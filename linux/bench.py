#!/usr/bin/env python3
"""Compare KVM snapshots, pswf restores and guest-observed pauses on one Linux host."""
import argparse
import contextlib
import datetime
import fcntl
import errno
import json
import os
from pathlib import Path
import platform
import re
import select
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
try:
    import baseline as wire  # Shared HTTP request format, serial reader and gap parser.
finally:
    sys.path.pop(0)  # Leave the Linux report module visible to other tools.

RV, BV, FC = "TachyonVM", "BloodVM", "Firecracker"
PREPARED = "BloodVM prepared"
RATES = (0, 5, -1)
RESTORE_MODES = {b"F": "kvm-lazy", b"E": "eager", b"D": "demand"}
MIB = 1 << 20
MEMORY = 512 * MIB
CLOCK = time.monotonic_ns


def rotated(items, step):
    i = step % len(items)
    return items[i:] + items[:i]


def load_packet(path):
    return wire.request("/snapshot/load", snapshot_path=str(path) + ".state", resume_vm=True,
                        mem_backend={"backend_path": str(path), "backend_type": "File"})


def save_packet(path, kind="Full"):
    return wire.request("/snapshot/create", snapshot_type=kind, snapshot_path=str(path) + ".state",
                        mem_file_path=str(path))


class Monitor(wire.Monitor):
    """Drain guest output while commands run, just as upstream client.h does."""
    def __init__(self, proc, api):
        super().__init__(proc, api)
        self.pending = bytearray()

    def response(self, size):
        deadline = time.monotonic() + 60
        while True:
            left = max(0, deadline - time.monotonic())
            ready = select.select([self.proc.stdout, self.api], [], [], left)[0]
            if not ready or left == 0:
                raise TimeoutError("monitor command timed out")
            if self.proc.stdout in ready:
                chunk = os.read(self.proc.stdout.fileno(), 4096)
                # A final piped reply can arrive together with serial EOF.
                if not chunk and self.api not in ready:
                    raise RuntimeError(f"monitor exited, serial tail: {self.pending[-1024:]!r}")
                self.pending.extend(chunk)
            if self.api in ready:
                chunk = os.read(self.api, size) if isinstance(self.api, int) else self.api.recv(size)
                if not chunk:
                    raise RuntimeError("monitor closed its control channel")
                return chunk

    def serial(self, seconds=None):
        data, self.pending = self.pending, bytearray()
        if seconds is not None or b"\x01" not in data:
            data.extend(super().serial(seconds))
        return data

    def call(self, packet):
        self.api.sendall(packet)
        data = b""
        while b"\r\n\r\n" not in data:
            data += self.response(4096)
        if data.splitlines()[0].split()[:2] != [b"HTTP/1.1", b"204"]:
            raise RuntimeError(f"{packet.splitlines()[0]!r}: {data!r}")


class Pipe(Monitor):
    """TachyonVM returns 'K' on a dedicated descriptor, never on guest stdout."""
    def read_ack(self, count):
        data = b""
        while len(data) < count:
            data += self.response(count - len(data))
        return data

    def ack(self):
        if self.read_ack(1) != b"K":
            raise RuntimeError("TachyonVM command failed")

    def command(self, op):
        self.proc.stdin.write(op)
        self.ack()


@contextlib.contextmanager
def tachyon(cfg, path, init=None, extra=""):
    read_end, write_end = os.pipe()
    args = [cfg.tachyon, path, str(write_end)]
    if init:
        args += [cfg.assets / "Image", cfg.assets / (init + ".cpio"), wire.ARGS + extra]
    try:
        launched = CLOCK()
        with subprocess.Popen(args, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              bufsize=0, pass_fds=(write_end,)) as proc:
            os.close(write_end)
            write_end = None
            try:
                vm = Pipe(proc, read_end)
                vm.launched_ns = launched
                vm.ack()
                if init:
                    vm.command(b"B")
                    vm.serial()
                yield vm
                observe(cfg, RV, proc.pid)
                proc.stdin.close()
                if proc.wait(timeout=15):
                    raise RuntimeError("TachyonVM exited abnormally")
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(read_end)
        if write_end is not None:
            os.close(write_end)


