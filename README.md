<h1 align="center">⚡️ TachyonVM</h1>
<p align="center"><strong>A C++ microVM monitor for Linux KVM and Apple silicon.</strong><br>
A tachyon is a hypothetical particle that travels faster than light in a vacuum.</p>
<p align="center">
  <a href="#install">Install</a> ·
  <a href="scripts/firecracker.md#boot-your-own-linux-image">Boot Linux</a> ·
  <a href="#firecracker-api">Firecracker API</a> ·
  <a href="sdk/README.md">TypeScript SDK</a> ·
  <a href="#release-benchmarks">Benchmarks</a>
</p>

<!-- firecracker:start -->
## Snapshot an idle VM 16.3× faster than Firecracker

| Operation · p95 | Firecracker | TachyonVM | Speedup |
|---|---:|---:|---:|
| Create a full snapshot of an idle VM | 339.35 ms | **20.84 ms** | 16.28× |
| Overwrite an existing full snapshot | 130.26 ms | **23.89 ms** | 5.45× |
| First snapshot of a busy VM at maximum writes | 320.39 ms | **71.04 ms** | 4.51× |
| Acknowledge a snapshot load | **5.52 ms** | 6.33 ms | 0.87× |
| Process launch to load acknowledgement | **6.75 ms** | 7.14 ms | 0.95× |
| Restore through the first guest reply | 21.19 ms | **19.65 ms** | 1.08× |
| Rewrite 16 MiB of used memory after restore | 84.08 ms | **3.06 ms** | 27.51× |
| Write 256 MiB of free memory after restore | 1,511.20 ms | **169.76 ms** | 8.90× |

<!-- firecracker:end -->

TachyonVM v0.1.0 and Firecracker 1.19.0 ran on the same x86-64 KVM host with one vCPU, 512 MiB RAM and memory-backed storage. The idle guest was already paused. The busy test includes pause, save and resume during continuous writes. [Full results including BloodVM](results/linux/http-release.md) · [Raw samples](results/linux/http-release.json)

## Install

```sh
curl -fsSL https://raw.githubusercontent.com/ashleyrudland/TachyonVM/v0.1.0/install.sh | sh
"$HOME/.local/bin/tachyonvm" --version
```

