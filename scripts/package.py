#!/usr/bin/env python3
"""Package only the project sources, reports and verified Linux executables."""
import hashlib
from pathlib import Path
import stat
import zipfile

ROOT = Path(__file__).resolve().parents[1]
FOLDERS = ("LICENSES", "io", "linux", "net", "results", "scripts", "sdk", "src", "startup", "tests", "web")
FILES = (".gitignore", "LICENSE", "Makefile", "README.md", "install.sh")


def inputs():
    for name in FILES:
        yield ROOT / name
    for name in FOLDERS:
        for file in sorted((ROOT / name).rglob("*")):
            if not file.is_file() or file.is_symlink():
                continue
            if any(part.startswith(".") or part in ("__pycache__", "node_modules", "dist")
                   for part in file.relative_to(ROOT).parts):
                continue
            if file.suffix not in (".mk", ".md", ".hpp", ".cpp", ".inc", ".h", ".c", ".sh", ".py", ".js",
                                   ".txt", ".log", ".json", ".sha256", ".entitlements", ".ts", ".mjs") and file.name != "init":
                continue
            yield file


def digest(data):
    return hashlib.sha256(data).hexdigest()


def linux_binaries():
    # The archive records the actual earlier VM trial binaries. Pin the
    # rebuilt executables separately so those recorded hashes remain intact.
    checksums = []
    architectures = {"x86_64": 62, "aarch64": 183}
    for prefix, filename in (("tachyonvm-", "builds.sha256"),
                             ("tachyonvm-api-worker-", "api-builds.sha256"),
                             ("tachyonvm-api-", "api-server-builds.sha256")):
        manifest = (ROOT / "results/linux" / filename).read_text().splitlines()
        expected = {name: sha for sha, name in (line.split() for line in manifest)}
        if set(expected) != {prefix + arch for arch in architectures} or len(manifest) != 2:
            raise ValueError("Expected one checksum per release architecture")
        for arch, machine in architectures.items():
            name = prefix + arch
            data = (ROOT / "build/linux" / name).read_bytes()
            if data[:6] != b"\x7fELF\x02\x01" or int.from_bytes(data[18:20], "little") != machine:
                raise ValueError("Wrong binary format for " + name)
            checksum = digest(data)
            if checksum != expected[name]:
                raise ValueError("Binary differs from the tested build of " + name)
            checksums.append(f"{checksum}  bin/{name}\n")
            yield "bin/" + name, data, 0o755
    yield "bin/SHA256SUMS", "".join(checksums).encode(), 0o644


def package(suffix, extras=()):
    out = ROOT / ("TachyonVM-" + suffix + ".zip")
    files = [(f.relative_to(ROOT).as_posix(), f.read_bytes(),
              0o755 if f.stat().st_mode & 0o111 else 0o644) for f in inputs()]
    files.extend(extras)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data, mode in files:
            info = zipfile.ZipInfo("TachyonVM/" + name)
            info.create_system = 3
            info.external_attr = (stat.S_IFREG | mode) << 16
            z.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(out) as z:
        if z.testzip() is not None or len(set(z.namelist())) != len(files):
            raise ValueError("Archive check failed")
    print(out.name, len(files), "files", digest(out.read_bytes()))


if __name__ == "__main__":
    package("source")
    package("linux", linux_binaries())