@contextlib.contextmanager
def upstream(cfg, name, init=None, extra=""):
    binary = cfg.assets / ("firecracker" if name == FC else "bloodvm")
    # Keep the AF_UNIX path short even for snapshots on deeply nested mounts.
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="rv-api-") as directory:
        sock = directory + "/api"
        args = [binary, "--api-sock", sock, "--log-path", "/dev/null"]
        launched = CLOCK()
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc, \
                socket.socket(socket.AF_UNIX) as api:
            try:
                deadline = time.monotonic() + 10
                api.settimeout(60)
                while True:
                    try:
                        api.connect(sock)
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if proc.poll() is not None or time.monotonic() >= deadline:
                            raise RuntimeError(f"{name} API socket unavailable")
                        time.sleep(0.0001)
                vm = Monitor(proc, api)
                vm.launched_ns = launched
                if init:
                    vm.call(wire.request("/machine-config", vcpu_count=1, mem_size_mib=512,
                                         track_dirty_pages=init == "busy"))
                    vm.call(wire.request("/boot-source", kernel_image_path=str(cfg.assets / "Image"),
                                         initrd_path=str(cfg.assets / (init + ".cpio")),
                                         boot_args=wire.ARGS + extra))
                    vm.call(wire.request("/actions", action_type="InstanceStart"))
                    vm.serial()
                yield vm
                observe(cfg, BV if name == PREPARED else name, proc.pid)
            finally:
                proc.kill()
                proc.wait()


def launch(cfg, name, path, init=None, extra=""):
    if name == RV:
        return tachyon(cfg, path, init, extra)
    return upstream(cfg, name, init, extra)


def snapshot(cfg, name, path):
    fresh, overwrite = [], []
    packet = save_packet(path)
    with launch(cfg, name, path, "restored") as vm:
        vm.serial(0.3)
        if name == RV:
            vm.command(b"P")
        else:
            vm.call(wire.PAUSE)
        for _ in range(cfg.runs):
            path.unlink(missing_ok=True)
            for series in (fresh, overwrite):
                start = CLOCK()
                if name == RV:
                    vm.command(b"S")
                else:
                    vm.call(packet)
                series.append((CLOCK() - start) / 1e6)
                if series is fresh:
                    fresh_bytes = path.stat().st_blocks * 512
        if name == RV:
            vm.command(b"I")  # Compare decoded bytes against the paused original.
    os.sync()
    info = path.stat()
    if name != RV and info.st_size != MEMORY:
        raise RuntimeError(f"{name} returned a short memory file")
    state = Path(str(path) + ".state").stat() if name != RV else None
    return dict(snapshot_ms=fresh, overwrite_ms=overwrite, fresh_allocated_bytes=fresh_bytes,
                allocated_bytes=info.st_blocks * 512, logical_bytes=info.st_size,
                state_bytes=state.st_size if state else 0,
                state_allocated_bytes=state.st_blocks * 512 if state else 0,
                verified_idle_snapshot=name == RV,
                restore_us={key: [] for key in ("answer", "p", "s", "w", "f",
                                                   "launch_answer", "launch_p", "sleep_before_p")})


def restore_mode(vm):
    vm.command(b"M")
    byte = vm.read_ack(1)
    if byte not in RESTORE_MODES:
        raise RuntimeError(f"unexpected restore mode {byte!r}")
    return RESTORE_MODES[byte]


def restore(cfg, name, path, timings, *, ping_only=False):
    packet = load_packet(path)
    with launch(cfg, name, path) as vm:
        for key in ("p" if ping_only else "pswf"):
            op = key.encode()
            sleep_begin = CLOCK()
            time.sleep(0.005)
            start = CLOCK()
            if name == RV:
                # B queues 'p' as part of restore, before the guest runs.
                vm.command(b"B" if key == "p" else op)
            else:
                vm.proc.stdin.write(op)
                if key == "p":
                    vm.call(packet)
            if key == "p":
                timings["answer"].append((CLOCK() - start) / 1e3)
            vm.serial()
            timings[key].append((CLOCK() - start) / 1e3)
            if key == "p":
                # Also account for process startup, connection and readiness.
                # Subtract only the deliberate 5 ms sleep, including oversleep.
                setup_us = (sleep_begin - vm.launched_ns) / 1e3
                timings["sleep_before_p"].append((start - sleep_begin) / 1e3)
                for label in ("answer", "p"):
                    timings["launch_" + label].append(setup_us + timings[label][-1])
        if name == RV:
            return restore_mode(vm)


