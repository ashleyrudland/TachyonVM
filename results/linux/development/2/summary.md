# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The controller and 162 monitor processes ran without root or effective capabilities.

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank (26 of 27 pooled samples per monitor). First pauses and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. All monitors shared the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.370 ms | 54.821 ms | 193.858 ms | 3.35× | 11.84× |
| Overwrite | 19.161 ms | 33.018 ms | 116.232 ms | 1.72× | 6.07× |
| Fresh allocation | 33.562 MiB | 113.684 MiB | 512.000 MiB | 3.39× | 15.26× |
| Allocation after overwrite | 33.605 MiB | 113.684 MiB | 512.000 MiB | 3.38× | 15.24× |
| Overwrite including separate state | 33.605 MiB | 113.699 MiB | 512.016 MiB | 3.38× | 15.24× |
| Load acknowledgement | 2.833 ms | 4.584 ms | 4.376 ms | 1.62× | 1.54× |
| Load acknowledgement p95 | 5.043 ms | 6.014 ms | 4.777 ms | 1.19× | 0.95× |
| Load to guest reply | 14.797 ms | 17.827 ms | 18.421 ms | 1.20× | 1.24× |
| Process launch to load acknowledgement | 3.658 ms | 5.770 ms | 5.360 ms | 1.58× | 1.47× |
| Process launch to load acknowledgement p95 | 5.803 ms | 7.124 ms | 5.747 ms | 1.23× | 0.99× |
| Process launch to guest reply | 15.549 ms | 18.962 ms | 19.386 ms | 1.22× | 1.25× |
| 800 scattered accesses | 8.753 ms | 40.146 ms | 39.947 ms | 4.59× | 4.56× |
| Write 16 MiB of old memory | 3.033 ms | 79.531 ms | 79.705 ms | 26.22× | 26.28× |
| First write to 256 MiB of free memory | 165.049 ms | 206.083 ms | 1462.138 ms | 1.25× | 8.86× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

Firecracker had lower values for load acknowledgement p95, process launch to load acknowledgement p95.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples out of all trials when coverage is incomplete. First pause covers the first save per round. Later pauses exclude that save. Worst overall includes every save. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | Unreported (1/3) | 11.046 | 121.234 | 324.703 | Incomplete |
| 0 | Later pause | Unreported (0/27) | 1.121 | 110.090 | 204.940 | Incomplete |
| 0 | Worst later pause | Unreported (0/27) | 3.112 | 118.765 | 231.053 | Incomplete |
| 0 | Worst overall pause | 1.212 (1/30) | 11.594 | 125.058 | 325.807 | Incomplete |
| 0 | First elapsed | 47.076 | 125.741 | 111.430 | 316.277 | — |
| 0 | Second elapsed | 64.909 | 149.467 | 131.606 | 251.777 | — |
| 0 | Later elapsed | 62.711 | 143.364 | 131.396 | 248.594 | — |
| 0 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| 5 | First pause | 1.110 | 12.000 | 123.074 | 315.363 | — |
| 5 | Later pause | 0.881 | 2.352 | 111.156 | 204.868 | — |
| 5 | Worst later pause | 2.153 | 3.396 | 115.653 | 299.279 | — |
| 5 | Worst overall pause | 2.153 | 12.537 | 123.802 | 319.231 | — |
| 5 | First elapsed | 54.960 | 127.058 | 112.940 | 305.736 | — |
| 5 | Second elapsed | 71.331 | 153.744 | 135.282 | 255.922 | — |
| 5 | Later elapsed | 69.598 | 138.360 | 130.454 | 247.473 | — |
| 5 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| Unlimited | First pause | 1.063 | 12.194 | 123.019 | 314.047 | — |
| Unlimited | Later pause | 1.068 | 3.830 | 113.327 | 207.925 | — |
| Unlimited | Worst later pause | 1.619 | 5.280 | 118.594 | 213.708 | — |
| Unlimited | Worst overall pause | 1.619 | 16.123 | 124.741 | 314.165 | — |
| Unlimited | First elapsed | 63.341 | 161.046 | 112.504 | 304.507 | — |
| Unlimited | Second elapsed | 77.737 | 170.978 | 137.123 | 250.216 | — |
| Unlimited | Later elapsed | 78.020 | 173.096 | 132.066 | 250.415 | — |
| Unlimited | Without snapshot | 1.167 | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |

TachyonVM starts a RAM mirror and caches block layouts after the guest ready signal. The first elapsed time starts at the save request and excludes earlier background work. Each save writes, syncs and publishes a full independent checkpoint.

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 18 full-memory checks. The running guests changed 14,981 4 KiB pages across these checks.
- BloodVM prepared passed 18 full-memory checks. The running guests changed 56,963 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (9).
- All 36 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
