# TachyonVM on Linux KVM

The C++23 benchmark monitor boots a single-vCPU, 512 MiB Linux guest, exposes its serial console and saves full, standalone checkpoints. FTLC 0.4.28 compiles the complete Linux executable, including the KVM driver, codec and restore path. The build needs the host Linux userspace headers. The [C++ API build](../scripts/firecracker.md) adds 1–8 vCPUs, virtio devices, device checkpoints and Linux worker restrictions. The [x86-64 backend](kvm.cpp) loads an ELF kernel. The [ARM64 backend](arm.cpp) loads an uncompressed Image with a device tree and a virtual GICv3.

[HTTP comparison](../results/linux/http.md) · [HTTP samples](../results/linux/http.json) · [Native benchmark](../results/linux/summary.md) · [ARM64 verification](../results/linux/arm64-functional.log) · [Remote runner](remote.md)

## Which route to use

| System | How to run | Evidence |
| --- | --- | --- |
| Linux x86-64, Intel VT-x or AMD-V | Use the KVM build locally | Full and live restores tested on x86-64. Performance may vary across processors. |
| Linux ARM64 with KVM and GICv3 | Use the KVM build locally | Full and live restores tested through real KVM ioctls inside an emulated ARM64 host. Hardware performance remains unmeasured. |
| Apple silicon macOS | Run the existing Hypervisor.framework build locally or use the SSH runner for the KVM comparison | Linux guest tests passed. |
| Intel macOS, Windows or other SSH clients | Run the comparison on a Linux KVM host using Python 3 and OpenSSH | Verified the client on macOS. Windows and Intel Mac clients remain untested. |
| A Linux VM, container or WSL2 | Run the Linux checks below. The environment must expose working KVM. | The preflight creates an empty VM, which checks more than the presence of a device node. |

The benchmarks compare monitors running on one host under KVM. The SSH client only stages files and collects results. Its network latency is outside all timed intervals. There is no native Windows Hypervisor Platform or Intel Mac hypervisor backend in this release. Guest and host architectures must match. Checkpoints are tied to the board layout, CPU features and monitor build that saved them.

## Run on a Linux host

Use an idle machine with four logical CPUs, at least 8 GiB of RAM and 2 GiB free on the snapshot filesystem. Run under a login that already has read/write access to `/dev/kvm`, typically through the `kvm` group. The monitor needs no root privileges, Linux capabilities, userfaultfd access, pinned memory or sysctl change. For a cloud VM, choose a machine type that supports nested virtualisation and enable it when creating the VM. An administrator can install any missing Ubuntu 24.04 build packages once. The remaining commands run as the login user.

```sh
sudo apt-get install build-essential linux-libc-dev python3 curl ca-certificates tar gzip xz-utils
make kvm-check
make test
make kvm-compare CHECKS=2
```

The first run downloads checksum-pinned tools and images. The measured run used three rounds of nine samples, plus a first live save and two additional verification saves per write rate in each round. The default is one verification save. Read `build/linux/summary.md` and `build/linux/results.json`. The default snapshot directory is `/dev/shm`. It should be a sufficiently large tmpfs. For a quick smoke test use `make kvm-compare ROUNDS=1 RUNS=1 CHECKS=1`. To test a disk-backed directory, set `SNAPDIR=/path/to/directory` and keep the results separate.

`make test` exercises the page codec, complete checkpoint files, overwrites, invalid inputs and controller logic without requiring KVM. `make kvm-compare` adds real guest boots, fresh-process restores and comparison runs. The [remote instructions](remote.md) cover Windows, macOS and Linux clients.

### Compare all three HTTP APIs

Use the same x86-64 Linux KVM host for all trials. The [HTTP harness](http_bench.py) launches the native C++ server, BloodVM 0.1.0 and Firecracker 1.19.0 with identical Unix socket arguments. Use a filesystem with at least 4 GiB free on top of the memory needed for the guests. All three use a local tmpfs for the published results. Run under an ordinary account with KVM access, no effective capabilities, `vm.unprivileged_userfaultfd=0` and no access to `/dev/userfaultfd`.