def live_image(path, *, remove=False):
    """Account for a legacy file or the exact, flat TachyonVM live directory."""
    try:
        root = path.lstat()
    except FileNotFoundError:
        if remove:
            return 0
        raise
    if stat.S_ISREG(root.st_mode):
        if remove:
            path.unlink()
        return root.st_blocks * 512
    if not stat.S_ISDIR(root.st_mode):
        raise RuntimeError(f"unexpected live checkpoint type: {path}")
    names = ("0", "1", "2", "header")
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        if not os.path.samestat(root, os.fstat(fd)) or set(os.listdir(fd)) != set(names):
            raise RuntimeError(f"unexpected live checkpoint contents: {path}")
        parts = [os.stat(name, dir_fd=fd, follow_symlinks=False) for name in names]
        if not all(stat.S_ISREG(part.st_mode) for part in parts):
            raise RuntimeError(f"non-regular live checkpoint member: {path}")
        if remove:
            # Validate the whole set first. Never walk subdirectories or links.
            for name in names:
                os.unlink(name, dir_fd=fd)
            if not os.path.samestat(root, path.lstat()):
                raise RuntimeError(f"live checkpoint replaced: {path}")
            path.rmdir()
        return (root.st_blocks + sum(part.st_blocks for part in parts)) * 512
    finally:
        os.close(fd)


def take(vm, name, path, stay=False):
    """Match tests/live.c: unlink, optional pre-copy, pause, finish and resume."""
    if name == RV:
        live_image(path, remove=True)
        vm.command(b"C")
        return
    path.unlink(missing_ok=True)
    if name == PREPARED:
        vm.call(wire.request("/snapshot/prepare", mem_file_path=str(path)))
    vm.call(wire.PAUSE)
    vm.call(save_packet(path, "Diff" if name == PREPARED else "Full"))
    if not stay:
        vm.call(wire.RESUME)


def compare_memory(before, prepared, reference, size=MEMORY):
    """Check *all* bytes of a prepared file and count pages changed during pre-copy."""
    changed = 0
    if any(p.stat().st_size != size for p in (before, prepared, reference)):
        raise RuntimeError("incomplete comparison image")
    with before.open("rb") as old, prepared.open("rb") as copy, reference.open("rb") as full:
        for offset in range(0, size, MIB):
            now = full.read(MIB)
            then = old.read(MIB)
            if len(now) != min(MIB, size - offset) or len(then) != len(now) or copy.read(MIB) != now:
                raise RuntimeError(f"prepared snapshot differs from Full near byte {offset}")
            if now != then:
                changed += sum(now[i:i+4096] != then[i:i+4096] for i in range(0, len(now), 4096))
    return changed


def verify_live(vm, name, path):
    if name == RV:
        live_image(path, remove=True)
        vm.command(b"V")
        vm.command(b"X")
        return int.from_bytes(vm.read_ack(4), "little")
    # Compare prepared+Diff with a second Full save at the same paused instant.
    before, reference = path.parent / "before", path.parent / "reference"
    vm.call(wire.PAUSE)
    vm.call(save_packet(before))
    vm.call(wire.RESUME)
    take(vm, PREPARED, path, stay=True)
    vm.call(save_packet(reference))
    changed = compare_memory(before, path, reference)
    vm.call(wire.RESUME)
    return changed


def clock_probes(vm, name):
    """Validate guest progress separately from timed samples, including serial loss."""
    vm.gap(0.35)
    attempts = []
    # Two distinct pulse lengths make old boot or restore output a poor match.
    # Retry only an untimed control pulse if its serial report is missing.
    for target in (25, 55):
        for _ in range(3):
            begin = CLOCK()
            if name == RV:
                vm.command(b"P")
            else:
                vm.call(wire.PAUSE)
            paused = CLOCK()
            vm.serial(0.001)  # Drain pending output while the vCPU is stopped.
            vm.partial_line = b""
            time.sleep(max(0.0, target / 1000 - (CLOCK() - paused) / 1e9))
            held = (CLOCK() - paused) / 1e6
            if name == RV:
                vm.command(b"U")
            else:
                vm.call(wire.RESUME)
            elapsed = (CLOCK() - begin) / 1e6
            lines = vm.serial(0.3)
            gaps = [int(us) / 1000 for us in re.findall(rb"gap (\d+)\r?\n", lines)]
            # The vCPU stopped no later than the pause acknowledgement and
            # resumed no earlier than the resume request. Allow scheduling jitter.
            matched = next((x for x in gaps if held - 5 <= x <= elapsed + 20), None)
            attempts.append(dict(target_ms=target, held_ms=held, elapsed_ms=elapsed,
                                 gaps_ms=gaps, matched_ms=matched))
            if matched is not None:
                break
        else:
            raise RuntimeError(f"{name}: restored guest missed {target} ms clock probe: {attempts}")
    return attempts


