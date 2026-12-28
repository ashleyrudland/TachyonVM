#!/usr/bin/env python3
"""Time steady HTTP replies around snapshots, using guest loopback on macOS."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import re
import statistics
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import baseline as blood
import bench as rv

INITRD = blood.ASSETS / "ubuntu.cpio"
EXTRA = " rootfstype=ramfs"
CLOCK = time.monotonic_ns


@contextlib.contextmanager
def service(tmp, monitor):
    path = tmp / "web.rv"
    if monitor == "TachyonVM":
        with rv.launch(path, "ubuntu", EXTRA) as vm:
            yield vm, lambda: vm.command(b"C")
    else:
        with blood.launch(tmp) as vm:
            vm.call(blood.request("/machine-config", vcpu_count=1, mem_size_mib=512,
                                  track_dirty_pages=True))
            vm.call(blood.request("/boot-source", kernel_image_path=str(blood.ASSETS / "Image"),
                                  initrd_path=str(INITRD), boot_args=blood.ARGS + EXTRA))
            vm.call(blood.request("/actions", action_type="InstanceStart"))
            vm.serial()
            create = blood.request("/snapshot/create", snapshot_type="Full",
                                   mem_file_path=str(path), snapshot_path=str(tmp / "state"))

            def save():
                vm.call(blood.PAUSE)
                vm.call(create)
                vm.call(blood.RESUME)
            yield vm, save


def measure(tmp, monitor, runs):
    samples = []
    with service(tmp, monitor) as (vm, save):
        events = []
        stop = threading.Event()

        def observe():
            partial = b""
            while not stop.is_set():
                chunk = os.read(vm.proc.stdout.fileno(), 4096)
                if not chunk:
                    return
                at = CLOCK()
                *lines, partial = (partial + chunk).split(b"\n")
                for line in lines:
                    m = re.fullmatch(rb"http (\d+)\r?", line)
                    if m:
                        events.append((at, int(m[1])))

        reader = threading.Thread(target=observe, daemon=True)
        reader.start()
        try:
            for n in range(runs):
                (tmp / "web.rv").unlink(missing_ok=True)
                time.sleep(.3)
                if len(events) < 10 or CLOCK() - events[-1][0] > 100_000_000:
                    raise RuntimeError("Python service stopped replying")
                first = len(events)
                start = CLOCK()
                save()
                saved = (CLOCK() - start) / 1e6
                time.sleep(.2)
                end = len(events)
                if end - first < 5 or CLOCK() - events[-1][0] > 100_000_000:
                    raise RuntimeError("insufficient HTTP replies after save")
                gaps = [(events[i][0] - events[i-1][0]) / 1e6 for i in range(first, end)]
                samples.append(dict(save_ms=saved, max_host_gap_ms=max(gaps),
                                    max_guest_gap_ms=max(e[1] for e in events[first:end]) / 1e3,
                                    replies=end-first, usual_ms=statistics.median(gaps)))
        finally:
            stop.set()
            reader.join(timeout=1)
    return samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=11)
    parser.add_argument("--output", type=Path, default=ROOT / "build/web.json")
    args = parser.parse_args()
    if args.runs <= 0:
        parser.error("expected positive runs")
    blood.build()
    data = {}
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        for name in ["TachyonVM", "BloodVM"]:
            trials = measure(Path(tmp), name, args.runs)
            data[name] = {"medians": {k: statistics.median(x[k] for x in trials)
                                       for k in trials[0]}, "trials": trials}
            print(name, data[name]["medians"], file=sys.stderr)
    report = dict(backend="Apple HVF", vcpus=1, guest_mib=512, ubuntu="24.04",
                  initrd_sha256=blood.digest(INITRD), bloodvm_revision=blood.REV,
                  method="Guest loopback HTTP plus host serial observation, same service source, no TAP",
                  results=data)
    args.output.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