```sh
make kvm-check api kvm-assets
# v0.1.0 headline comparison, with maximum guest writes
python3 -B linux/http_bench.py --idle-rounds 4 --runs 15 --live-rounds 20 --rates -1 --repeats 1 --dir /dev/shm --output build/linux/http-release.json
python3 -B linux/http_report.py build/linux/http-release.json --output build/linux/http-release.md
python3 -B linux/http_report.py results/linux/http-release.json --check results/linux/http-release.md

# Earlier three-rate comparison, including preparation and Diff
python3 -B linux/http_bench.py --idle-rounds 4 --runs 15 --live-rounds 20 --repeats 1 --prepared --dir /dev/shm --output build/linux/http.json
python3 -B linux/http_report.py build/linux/http.json --output build/linux/http.md
python3 -B linux/http_report.py results/linux/http.json --check results/linux/http.md
```

Each round rotates the starting monitor. The harness measures 60 fresh and 60 overwrite Full snapshots per monitor, then 60 restores per monitor with a new server for every load. A serial ping is queued and the load request is sent immediately after connecting. The first guest reply demonstrates guest execution. The API acknowledgement may come earlier. Separate launch timings include process startup. CPU time includes workers through shutdown. One guest vCPU does not limit host parallelism. TachyonVM can run snapshot helpers on other CPUs in its allowed affinity mask.

The busy workload uses 20 new guests per mode and write rate. Each saves twice. The clock covers pause, Full save and resume. A second comparison adds pre-copy before the pause and Diff completion for TachyonVM and BloodVM. Firecracker has no prepare endpoint. On every guest, a fresh process reloads the last save and checks the guest clock. Missing guest pause reports remain missing. They are never imputed as zero. The [full report](../results/linux/http.md) explains the scoring.

The x86 API starts one worker when its socket begins listening. It creates a blank KVM board and can validate a requested snapshot concurrently with board setup. No snapshot file is read before the request. Set `TACHYON_NO_STANDBY=1` to defer worker creation until boot or load. The published HTTP runs use the default.

The main run used commit `e7e6ada` and the [recorded server and worker](../results/linux/http-builds.sha256). The repeat at commit `1ab98b4` lets the server reap a failed standby worker before receiving a configuration. To repeat the idle trials on that build, use the same harness with `--idle-rounds 4 --runs 15 --live-rounds 0`, omitting `--prepared`. The commands below describe the separate native benchmark.

### Check repeated restores

The [checkpoint chain test](lifecycle_test.py) starts a busy guest, verifies live saves, replaces a live directory with a paused file and switches back. A new process restores the last checkpoint and repeats the cycle. A third process confirms the clock still advances, checks the order of queued replies and closes its input during one final save. Run it after installing the guest assets and building the monitor.

```sh
python3 -B linux/lifecycle_test.py
TACHYON_EAGER=1 python3 -B linux/lifecycle_test.py
TACHYON_ON_DEMAND=1 python3 -B linux/lifecycle_test.py
```

The [x86-64 test log](../results/linux/x86_64-chain.log) includes both runs and an on-demand run with the measured executable. [ARM64 functional checks](../results/linux/arm64-functional.log) cover the separate ARM guest test.

### Run a supplied binary