def live(cfg, name, path, rate):
    gaps, total, changed = [], [], []
    with launch(cfg, name, path, "busy", f" MIB=200 WINDOW=64 RATE={rate}") as vm:
        vm.gap(0.2)
        for _ in range(cfg.runs + 1):
            start = CLOCK()
            take(vm, name, path)
            total.append((CLOCK() - start) / 1e6)
            gaps.append(vm.gap(0.1))
        quiet = vm.gap(0.3)
        size = live_image(path) if name == RV else path.stat().st_blocks * 512
        # Verification writes a *different* checkpoint to the normal path. Keep
        # the last timed save for the independent restore and clock checks.
        timed = path
        if name in (RV, PREPARED):
            timed = path.with_name("timed")
            path.rename(timed)
            if name == PREPARED:
                Path(str(path) + ".state").rename(str(timed) + ".state")
            for _ in range(cfg.checks):
                changed.append(verify_live(vm, name, path))
                vm.gap(0.01)
            if rate and changed and not any(changed):
                raise RuntimeError(f"{name}: busy guest made no changes during validation")
    with launch(cfg, name, timed) as vm:
        if name == RV:
            vm.command(b"L")
        else:
            vm.call(load_packet(timed))
        probes = clock_probes(vm, name)
        mode = restore_mode(vm) if name == RV else "file"
    return dict(first_gap_ms=gaps[0], gap_ms=gaps[1:], first_total_ms=total[0],
                total_ms=total[1:], quiet_gap_ms=quiet, allocated_bytes=size,
                changed_4k_pages=changed, restore_mode=mode, probe_source="last_timed_save",
                probe_ms=probes[-1]["matched_ms"], clock_probes=probes,
                probe_attempts_ms=[p["matched_ms"] or 0 for p in probes])


def one_round(cfg, index):
    names = rotated([RV, BV, FC], index)
    modes = [RV, PREPARED, BV, FC]
    snapshots = {}
    with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-idle-") as tmp:
        for name in names:
            print(f"Round {index + 1}, saving {name}", file=sys.stderr)
            snapshots[name] = snapshot(cfg, name, Path(tmp) / name)
        # Rotate the three fresh processes on each restore, as in restore.c.
        for i in range(cfg.runs):
            for name in rotated(names, i):
                mode = restore(cfg, name, Path(tmp) / name, snapshots[name]["restore_us"])
                if name == RV:
                    snapshots[name].setdefault("restore_modes", []).append(mode)
    busy = {}
    for j, rate in enumerate(RATES):
        samples = {}
        for name in rotated(modes, index + j):
            print(f"Round {index + 1}, live rate {rate}, {name}", file=sys.stderr)
            with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-live-") as tmp:
                samples[name] = live(cfg, name, Path(tmp) / "memory", rate)
        busy[str(rate)] = samples
    return dict(snapshots=snapshots, live=busy)


def credentials(pid="self"):
    """Read the subject's effective credentials without asking for privileges."""
    status = Path(f"/proc/{pid}/status").read_text().splitlines()
    fields = dict(line.split(":", 1) for line in status if ":" in line)
    return dict(euid=int(fields["Uid"].split()[1]), cap_eff=fields["CapEff"].strip(),
                seccomp=int(fields.get("Seccomp", "-1")))


def observe(cfg, name, pid):
    # Sample after timing, while the actual monitor is still running.
    item = credentials(pid)
    records = cfg.process_credentials.setdefault(name, [])
    for record in records:
        if record["credentials"] == item:
            record["instances"] += 1
            return
    records.append(dict(credentials=item, instances=1))


def userfaultfd():
    node = "/dev/userfaultfd"
    sysctl = Path("/proc/sys/vm/unprivileged_userfaultfd")
    try:
        setting = int(sysctl.read_text())
    except OSError:
        setting = None
    result = dict(unprivileged_sysctl=setting, present=os.path.exists(node),
                  readable=os.access(node, os.R_OK, effective_ids=True),
                  writable=os.access(node, os.W_OK, effective_ids=True), access_acl=None)
    if result["present"]:
        result["mode"] = f"{os.stat(node).st_mode & 0o777:04o}"
        try:
            os.getxattr(node, "system.posix_acl_access")
            result["access_acl"] = True
        except OSError as exc:
            if exc.errno == errno.ENODATA:
                result["access_acl"] = False
    return result


def conditions(path):
    # Keep volatile observations outside the host identity used for pooling.
    info = dict(line.split(":", 1) for line in Path("/proc/meminfo").read_text().splitlines())
    return dict(load_average=list(os.getloadavg()), snapshot_free_bytes=shutil.disk_usage(path).free,
                available_mem_kib=int(info["MemAvailable"].split()[0]))


