#!/usr/bin/env python3
"""Package the native API builds and their licenses, with no local metadata."""
import argparse
import gzip
import hashlib
import io
from pathlib import Path
import re
import tarfile

ROOT = Path(__file__).resolve().parents[1]
TARGETS = {"linux-x86_64": 62, "linux-aarch64": 183, "darwin-arm64": None}


def archive(directory, target):
    machine = TARGETS[target]
    names = ["tachyonvm-api", "tachyonvm-api-worker"]
    if machine is None:
        names.append("rv-store-api")
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", mtime=0) as compressed, \
            tarfile.open(fileobj=compressed, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name in names + ["LICENSE", "LICENSES/BloodVM.txt"]:
            executable = name in names
            data = ((directory / target if executable else ROOT) / name).read_bytes()
            if executable:
                if machine is None:
                    valid = data[:8] == bytes.fromhex("cffaedfe0c000001")
                else:
                    valid = (data[:6] == b"\x7fELF\x02\x01" and
                             int.from_bytes(data[18:20], "little") == machine)
                if not valid:
                    raise ValueError(f"Wrong binary format for {target}/{name}")
            entry = tarfile.TarInfo(name)
            entry.size = len(data)
            entry.mode = 0o755 if executable else 0o644
            tar.addfile(entry, io.BytesIO(data))
    return buf.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("builds", type=Path, help="Directory of per-platform native API builds")
    parser.add_argument("output", type=Path)
    parser.add_argument("--update-installer", action="store_true", help="Pin the new archives in install.sh")
    args = parser.parse_args()
    installer = ROOT / "install.sh"
    script = installer.read_text()
    version = re.search(r"^    version=(v\d+\.\d+\.\d+)$", script, re.M).group(1)
    args.output.mkdir(parents=True, exist_ok=True)
    checksums = []
    for target in TARGETS:
        data = archive(args.builds, target)
        sha = hashlib.sha256(data).hexdigest()
        name = f"tachyonvm-{version}-{target}.tar.gz"
        (args.output / name).write_bytes(data)
        checksums.append(f"{sha}  {name}\n")
        script, count = re.subn(rf"(target={target}; sha=)[0-9a-f]+", rf"\g<1>{sha}", script)
        if count != 1:
            raise ValueError(f"Missing or duplicate installer target {target}")
    if args.update_installer:
        installer.write_text(script)
    elif installer.read_text() != script:
        raise ValueError("The archives differ from the installer pins. Review before using --update-installer.")
    (args.output / "SHA256SUMS").write_text("".join(checksums))


if __name__ == "__main__":
    main()
