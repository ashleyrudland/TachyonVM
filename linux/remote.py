#!/usr/bin/env python3
"""Run the KVM comparison over OpenSSH from Windows, macOS or Linux.

Example: python3 linux/remote.py user@my-kvm-host --check-only
         python3 linux/remote.py user@my-kvm-host --rounds 3 --dir /dev/shm
"""
import argparse
import io
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
# List each build input explicitly. Do not send the checkout, local assets,
# binaries, repository history, home directory or SSH configuration.
SOURCES = (
    "Makefile", "LICENSES/BloodVM.txt", "tests/codec.cpp", "scripts/baseline.py",
    "src/boot.cpp", "src/boot.hpp", "src/codec.hpp", "src/shared.hpp", "src/api_devices.hpp",
    "linux/acpi.hpp", "linux/acpi_test.cpp",
    "linux/arm.cpp", "linux/arm.hpp", "linux/assets-common.sh", "linux/assets.sh",
    "linux/baselines.sh", "linux/bench.py", "linux/bench_test.py", "linux/check.py",
    "linux/driver.mk", "linux/ftlc.sh", "linux/kvm.cpp", "linux/kvm.hpp",
    "linux/prior.py", "linux/regression.py", "linux/regression_test.py",
    "linux/restore_series.py", "linux/restore_series_test.py",
    "linux/restore_trio.py", "linux/restore_trio_test.py",
    "linux/save_series.py", "linux/save_series_test.py",
    "linux/gap_probe.py", "linux/gap_probe_test.py",
    "linux/kvm_uart.inc", "linux/uart.hpp", "linux/uart_test.cpp",
    "linux/main.cpp", "linux/report.py", "linux/store.cpp",
    "linux/store.hpp", "linux/store_test.cpp", "linux/uapi.hpp", "linux/packed.hpp",
)
RESULTS = ("results.json", "summary.md")


def source(name):
    path = ROOT / name
    if path.resolve(strict=True) != path or not path.is_file():
        raise ValueError(f"Expected a regular source file without symlinks: {name}")
    # A Windows checkout may have CRLF endings and no Unix executable bits.
    return path.read_bytes().replace(b"\r\n", b"\n")


def source_archive():
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:gz") as tar:
        for name in SOURCES:
            data = source(name)
            member = tarfile.TarInfo(name)
            member.size = len(data)
            member.mode = 0o755 if name.endswith(".sh") else 0o644
            tar.addfile(member, io.BytesIO(data))
    return buf.getvalue()


def positive(text):
    if not re.fullmatch(r"[1-9][0-9]*", text):
        raise argparse.ArgumentTypeError("expected a positive integer")
    return int(text)


def host(text):
    # SSH itself handles aliases, addresses, ProxyJump and identity selection.
    if not re.fullmatch(r"(?:[\w.][\w.-]*@)?(?!-)[\w.:\[\]%-]+", text, re.ASCII):
        raise argparse.ArgumentTypeError("use an SSH host or user@host, with options in SSH config")
    return text


def snapdir(text):
    # The value is used in a Make assignment and subsequently in a shell recipe.
    if not re.fullmatch(r"/[a-zA-Z0-9_./+-]*", text) or ".." in text.split("/"):
        raise argparse.ArgumentTypeError("expected an absolute Linux directory without spaces or '..'")
    return text


def command(args):
    argv = ["ssh", "-T", "-o", "ClearAllForwardings=yes", "-o", "ForwardAgent=no"]
    if args.ssh_config:
        config = args.ssh_config.expanduser().resolve(strict=True)
        if not config.is_file():
            raise ValueError("SSH configuration must be a file")
        argv.extend(["-F", str(config)])
    argv.extend(["--", args.host])
    if args.check_only:
        return argv + ["python3 -"]
    make = shlex.join(["make", "kvm-compare", f"RUNS={args.runs}", f"ROUNDS={args.rounds}",
                       f"CHECKS={args.checks}", f"SNAPDIR={args.dir}"])
    # One SSH session owns the temporary directory from creation through
    # collection. Keep stdout exclusively for the two returned files.
    script = """set -eu
umask 077
work=$(mktemp -d "$HOME/tachyonvm.XXXXXXXXXX")
cleanup() { cd / && rm -rf -- "$work"; }
trap cleanup 0
trap 'exit 130' HUP INT TERM
cd "$work"
tar -xzf -
""" + make + """ </dev/null >&2
tar -C build/linux -cf - results.json summary.md
"""
    return argv + [shlex.join(["sh", "-c", script])]


def collect(stream, destination):
    # Never extract arbitrary paths, links or permissions from the remote host.
    files = {}
    stream.seek(0)
    with tarfile.open(fileobj=stream, mode="r:") as tar:
        for member in tar:
            if member.name not in RESULTS or member.name in files or not member.isfile():
                raise ValueError(f"Unexpected result archive entry: {member.name!r}")
            if not 0 < member.size <= 64 * 1024 * 1024:
                raise ValueError("Empty or oversized result file")
            files[member.name] = tar.extractfile(member).read()
    if set(files) != set(RESULTS):
        raise ValueError("Remote comparison did not return both result files")
    raw = json.loads(files["results.json"])
    if (not isinstance(raw, dict) or not isinstance(raw.get("environment"), dict)
            or raw["environment"].get("backend") != "KVM"
            or not isinstance(raw.get("rounds"), list) or not raw["rounds"]):
        raise ValueError("Missing KVM benchmark data")
    if not files["summary.md"].decode("utf-8").strip():
        raise ValueError("Empty comparison report")
    destination.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination) as tmp:
        for name, data in files.items():
            (Path(tmp) / name).write_bytes(data)
        for name in RESULTS:
            os.replace(Path(tmp) / name, destination / name)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("host", type=host, help="OpenSSH alias or [user@]host")
    parser.add_argument("--ssh-config", type=Path, help="local OpenSSH config file for ssh -F")
    parser.add_argument("--check-only", action="store_true", help="only test KVM_CREATE_VM over SSH")
    parser.add_argument("--runs", type=positive, default=9)
    parser.add_argument("--rounds", type=positive, default=3)
    parser.add_argument("--checks", type=positive, default=1)
    parser.add_argument("--dir", type=snapdir, default="/dev/shm", help="remote snapshot directory")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "build/linux/remote",
                        help="local destination for results.json and summary.md")
    args = parser.parse_args(argv)
    try:
        ssh = command(args)
        if args.check_only:
            subprocess.run(ssh, input=source("linux/check.py"), check=True)
            return
        with tempfile.TemporaryFile() as stream:
            subprocess.run(ssh, input=source_archive(), stdout=stream, check=True)
            collect(stream, args.output_dir)
        print(f"Saved {args.output_dir / 'results.json'} and {args.output_dir / 'summary.md'}")
    except subprocess.CalledProcessError as exc:
        sys.exit(f"SSH or remote command failed with status {exc.returncode}. See the error above.")
    except (ValueError, OSError, tarfile.TarError) as exc:
        sys.exit(str(exc))


if __name__ == "__main__":
    main()