def filesystem(path):
    # Read the innermost covering mount. /proc escapes spaces, tabs and backslashes.
    best = (0, "unknown")
    for line in Path("/proc/self/mountinfo").read_text().splitlines():
        mount, info = line.split(" - ", 1)
        raw = mount.split()[4]
        point = Path(re.sub(r"\\([0-7]{3})", lambda m: chr(int(m[1], 8)), raw))
        if point == path or point in path.parents:
            best = max(best, (len(point.parts), info.split()[0]))
    return best[1]


def environment(cfg):
    if platform.system() != "Linux" or platform.machine() not in ("x86_64", "aarch64"):
        raise SystemExit("Run this benchmark under Linux on x86_64 or aarch64 with /dev/kvm.")
    try:
        with open("/dev/kvm", "r+b", buffering=0) as kvm:
            if fcntl.ioctl(kvm.fileno(), 0xAE00) != 12:  # KVM_GET_API_VERSION
                raise SystemExit("Unexpected KVM API version")
    except OSError as exc:
        raise SystemExit(f"KVM unavailable: {exc}") from exc
    cfg.dir.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(cfg.dir).free < 2 << 30:
        raise SystemExit(f"Need at least 2 GiB free in {cfg.dir} for the snapshot comparisons.")
    cpu = platform.machine()
    for line in Path("/proc/cpuinfo").read_text().splitlines():
        label, _, val = line.partition(":")
        if label.strip() in ("model name", "Hardware", "CPU part"):
            cpu = val.strip()
            break
    thp = Path("/sys/kernel/mm/transparent_hugepage/enabled")
    files = [cfg.tachyon, cfg.assets / "bloodvm", cfg.assets / "firecracker"]
    for binary in files:
        if not os.access(binary, os.X_OK):
            raise SystemExit(f"Missing executable: {binary}")
    versions = {}
    for binary in files[1:]:
        version = subprocess.check_output([binary, "--version"], text=True, timeout=10,
                                          stderr=subprocess.STDOUT)
        versions[binary.name] = version.strip().partition("\n")[0] or "unknown"
    return dict(backend="KVM", cpu=cpu, arch=platform.machine(), kernel=platform.release(),
                credentials=credentials(), userfaultfd=userfaultfd(), host_page_bytes=os.sysconf("SC_PAGE_SIZE"),
                host_logical_cpus=len(os.sched_getaffinity(0)), cpu_affinity=sorted(os.sched_getaffinity(0)),
                host_mem_kib=int(Path("/proc/meminfo").read_text().splitlines()[0].split()[1]),
                filesystem=filesystem(cfg.dir), thp=thp.read_text().strip() if thp.exists() else "unknown",
                vcpus=1, mib=512, boot_args=wire.ARGS, versions=versions,
                binaries_sha256={key: wire.digest(p) for key, p in
                                 zip(("tachyonvm", "bloodvm", "firecracker"), files)},
                assets_sha256={p: wire.digest(cfg.assets / p) for p in ("Image", "busy.cpio", "restored.cpio")})


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--runs", type=int, default=9, help="paired trials per round plus a first live save")
    p.add_argument("--rounds", type=int, default=1, help="new VMs and snapshots per round")
    p.add_argument("--checks", type=int, default=1, help="extra live verifications per mode and rate")
    p.add_argument("--dir", type=Path, default=ROOT / "build/linux", help="snapshot filesystem")
    p.add_argument("--assets", type=Path, default=ROOT / ".assets/linux" / platform.machine())
    p.add_argument("--tachyon", type=Path, default=ROOT / "build/linux/tachyonvm")
    p.add_argument("--output", type=Path)
    cfg = p.parse_args()
    if min(cfg.runs, cfg.rounds, cfg.checks) < 1:
        p.error("runs, rounds and checks must be positive")
    cfg.dir, cfg.assets, cfg.tachyon = cfg.dir.resolve(), cfg.assets.resolve(), cfg.tachyon.resolve()
    cfg.process_credentials = {}
    report = dict(schema=2, started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  environment=environment(cfg), runs=cfg.runs, checks=cfg.checks, rounds=[],
                  live_preparation=("fork" if platform.machine() == "aarch64" else
                                    "on-demand" if "TACHYON_ON_DEMAND" in os.environ else "background"),
                  process_credentials=cfg.process_credentials,
                  gap_note="0 means no guest gap of at least 500 us was received. Serial output can be lost.")
    for i in range(cfg.rounds):
        before = conditions(cfg.dir)
        data = one_round(cfg, i)
        data["host_before"] = before
        data["host_after"] = conditions(cfg.dir)
        report["rounds"].append(data)
        if cfg.output:
            cfg.output.parent.mkdir(parents=True, exist_ok=True)
            cfg.output.write_text(json.dumps(report, indent=2) + "\n")
    if not cfg.output:
        print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
