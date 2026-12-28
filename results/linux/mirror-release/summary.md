# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The controller and 162 monitor processes ran without root or effective capabilities.

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank (26 of 27 pooled samples per monitor). First pauses and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. All monitors shared the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.111 ms | 54.671 ms | 199.455 ms | 3.39× | 12.38× |
| Overwrite | 18.688 ms | 32.902 ms | 118.031 ms | 1.76× | 6.32× |
| Fresh allocation | 33.699 MiB | 113.680 MiB | 512.000 MiB | 3.37× | 15.19× |
| Allocation after overwrite | 33.742 MiB | 113.680 MiB | 512.000 MiB | 3.37× | 15.17× |
| Overwrite including separate state | 33.742 MiB | 113.695 MiB | 512.016 MiB | 3.37× | 15.17× |
| Load acknowledgement | 2.876 ms | 4.347 ms | 4.252 ms | 1.51× | 1.48× |
| Load acknowledgement p95 | 3.747 ms | 5.552 ms | 4.779 ms | 1.48× | 1.28× |
| Load to guest reply | 14.200 ms | 17.715 ms | 18.456 ms | 1.25× | 1.30× |
| Process launch to load acknowledgement | 3.650 ms | 5.540 ms | 5.222 ms | 1.52× | 1.43× |
| Process launch to load acknowledgement p95 | 4.397 ms | 6.712 ms | 5.653 ms | 1.53× | 1.29× |
| Process launch to guest reply | 14.946 ms | 18.826 ms | 19.454 ms | 1.26× | 1.30× |
| 800 scattered accesses | 8.676 ms | 39.866 ms | 39.833 ms | 4.60× | 4.59× |
| Write 16 MiB of old memory | 2.916 ms | 78.496 ms | 78.936 ms | 26.92× | 27.07× |
| First write to 256 MiB of free memory | 162.737 ms | 203.436 ms | 1453.678 ms | 1.25× | 8.93× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples out of all trials when coverage is incomplete. First pause covers the first save per round. Later pauses exclude that save. Worst overall includes every save. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | 0.738 | 11.781 | 125.642 | 314.121 | — |
| 0 | Later pause | Unreported (1/27) | 0.991 | 112.346 | 206.777 | Incomplete |
| 0 | Worst later pause | 0.550 (1/27) | 3.176 | 118.114 | 213.888 | Incomplete |
| 0 | Worst overall pause | 1.647 (4/30) | 12.477 | 125.895 | 320.514 | Incomplete |
| 0 | First elapsed | 78.626 | 125.092 | 114.933 | 302.672 | — |
| 0 | Second elapsed | 67.912 | 145.338 | 138.140 | 254.018 | — |
| 0 | Later elapsed | 63.546 | 138.746 | 134.276 | 253.301 | — |
| 0 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| 5 | First pause | 0.939 | 11.561 | 119.855 | 313.727 | — |
| 5 | Later pause | 0.722 | 2.322 | 111.304 | 205.358 | — |
| 5 | Worst later pause | 2.951 | 3.221 | 114.897 | 210.489 | — |
| 5 | Worst overall pause | 2.951 | 13.003 | 121.586 | 314.517 | — |
| 5 | First elapsed | 53.283 | 126.546 | 109.338 | 304.191 | — |
| 5 | Second elapsed | 68.451 | 143.694 | 137.627 | 253.216 | — |
| 5 | Later elapsed | 68.216 | 139.344 | 131.550 | 249.456 | — |
| 5 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| Unlimited | First pause | 1.137 | 12.316 | 125.702 | 314.736 | — |
| Unlimited | Later pause | 0.996 | 3.996 | 113.058 | 209.532 | — |
| Unlimited | Worst later pause | 1.640 | 5.164 | 118.932 | 215.065 | — |
| Unlimited | Worst overall pause | 1.640 | 13.082 | 128.442 | 332.550 | — |
| Unlimited | First elapsed | 64.219 | 160.069 | 113.954 | 305.196 | — |
| Unlimited | Second elapsed | 88.237 | 190.012 | 136.485 | 258.222 | — |
| Unlimited | Later elapsed | 79.074 | 177.376 | 132.913 | 253.128 | — |
| Unlimited | Without snapshot | 1.231 | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |

TachyonVM starts a RAM mirror and caches block layouts after the guest ready signal. The first elapsed time starts at the save request and excludes earlier background work. Each save writes, syncs and publishes a full independent checkpoint.

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 18 full-memory checks. The running guests changed 14,887 4 KiB pages across these checks.
- BloodVM prepared passed 18 full-memory checks. The running guests changed 55,342 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (9).
- All 36 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