Use the [native installer](../README.md#install) or [extract the release archive](../scripts/firecracker.md#install-the-native-monitor). Each Linux release contains two static executables, `tachyonvm-api` and `tachyonvm-api-worker`. They must stay in the same directory. The installed `tachyonvm` command starts the API server.

### Earlier benchmark archive

The Linux archive contains static executables under `bin/`. The [build checksums](../results/linux/builds.sha256) identify the renamed builds. The archived VM trials used the earlier binaries identified in the reports. Use the corresponding program on a matching Linux host. Use the Python harness for the native pipe protocol. For the [Firecracker lifecycle API](../scripts/firecracker.md), run `bin/tachyonvm-api-$(uname -m) --api-sock /path/to/vm.sock` with a private parent directory. The archive includes [servers](../results/linux/api-server-builds.sha256) and [workers](../results/linux/api-builds.sha256) for both architectures. Keep each pair in the same directory. Source builds produce `build/linux/tachyonvm-api` and its sibling worker.

```sh
make kvm-check
make kvm-assets
chmod +x "bin/tachyonvm-$(uname -m)"
python3 linux/bench.py --tachyon "bin/tachyonvm-$(uname -m)" --dir /dev/shm \
  --rounds 3 --runs 9 --checks 2 --output build/linux/results.json
python3 linux/report.py --score build/linux/results.json --output build/linux/summary.md
```

## What the native benchmark measures

- Each comparison used a single Linux KVM host. The snapshots used tmpfs with a warm file cache. A sync on tmpfs provides no durability through host shutdown. The published data retains guest configuration and performance samples. Host configuration and account details have been removed.
- The [assets script](assets.sh) builds BloodVM’s unmodified [busy](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/guest/busy.c) and [restore](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/guest/restored.c) programs with Zig 0.17.1. All three monitors use the same Linux 6.1.188 kernel, the same initrds, the same kernel arguments and the same memory size. The [baseline installer](baselines.sh) verifies official BloodVM 0.1.0 and Firecracker 1.19.0 release archives.
- Fresh file and overwrite timings include completing the save. Each restore uses a fresh monitor process. The controller measures from the load request to acknowledgement and to the first guest reply. The next commands touch 800 scattered ranges, write 16 MiB of existing data, then write 256 MiB of previously free memory. They run separately with 5 ms gaps. The two process-launch rows include starting and connecting to the monitor. They subtract the measured wait before the controller sends its first command. The host file cache stays warm.
- The busy guest fills 200 MiB with pseudorandom data and writes within 64 MiB at zero, five or unlimited writes per millisecond. BloodVM prepared uses its copy-ahead API followed by a paused Diff to the same file. BloodVM Full and Firecracker Full pause for the entire save. KVM dirty tracking is on for the two upstream monitors during the busy workload. By default, the x86 monitor starts tracking after the guest signals readiness. Its first live request can use an existing RAM mirror. The first elapsed measurement includes any unfinished preparation and excludes earlier background work. [Preparation measurements](../results/linux/preparation.md) show the cost separately, including the alternative with preparation disabled.
- For every live snapshot the guest reports clock gaps of at least 500 microseconds. The controller drains serial output throughout the save and for 100 ms afterward. A zero in the raw output means no qualifying gap was received. Serial output can occasionally be lost. The first and second saves have one sample each per write rate per round. Repeat medians include the second save. The longest later pause is the maximum over every repeat in all rounds. The elapsed timer includes removal of the prior memory image, the complete save and acknowledgement. Each mode gets a fresh-process restore of its last timed busy checkpoint and two untimed clock probes of 25 and 55 ms. The JSON records each attempt.
- The controller rotates the order of monitors, then alternates restore order on each trial. It uses private pipes for TachyonVM and Unix-domain HTTP for the release binaries. The release monitors keep their default security settings. TachyonVM has a smaller device model and no equivalent seccomp filter or jailer. Use trusted local inputs only.
- Extra untimed saves check all 512 MiB and the captured CPU and device bytes against a paused reference. BloodVM prepared files are checked against separate Full saves at the same paused instant. The changed-page counts cover each verification interval.

### Recheck the timings

Run `python3 -B linux/report.py --score results/linux/results.json` from the repository root to regenerate the [three-way comparison and timing score](../results/linux/summary.md#timing-score) offline. Each timing row counts once. A win requires beating every other mode. Incomplete rows, no-snapshot controls and storage measurements do not enter the denominator. With just one repeat, the second save and all later saves are the same sample, so only the latter counts.

On Linux or macOS, `python3 -B linux/verify_results.py` also checks the published tables against the raw samples, recomputes the paired intervals, and checks the publication groups, executable hashes and anonymized privilege flags. This checks the consistency of the records. Reproducing the measurements requires a KVM host.

The [comparison with the previous executable](../results/linux/regression.md) uses the same host and guest assets for both runs. The old binary ran separately and the new one ran in rotation with the released competitors. The strict check reports every increase, including small changes and outliers. It does not estimate statistical significance. It also reports missing guest messages separately. The p95 is the 26th ordered value out of 27. A first-save median has only three observations.

Run these commands from the repository root if you have the original x86-64 reference builds. Set `$OLD` to the prior binary and `$PREVIOUS` to the intermediate binary listed in the [three-build report](../results/linux/trio.md). Neither is required to compare TachyonVM against BloodVM and Firecracker. The prior runner verifies its published SHA-256. The regular comparison must have completed on this host using the same assets and three rounds of nine trials with two checks.

```sh
python3 -B linux/prior.py --tachyon "$OLD" --output build/linux/prior.json
python3 -B linux/regression.py build/linux/prior.json build/linux/results.json --output build/linux/regression.md
python3 -B linux/preparation.py --prior "$OLD" --candidate build/linux/tachyonvm --output build/linux/preparation.json
python3 -B linux/ondemand.py --output build/linux/on-demand.json
python3 -B linux/restore_trio.py --prior "$OLD" --previous "$PREVIOUS" --candidate build/linux/tachyonvm --runs 30 --rounds 4 --output build/linux/trio.json
python3 -B linux/restore_series.py --prior "$OLD" --candidate build/linux/tachyonvm --runs 30 --rounds 4 --output build/linux/series.json
python3 -B linux/save_series.py --prior "$OLD" --candidate build/linux/tachyonvm --runs 9 --rounds 24 --checks 2 --intervals --output build/linux/saves.json
python3 -B linux/save_series.py --prior "$OLD" --candidate build/linux/tachyonvm --rate 5 --rounds 48 --runs 9 --checks 2 --intervals --output build/linux/replicate.json
python3 -B linux/paired.py --prior "$OLD" --candidate build/linux/tachyonvm --output build/linux/pairs.json
python3 -B linux/bench.py --rounds 20 --runs 1 --checks 2 --dir /dev/shm --output build/linux/first.json
python3 -B linux/report.py --score build/linux/first.json --output build/linux/first.md
python3 -B linux/gap_probe.py --all-monitors --prior "$OLD" --candidate build/linux/tachyonvm --output build/linux/gaps.json
```

The regression command exits 1 after writing the report if any timing rose or data were missing. Exit 2 means the runs could not be compared. `preparation.py` measures cold startup, CPU, resident memory and gaps before any save request. `ondemand.py` measures maximum writes with the first request paying the full preparation cost. The separate zero-write diagnostic uses a temporary guest with a 100 µs reporting threshold. It never replaces the 500 µs guest or contributes to the main timing table.

### Privilege and timing checks

The [three-build check](../results/linux/trio.md) compares the release, previous candidate and current executable. Each block of six fresh restores per build uses all six orders. CPU measurements include the vCPU, worker threads, startup and shutdown. The confidence intervals resample complete matched trials within each round. See the [development trials](../results/linux/development/pacing/README.md) for the selection process.

The [restore series](../results/linux/series.md) rotates both TachyonVM builds and both released competitors through 120 full restores each. Each of four rounds creates new images and runs 30 trials per monitor, with every trial going through the first reply and all three memory commands. No warmup trials are removed. The p95 is the 114th ordered value of 120. Each pair of TachyonVM observations comes from the same trial in the same round.

The [first and second save comparison](../results/linux/first.md) runs the same suite for 20 fresh guests per monitor and write rate. Each guest completes two timed live saves. The first and second save p95s use rank 19 of 20. The second save is the only repeat in this diagnostic. Use the original three-round comparison for a longer stream of consecutive saves.

The [save series](../results/linux/saves.md) uses pairs of fresh guests with both builds, reversing their order and rotating the workload. The restore comparison resamples matched trials within each round. The save comparison resamples whole paired rounds to keep each guest’s repeats together. Each uses 5,000 deterministic bootstrap samples. The 95% intervals describe uncertainty for a single comparison. An interval that contains zero leaves the direction unresolved. These checks leave every result in the strict report intact.

The [five-write replication](../results/linux/replicate.md) checks repeat pauses at five writes per millisecond separately from the full suite. It uses 48 additional matched guests per binary. The [two-build restore check](../results/linux/pairs.json) alternates 55 more full restores per binary to cross-check the small 16 MiB write difference. Each dataset is independent of the original timing tables.

The benchmark records process credentials locally. Published reports keep only the non-root and capability checks and whether userfaultfd was available. The current monitor never opens that device or invokes the userfaultfd syscall. The [earlier comparison](../results/linux/previous/summary.md) used a different restore configuration and is excluded from these medians.

All three programs start a new process for each restore. On x86, TachyonVM opens an empty KVM VM before reporting control readiness. No checkpoint is opened before the load request. Device and vCPU creation overlap with validating the checkpoint, preparing clock pages and protecting pending memory. A futex holds the bulk decoder until KVM has restored the CPU and devices. This keeps its mapping changes out of device setup. The load acknowledgement follows restoration of the CPU, clocks and devices, installation of the memory protections, queuing the initial ping and arming the control channel. It can precede the last background memory copy. The separate guest-reply measurement ends when the controller receives the guest's serial response.

## How it works

### Live capture

On x86, the [monitor](main.cpp) starts a worker when a freshly booted guest sends its ready byte (SOH, `0x01`) on the UART. An earlier live-save request starts the worker immediately. Silent guests and restored machines start it on demand. Set `TACHYON_ON_DEMAND=1` to defer all preparation to the first live request. Neither mode opens the output path until a save has been requested.

The worker enables KVM dirty logging before copying resident and swapped blocks into a private RAM mirror. With [manual dirty-log protection](https://docs.kernel.org/virt/kvm/api.html), the worker gradually enables protection and can inspect the bitmap without clearing it. It checks roughly every 8 ms for at least 48 MiB of dirty pages. Smaller changes wait for a save request. Older kernels use KVM’s automatic dirty-log reset and skip those background checks. The mirror can consume up to another 512 MiB per guest plus encoder buffers.

A live request copies dirty pages while the vCPU runs. With manual logging, changes smaller than 512 KiB wait for a single stopped copy. The worker re-arms protection before copying each batch. Dense ranges span 4 MiB and sparse ranges up to 32 MiB. For 128–2,047 dirty pages on manual-logging hosts, the running pass advances five ranges at a time, wrapping around a 16-range bitmap. It visits each range once and spreads out protection updates to adjacent addresses. The stopped pass still walks the entire map in order. The vCPU then exits KVM, finishes pending I/O, captures CPU and device state, and copies the pages dirtied during that pass. The worker reuses block classifications only for unchanged blocks. It packs and writes every payload, so each checkpoint stands alone. ARM64 continues to fork a copy-on-write writer while the guest is stopped.

With at least three allowed logical CPUs, the monitor tries to keep the vCPU on its current CPU and place workers elsewhere within the inherited affinity mask. The vCPU releases that reservation for paused saves. The kernel can decline the hint. The monitor acknowledges a live save only after the writer has synced and closed the files and published the checkpoint by rename. No earlier snapshot, background writer or running source VM is needed for restore.

Paused saves use a single file. On x86 a live save uses a single directory with `header` and three payload files named `0`, `1` and `2`. The independent streams let the encoders write in parallel. Keep all four together. The controller counts the directory and all members and removes them inside the next live timing interval. Replacing a nonempty directory or switching formats at the same path uses Linux `renameat2(RENAME_EXCHANGE)`. ARM live saves use the single-file format.

### Encoding and restore

The [store](store.cpp) checks whether private anonymous pages are present or swapped using the process's own pagemap. If pagemap is unavailable it scans RAM directly. The [codec](../src/codec.hpp) verifies every 64-bit word before treating a 16 KiB page as zero or a constant-increment sequence. For otherwise literal 128 KiB blocks, the [packed codec](packed.hpp) can store 16 unsigned 64-bit words in 88 bytes when every value fits in 44 bits. A single high bit forces a lossless fallback. The test guests contain regular arrays and bounded pseudorandom integers. Fully random bytes will generally use more space and take longer.

On x86, the loader reconstructs the regions needed by KVM's clock and device pages before restoring the CPU. It marks other nonempty 2 MiB regions inaccessible, then builds them privately on three threads. `mremap` publishes each complete region atomically. A KVM memory fault waits for the requested region, or for further progress if the kernel supplies no address. A persistent fault fails the restore. The monitor finishes all pending work before re-snapshotting the guest. This approach trades extra resident memory for fast access once a region is ready.

Each worker reuses two private staging regions. Moving the page tables into guest RAM leaves a new zero-on-demand source for the next region. For each guarded 2 MiB region, the loader counts the 16 KiB pages that expand to data. With at most 640 KiB in use it asks the kernel to use base pages in the staging area. A short arithmetic series that expands to 2 MiB still qualifies for huge pages. The kernel can preallocate a fully occupied region before the worker fills it.

After publishing all saved data and releasing the checkpoint mapping, the x86 worker tries to move off the vCPU’s physical core within the permitted CPU mask. It looks for a stream of new allocations in previously empty RAM. Four more minor faults trigger a residency scan. Three consecutive resident extents can start a window of fifteen 2 MiB extents. The worker skips the first of every five, skips anything already resident, and spaces `MADV_POPULATE_WRITE` hints by 610 µs. This limits one window to 24 MiB of advice. The worker leaves the next extent untouched and waits for the guest to reach it before advancing. It never stores data in guest RAM.

The worker waits about 40 ms for a stream, then about 33 ms for progress between windows. Kernel calls and scheduling can extend those waits. Verification, re-snapshot and teardown cancel the optional work and join the worker. Unsupported hints leave normal demand allocation available. The [measurements](../results/linux/trio.md) include CPU time spent speculatively allocating pages.

ARM64 and hosts without the necessary mapping support reconstruct the entire guest before running it. Set `TACHYON_EAGER=1` to exercise this fallback on x86. The raw data identify the actual restore mode of every trial.

## Protocol and scope

The private invocation is `tachyonvm CHECKPOINT ACK_FD [KERNEL INITRD BOOT_ARGS]`. Standard input is a command pipe, standard output carries guest serial bytes, and the separate descriptor returns `K` when ready and on each completed command. Wait for one acknowledgement before sending the next command. The [controller](bench.py) implements the protocol.

| Command | Meaning |
| --- | --- |
| `B` | Boot from the supplied kernel and initrd, or restore and send the first ping |
| `L` | Restore without sending a ping |
| `P`, `U` | Pause and resume |
| `S`, `C` | Save a paused or running guest |
| `I` | Compare a save from this pause against the live mapping |
| `V`, `X` | Capture a verification reference, then compare and return a little-endian changed-page count |
| `p`, `s`, `w`, `f` | Send a byte to the guest's serial input |
| `M` | Return the restore mode as `F` for KVM lazy or `E` for eager after the acknowledgement |
| `Q` or EOF | Shut down the monitor |

This native benchmark monitor provides an initramfs and UART. The [separate API worker](../scripts/firecracker.md) also supports virtio devices and a root disk. The Apple disk, network, HTTP and startup benchmarks remain separate. The snapshot format checks layout and bounds. It has no payload checksum or authentication, so same-size data corruption requires a separate integrity check. It is intended for trusted checkpoints on the same host.
