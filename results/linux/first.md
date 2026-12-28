# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The archive records the controller and 600 monitor processes running without root or effective capabilities. Userfaultfd was unavailable. Host configuration and load averages were omitted.

Each monitor used the same guest images for 20 rounds and 20 timed samples per workload. Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank (19 of 20 pooled samples per monitor). First and second live saves and allocations have one sample per round. First and second live save p95s use rank 19 of 20 rounds. With one repeat per guest, second and later elapsed use the same samples. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. Timings include the controller round trip.

## Timing score

Each timing row counts once. A win requires a strictly lower unrounded time than every alternative, including both BloodVM modes for live saves. Ties count against the win rate. A missing sample in any column excludes that row. Storage sizes and no-snapshot controls are outside the score. With one repeat per guest, second and later elapsed count only once. Several rows summarize the same trials.

| Statistic | Wins | Complete rows | Incomplete rows | Win rate |
| --- | ---: | ---: | ---: | ---: |
| Upper median | 19 | 19 | 2 | 100.0% |
| p95 | 19 | 19 | 2 | 100.0% |
| Maximum | 4 | 4 | 2 | 100.0% |
| All | 42 | 42 | 6 | 100.0% |

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.893 ms | 55.917 ms | 336.685 ms | 3.31× | 19.93× |
| New snapshot p95 | 18.067 ms | 56.924 ms | 362.958 ms | 3.15× | 20.09× |
| Overwrite | 19.854 ms | 33.976 ms | 119.167 ms | 1.71× | 6.00× |
| Overwrite p95 | 21.509 ms | 37.442 ms | 124.315 ms | 1.74× | 5.78× |
| Fresh allocation | 33.523 MiB | 113.691 MiB | 512.000 MiB | 3.39× | 15.27× |
| Allocation after overwrite | 33.566 MiB | 113.691 MiB | 512.000 MiB | 3.39× | 15.25× |
| Overwrite including separate state | 33.566 MiB | 113.707 MiB | 512.016 MiB | 3.39× | 15.25× |
| Load acknowledgement | 2.654 ms | 4.606 ms | 4.513 ms | 1.74× | 1.70× |
| Load acknowledgement p95 | 3.253 ms | 6.168 ms | 5.449 ms | 1.90× | 1.67× |
| Load to guest reply | 12.930 ms | 17.365 ms | 18.118 ms | 1.34× | 1.40× |
| Load to guest reply p95 | 16.640 ms | 19.019 ms | 18.967 ms | 1.14× | 1.14× |
| Process launch to load acknowledgement | 3.489 ms | 5.888 ms | 5.656 ms | 1.69× | 1.62× |
| Process launch to load acknowledgement p95 | 4.001 ms | 7.429 ms | 6.501 ms | 1.86× | 1.63× |
| Process launch to guest reply | 13.785 ms | 18.682 ms | 19.230 ms | 1.36× | 1.40× |
| Process launch to guest reply p95 | 17.804 ms | 20.329 ms | 20.033 ms | 1.14× | 1.13× |
| 800 scattered accesses | 8.525 ms | 40.087 ms | 40.484 ms | 4.70× | 4.75× |
| 800 scattered accesses p95 | 9.716 ms | 42.030 ms | 43.316 ms | 4.33× | 4.46× |
| Write 16 MiB of old memory | 3.061 ms | 80.488 ms | 79.296 ms | 26.30× | 25.91× |
| Write 16 MiB of old memory p95 | 3.912 ms | 83.919 ms | 84.825 ms | 21.45× | 21.69× |
| First write to 256 MiB of free memory | 146.235 ms | 206.494 ms | 1481.492 ms | 1.41× | 10.13× |
| First write to 256 MiB of free memory p95 | 167.129 ms | 221.143 ms | 1510.400 ms | 1.32× | 9.04× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples out of all trials when coverage is incomplete. A pause p95 requires every report. First pause covers the first save per round. Later pauses exclude that save. Worst overall includes every save. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | Unreported (7/20) | 12.514 | 122.982 | 315.166 | Incomplete |
| 0 | First pause p95 | Unreported (7/20) | 15.274 | 126.288 | 330.937 | Incomplete |
| 0 | Later pause | Unreported (0/20) | 1.135 | 111.952 | 207.423 | Incomplete |
| 0 | Later pause p95 | Unreported (0/20) | 3.146 | 119.661 | 209.474 | Incomplete |
| 0 | Worst later pause | Unreported (0/20) | 3.261 | 122.923 | 222.641 | Incomplete |
| 0 | Worst overall pause | 0.686 (7/40) | 15.661 | 126.344 | 339.324 | Incomplete |
| 0 | First elapsed | 48.124 | 126.751 | 111.917 | 306.141 | — |
| 0 | First elapsed p95 | 54.581 | 133.292 | 115.896 | 328.741 | — |
| 0 | Second elapsed | 63.084 | 141.636 | 139.894 | 256.409 | — |
| 0 | Second elapsed p95 | 73.864 | 157.794 | 158.569 | 275.497 | — |
| 0 | Later elapsed | 63.084 | 141.636 | 139.894 | 256.409 | — |
| 0 | Later elapsed p95 | 73.864 | 157.794 | 158.569 | 275.497 | — |
| 0 | Without snapshot | Unreported (2/20) | Unreported (0/20) | Unreported (1/20) | Unreported (1/20) | Incomplete |
| 5 | First pause | 0.986 | 12.204 | 123.126 | 317.917 | — |
| 5 | First pause p95 | 1.391 | 17.131 | 132.194 | 335.459 | — |
| 5 | Later pause | 0.641 | 2.572 | 113.130 | 207.798 | — |
| 5 | Later pause p95 | 1.385 | 3.226 | 119.664 | 220.504 | — |
| 5 | Worst later pause | 1.391 | 3.311 | 120.594 | 226.891 | — |
| 5 | Worst overall pause | 1.563 | 17.452 | 137.945 | 350.131 | — |
| 5 | First elapsed | 54.119 | 130.942 | 112.801 | 307.781 | — |
| 5 | First elapsed p95 | 57.736 | 139.238 | 121.196 | 325.879 | — |
| 5 | Second elapsed | 68.417 | 149.139 | 137.906 | 257.888 | — |
| 5 | Second elapsed p95 | 79.719 | 169.777 | 151.767 | 285.198 | — |
| 5 | Later elapsed | 68.417 | 149.139 | 137.906 | 257.888 | — |
| 5 | Later elapsed p95 | 79.719 | 169.777 | 151.767 | 285.198 | — |
| 5 | Without snapshot | Unreported (2/20) | Unreported (1/20) | Unreported (1/20) | Unreported (0/20) | Incomplete |
| Unlimited | First pause | 0.986 | 12.637 | 123.488 | 314.974 | — |
| Unlimited | First pause p95 | 1.614 | 16.935 | 129.637 | 325.719 | — |
| Unlimited | Later pause | 1.010 | 4.768 | 115.105 | 209.835 | — |
| Unlimited | Later pause p95 | 1.774 | 5.133 | 124.828 | 215.343 | — |
| Unlimited | Worst later pause | 2.590 | 5.686 | 134.581 | 215.542 | — |
| Unlimited | Worst overall pause | 3.304 | 18.275 | 140.534 | 329.201 | — |
| Unlimited | First elapsed | 64.755 | 161.805 | 113.023 | 304.350 | — |
| Unlimited | First elapsed p95 | 67.912 | 169.011 | 117.443 | 316.701 | — |
| Unlimited | Second elapsed | 81.545 | 178.571 | 141.294 | 256.942 | — |
| Unlimited | Second elapsed p95 | 95.846 | 206.715 | 157.409 | 277.351 | — |
| Unlimited | Later elapsed | 81.545 | 178.571 | 141.294 | 256.942 | — |
| Unlimited | Later elapsed p95 | 95.846 | 206.715 | 157.409 | 277.351 | — |
| Unlimited | Without snapshot | 0.992 | Unreported (0/20) | Unreported (1/20) | Unreported (1/20) | Incomplete |

TachyonVM starts a RAM mirror and caches block layouts after the guest ready signal. The first elapsed time starts at the save request and excludes earlier background work. Each save writes, syncs and publishes a full independent checkpoint.

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 120 full-memory checks. The running guests changed 102,420 4 KiB pages across these checks.
- BloodVM prepared passed 120 full-memory checks. The running guests changed 361,803 4 KiB pages across these checks.
- 20 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (60).
- All 240 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 1 additional attempt. Timed samples were never retried.
