# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The archive records the controller and 162 monitor processes running without root or effective capabilities. Userfaultfd was unavailable. Host configuration and load averages were omitted.

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank (26 of 27 pooled samples per monitor). First and second live saves and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. Timings include the controller round trip.

## Timing score

Each timing row counts once. A win requires a strictly lower unrounded time than every alternative, including both BloodVM modes for live saves. Ties count against the win rate. A missing sample in any column excludes that row. Storage sizes and no-snapshot controls are outside the score. With one repeat per guest, second and later elapsed count only once. Several rows summarize the same trials.

| Statistic | Wins | Complete rows | Incomplete rows | Win rate |
| --- | ---: | ---: | ---: | ---: |
| Upper median | 22 | 22 | 2 | 100.0% |
| p95 | 12 | 14 | 1 | 85.7% |
| Maximum | 4 | 4 | 2 | 100.0% |
| All | 38 | 40 | 5 | 95.0% |

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.871 ms | 54.711 ms | 201.800 ms | 3.24× | 11.96× |
| New snapshot p95 | 18.416 ms | 62.805 ms | 366.651 ms | 3.41× | 19.91× |
| Overwrite | 19.737 ms | 33.608 ms | 121.283 ms | 1.70× | 6.14× |
| Overwrite p95 | 21.463 ms | 36.117 ms | 130.083 ms | 1.68× | 6.06× |
| Fresh allocation | 33.617 MiB | 113.691 MiB | 512.000 MiB | 3.38× | 15.23× |
| Allocation after overwrite | 33.660 MiB | 113.691 MiB | 512.000 MiB | 3.38× | 15.21× |
| Overwrite including separate state | 33.660 MiB | 113.707 MiB | 512.016 MiB | 3.38× | 15.21× |
| Load acknowledgement | 2.616 ms | 4.574 ms | 4.281 ms | 1.75× | 1.64× |
| Load acknowledgement p95 | 3.084 ms | 5.690 ms | 5.536 ms | 1.84× | 1.79× |
| Load to guest reply | 13.519 ms | 17.881 ms | 18.612 ms | 1.32× | 1.38× |
| Load to guest reply p95 | 19.959 ms | 19.769 ms | 20.456 ms | 0.99× | 1.02× |
| Process launch to load acknowledgement | 3.378 ms | 5.767 ms | 5.356 ms | 1.71× | 1.59× |
| Process launch to load acknowledgement p95 | 3.894 ms | 6.962 ms | 6.648 ms | 1.79× | 1.71× |
| Process launch to guest reply | 14.207 ms | 19.342 ms | 19.668 ms | 1.36× | 1.38× |
| Process launch to guest reply p95 | 20.918 ms | 20.987 ms | 21.886 ms | 1.00× | 1.05× |
| 800 scattered accesses | 8.814 ms | 40.504 ms | 40.486 ms | 4.60× | 4.59× |
| 800 scattered accesses p95 | 20.517 ms | 42.431 ms | 43.879 ms | 2.07× | 2.14× |
| Write 16 MiB of old memory | 3.252 ms | 81.137 ms | 80.861 ms | 24.95× | 24.87× |
| Write 16 MiB of old memory p95 | 4.517 ms | 84.562 ms | 83.956 ms | 18.72× | 18.58× |
| First write to 256 MiB of free memory | 152.992 ms | 213.925 ms | 1485.650 ms | 1.40× | 9.71× |
| First write to 256 MiB of free memory p95 | 294.883 ms | 252.404 ms | 1542.776 ms | 0.86× | 5.23× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

BloodVM had lower values for load to guest reply p95, first write to 256 MiB of free memory p95.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples out of all trials when coverage is incomplete. A pause p95 requires every report. First pause covers the first save per round. Later pauses exclude that save. Worst overall includes every save. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | 0.524 (2/3) | 12.664 | 125.071 | 325.004 | Incomplete |
| 0 | Later pause | Unreported (5/27) | 1.118 | 112.059 | 208.222 | Incomplete |
| 0 | Later pause p95 | Unreported (5/27) | 3.112 | 117.293 | 217.610 | Incomplete |
| 0 | Worst later pause | 0.970 (5/27) | 3.661 | 121.480 | 223.145 | Incomplete |
| 0 | Worst overall pause | 0.970 (7/30) | 13.001 | 125.691 | 329.801 | Incomplete |
| 0 | First elapsed | 47.847 | 125.588 | 115.676 | 314.177 | — |
| 0 | Second elapsed | 65.293 | 147.765 | 142.718 | 261.149 | — |
| 0 | Later elapsed | 65.570 | 135.398 | 134.655 | 254.061 | — |
| 0 | Later elapsed p95 | 70.522 | 151.299 | 144.959 | 265.122 | — |
| 0 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| 5 | First pause | 0.591 | 11.764 | 121.183 | 318.757 | — |
| 5 | Later pause | 0.947 | 2.513 | 111.066 | 210.680 | — |
| 5 | Later pause p95 | 1.688 | 3.113 | 116.508 | 217.080 | — |
| 5 | Worst later pause | 1.813 | 3.285 | 116.734 | 226.457 | — |
| 5 | Worst overall pause | 1.813 | 11.852 | 123.575 | 323.435 | — |
| 5 | First elapsed | 52.387 | 130.352 | 111.729 | 308.683 | — |
| 5 | Second elapsed | 66.741 | 150.916 | 134.206 | 256.263 | — |
| 5 | Later elapsed | 70.732 | 149.415 | 130.546 | 255.766 | — |
| 5 | Later elapsed p95 | 75.923 | 167.636 | 137.735 | 263.299 | — |
| 5 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (1/3) | Incomplete |
| Unlimited | First pause | 0.861 | 12.763 | 125.840 | 318.771 | — |
| Unlimited | Later pause | 1.144 | 4.145 | 114.032 | 210.349 | — |
| Unlimited | Later pause p95 | 1.684 | 4.920 | 117.738 | 218.733 | — |
| Unlimited | Worst later pause | 2.146 | 5.243 | 118.650 | 222.796 | — |
| Unlimited | Worst overall pause | 2.146 | 15.572 | 137.679 | 319.265 | — |
| Unlimited | First elapsed | 67.828 | 164.078 | 115.816 | 306.711 | — |
| Unlimited | Second elapsed | 81.386 | 189.309 | 137.277 | 253.095 | — |
| Unlimited | Later elapsed | 82.466 | 174.576 | 134.118 | 255.827 | — |
| Unlimited | Later elapsed p95 | 87.531 | 200.551 | 138.794 | 268.974 | — |
| Unlimited | Without snapshot | 1.069 | Unreported (1/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |

TachyonVM starts a RAM mirror and caches block layouts after the guest ready signal. The first elapsed time starts at the save request and excludes earlier background work. Each save writes, syncs and publishes a full independent checkpoint.

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 18 full-memory checks. The running guests changed 15,027 4 KiB pages across these checks.
- BloodVM prepared passed 18 full-memory checks. The running guests changed 54,017 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (9).
- All 36 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
