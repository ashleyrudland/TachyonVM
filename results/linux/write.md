# 512-byte file writes on x86-64 KVM

**A 512-byte write on a freshly booted Linux guest took 0.817 ms at p95, down from 0.936 ms.** The release was faster in all four 160-pair blocks. The Linux template also improved. Both Node example write estimates were lower, but their uncertainty intervals included zero.

We compared [df9178b](https://github.com/ashleyrudland/TachyonVM/commit/df9178b8c0bf3121a011362963133a6c2d6ee48c) with the v0.1.0 release. Both monitors ran on the same host under an ordinary user account, with no effective capabilities. Both used identical SDK code, guest kernels and guest files. Each guest had one vCPU, 512 MiB of RAM and no network interface.

A 512-byte payload written to `/tmp/bench.bin` occupies 535 bytes on the wire. The old Linux API read 256 bytes at a time but could queue only 255 per worker request. A full read split that frame into five requests of 255, 1, 255, 1 and 23 bytes. The release can queue up to 4,096 bytes at once. If the worker has less space, the server retains the unaccepted suffix. The SDK still waits for the guest to finish the write. Each lifecycle verifies the file contents before and after restoring a durable checkpoint.

All values are in milliseconds. Lower is faster. Each interval estimates uncertainty in one change using 4,000 paired bootstrap resamples. A positive change means the release was slower. Differences use unrounded values.

## File writes

| Operation | Previous p95 | Release p95 | Change | 95% interval for change |
|---|---:|---:|---:|---:|
| Cold Linux, 640 pairs | 0.936 | 0.817 | -0.119 | [-0.163, -0.058] |
| Linux template, 160 pairs | 0.969 | 0.841 | -0.128 | [-0.217, -0.062] |
| Cold Node example, 160 pairs | 1.200 | 1.047 | -0.153 | [-0.293, +0.019] |
| Node template, 160 pairs | 1.021 | 0.927 | -0.094 | [-0.200, +0.074] |

## Cold Linux by run

Each block alternates the two builds. Two blocks began with the previous build and two began with the release. The table follows the order in the archive. The first block was rerun with staged images after the second block. The pooled result above uses all 640 pairs.

| Operation | Previous p95 | Release p95 | Change | 95% interval for change |
|---|---:|---:|---:|---:|
| Block 1, previous first | 0.967 | 0.875 | -0.092 | [-0.184, -0.00009] |
| Block 2, release first | 0.925 | 0.875 | -0.049 | [-0.228, +0.166] |
| Block 3, previous first | 0.842 | 0.765 | -0.077 | [-0.291, -0.00029] |
| Block 4, release first | 0.931 | 0.795 | -0.136 | [-0.192, -0.032] |

## Other SDK operations

The controller starts with an empty store for each fresh start. The end-to-end timer runs from the call to `Sandbox.start()` until the first command replies. Cold mode bypasses templates. Automatic mode can prepare a template in another VM in the background. We also repeated two automatic workloads with higher p95 estimates in the first run.

| Operation | Previous p95 | Release p95 | Change | 95% interval for change |
|---|---:|---:|---:|---:|
| Fresh cold boot through first shell reply | 50.369 | 50.086 | -0.283 | [-1.617, +1.502] |
| Fresh cold boot through first JavaScript reply | 90.542 | 91.106 | +0.564 | [-2.597, +2.817] |
| First automatic start through shell reply | 52.138 | 53.508 | +1.370 | [-1.045, +3.652] |
| First automatic start through JavaScript reply | 96.966 | 98.054 | +1.088 | [-3.738, +6.810] |
| Automatic start, Node example | 49.156 | 50.591 | +1.435 | [-0.132, +2.415] |
| Automatic start through shell reply, Node example | 51.390 | 52.690 | +1.300 | [+0.154, +2.472] |
| Shell arithmetic, automatic Linux guest | 1.756 | 1.885 | +0.129 | [+0.004, +0.244] |
| Second shell command, cold Linux | 1.771 | 1.833 | +0.062 | [-0.018, +0.148] |
| File read, cold Linux | 0.708 | 0.749 | +0.040 | [-0.057, +0.096] |
| File copy, cold Linux | 0.533 | 0.498 | -0.035 | [-0.074, +0.013] |
| Durable pause, cold Linux | 74.368 | 74.907 | +0.539 | [-0.384, +1.540] |
| Durable resume, cold Linux | 19.627 | 19.469 | -0.158 | [-0.923, +0.528] |
| Resume through first reply, cold Linux | 20.892 | 20.631 | -0.261 | [-1.638, +0.951] |

## Independent automatic start check

Two of the 145 original intervals were entirely above zero. The automatic Linux guest took 0.129 ms longer for shell arithmetic. The Node example took 1.300 ms longer from automatic start through the first shell reply. We selected these two measurements for a separate run of four blocks on the same host. The previous build ran first in blocks one and four, and the release ran first in blocks two and three. The [additional samples](sdk-write-confirm.json) are separate from the original table.

| Operation | Previous p95 | Release p95 | Change | 95% interval for change |
|---|---:|---:|---:|---:|
| Linux shell arithmetic, 640 pairs | 1.762 | 1.810 | +0.048 | [-0.047, +0.122] |
| Node image through first shell reply, 400 pairs | 52.520 | 52.143 | -0.378 | [-0.919, +0.210] |

Neither slowdown was clear in the independent run. Both intervals include zero. A small regression in either measurement remains possible.

## Native HTTP lifecycle

The native comparison uses a separate serial test guest and two sets of 100 paired trials. Each set excludes one warmup pair. The second set reverses the initial order. Timings from load acknowledgement through the 256 MiB write are cumulative from the load request. The [three-way comparison](http-release.md) times post-restore memory operations individually.

| Operation | Previous p95 | Release p95 | Change | 95% interval for change |
|---|---:|---:|---:|---:|
| API ready | 1.394 | 1.400 | +0.007 | [-0.040, +0.066] |
| Start to guest ready | 559.759 | 559.212 | -0.548 | [-2.270, +1.808] |
| Pause acknowledgement | 0.385 | 0.346 | -0.039 | [-0.098, +0.008] |
| Full snapshot | 111.889 | 112.252 | +0.363 | [-0.260, +1.234] |
| Resume acknowledgement | 0.275 | 0.268 | -0.008 | [-0.040, +0.028] |
| Load acknowledgement | 5.815 | 5.801 | -0.015 | [-0.897, +0.746] |
| First guest reply | 16.850 | 16.700 | -0.150 | [-0.864, +0.795] |
| Scattered access | 30.250 | 30.516 | +0.266 | [-0.650, +1.615] |
| 16 MiB write | 33.392 | 33.149 | -0.243 | [-0.898, +1.819] |
| 256 MiB write | 198.065 | 196.524 | -1.541 | [-10.311, +3.151] |
| CPU time | 612.920 | 606.741 | -6.179 | [-20.820, +6.885] |

## Guest image preparation

The first three cold series used files unpacked directly from tar. This skipped the [SDK builder's 2 MiB writes](../../sdk/guest/image.py). Both versions took longer to launch the example JavaScript runtime. We kept [all three diagnostic series](sdk-write-unpacked.json) separate, staged both files with the SDK builder, checked their SHA-256 digests, and reran the three series. All primary results use the staged images.

| Operation | Previous p95 | Release p95 | Change | 95% interval for change |
|---|---:|---:|---:|---:|
| Cold boot through JavaScript, unpacked | 154.505 | 154.765 | +0.259 | [-1.623, +4.256] |
| Cold boot through JavaScript, staged | 89.432 | 90.922 | +1.490 | [-0.854, +4.195] |
| Cold Linux file write, unpacked | 0.943 | 0.916 | -0.027 | [-0.126, +0.073] |

## Reproduce the checks

[SDK samples](sdk-write.json) · [HTTP samples](api-write.json) · [Trial schedule and setup](../../sdk/bench/README.md#check-the-release-against-the-previous-build)

The main comparison covers 2,620 paired SDK trials and 200 paired HTTP trials. Of 145 p95 values, 75 were lower and 70 were higher. With this many comparisons, some pointwise intervals can exclude zero by chance. No single run can rule out all regressions.

```sh
python3 -B linux/verify_results.py
python3 -B sdk/bench/p95.py results/linux/sdk-write.json --intervals
python3 -B sdk/bench/p95.py results/linux/sdk-write-confirm.json --intervals
python3 -B sdk/bench/p95.py results/linux/api-write.json --intervals
```
