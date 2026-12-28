#!/usr/bin/env python3
"""Measure TachyonVM and the original BloodVM on the same guest binaries."""
import argparse
import contextlib
import datetime
import json
import os
from pathlib import Path
import platform
import select
import statistics
import subprocess
import sys
import tempfile
import time

import baseline as blood

ROOT = Path(__file__).resolve().parents[1]
CLOCK = time.monotonic_ns
RATES = [0, 5, -1]


class Monitor(blood.Monitor):
    def ack(self):
        if not select.select([self.api], [], [], 20)[0]:
            raise TimeoutError("monitor did not respond")
        if os.read(self.api, 1) != b"K":
            raise RuntimeError("monitor stopped")

    def command(self, op):
        self.proc.stdin.write(op)
        self.ack()


@contextlib.contextmanager
def launch(path, guest=None, extra=""):
    r, w = os.pipe()
    argv = [ROOT / "build/tachyonvm", path, str(w)]
    if guest:
        argv += [blood.ASSETS / (guest + ".cpio"), blood.ARGS + extra]
    try:
        with subprocess.Popen(argv, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              bufsize=0, pass_fds=(w,)) as proc:
            os.close(w)
            w = None
            vm = Monitor(proc, r)
            try:
                vm.ack()
                if guest:
                    vm.command(b"B")
                    vm.serial()
                yield vm
                proc.stdin.close()
                if proc.wait(timeout=5):
                    raise RuntimeError("monitor exited abnormally")
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(r)
        if w is not None:
            os.close(w)


def restore(tmp, runs):
    path = tmp / "idle.rv"
    fresh, overwrite = [], []
    with launch(path, "restored") as vm:
        vm.serial(0.3)
        vm.command(b"P")
        for _ in range(runs):
            path.unlink(missing_ok=True)
            for series in (fresh, overwrite):
                start = CLOCK()
                vm.command(b"S")
                series.append((CLOCK() - start) / 1e6)
                if series is fresh:
                    fresh_bytes = path.stat().st_blocks * 512
        # Outside timing. Decode into an independent mapping, including holes.
        vm.command(b"I")
    os.sync()
    info = path.stat()
    timings = {k: [] for k in ("answer", "p", "s", "w", "f")}
    for _ in range(runs):
        with launch(path) as vm:
            for key in "pswf":
                time.sleep(0.005)
                start = CLOCK()
                vm.command(b"B" if key == "p" else key.encode())
                if key == "p":
                    timings["answer"].append((CLOCK() - start) / 1e3)
                vm.serial()
                timings[key].append((CLOCK() - start) / 1e3)
    return dict(snapshot_ms=fresh, overwrite_ms=overwrite, fresh_allocated_bytes=fresh_bytes,
                allocated_bytes=info.st_blocks * 512, logical_bytes=info.st_size,
                state_bytes=0, verified_idle_snapshot=True, restore_us=timings)


def live(tmp, runs, rate, checks):
    path = tmp / "live.rv"
    gaps, total, changed = [], [], []
    with launch(path, "busy", f" MIB=200 WINDOW=64 RATE={rate}") as vm:
        vm.serial(0.2)
        for _ in range(runs + 1):
            start = CLOCK()
            path.unlink(missing_ok=True)
            vm.command(b"C")
            total.append((CLOCK() - start) / 1e6)
            gaps.append(vm.gap(0.1))
        quiet_gap = vm.gap(0.3)
        size = path.stat().st_blocks * 512
        for _ in range(checks):
            vm.command(b"V")
            vm.command(b"X")
            count = os.read(vm.api, 4)
            if len(count) != 4:
                raise RuntimeError("missing validation result")
            changed.append(int.from_bytes(count, "little"))
            vm.serial(0.01)
    # Boot from the live image in a separate process. Force a detectable
    # pause and check that Linux userspace is still timing and reporting gaps.
    with launch(path) as vm:
        vm.command(b"L")
        vm.serial(0.1)
        vm.command(b"P")
        time.sleep(0.025)
        vm.command(b"U")
        if vm.gap(0.1) < 10:
            raise RuntimeError("restored live guest failed its clock probe")
    if rate and checks and not any(changed):
        raise RuntimeError("busy guest did not modify any memory")
    return dict(first_gap_ms=gaps[0], gap_ms=gaps[1:], first_total_ms=total[0],
                total_ms=total[1:], quiet_gap_ms=quiet_gap, allocated_bytes=size,
                verified_snapshots=checks, changed_4k_pages=changed, resumed=True)


