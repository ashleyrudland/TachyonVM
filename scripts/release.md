# Building the native release

Each archive contains one API server, its matching worker and the MIT notices. The Apple silicon build also includes the snapshot helper. The monitor runs without the SDK. The guest kernel and filesystem are supplied by the user.

## Assemble the executables

Build the same revision on each target. Use FTLC 0.4.28 with the Debian 12 Linux userspace headers for the Linux release. Both Linux executables are static. On Linux x86-64 and ARM64, run the following in a clean checkout.

```sh
make api api-test
dir="build/release/linux-$(uname -m)"
mkdir -p "$dir"
cp build/linux/tachyonvm-api build/linux/tachyonvm-api-worker "$dir/"
```

On Apple silicon, use an SDK with the Hypervisor.framework GIC APIs. The worker targets macOS 15 and carries the hypervisor entitlement.

```sh
make api api-test CXXFLAGS="-std=c++20 -O3 -Wall -Wextra -Werror=unguarded-availability-new -mmacosx-version-min=15.0"
codesign --verify --strict build/tachyonvm-api-worker
mkdir -p build/release/darwin-arm64
cp build/tachyonvm-api build/tachyonvm-api-worker build/rv-store-api build/release/darwin-arm64/
```

## Package and verify

Collect the three platform directories under `build/release/`. The [packager](release.py) checks the executable format and architecture, writes only the named files, and omits local paths, ownership and timestamps. For a new version, update the version in [install.sh](../install.sh) and the README links. Generate the archives and review the three updated SHA-256 pins.

```sh
python3 -B scripts/release.py build/release build/dist --update-installer
git diff -- install.sh
python3 -B scripts/release.py build/release build/dist
sh tests/install_test.sh build/dist
```

The second invocation checks the pins without modifying the installer. Run the install test on each platform. It substitutes a local archive for the download, checks a corrupt download, installs twice under a temporary home, and checks the command from a different directory. Run the [guest tests](firecracker.md#run-an-example) on a host with virtualization.

Publish `SHA256SUMS` and the three `.tar.gz` files together on the GitHub release for the verified commit. The README command fetches the installer from the matching tag. A different build needs a new version so that an existing install always resolves to the original files.
