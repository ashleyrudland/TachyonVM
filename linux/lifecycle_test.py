#!/usr/bin/env python3
"""Exercise a whole KVM checkpoint chain outside the timed workload."""

import argparse
from pathlib import Path
import platform
import tempfile

import bench


def check(cfg):
    print("Monitor SHA256", bench.wire.digest(cfg.tachyon))
    with tempfile.TemporaryDirectory(dir=cfg.dir, prefix="rv-chain-") as work:
        path = Path(work) / "image"
        for generation in range(3):
            init = None if generation else "busy"
            with bench.tachyon(cfg, path, init, " MIB=200 WINDOW=64 RATE=-1") as vm:
                if generation:
                    # Queue the pause before KVM can execute an instruction.
                    # Restoring the clock updates its shared page, so
                    # capture a fresh paused reference before comparing.
                    vm.proc.stdin.write(b"LPSI")
                    for _ in range(4):
                        vm.ack()
                    vm.command(b"U")
                    print(f"Generation {generation} restored via {bench.restore_mode(vm)}")
                    bench.clock_probes(vm, bench.RV)
                if generation == 2:
                    # A queued mode query must follow the live-save ACK,
                    # including when the worker is still finishing the save.
                    vm.proc.stdin.write(b"CM")
                    if vm.read_ack(3) not in (b"KKF", b"KKE"):
                        raise RuntimeError("pipelined save and mode replies out of order")
                    print("Pipelined live save and restore-mode query passed")
                    vm.proc.stdin.write(b"C")
                    vm.proc.stdin.close()
                    vm.ack()
                    if bench.live_image(path) <= 0:
                        raise RuntimeError("missing live save at EOF")
                    print("Immediate verification and final live save at EOF passed")
                    break
                vm.gap(0.2)
                for index in range(3):
                    if index == 1:
                        # Replace the live image with a paused file, then
                        # replace that file by the next live checkpoint.
                        for op in (b"P", b"S", b"I", b"U"):
                            vm.command(op)
                        if not path.is_file():
                            raise RuntimeError("missing paused file")
                    changed = bench.verify_live(vm, bench.RV, path)
                    if not changed or bench.live_image(path) <= 0:
                        raise RuntimeError("live save or concurrent writes missing")
                    print(f"Generation {generation}, save {index + 1} passed CPU and RAM checks "
                          f"with {changed} changed pages")
                    vm.gap(0.05)
    print("KVM checkpoint chain passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dir", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--tachyon", type=Path, default=bench.ROOT / "build/linux/tachyonvm")
    args = parser.parse_args()
    args.tachyon = args.tachyon.resolve()
    args.dir = args.dir.resolve()
    args.assets = bench.ROOT / ".assets/linux" / platform.machine()
    args.process_credentials = {}
    check(args)
