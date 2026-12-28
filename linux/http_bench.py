#!/usr/bin/env python3
"""Run the same Unix-socket HTTP workload on three x86-64 KVM monitors."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import platform
import re
import resource
import socket
import subprocess
import sys
import tempfile
import time

if __package__:
    from . import bench
else:
    import bench

RV, BV, FC = NAMES = (bench.RV, bench.BV, bench.FC)
PREPARED = {RV + " prepared": RV, BV + " prepared": BV}
clock, wire = bench.CLOCK, bench.wire


def binaries(cfg):
    return {RV: cfg.tachyon, BV: cfg.assets / "bloodvm", FC: cfg.assets / "firecracker"}


def hashes(cfg):
    files = [*binaries(cfg).values(), cfg.tachyon.with_name("tachyonvm-api-worker")]
    files.extend(cfg.assets / name for name in ("Image", "busy.cpio", "restored.cpio"))
    return {p.name: wire.digest(p) for p in files}


def check_identity(pid="self"):
    info = bench.credentials(pid)
    if not info["euid"] or info["euid"] != os.geteuid() or int(info["cap_eff"], 16):
        raise RuntimeError("Run controller and monitors under one non-root user with no effective capabilities")


def check_permissions():
    check_identity()
    uffd = bench.userfaultfd()
    if uffd["readable"] or uffd["writable"] or uffd["unprivileged_sysctl"] != 0:
        raise RuntimeError("Use a host without unprivileged userfaultfd or device access")


def observe(cfg, name, pid):
    # Read credentials after the timed workload, before shutting the VMM down.
    check_identity(pid)
    cfg.counts[name] += 1
    if name == RV:
        children = Path(f"/proc/{pid}/task/{pid}/children").read_text().split()
        if len(children) != 1:
            raise RuntimeError("Expected one TachyonVM worker")
        check_identity(int(children[0]))
        cfg.counts[RV + " worker"] += 1


@contextlib.contextmanager
def launch(cfg, name):
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tvm-http-") as tmp, \
            socket.socket(socket.AF_UNIX) as client:
        sock = tmp + "/api"
        args = [binaries(cfg)[name], "--api-sock", sock, "--log-path", "/dev/null"]
        client.settimeout(60)
        started = clock()
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc:
            try:
                while True:
                    try:
                        client.connect(sock)
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if proc.poll() is not None or clock() - started > 10_000_000_000:
                            raise RuntimeError(f"{name} failed to open the API socket")
                        time.sleep(0.0001)
                ready = (clock() - started) / 1e6
                vm = bench.Monitor(proc, client)
                vm.ready_ms = ready
                vm.launched_ns = started
                yield vm
                observe(cfg, name, proc.pid)
            finally:
                # Let the server reap its own workers so their CPU is included.
                proc.terminate()
                try:
                    status = proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise
                if name == RV and status != 0 and sys.exc_info()[0] is None:
                    raise RuntimeError(f"TachyonVM did not shut down cleanly ({status})")


def ack(vm):
    if vm.serial().count(b"\x01") != 1:
        raise RuntimeError("Expected exactly one guest acknowledgement")


def boot(cfg, vm, rate=None):
    busy = rate is not None
    init = "busy.cpio" if busy else "restored.cpio"
    args = wire.ARGS + (f" MIB=200 WINDOW=64 RATE={rate}" if busy else "")
    vm.call(wire.request("/machine-config", vcpu_count=1, mem_size_mib=512, track_dirty_pages=busy))
    vm.call(wire.request("/boot-source", kernel_image_path=str(cfg.assets / "Image"),
                         initrd_path=str(cfg.assets / init), boot_args=args))
    vm.call(wire.request("/actions", action_type="InstanceStart"))
    ack(vm)


def pair(path):
    return path, Path(str(path) + ".state")


def allocated(path):
    stats = [file.stat() for file in pair(path)]
    if any(s.st_size <= 0 for s in stats):
        raise RuntimeError("Missing snapshot data")
    return sum(s.st_blocks for s in stats) * 512


def snapshot(cfg, name, path):
    result = dict(fresh_ms=[], overwrite_ms=[], restore=[])
    packet = bench.save_packet(path)
    with launch(cfg, name) as vm:
        boot(cfg, vm)
        vm.serial(0.3)
        vm.call(wire.PAUSE)
        for _ in range(cfg.runs):
            for file in pair(path):
                file.unlink(missing_ok=True)
            for metric in ("fresh_ms", "overwrite_ms"):
                start = clock()
                vm.call(packet)
                result[metric].append((clock() - start) / 1e6)
                result["allocated_bytes"] = allocated(path)
    return result


def cpu_ms():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return (usage.ru_utime + usage.ru_stime) * 1000


def restore(cfg, name, path):
    load = bench.load_packet(path)
    before = cpu_ms()
    with launch(cfg, name) as vm:
        sample = dict(ready=vm.ready_ms)
        for key in "pswf":
            op = key.encode()
            # Start the load immediately. No startup work can be hidden
            # behind a deliberate wait after the client connects.
            if key != "p":
                time.sleep(0.005)
            start = clock()
            if key == "p":
                sample["launch_to_request"] = (start - vm.launched_ns) / 1e6
            vm.proc.stdin.write(op)
            if key == "p":
                vm.call(load)
                sample["answer"] = (clock() - start) / 1e6
            ack(vm)
            sample[key] = (clock() - start) / 1e6
        for key in ("answer", "p"):
            sample["launch_" + key] = sample["launch_to_request"] + sample[key]
    sample["cpu_ms"] = cpu_ms() - before
    return sample


def idle_round(cfg, index):
    order = bench.rotated(list(NAMES), index)
    trials = [bench.rotated(order, j) for j in range(cfg.runs)]
    with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="idle-") as tmp:
        # Each monitor gets the same length filename and the same storage.
        images = {name: Path(tmp) / f"ram{i}" for i, name in enumerate(NAMES)}
        results = {name: snapshot(cfg, name, images[name]) for name in order}
        for trial in trials:
            for name in trial:
                results[name]["restore"].append(restore(cfg, name, images[name]))
    return dict(order=order, restore_order=trials, monitors=results)


def save_live(vm, path, prepared):
    for file in pair(path):
        file.unlink(missing_ok=True)
    pre = wire.request("/snapshot/prepare", mem_file_path=str(path))
    packet = bench.save_packet(path, "Diff" if prepared else "Full")
    start = clock()
    if prepared:
        vm.call(pre)
    pause = clock() if prepared else start
    vm.call(wire.PAUSE)
    vm.call(packet)
    vm.call(wire.RESUME)
    done = clock()
    # The busy guest reports only gaps >= 500 us. Never treat silence as zero.
    return dict(total_ms=(done - start) / 1e6, paused_ms=(done - pause) / 1e6,
                gap_ms=vm.gap(0.1) or None)


def probe(vm):
    # Require a live clock in a fresh restore of the last timed image. Retry
    # only this untimed pulse if serial output is lost.
    vm.gap(0.1)
    for _ in range(3):
        start = clock()
        vm.call(wire.PAUSE)
        paused = clock()
        vm.serial(0.001)
        time.sleep(max(0, 0.025 - (clock() - paused) / 1e9))
        held = (clock() - paused) / 1e6
        vm.call(wire.RESUME)
        elapsed = (clock() - start) / 1e6
        for us in re.findall(rb"gap (\d+)\r?\n", vm.serial(0.1)):
            gap = int(us) / 1000
            if held - 5 <= gap <= elapsed + 20:
                return gap
    raise RuntimeError("Restored guest failed clock probe")


def live(cfg, mode, rate):
    name = PREPARED.get(mode, mode)
    with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="live-") as tmp:
        path = Path(tmp) / "memory"
        with launch(cfg, name) as vm:
            boot(cfg, vm, rate)
            vm.gap(0.2)
            saves = [save_live(vm, path, mode in PREPARED) for _ in range(cfg.repeats + 1)]
            size = allocated(path)
        with launch(cfg, name) as vm:
            vm.call(bench.load_packet(path))
            pulse = probe(vm)
    return dict(saves=saves, allocated_bytes=size, probe_ms=pulse)


def live_round(cfg, index, j):
    modes = list(NAMES) + (list(PREPARED) if cfg.prepared else [])
    order = bench.rotated(modes, index + j)
    rate = cfg.rates[j]
    samples = {}
    for mode in order:
        print(f"Busy round {index+1}, rate {rate}, {mode}", file=sys.stderr, flush=True)
        samples[mode] = live(cfg, mode, rate)
    return dict(rate=rate, order=order, monitors=samples)


def run(cfg):
    if sys.platform != "linux" or platform.machine() != "x86_64":
        raise RuntimeError("Requires an x86-64 Linux KVM host")
    cfg.assets = bench.ROOT / ".assets/linux/x86_64"
    cfg.tachyon = bench.ROOT / "build/linux/tachyonvm-api"
    cfg.counts = dict.fromkeys([*NAMES, RV + " worker"], 0)
    check_permissions()
    env = bench.environment(cfg)
    config = {k: getattr(cfg, k) for k in ("idle_rounds", "runs", "live_rounds", "rates", "repeats", "prepared")}
    config.update(filesystem=env["filesystem"], vcpus=1, mib=512)
    result = dict(schema=1, config=config, sha256=hashes(cfg), idle=[], live=[],
                  privileges=dict(non_root=True, effective_capabilities=False, userfaultfd_access=False,
                                  verified_processes=cfg.counts))
    for index in range(cfg.idle_rounds):
        print(f"Idle round {index+1}", file=sys.stderr, flush=True)
        result["idle"].append(idle_round(cfg, index))
        progress(cfg, result)
    for index in range(cfg.live_rounds):
        for j in range(len(cfg.rates)):
            result["live"].append(live_round(cfg, index, j))
            progress(cfg, result)
    check_permissions()
    if hashes(cfg) != result["sha256"]:
        raise RuntimeError("A monitor or guest binary changed during the trial")
    return result


def progress(cfg, result):
    # A failed or interrupted measurement is never published as complete.
    # Retain all completed rounds so failures can be investigated.
    cfg.output.parent.mkdir(parents=True, exist_ok=True)
    partial = cfg.output.with_suffix(".partial")
    partial.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--idle-rounds", type=int, default=4)
    parser.add_argument("--runs", type=int, default=15, help="restore and save pairs per idle round")
    parser.add_argument("--live-rounds", type=int, default=20)
    parser.add_argument("--repeats", type=int, default=1, help="additional saves per busy guest")
    parser.add_argument("--rates", nargs="+", type=int, choices=bench.RATES, default=list(bench.RATES))
    parser.add_argument("--prepared", action="store_true", help="also compare prepare plus Diff on both capable monitors")
    cfg = parser.parse_args()
    if (cfg.idle_rounds < 0 or cfg.live_rounds < 0 or not (cfg.idle_rounds or cfg.live_rounds)
            or cfg.runs < 1 or cfg.repeats < 1 or len(set(cfg.rates)) != len(cfg.rates)):
        parser.error("Use at least one round, positive runs and repeats, and distinct rates.")
    cfg.dir = cfg.dir.resolve()
    result = run(cfg)
    cfg.output.with_suffix(".partial").replace(cfg.output)


if __name__ == "__main__":
    main()