The [installer](install.sh) verifies the SHA-256 checksum and installs **TachyonVM v0.1.0** under `~/.local` without sudo. The `--version` flag reports the Firecracker API target. Use Linux x86-64 or ARM64 with access to `/dev/kvm`, or Apple silicon with macOS 15 or later. [Manual installation](scripts/firecracker.md#install-the-native-monitor) · [Binaries and checksums](https://github.com/ashleyrudland/TachyonVM/releases/tag/v0.1.0)

**Coming from Firecracker?** Start a local API server and point your client at the socket printed below.

```sh
socket="$(mktemp -d)/vm.sock"
echo "$socket"
"$HOME/.local/bin/tachyonvm" --api-sock "$socket" --id demo
```

TachyonVM supports [36 of 45 Firecracker v1.19 operations](#firecracker-api) over a Unix socket. Use trusted guests and clients. Review the [isolation limits](scripts/firecracker.md#isolation-and-trust) before deploying.

## How it works

TachyonVM can save a running Linux guest and restore it in a fresh process. The [Linux build](linux/README.md) uses FTLC. TachyonVM is [MIT licensed](LICENSE).

**Bring your own Linux image.** Boot a matching kernel with an initramfs, a raw root filesystem, or both. The native monitor needs no Node.js or guest agent. Use the [native configuration file](scripts/firecracker.md#boot-your-own-linux-image) or [direct boot from TypeScript](sdk/README.md#choose-a-guest-image) to control the VM and read its serial console.

The **[C++ HTTP server and worker](#firecracker-api)** in the Linux release total 712 KiB on ARM64 and 853 KiB on x86-64. They support 1–8 vCPUs and snapshots with attached devices. The separate **benchmark monitor** is about 137 kB on Linux and runs a one-vCPU guest over a serial console.

## Sandbox speed comparison

[Command execution against Bloodbox](#bloodbox-comparison) · [Snapshots and restores against BloodVM and Firecracker](#release-benchmarks)

### Bloodbox comparison

From the request to boot a fresh Linux guest through the first `echo hi` reply, TachyonVM took **340–345 ms at p95** and the two [Bloodbox implementations](https://github.com/tonychang04/bloodbox/tree/cce03df3bc5455a9139b6724f4747fe2320fb193) took **942–943 ms**. With a prepared snapshot, the same end-to-end operation took **about 58 ms** on TachyonVM and **80 ms** on Bloodbox.

Each column pairs TachyonVM with one Bloodbox implementation in a separate run. The first number is TachyonVM's time. Lower is faster.

<!-- bloodbox:start -->
| Fresh boot · p95 (ms) | TachyonVM vs Bloodbox (Blood) | TachyonVM vs Bloodbox (Rust) |
|---|---:|---:|
| Start | **342.55** vs 939.42 | **337.15** vs 936.63 |
| First `echo hi` | **3.04** vs 4.49 | **2.88** vs 5.93 |
| Start through first reply | **345.29** vs 943.22 | **339.90** vs 941.63 |
| Second `echo hi` | **2.53** vs 3.45 | **2.44** vs 4.16 |

<details><summary>Fresh boot · all medians and remaining p95s (30 trials)</summary>

| Fresh boot · Median (ms) | TachyonVM vs Bloodbox (Blood) | TachyonVM vs Bloodbox (Rust) |
|---|---:|---:|
| Start | **331.65** vs 906.26 | **331.29** vs 920.08 |
| First `echo hi` | **2.70** vs 3.90 | **2.53** vs 5.14 |
| Start through first reply | **334.25** vs 910.37 | **333.79** vs 925.28 |
| Second `echo hi` | **2.05** vs 2.84 | **2.01** vs 3.31 |
| Shell arithmetic | **2.00** vs 2.81 | **1.92** vs 3.10 |
| `uname -s` | **3.64** vs 4.83 | **3.67** vs 5.15 |
| Delete | **14.91** vs 39.71 | **15.29** vs 37.59 |

| Fresh boot · p95 (ms) | TachyonVM vs Bloodbox (Blood) | TachyonVM vs Bloodbox (Rust) |
|---|---:|---:|
| Shell arithmetic | **2.29** vs 3.36 | **2.24** vs 3.81 |
| `uname -s` | **3.99** vs 5.27 | **4.36** vs 6.15 |
| Delete | **20.59** vs 45.22 | **20.25** vs 42.81 |

</details>

| Prepared start · p95 (ms) | TachyonVM vs Bloodbox (Blood) | TachyonVM vs Bloodbox (Rust) |
|---|---:|---:|
| Start | **54.24** vs 61.81 | **53.52** vs 60.16 |
| First `echo hi` | **4.60** vs 20.28 | **5.19** vs 20.90 |
| Start through first reply | **58.26** vs 80.32 | **57.73** vs 80.02 |
| Second `echo hi` | **4.38** vs 5.14 | **5.10** vs 5.11 |

<details><summary>Prepared start · all medians and remaining p95s (90 trials)</summary>

| Prepared start · Median (ms) | TachyonVM vs Bloodbox (Blood) | TachyonVM vs Bloodbox (Rust) |
|---|---:|---:|
| Start | **49.67** vs 56.40 | **48.83** vs 56.84 |
| First `echo hi` | **3.49** vs 17.77 | **3.56** vs 20.07 |
| Start through first reply | **53.30** vs 74.72 | **52.70** vs 77.01 |
| Second `echo hi` | **3.25** vs 4.44 | **3.19** vs 4.72 |
| Shell arithmetic | **3.25** vs 4.32 | **3.16** vs 4.06 |
| `uname -s` | **5.87** vs 9.98 | **5.82** vs 11.35 |
| Delete | **20.05** vs 35.21 | **21.28** vs 32.70 |

| Prepared start · p95 (ms) | TachyonVM vs Bloodbox (Blood) | TachyonVM vs Bloodbox (Rust) |
|---|---:|---:|
| Shell arithmetic | **4.60** vs 4.82 | **4.52** vs 5.10 |
| `uname -s` | **7.27** vs 10.93 | **7.05** vs 12.27 |
| Delete | **24.75** vs 40.86 | **27.91** vs 37.91 |

</details>

<!-- bloodbox:end -->

The second command after a prepared start was effectively tied in the Rust comparison. Each pair used the same local HTTP client, one vCPU per guest, 512 MiB of guest RAM and no guest internet access. Each product used its own guest image and shell. Bloodbox ran on Firecracker. These timings include the local API round trip.

These results used [TachyonVM 92b9161](https://github.com/ashleyrudland/TachyonVM/commit/92b91610317ba51a28d3bd6c965c76471ce0483b) with a self-contained guest image. Fresh starts used `bootMode: "cold"` to skip templates. Prepared starts used a snapshot created before the trial. The current [SDK](sdk/README.md#prepare-a-linux-worker) boots a smaller image and prepares a template in the background on the first default start.

[Timing samples](results/linux/bloodbox.json) · [Method and reproduction steps](sdk/bench/README.md#reproduce-the-bloodbox-comparison)

### Release benchmarks

The [v0.1.0 comparison](results/linux/http-release.md) uses the Linux x86-64 executables in the downloadable release. TachyonVM finished first on **12 of 14 p95 timings**. Firecracker acknowledged loads sooner, both from the load request and from process launch. TachyonVM returned the first guest reply sooner in both cases.

Each monitor had 60 fresh restores and 20 busy guests at maximum writes. The [earlier comparison](#same-host-http-comparison) below also covers intermediate write rates, live pre-copy and Diff snapshots. [Check the release against the previous build](results/linux/write.md).

<!-- http:start -->
Each row ranks TachyonVM v0.1.0, BloodVM v0.1.0 and Firecracker v1.19.0 by p95 in milliseconds. CPU time is shown separately from the latency score.

| Release · snapshots and restores | Fastest | Second | Third |
|---|---:|---:|---:|
| Fresh Full snapshot | **TachyonVM 20.844** | BloodVM 63.382 | Firecracker 339.353 |
| Overwrite Full snapshot | **TachyonVM 23.885** | BloodVM 38.253 | Firecracker 130.262 |
| API socket ready | **TachyonVM 0.846** | Firecracker 1.315 | BloodVM 1.476 |
| Load acknowledgement | **Firecracker 5.523** | TachyonVM 6.329 | BloodVM 6.928 |
| First guest reply | **TachyonVM 19.653** | Firecracker 21.193 | BloodVM 21.482 |
| Launch to load acknowledgement | **Firecracker 6.751** | TachyonVM 7.137 | BloodVM 8.164 |
| Launch to first guest reply | **TachyonVM 20.586** | Firecracker 22.463 | BloodVM 22.877 |
| 800 scattered accesses | **TachyonVM 6.860** | BloodVM 42.099 | Firecracker 43.726 |
| Write 16 MiB of used memory | **TachyonVM 3.057** | BloodVM 83.134 | Firecracker 84.082 |
| Write 256 MiB of free memory | **TachyonVM 169.756** | BloodVM 211.555 | Firecracker 1,511.202 |
| Restore sequence CPU | **TachyonVM 247.216** | BloodVM 365.294 | Firecracker 1,693.955 |

At maximum writes, elapsed time covers pause, save and resume. The guest gap is the longest interruption measured inside the VM.

| Release · busy guest | Fastest | Second | Third |
|---|---:|---:|---:|
| Max, first guest gap | **TachyonVM 71.490** | BloodVM 134.623 | Firecracker 327.122 |
| Max, first elapsed | **TachyonVM 71.040** | BloodVM 121.663 | Firecracker 320.388 |
| Max, repeat guest gap | **TachyonVM 72.881** | BloodVM 121.811 | Firecracker 219.955 |
| Max, repeat elapsed | **TachyonVM 72.840** | BloodVM 118.384 | Firecracker 216.600 |

### Same-host HTTP comparison

<details><summary>Earlier builds with three write rates, live pre-copy and Diff snapshots</summary>

Time from load request to first guest reply at p95, fastest first — **TachyonVM 15.00 ms**, **BloodVM 20.27 ms**, **Firecracker 20.34 ms**.

TachyonVM led on **22 of 22 complete p95 timings** across all three monitors. Each used the same x86-64 Linux KVM host, one vCPU, 512 MiB of guest RAM, warm tmpfs storage and the Firecracker HTTP API over a Unix socket. The controller launched a new process for each of 60 restores per monitor and sent the load request immediately after connecting. The monitors ran without root, effective Linux capabilities or userfaultfd access.

Each row is sorted from fastest to slowest in milliseconds. The p95 is the time at or below which 95% of the trials finished. CPU time includes helper threads and shutdown. It is excluded from the latency score.

| Snapshots and restores · p95 | Fastest | Second | Third |
|---|---:|---:|---:|
| Fresh Full snapshot | **TachyonVM 14.847** | BloodVM 48.945 | Firecracker 271.398 |
| Overwrite Full snapshot | **TachyonVM 18.186** | BloodVM 32.051 | Firecracker 99.816 |
| API socket ready | **TachyonVM 0.743** | Firecracker 1.022 | BloodVM 1.300 |
| Load acknowledgement | **TachyonVM 4.975** | Firecracker 5.248 | BloodVM 5.648 |
| First guest reply | **TachyonVM 14.998** | BloodVM 20.271 | Firecracker 20.342 |
| Launch to load acknowledgement | **TachyonVM 5.650** | Firecracker 6.152 | BloodVM 6.968 |
| Launch to first guest reply | **TachyonVM 15.700** | Firecracker 21.248 | BloodVM 21.477 |
| 800 scattered accesses | **TachyonVM 5.052** | Firecracker 45.178 | BloodVM 45.503 |
| Write 16 MiB of used memory | **TachyonVM 3.772** | Firecracker 84.067 | BloodVM 85.437 |
| Write 256 MiB of free memory | **TachyonVM 137.083** | BloodVM 185.156 | Firecracker 1,480.580 |
| Restore sequence CPU | **TachyonVM 200.223** | BloodVM 339.919 | Firecracker 1,651.956 |

Each write rate used 20 fresh guests per mode. Full snapshot elapsed time includes pause, save and resume. The guest gap is the largest interruption reported by the guest clock. At 20 samples, p95 is the second-largest observation.

| Full snapshots · p95 | Fastest | Second | Third |
|---|---:|---:|---:|
| 0 writes/ms, first guest gap | **TachyonVM 49.321** | BloodVM 103.780 | Firecracker 268.441 |
| 0 writes/ms, first elapsed | **TachyonVM 49.395** | BloodVM 97.717 | Firecracker 259.971 |
| 0 writes/ms, repeat guest gap | **TachyonVM 47.363** | BloodVM 98.690 | Firecracker 172.057 |
| 0 writes/ms, repeat elapsed | **TachyonVM 47.368** | BloodVM 97.745 | Firecracker 171.170 |
| 5 writes/ms, first guest gap | **TachyonVM 50.530** | BloodVM 105.409 | Firecracker 261.764 |
| 5 writes/ms, first elapsed | **TachyonVM 50.585** | BloodVM 97.614 | Firecracker 252.911 |
| 5 writes/ms, repeat guest gap | **TachyonVM 50.727** | BloodVM 98.314 | Firecracker 174.255 |
| 5 writes/ms, repeat elapsed | **TachyonVM 50.804** | BloodVM 96.670 | Firecracker 172.380 |
| Max, first guest gap | **TachyonVM 48.428** | BloodVM 102.211 | Firecracker 265.127 |
| Max, first elapsed | **TachyonVM 48.484** | BloodVM 92.910 | Firecracker 261.258 |
| Max, repeat guest gap | **TachyonVM 47.073** | BloodVM 105.276 | Firecracker 170.309 |
| Max, repeat elapsed | **TachyonVM 47.077** | BloodVM 102.430 | Firecracker 167.571 |

<details><summary>Live pre-copy and Diff snapshots against BloodVM · 11/12 p95 wins</summary>

TachyonVM led on **11 of 12 complete p95 timings** in this separate comparison. Firecracker has no snapshot preparation endpoint. Elapsed time includes the running memory copy. The host pause window begins after that copy and is shown as a separate diagnostic. A dash indicates an incomplete row.

| Prepared snapshots · p95 | Fastest | Second |
|---|---:|---:|
| 0 writes/ms, first guest gap | **TachyonVM 2.843** | BloodVM 10.879 |
| 0 writes/ms, first elapsed | **TachyonVM 82.534** | BloodVM 112.379 |
| 0 writes/ms, repeat guest gap | **TachyonVM 1.256** | BloodVM 2.704 |
| 0 writes/ms, repeat elapsed | **TachyonVM 69.387** | BloodVM 103.058 |
| 5 writes/ms, first guest gap | **TachyonVM 3.575** | BloodVM 10.718 |
| 5 writes/ms, first elapsed | **TachyonVM 83.564** | BloodVM 112.377 |
| 5 writes/ms, repeat guest gap | **BloodVM 2.473** | TachyonVM 3.388 |
| 5 writes/ms, repeat elapsed | **TachyonVM 76.934** | BloodVM 100.989 |
| Max, first guest gap | **TachyonVM 2.856** | BloodVM 12.782 |
| Max, first elapsed | **TachyonVM 88.232** | BloodVM 127.044 |
| Max, repeat guest gap | **TachyonVM 2.678** | BloodVM 3.957 |
| Max, repeat elapsed | **TachyonVM 83.626** | BloodVM 123.735 |

| Host pause window · p95 | Fastest | Second |
|---|---:|---:|
| 0 writes/ms, first pause to resume | **TachyonVM 1.096** | BloodVM 1.681 |
| 0 writes/ms, repeat pause to resume | **TachyonVM 0.955** | BloodVM 1.155 |
| 5 writes/ms, first pause to resume | **TachyonVM 1.093** | BloodVM 1.390 |
| 5 writes/ms, repeat pause to resume | **TachyonVM 0.824** | BloodVM 1.298 |
| Max, first pause to resume | **TachyonVM 1.210** | BloodVM 1.758 |
| Max, repeat pause to resume | **TachyonVM 1.103** | BloodVM 1.370 |

</details>

<details><summary>Repeat run after improving standby worker cleanup · 10/10 p95 wins</summary>

TachyonVM led on **10 of 10 complete p95 timings** in a second set of 60 fresh restores per monitor. The server at `1ab98b4` reaps a failed standby worker before configuration. The KVM worker, other monitors and guest binaries were unchanged. This repeat covers idle snapshots and restores only. Its samples are separate from the original run.

| Repeat run · p95 | Fastest | Second | Third |
|---|---:|---:|---:|
| Fresh Full snapshot | **TachyonVM 13.759** | BloodVM 49.969 | Firecracker 267.521 |
| Overwrite Full snapshot | **TachyonVM 16.169** | BloodVM 32.600 | Firecracker 96.487 |
| API socket ready | **TachyonVM 0.713** | Firecracker 1.026 | BloodVM 1.338 |
| Load acknowledgement | **TachyonVM 5.066** | Firecracker 5.320 | BloodVM 5.991 |
| First guest reply | **TachyonVM 15.195** | BloodVM 20.961 | Firecracker 21.916 |
| Launch to load acknowledgement | **TachyonVM 5.716** | Firecracker 6.227 | BloodVM 7.206 |
| Launch to first guest reply | **TachyonVM 15.818** | BloodVM 22.053 | Firecracker 22.810 |
| 800 scattered accesses | **TachyonVM 5.246** | BloodVM 44.485 | Firecracker 45.562 |
| Write 16 MiB of used memory | **TachyonVM 3.529** | Firecracker 83.521 | BloodVM 85.092 |
| Write 256 MiB of free memory | **TachyonVM 137.123** | BloodVM 184.475 | Firecracker 1,491.031 |
| Restore sequence CPU | **TachyonVM 197.147** | BloodVM 334.940 | Firecracker 1,661.341 |

[Repeat report](results/linux/http-repeat.md) · [Repeat samples](results/linux/http-repeat.json)

</details>

[Medians, p95s and executable hashes](results/linux/http.md) · [Raw samples](results/linux/http.json) · [Reproduce on x86 KVM](linux/README.md#compare-all-three-http-apis)

The comparison uses TachyonVM `e7e6ada`, [BloodVM 0.1.0](https://github.com/Deepam02/bloodvm/releases/tag/v0.1.0) and [Firecracker 1.19.0](https://github.com/firecracker-microvm/firecracker/releases/tag/v1.19.0). These timings describe local microVM operations. Hosted sandbox provisioning also includes scheduling, networking and application startup.

</details>
<!-- http:end -->

### Earlier native protocol comparison

<details><summary>Historical results using TachyonVM’s pipe protocol and the other monitors’ HTTP APIs</summary>


**TachyonVM took 15.02 ms at p95, followed by BloodVM at 19.05 ms and Firecracker at 19.55 ms.**

| Rank | Monitor | Median | p95 |
|---:|---|---:|---:|
| 1 | **TachyonVM** | **12.84 ms** | **15.02 ms** |
| 2 | [BloodVM v0.1.0](https://github.com/Deepam02/bloodvm) | 17.61 ms | 19.05 ms |
| 3 | [Firecracker v1.19.0](https://github.com/firecracker-microvm/firecracker/releases/tag/v1.19.0) | 18.16 ms | 19.55 ms |

Each monitor restored the same 512 MiB, one-vCPU guest 120 times on the same Linux KVM host. Each restore used a fresh process and warm snapshot files. The clock ran from the load request to the first guest reply. TachyonVM used its native pipe, while BloodVM and Firecracker used HTTP. These results exclude the optional TachyonVM HTTP server. [Report](results/linux/series.md) · [Samples](results/linux/series.json)

TachyonVM led on all seven restore p95s in that test. It also led on **38 of 40 complete timing rows (95%)** in the [27-trial suite](results/linux/summary.md#timing-score) and **42 of 42** in the [20-round test](results/linux/first.md#timing-score). BloodVM won two p95s in the 27-trial suite, first guest reply and the 256 MiB write. The scores exclude incomplete rows and count several statistics from the same trials.

<!-- rankings:start -->
### Restore times in milliseconds

Each row runs from fastest to slowest. The p95 is the time at or below which 95% of trials finished. CPU time adds up work across all threads.

| 120 restores · p95 | Fastest | Second | Third |
|---|---:|---:|---:|
| Load acknowledgement | **TachyonVM 3.140** | Firecracker 5.472 | BloodVM 5.923 |
| First guest reply | **TachyonVM 15.021** | BloodVM 19.048 | Firecracker 19.553 |
| Launch to acknowledgement | **TachyonVM 3.924** | Firecracker 6.492 | BloodVM 7.128 |
| Launch to reply | **TachyonVM 15.798** | BloodVM 20.335 | Firecracker 20.583 |
| 800 scattered accesses | **TachyonVM 10.903** | Firecracker 42.356 | BloodVM 42.978 |
| Overwrite 16 MiB | **TachyonVM 3.778** | Firecracker 84.523 | BloodVM 85.391 |
| First write to 256 MiB | **TachyonVM 159.207** | BloodVM 220.636 | Firecracker 1,516.033 |
| Total process CPU | **TachyonVM 278.529** | BloodVM 373.577 | Firecracker 1,690.007 |

<details><summary>All 120-restore medians</summary>

| 120 restores · median | Fastest | Second | Third |
|---|---:|---:|---:|
| Load acknowledgement | **TachyonVM 2.596** | Firecracker 4.337 | BloodVM 4.710 |
| First guest reply | **TachyonVM 12.836** | BloodVM 17.608 | Firecracker 18.164 |
| Launch to acknowledgement | **TachyonVM 3.381** | Firecracker 5.456 | BloodVM 5.982 |
| Launch to reply | **TachyonVM 13.618** | BloodVM 18.927 | Firecracker 19.160 |
| 800 scattered accesses | **TachyonVM 8.607** | BloodVM 40.531 | Firecracker 40.591 |
| Overwrite 16 MiB | **TachyonVM 3.076** | BloodVM 80.813 | Firecracker 80.993 |
| First write to 256 MiB | **TachyonVM 148.758** | BloodVM 208.609 | Firecracker 1,480.014 |
| Total process CPU | **TachyonVM 259.113** | BloodVM 357.004 | Firecracker 1,650.876 |

</details>

<details><summary>27-trial snapshot and restore suite · snapshots, restores and live pauses</summary>

[Full report](results/linux/summary.md) · All times in milliseconds. Live saves include both BloodVM modes. A dash means some pause reports were missing. Only the complete measurements in those rows are sorted, and the row is excluded from the score.

| p95 | Fastest | Second | Third |
|---|---:|---:|---:|
| New snapshot | **TachyonVM 18.416** | BloodVM 62.805 | Firecracker 366.651 |
| Overwrite | **TachyonVM 21.463** | BloodVM 36.117 | Firecracker 130.083 |
| Load acknowledgement | **TachyonVM 3.084** | Firecracker 5.536 | BloodVM 5.690 |
| First guest reply | **BloodVM 19.769** | TachyonVM 19.959 | Firecracker 20.456 |
| Launch to acknowledgement | **TachyonVM 3.894** | Firecracker 6.648 | BloodVM 6.962 |
| Launch to reply | **TachyonVM 20.918** | BloodVM 20.987 | Firecracker 21.886 |
| 800 scattered accesses | **TachyonVM 20.517** | BloodVM 42.431 | Firecracker 43.879 |
| Overwrite 16 MiB | **TachyonVM 4.517** | Firecracker 83.956 | BloodVM 84.562 |
| First write to 256 MiB | **BloodVM 252.404** | TachyonVM 294.883 | Firecracker 1,542.776 |

| Median | Fastest | Second | Third |
|---|---:|---:|---:|
| New snapshot | **TachyonVM 16.871** | BloodVM 54.711 | Firecracker 201.800 |
| Overwrite | **TachyonVM 19.737** | BloodVM 33.608 | Firecracker 121.283 |
| Load acknowledgement | **TachyonVM 2.616** | Firecracker 4.281 | BloodVM 4.574 |
| First guest reply | **TachyonVM 13.519** | BloodVM 17.881 | Firecracker 18.612 |
| Launch to acknowledgement | **TachyonVM 3.378** | Firecracker 5.356 | BloodVM 5.767 |
| Launch to reply | **TachyonVM 14.207** | BloodVM 19.342 | Firecracker 19.668 |
| 800 scattered accesses | **TachyonVM 8.814** | Firecracker 40.486 | BloodVM 40.504 |
| Overwrite 16 MiB | **TachyonVM 3.252** | Firecracker 80.861 | BloodVM 81.137 |
| First write to 256 MiB | **TachyonVM 152.992** | BloodVM 213.925 | Firecracker 1,485.650 |

| No writes | Fastest | Second | Third | Fourth |
|---|---:|---:|---:|---:|
| First save median | **TachyonVM 47.847** | BloodVM Full 115.676 | BloodVM prepared 125.588 | Firecracker 314.177 |
| Repeat save median | **TachyonVM 65.570** | BloodVM Full 134.655 | BloodVM prepared 135.398 | Firecracker 254.061 |
| Repeat save p95 | **TachyonVM 70.522** | BloodVM Full 144.959 | BloodVM prepared 151.299 | Firecracker 265.122 |
| Second save median | **TachyonVM 65.293** | BloodVM Full 142.718 | BloodVM prepared 147.765 | Firecracker 261.149 |
| First pause median | BloodVM prepared 12.664 | BloodVM Full 125.071 | Firecracker 325.004 | TachyonVM — |
| Repeat pause median | BloodVM prepared 1.118 | BloodVM Full 112.059 | Firecracker 208.222 | TachyonVM — |
| Repeat pause p95 | BloodVM prepared 3.112 | BloodVM Full 117.293 | Firecracker 217.610 | TachyonVM — |
| Worst repeat pause | BloodVM prepared 3.661 | BloodVM Full 121.480 | Firecracker 223.145 | TachyonVM — |
| Worst pause overall | BloodVM prepared 13.001 | BloodVM Full 125.691 | Firecracker 329.801 | TachyonVM — |

| Five writes/ms | Fastest | Second | Third | Fourth |
|---|---:|---:|---:|---:|
| First save median | **TachyonVM 52.387** | BloodVM Full 111.729 | BloodVM prepared 130.352 | Firecracker 308.683 |
| Repeat save median | **TachyonVM 70.732** | BloodVM Full 130.546 | BloodVM prepared 149.415 | Firecracker 255.766 |
| Repeat save p95 | **TachyonVM 75.923** | BloodVM Full 137.735 | BloodVM prepared 167.636 | Firecracker 263.299 |
| Second save median | **TachyonVM 66.741** | BloodVM Full 134.206 | BloodVM prepared 150.916 | Firecracker 256.263 |
| First pause median | **TachyonVM 0.591** | BloodVM prepared 11.764 | BloodVM Full 121.183 | Firecracker 318.757 |
| Repeat pause median | **TachyonVM 0.947** | BloodVM prepared 2.513 | BloodVM Full 111.066 | Firecracker 210.680 |
| Repeat pause p95 | **TachyonVM 1.688** | BloodVM prepared 3.113 | BloodVM Full 116.508 | Firecracker 217.080 |
| Worst repeat pause | **TachyonVM 1.813** | BloodVM prepared 3.285 | BloodVM Full 116.734 | Firecracker 226.457 |
| Worst pause overall | **TachyonVM 1.813** | BloodVM prepared 11.852 | BloodVM Full 123.575 | Firecracker 323.435 |

| Maximum writes | Fastest | Second | Third | Fourth |
|---|---:|---:|---:|---:|
| First save median | **TachyonVM 67.828** | BloodVM Full 115.816 | BloodVM prepared 164.078 | Firecracker 306.711 |
| Repeat save median | **TachyonVM 82.466** | BloodVM Full 134.118 | BloodVM prepared 174.576 | Firecracker 255.827 |
| Repeat save p95 | **TachyonVM 87.531** | BloodVM Full 138.794 | BloodVM prepared 200.551 | Firecracker 268.974 |
| Second save median | **TachyonVM 81.386** | BloodVM Full 137.277 | BloodVM prepared 189.309 | Firecracker 253.095 |
| First pause median | **TachyonVM 0.861** | BloodVM prepared 12.763 | BloodVM Full 125.840 | Firecracker 318.771 |
| Repeat pause median | **TachyonVM 1.144** | BloodVM prepared 4.145 | BloodVM Full 114.032 | Firecracker 210.349 |
| Repeat pause p95 | **TachyonVM 1.684** | BloodVM prepared 4.920 | BloodVM Full 117.738 | Firecracker 218.733 |
| Worst repeat pause | **TachyonVM 2.146** | BloodVM prepared 5.243 | BloodVM Full 118.650 | Firecracker 222.796 |
| Worst pause overall | **TachyonVM 2.146** | BloodVM prepared 15.572 | BloodVM Full 137.679 | Firecracker 319.265 |

</details>

<details><summary>20-round fresh-guest test · snapshots, restores and live pauses</summary>

[Full report](results/linux/first.md) · All times in milliseconds. Live saves include both BloodVM modes. A dash means some pause reports were missing. Only the complete measurements in those rows are sorted, and the row is excluded from the score.

| p95 | Fastest | Second | Third |
|---|---:|---:|---:|
| New snapshot | **TachyonVM 18.067** | BloodVM 56.924 | Firecracker 362.958 |
| Overwrite | **TachyonVM 21.509** | BloodVM 37.442 | Firecracker 124.315 |
| Load acknowledgement | **TachyonVM 3.253** | Firecracker 5.449 | BloodVM 6.168 |
| First guest reply | **TachyonVM 16.640** | Firecracker 18.967 | BloodVM 19.019 |
| Launch to acknowledgement | **TachyonVM 4.001** | Firecracker 6.501 | BloodVM 7.429 |
| Launch to reply | **TachyonVM 17.804** | Firecracker 20.033 | BloodVM 20.329 |
| 800 scattered accesses | **TachyonVM 9.716** | BloodVM 42.030 | Firecracker 43.316 |
| Overwrite 16 MiB | **TachyonVM 3.912** | BloodVM 83.919 | Firecracker 84.825 |
| First write to 256 MiB | **TachyonVM 167.129** | BloodVM 221.143 | Firecracker 1,510.400 |

| Median | Fastest | Second | Third |
|---|---:|---:|---:|
| New snapshot | **TachyonVM 16.893** | BloodVM 55.917 | Firecracker 336.685 |
| Overwrite | **TachyonVM 19.854** | BloodVM 33.976 | Firecracker 119.167 |
| Load acknowledgement | **TachyonVM 2.654** | Firecracker 4.513 | BloodVM 4.606 |
| First guest reply | **TachyonVM 12.930** | BloodVM 17.365 | Firecracker 18.118 |
| Launch to acknowledgement | **TachyonVM 3.489** | Firecracker 5.656 | BloodVM 5.888 |
| Launch to reply | **TachyonVM 13.785** | BloodVM 18.682 | Firecracker 19.230 |
| 800 scattered accesses | **TachyonVM 8.525** | BloodVM 40.087 | Firecracker 40.484 |
| Overwrite 16 MiB | **TachyonVM 3.061** | Firecracker 79.296 | BloodVM 80.488 |
| First write to 256 MiB | **TachyonVM 146.235** | BloodVM 206.494 | Firecracker 1,481.492 |

| No writes | Fastest | Second | Third | Fourth |
|---|---:|---:|---:|---:|
| First save median | **TachyonVM 48.124** | BloodVM Full 111.917 | BloodVM prepared 126.751 | Firecracker 306.141 |
| First save p95 | **TachyonVM 54.581** | BloodVM Full 115.896 | BloodVM prepared 133.292 | Firecracker 328.741 |
| Second save median | **TachyonVM 63.084** | BloodVM Full 139.894 | BloodVM prepared 141.636 | Firecracker 256.409 |
| Second save p95 | **TachyonVM 73.864** | BloodVM prepared 157.794 | BloodVM Full 158.569 | Firecracker 275.497 |
| First pause median | BloodVM prepared 12.514 | BloodVM Full 122.982 | Firecracker 315.166 | TachyonVM — |
| First pause p95 | BloodVM prepared 15.274 | BloodVM Full 126.288 | Firecracker 330.937 | TachyonVM — |
| Second pause median | BloodVM prepared 1.135 | BloodVM Full 111.952 | Firecracker 207.423 | TachyonVM — |
| Second pause p95 | BloodVM prepared 3.146 | BloodVM Full 119.661 | Firecracker 209.474 | TachyonVM — |
| Worst second pause | BloodVM prepared 3.261 | BloodVM Full 122.923 | Firecracker 222.641 | TachyonVM — |
| Worst pause overall | BloodVM prepared 15.661 | BloodVM Full 126.344 | Firecracker 339.324 | TachyonVM — |

| Five writes/ms | Fastest | Second | Third | Fourth |
|---|---:|---:|---:|---:|
| First save median | **TachyonVM 54.119** | BloodVM Full 112.801 | BloodVM prepared 130.942 | Firecracker 307.781 |
| First save p95 | **TachyonVM 57.736** | BloodVM Full 121.196 | BloodVM prepared 139.238 | Firecracker 325.879 |
| Second save median | **TachyonVM 68.417** | BloodVM Full 137.906 | BloodVM prepared 149.139 | Firecracker 257.888 |
| Second save p95 | **TachyonVM 79.719** | BloodVM Full 151.767 | BloodVM prepared 169.777 | Firecracker 285.198 |
| First pause median | **TachyonVM 0.986** | BloodVM prepared 12.204 | BloodVM Full 123.126 | Firecracker 317.917 |
| First pause p95 | **TachyonVM 1.391** | BloodVM prepared 17.131 | BloodVM Full 132.194 | Firecracker 335.459 |
| Second pause median | **TachyonVM 0.641** | BloodVM prepared 2.572 | BloodVM Full 113.130 | Firecracker 207.798 |
| Second pause p95 | **TachyonVM 1.385** | BloodVM prepared 3.226 | BloodVM Full 119.664 | Firecracker 220.504 |
| Worst second pause | **TachyonVM 1.391** | BloodVM prepared 3.311 | BloodVM Full 120.594 | Firecracker 226.891 |
| Worst pause overall | **TachyonVM 1.563** | BloodVM prepared 17.452 | BloodVM Full 137.945 | Firecracker 350.131 |

| Maximum writes | Fastest | Second | Third | Fourth |
|---|---:|---:|---:|---:|
| First save median | **TachyonVM 64.755** | BloodVM Full 113.023 | BloodVM prepared 161.805 | Firecracker 304.350 |
| First save p95 | **TachyonVM 67.912** | BloodVM Full 117.443 | BloodVM prepared 169.011 | Firecracker 316.701 |
| Second save median | **TachyonVM 81.545** | BloodVM Full 141.294 | BloodVM prepared 178.571 | Firecracker 256.942 |
| Second save p95 | **TachyonVM 95.846** | BloodVM Full 157.409 | BloodVM prepared 206.715 | Firecracker 277.351 |
| First pause median | **TachyonVM 0.986** | BloodVM prepared 12.637 | BloodVM Full 123.488 | Firecracker 314.974 |
| First pause p95 | **TachyonVM 1.614** | BloodVM prepared 16.935 | BloodVM Full 129.637 | Firecracker 325.719 |
| Second pause median | **TachyonVM 1.010** | BloodVM prepared 4.768 | BloodVM Full 115.105 | Firecracker 209.835 |
| Second pause p95 | **TachyonVM 1.774** | BloodVM prepared 5.133 | BloodVM Full 124.828 | Firecracker 215.343 |
| Worst second pause | **TachyonVM 2.590** | BloodVM prepared 5.686 | BloodVM Full 134.581 | Firecracker 215.542 |
| Worst pause overall | **TachyonVM 3.304** | BloodVM prepared 18.275 | BloodVM Full 140.534 | Firecracker 329.201 |

</details>

<!-- rankings:end -->

The workloads come from [BloodVM’s comparison](https://x.com/deepam02/status/2137232238614081674). The [BloodVM release](https://github.com/Deepam02/bloodvm/releases/tag/v0.1.0) and main branch both pointed to [`da15244`](https://github.com/Deepam02/bloodvm/commit/da15244a9f85af3a433de4ce1bbb3e2601c53dc9) when checked on 28 December 2026. The release archive checksum matched.

</details>

### Hosted sandboxes

[ComputeSDK’s 25 December 2026 benchmark](https://www.computesdk.com/benchmarks/sandboxes/burst-tti) launched 100 sandboxes per provider at once. It measured the time from the API create call to the first successful command. Each platform shown completed all 100 starts. Times are rounded to the nearest 10 ms.

TachyonVM has no hosted result in that test. Local restores exclude network transit, placement, provisioning and command startup. A speed or cost comparison with hosted services would need the same end-to-end test.

| Platform | Median (ms) | p95 (ms) |
|---|---:|---:|
| Kedge | 40 | 50 |
| Runtime | 90 | 100 |
| Blaxel | 320 | 360 |
| Vercel Sandbox | 380 | 540 |
| Cloudflare Sandboxes | 640 | 820 |
| Modal Sandboxes | 650 | 760 |
| Beam | 690 | 1,020 |
| Boxlite | 750 | 880 |
| E2B | 1,330 | 2,600 |
| Freestyle | 1,380 | 1,880 |
| Daytona | 1,470 | 1,560 |
| Upstash | 1,760 | 3,250 |
| Tensorlake | 2,110 | 3,000 |
| Google Cloud Run | 2,510 | 3,560 |
| Microsandbox | 3,420 | 4,230 |
| Fly.io Sprites | 4,350 | 5,400 |
| Railway | 4,380 | 7,190 |
| CodeSandbox | 10,320 | 16,720 |

## Getting started

Use trusted guest images, clients and checkpoints. For Linux API workers, TachyonVM drops capabilities and applies a seccomp filter. Pass `--sandbox-dir` to restrict filesystem access with Landlock. The project has no production jailer or independent isolation audit. Keep untrusted tenants off this host.

On Linux x86-64 or ARM64, run `make test` to build and check the codec and snapshot store. Run `make kvm-check` to verify access to `/dev/kvm`. See the [Linux instructions](linux/README.md) for dependencies, supported hosts and full guest tests. On Apple silicon, follow the [macOS instructions](#apple-silicon-and-hypervisorframework).

As an optional JavaScript example on Apple silicon, `make node-demo` boots Linux in TachyonVM and evaluates `6 * 7` in Node.js. Use the [serial console and benchmark guide](web/node.md) to send more commands, restore a ready guest or compare the image formats. See [CPU and RAM limits](scripts/firecracker.md#cpu-and-memory-limits) for configuration and enforcement.

### Local TypeScript SDK

Run `make sdk-demo` to try the [TypeScript SDK](sdk/README.md). The default sandbox includes Bash, Linux utilities and a small agent for commands and files. On a worker with no template, `Sandbox.start()` boots Linux and returns when the guest accepts commands. A separate clean VM saves a template for future starts in the background. To have a template ready before the first request, run `make sdk-prepare` on each worker under the account that will launch sandboxes.

```ts
import { Sandbox } from "@tachyonvm/sdk";

const vm = await Sandbox.start({ timeoutMs: 60_000, cleanupOnTimeout: false });
const { sandboxId } = vm;
try {
  await vm.files.write("/tmp/answer.sh", "echo $((6 * 7))\n");
  await vm.files.copy("/tmp/answer.sh", "/tmp/run.sh");
  await vm.pause();

  // You can also resume by ID from a later controller process.
  const resumed = await Sandbox.resume(sandboxId);
  const result = await resumed.run("bash /tmp/run.sh");
  if (result.exitCode !== 0) throw new Error(result.stderr);
  console.log(result.stdout.trim()); // 42
} finally {
  await Sandbox.delete(sandboxId);
}
```

For the [Node.js example](sdk/examples/node.ts), build the optional image with `make sdk-node-image` and select it with `Sandbox.start({ image: "node" })`. Node.js runs on the host for the TypeScript SDK. The base Linux guest contains no JavaScript runtime.

Without an idle timeout, a sandbox runs until you stop it. By default, idle shutdown saves the VM so you can resume by ID. Set `cleanupOnTimeout: true` to delete it instead.

[Installation and API](sdk/README.md) · [File transfers](sdk/examples/files.ts) · [Snapshot restore](sdk/examples/snapshot.ts) · [Linux guest benchmarks](results/linux/sdk-images.md)

## Firecracker API

The [native C++ server](src/api/main.cpp) speaks HTTP over a private Unix socket. FTLC compiles the server on Linux and Apple silicon. The server and worker run without Python. Start one server per VM.

```sh
make api
run_dir=$(mktemp -d)
api=build/tachyonvm-api
if [ "$(uname -s)" = Linux ]; then api=build/linux/tachyonvm-api; fi
echo "$run_dir/vm.sock"
"$api" --api-sock "$run_dir/vm.sock" --id demo
```

TachyonVM implements the same **36 of 45 Firecracker v1.19 operations** as [BloodVM 0.1.0](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/vmm/api/request.blood). In the [three-way guest test](results/linux/api.md), both matched Firecracker on 41/41 HTTP statuses and 36/41 response bodies. The five differences were instance identity responses. This sample does not establish compatibility with every setting or client.

Configure 1–8 vCPUs, 64–512 MiB of base RAM, block drives, persistent memory, entropy, vsock, ballooning and memory hotplug. Linux also supports TAP networking, guest MMDS V1 and V2, snapshot preparation and working-set hints. A paused Full snapshot saves CPU, RAM and device state. Copy external disk and pmem files while paused. Use the same build and platform for restore, then reconnect streams and repopulate metadata. See the [API guide](scripts/firecracker.md) for a runnable example and limits.

Run `make api-guest-test api-smp-test api-device-test` to exercise real Linux guests. On Apple silicon, [31 paired trials](results/api-timing.md) against the previous Python frontend reduced p95 API startup from **74.36 to 7.06 ms** and p95 first guest reply after load from **13.60 to 11.08 ms**. The [v0.1.0 Linux comparison](results/linux/http-release.md) uses HTTP for all three monitors and includes the SHA-256 hashes of the tested binaries.

## Linux KVM

[HTTP comparison](results/linux/http-release.md) · [HTTP samples](results/linux/http-release.json) · [Native comparison](results/linux/summary.md) · [Setup and architecture](linux/README.md) · [SSH runner for Windows, macOS and Linux](linux/remote.md)

FTLC 0.4.28 builds the Linux monitor for x86-64 and ARM64. All three monitors ran on the same host with the same guest kernel, initramfs, memory and vCPU count. The controller and monitors ran without root or effective capabilities. Standard access to `/dev/kvm` was sufficient. No timed trial was discarded.

### Earlier native benchmark results

[All ranked timings](#restore-times-in-milliseconds) use upper medians and nearest-rank p95s. Each sample includes the controller round trip. Process-launch times include setup and exclude the controller’s deliberate wait. The [120-restore series](results/linux/series.md) measured median process CPU times of 259.1 ms for TachyonVM, 357.0 ms for BloodVM and 1,650.9 ms for Firecracker.

The [27-trial suite](results/linux/summary.md) covers three fresh guests per write rate, with a first save and nine repeats each. TachyonVM led on 22 of 22 complete medians, 12 of 14 p95s and four of four maxima. Five zero-write pause rows were incomplete. The p95 for first reply was 19.959 ms versus BloodVM’s 19.769 ms. For the 256 MiB first write, it was 294.883 ms versus 252.404 ms.

The [20-round test](results/linux/first.md) used 20 new guests per write rate and monitor, each saving twice. All 19 complete p95s favored TachyonVM. Six zero-write pause rows were incomplete. At maximum writes, first and second save p95s were 67.912 and 95.846 ms. The guest’s pause p95s were **1.614 and 1.774 ms**. Across [24 more guests](results/linux/saves.md), first and repeat pause p95s were 1.392 and 1.586 ms. Two of those 240 pauses exceeded 2 ms, with a [maximum of 3.346 ms](results/linux/preparation.md#maximum-write-pauses).

The reports retain the individual timings, guest and binary hashes, and privilege checks. Names and paths have been standardized. Host identifiers and configuration have been removed. The measurements predate the naming changes. The renamed binaries passed codec and storage tests. No new VM benchmark was run for the rename.

#### Comparison with earlier builds

The [three-build check](results/linux/trio.md) rotated all six trial orders. The previous candidate added speculative memory allocation. The measured build spaces these memory hints and skips some regions. The [tuning trials](results/linux/development/pacing/README.md) document the selection. Each build is identified by the SHA-256 of its executable.

| Measure (ms) | Release | Previous candidate | Current |
|---|---:|---:|---:|
| CPU median | 222.555 | 251.398 | 248.393 |
| CPU p95 | 238.149 | 264.400 | 263.918 |
| 16 MiB write p95 | 3.448 | 3.472 | 3.495 |
| 256 MiB write p95 | 168.352 | 148.316 | 149.939 |
| Load acknowledgement p95 | 3.972 | 3.101 | 3.038 |
| First reply p95 | 15.930 | 14.627 | 13.858 |

Median CPU time fell 1.2% from the previous candidate and remained 11.6% above the release. The 16 MiB write p95 varied by run. The [24-round comparison](results/linux/saves.md) also recorded a slower zero-write repeat save at p95, 84.29 ms against 73.59 ms for the release. At five writes/ms the first save median rose from 53.68 to 54.68 ms.

The [strict comparison](results/linux/regression.md) reran the release on the same host, then compared it with the three-monitor suite. **FAIL** · 18 no worse, 24 regressions, 6 incomplete. Every timing must be complete and no higher than the prior value. No tolerance or significance threshold is applied.

| Follow-up checks, p95 (ms) | Release | Current |
|---|---:|---:|
| [16 MiB write, 120 new restores](results/linux/series.md) | 3.788 | 3.778 |
| [16 MiB write, 55 more restores](results/linux/pairs.json) | 3.838 | 3.910 |
| [Five writes/ms, 216 repeats](results/linux/saves.md) | 1.441 | 1.314 |
| [Five writes/ms, 432 more repeats](results/linux/replicate.md) | 1.231 | 1.468 |

The two five-write runs disagreed on repeat-pause p95. In the 48-pair check, the 95% interval for the p95 difference ran from −0.636 to +0.471 ms. The median rose by 0.035 ms. That check recorded pauses of 2 ms or longer in 1 of 432 repeats on this build and 15 of 432 on the release. The standard guest reports pauses starting at 500 µs. Zero-write pauses with missing reports are unranked. The [100 µs diagnostic](results/linux/preparation.md) uses a separate guest and never fills in missing measurements.

These results cover the measured workload. TachyonVM begins preparing live saves at guest readiness. [Preparation costs](results/linux/preparation.md) include a separate run that starts preparation on request. The guest’s patterned memory compresses well. TachyonVM has a smaller device model and a private control pipe. The upstream releases use HTTP over Unix sockets with their default security settings. These measurements exclude networking, storage durability, provisioning and tenant isolation. They do not establish the cost or latency of a hosted sandbox service.

[Development runs](results/linux/development/README.md) · [x86-64 lifecycle tests](results/linux/x86_64-chain.log) · [ARM64 test](results/linux/arm64-functional.log)

### Reproduce the KVM comparison

On Linux, run `make kvm-check`, then `make kvm-compare CHECKS=2`. From another operating system, use `python3 linux/remote.py user@my-kvm-host --checks 2`. The [platform table](linux/README.md#which-route-to-use) explains which routes were tested. The [earlier run](results/linux/previous/summary.md) used a different restore configuration and is excluded from these medians.

## Apple silicon and Hypervisor.framework

The following measurements and build instructions cover the separate macOS backend. Linux users should follow the [KVM instructions](linux/README.md).

[Measured results and raw samples](results/summary.md) · [Upstream benchmarks](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/docs/benchmarks.md)

### Apple silicon results at a glance

In the Apple silicon test, a busy Linux guest paused for **0.785 ms** on its first live snapshot at maximum write rate. Later snapshots took **41.19 ms** end to end at that rate, with a median guest pause below the 0.5 ms reporting threshold. The other two write rates gave first-pause medians of 0.912 and 0.932 ms.

The middle column gives BloodVM’s public x86-64 numbers from the [demo](https://x.com/deepam02/status/2137232238614081674) and [benchmark notes](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/docs/benchmarks.md). The last two columns come from this Mac. Compare the two local columns to assess performance on the same hardware. Only the published pause used KVM’s prepare path.

| Metric | BloodVM published | BloodVM on macOS | TachyonVM on macOS |
| --- | ---: | ---: | ---: |
| First busy snapshot pause, range across three rates | 24–27 ms | 127.84–129.97 ms | **0.785–0.932 ms** |
| Full snapshot, new file | 33–41 ms | 132.12 ms | **9.49 ms** |
| Allocated size, new file | 114 MiB | 115.34 MiB | **35.38 MiB** |
| First write to 256 MiB of free memory after restore | 500–590 ms | 77.86 ms | **59.54 ms** |
| Load to guest response | 26–35 ms | 5.96 ms | **2.86 ms** |
| First byte after 50 ms of preparation | 0.8–1.0 ms | 181 µs | **89 µs** |
| 4 KiB disk read | 31 µs | 7.71 µs | **5.25 µs** |
| 1 MiB scattered disk read | 209 µs | 103.92 µs | **57.25 µs** |

The additional network and web tests use different transports. Their results are described below. Each row comes from a workload-specific build. A single monitor with all of BloodVM's devices enabled could have different timings.

### Run on Apple silicon

Use an Apple silicon Mac with Hypervisor.framework and GICv3 support, a recent Xcode or Command Line Tools installation, Python 3.9+, and make. Run from the project root. The first run downloads checksum-pinned tools and guest assets into the ignored `.tools` and `.assets` directories. Ad hoc signing grants the monitor the Apple hypervisor entitlement. No root privileges are needed.

```sh
make test        # codec tests, real Linux boots, byte comparisons and restore checks
make compare     # one paired run with BloodVM, saved in build/compare.json
make reproduce   # three paired snapshot rounds and a report in build/results/
make startup     # 40 alternating pairs per startup metric
make disk        # 5 paired boots with a warm backing file
make ping        # 5 boots with isolated ICMP loopback
make web         # 25 live saves per monitor, needs Docker for the Ubuntu image
```

For a quick standalone run use `make bench RUNS=3 CHECKS=1`. For a custom comparison use `make compare RUNS=11 CHECKS=3`. The raw JSON includes binary hashes, guest hashes, every timing sample and counts of changed pages. Temporary guest data stays under `/tmp` and is removed at the end. The benchmark writes several GiB per round.

### What runs where on macOS

- [FTLC 0.4.28](https://rysana.com/ftlc) compiles the C++23 [snapshot worker](src/worker.cpp) and [page codec](src/codec.hpp). It encodes guest RAM, writes and syncs the checkpoint, validates the block directory and reconstructs memory on restore. The standalone codec tests also run under FTLC.
- Apple Clang compiles the C++20 [monitor](src/monitor.cpp), [Linux loader](src/boot.cpp) and [Hypervisor.framework driver](src/hvf.cpp). FTLC’s experimental macOS target cannot link the Apple framework. A private, unlinked shared memory object lets both processes see the same guest RAM.
- Zig 0.17.1 builds the unmodified upstream [busy](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/guest/busy.c) and [restored](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/guest/restored.c) Linux programs. Both monitors use identical initrds and the same Firecracker CI 6.1.188 kernel. The [baseline script](scripts/baseline.py) builds unmodified BloodVM revision `da15244a9f85` with Blood 0.0.23.

### macOS snapshot design

The monitor begins with write protection and tracks the 128 KiB blocks written by Linux or populated by the boot loader. For a live checkpoint, it stops the vCPU, captures the registers, virtual clock, GICv3 and UART, and renews write protection. The guest resumes as soon as the worker has been notified. Its running clock includes the pause.

A first write to a pending block traps into the monitor, which preserves the old bytes before granting write access. If the worker has already started reading that block, the write waits for the worker to finish reading it. The worker never holds a block while it waits for disk. See [the ownership protocol](src/shared.hpp).

Each 16 KiB page becomes a zero tag, the first two words of a verified constant-increment sequence, or literal bytes. All words must match before a page can use the sequence representation. This compresses the restore workload’s 64 MiB array and 16 MiB repeated fill especially well. The busy guest fills 200 MiB with pseudorandom words, so its checkpoint is much larger. A fresh temporary file is synced and renamed into place, including when replacing an existing checkpoint.

On restore, empty pages keep their fresh zero backing. Two threads reconstruct the populated blocks. A fault on a pending block gives it priority. The guest can answer before background decoding finishes. Restore therefore trades additional host memory for earlier access to private pages. This implementation ultimately materializes all nonzero data per clone.

### How to read the Apple silicon measurements

The paired runs use macOS Hypervisor.framework, local storage, one vCPU, and a warm file cache. Both monitors sync their output. The Python harness measures elapsed time from the controller and reads acknowledgements from the guests. TachyonVM uses a private pipe protocol. BloodVM uses its HTTP API over a Unix socket. Monitor launch and guest setup precede the timed intervals.

**Full snapshot and restore.** After the restore guest signals readiness, the harness waits 300 ms and pauses it. It times a new file and an overwrite in alternation. Each restored clone handles the upstream `p`, `s`, `w`, `f` sequence. The last measurement covers the first write to 256 MiB that was free at snapshot time. It excludes load and the earlier commands. The harness waits 5 ms between commands as upstream does.

**Live pause.** The busy guest writes in a 64 MiB window at zero, five or unlimited writes per millisecond. It reports clock gaps of at least 500 µs over serial. The harness collects the longest gap during each save and the next 100 ms. It records the first snapshot separately from later saves. A gap below the reporting threshold is censored. It does not imply zero downtime.

**Correctness.** Separate validation saves take a paused reference copy before the guest resumes. The worker decodes the checkpoint into independent memory, and the monitor compares all 512 MiB plus the CPU and device bytes. The harness also restores the busy guest into a new monitor and checks that it detects a deliberate pause. Verification time is excluded from the performance samples.

### Additional macOS workloads from the video

**[Startup](results/startup.json).** The [FTLC-built controller](startup/controller.cpp) starts a fresh monitor for each trial. The dedicated startup monitor implements three API requests, maps the same 36 MiB padded ARM64 image as the baseline, and executes the guest only after the start request. The timed end is a byte from the guest UART. The 50 ms lead time excludes VM creation. With no lead time, launch through first byte took 4.272 ms versus 9.658 ms locally. See the [startup method](startup/README.md).

**[Disk reads](results/io.json).** The optional [virtio block driver](io/driver.cpp) uses a private mapping of the same warm 128 MiB backing file as the baseline. Both guests check a small read and a scattered read against a host checksum before timing the [upstream O_DIRECT workload](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/guest/io.c). All ten boots passed. These runs use one vCPU and 512 MiB versus upstream’s two vCPUs and 256 MiB. At queue depth 32, the median was 955,848 versus 501,942 reads per second locally.

**[Ping](results/net.json).** The same Linux guest benchmark sent 64-byte ICMP messages through a dedicated [virtio-net device](net/driver.cpp). The driver relayed each echo through a datagram socket to the macOS kernel on 127.0.0.1, then checked the reply identifier, sequence and payload. Median round-trip time was **26.17 µs** across five boots with 98,772 verified replies. The video’s 49 µs used Linux TAP. BloodVM’s Mac backend has no network device for a matched comparison.

**[Python HTTP service](results/web.json).** Both monitors ran the upstream Python, SQLite, NumPy and Node.js services in the same Ubuntu 24.04 initramfs. The [client](web/client.py) issued continuous HTTP requests over guest loopback and checked each answer against the initial response. A host thread timed successive serial completion messages throughout each snapshot and the next 200 ms. Across 25 snapshots per monitor, the median longest gap was **7.42 ms** for TachyonVM and **151.66 ms** for BloodVM Full. The largest TachyonVM gap was 19.39 ms. The demo’s 26–32 ms measured a host HTTP client over Linux TAP with a two-vCPU, disk-backed guest. This local test uses one vCPU, guest loopback and serial observation. The image build uses Docker only to assemble the ARM64 userspace. Ubuntu packages can change between builds.

### macOS scope and limits

The linked post compares BloodVM against Firecracker on nested Linux KVM. The [upstream status table](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/docs/status.md) limits BloodVM’s prepared snapshots to KVM. The local live comparison therefore uses its macOS Full path. Differences in hypervisor, CPU, storage, API and the breadth of emulated devices affect the numbers. No Firecracker speedup was measured here.

The benchmark monitor uses one vCPU, an initramfs and a serial console. Startup, disk and ICMP benchmarks have separate executables sharing the C++ HVF driver. The [API worker](#firecracker-api) adds multiple vCPUs and device snapshots on Apple silicon. Linux TAP, seccomp and Landlock are specific to Linux hosts. Use trusted local images and checkpoints. The binary format is tied to this board and build and has no authenticated integrity protection. ARM64 register selection and device behaviour draw on BloodVM under its [MIT license](LICENSES/BloodVM.txt).

## License

TachyonVM is available under the [MIT License](LICENSE). The [BloodVM copyright and MIT notice](LICENSES/BloodVM.txt) are included for the portions derived from BloodVM.