def summary(result):
    med = statistics.median_high
    def gap(ms):
        return f"{ms:.3f}" if ms else "<0.500"
    for name, r in result["results"].items():
        print(f"{name}   {r['fresh_allocated_bytes'] / 2**20:.2f} MiB fresh, "
              f"{r['allocated_bytes'] / 2**20:.2f} MiB overwritten", file=sys.stderr)
        print(f"  save {med(r['snapshot_ms']):.3f} ms, overwrite {med(r['overwrite_ms']):.3f} ms",
              file=sys.stderr)
        print("  " + "  ".join(f"{k} {med(v)/1e3:.3f} ms" for k, v in r["restore_us"].items()),
              file=sys.stderr)
        for rate, v in r["live"].items():
            print(f"  rate {rate:>2} first gap {gap(v['first_gap_ms'])} ms, "
                  f"repeat {gap(med(v['gap_ms']))} ms, elapsed {med(v['total_ms']):.3f} ms",
                  file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=9)
    parser.add_argument("--checks", type=int, default=1, help="extra live snapshots checked per rate")
    parser.add_argument("--baseline-first", action="store_true", help="reverse measurement order")
    parser.add_argument("--compare", action="store_true", help="also build and time the upstream monitor")
    parser.add_argument("--output", type=Path, help="save raw samples here instead of stdout")
    args = parser.parse_args()
    if args.runs < 1 or args.checks < 0:
        parser.error("expected positive runs and nonnegative checks")
    if args.compare:
        blood.build()
        subprocess.run(["codesign", "--verify", blood.VMM], check=True)
    started = datetime.datetime.now(datetime.timezone.utc).isoformat()
    names = ["TachyonVM", "BloodVM"] if args.compare else ["TachyonVM"]
    if args.baseline_first:
        names.reverse()
    results = {}
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tachyon-") as directory:
        tmp = Path(directory)
        for name in names:
            print(f"Measuring {name} snapshots and restores", file=sys.stderr)
            results[name] = (restore if name == "TachyonVM" else blood.restore)(tmp, args.runs)
            results[name]["live"] = {}
        for i, rate in enumerate(RATES):
            for name in (names[::-1] if i % 2 == 0 else names):
                print(f"Measuring {name} live rate {rate}", file=sys.stderr)
                sample = (live(tmp, args.runs, rate, args.checks) if name == "TachyonVM" else
                          blood.live(tmp, args.runs, rate))
                results[name]["live"][str(rate)] = sample
    report = dict(started_utc=started, cpu=subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip(),
                  macos=platform.mac_ver()[0], backend="Hypervisor.framework", runs=args.runs,
                  mib=512, vcpus=1, bloodvm_revision=blood.REV, first_monitor=names[0],
                  gap_note="0 means no gap reached the 500 us guest reporting threshold",
                  binaries_sha256={f: blood.digest(ROOT / "build" / f) for f in ("tachyonvm", "rv-store")},
                  assets_sha256={f: blood.digest(blood.ASSETS/f) for f in ("Image", "busy.cpio", "restored.cpio")},
                  results=results)
    if args.compare:
        report["binaries_sha256"]["bloodvm"] = blood.digest(blood.VMM)
    summary(report)
    data = json.dumps(report, indent=2) + "\n"
    if args.output:
        args.output.write_text(data)
    else:
        print(data, end="")


if __name__ == "__main__":
    main()
