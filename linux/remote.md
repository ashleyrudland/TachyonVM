# Run the KVM comparison over SSH

Use Python 3.9 or later and the OpenSSH client on Windows, macOS or Linux. From the project root, replace `my-kvm` with your SSH alias or `user@host`. On Windows, `py -3` can stand in for `python3`.

```sh
python3 linux/remote.py my-kvm --check-only
python3 linux/remote.py my-kvm --runs 9 --rounds 3 --checks 2
```

The check opens and closes an empty KVM VM. It runs a single Python script over SSH without building, fetching dependencies or starting a guest.

The full run needs an x86-64 or ARM64 Linux host with access to `/dev/kvm`, GNU Make, Python 3.9+, curl, tar, gzip, xz, sha256sum, the system C development headers and Linux UAPI headers. The host must be able to download the pinned tools, guests and baseline monitors and run executables in its home directory. Use an idle host and leave at least 2 GiB free for snapshots on the selected filesystem, in addition to space for the build and downloads.

The defaults place snapshots in remote `/dev/shm` and save `results.json` and `summary.md` under local `build/linux/remote`. To use a disk-backed mount and a separate local output directory, run the following command.

```sh
python3 linux/remote.py my-kvm --dir /mnt/bench --output-dir build/linux/disk
```

For a nonstandard local OpenSSH config, append `--ssh-config PATH`. Set your login, port, jump host and identity there. The runner sends only the named build inputs, runs `make kvm-compare` inside a temporary directory and cleans that directory on exit. It never uploads SSH settings or local binaries. Successful runs replace the two files in the selected local output directory. Keep results from different hosts and filesystems separate.
