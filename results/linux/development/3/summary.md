# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The controller and 162 monitor processes ran without root or effective capabilities.

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank (26 of 27 pooled samples per monitor). First pauses and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. All monitors shared the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.284 ms | 54.218 ms | 195.297 ms | 3.33× | 11.99× |
| Overwrite | 19.175 ms | 32.698 ms | 117.913 ms | 1.71× | 6.15× |
| Fresh allocation | 33.531 MiB | 113.695 MiB | 512.000 MiB | 3.39× | 15.27× |
| Allocation after overwrite | 33.574 MiB | 113.695 MiB | 512.000 MiB | 3.39× | 15.25× |
| Overwrite including separate state | 33.574 MiB | 113.711 MiB | 512.016 MiB | 3.39× | 15.25× |
| Load acknowledgement | 3.152 ms | 4.513 ms | 4.356 ms | 1.43× | 1.38× |
| Load acknowledgement p95 | 3.745 ms | 5.843 ms | 5.344 ms | 1.56× | 1.43× |
| Load to guest reply | 14.911 ms | 17.629 ms | 18.683 ms | 1.18× | 1.25× |
| Process launch to load acknowledgement | 3.845 ms | 5.571 ms | 5.324 ms | 1.45× | 1.38× |
| Process launch to load acknowledgement p95 | 4.415 ms | 6.984 ms | 6.409 ms | 1.58× | 1.45× |
| Process launch to guest reply | 15.732 ms | 18.689 ms | 19.671 ms | 1.19× | 1.25× |
| 800 scattered accesses | 9.688 ms | 39.729 ms | 39.733 ms | 4.10× | 4.10× |
| Write 16 MiB of old memory | 3.043 ms | 79.084 ms | 79.146 ms | 25.99× | 26.01× |
| First write to 256 MiB of free memory | 168.186 ms | 209.937 ms | 1460.884 ms | 1.25× | 8.69× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples out of all trials when coverage is incomplete. First pause covers the first save per round. Later pauses exclude that save. Worst overall includes every save. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | Unreported (0/3) | 12.346 | 122.294 | 313.538 | Incomplete |
| 0 | Later pause | Unreported (2/27) | 1.190 | 111.419 | 206.562 | Incomplete |
| 0 | Worst later pause | 1.266 (2/27) | 3.257 | 119.783 | 303.482 | Incomplete |
| 0 | Worst overall pause | 1.266 (2/30) | 17.166 | 122.354 | 315.793 | Incomplete |
| 0 | First elapsed | 47.909 | 130.829 | 112.587 | 304.652 | — |
| 0 | Second elapsed | 64.000 | 148.317 | 133.470 | 262.538 | — |
| 0 | Later elapsed | 62.818 | 136.802 | 133.767 | 254.722 | — |
| 0 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| 5 | First pause | 1.240 | 14.147 | 121.524 | 316.039 | — |
| 5 | Later pause | 0.797 | 2.372 | 111.304 | 206.047 | — |
| 5 | Worst later pause | 0.932 | 3.427 | 115.587 | 210.548 | — |
| 5 | Worst overall pause | 1.246 | 15.976 | 121.679 | 318.418 | — |
| 5 | First elapsed | 52.409 | 132.787 | 111.092 | 306.194 | — |
| 5 | Second elapsed | 72.970 | 153.888 | 137.084 | 254.259 | — |
| 5 | Later elapsed | 67.596 | 146.060 | 132.108 | 251.157 | — |
| 5 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| Unlimited | First pause | 1.191 | 12.457 | 120.756 | 312.788 | — |
| Unlimited | Later pause | 0.967 | 3.892 | 113.728 | 210.032 | — |
| Unlimited | Worst later pause | 1.562 | 5.187 | 117.174 | 230.006 | — |
| Unlimited | Worst overall pause | 1.562 | 12.548 | 124.121 | 314.484 | — |
| Unlimited | First elapsed | 62.828 | 159.458 | 110.946 | 302.973 | — |
| Unlimited | Second elapsed | 89.396 | 183.146 | 139.613 | 250.094 | — |
| Unlimited | Later elapsed | 90.622 | 173.134 | 134.382 | 253.801 | — |
| Unlimited | Without snapshot | 0.923 | Unreported (1/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |

TachyonVM starts a RAM mirror and caches block layouts after the guest ready signal. The first elapsed time starts at the save request and excludes earlier background work. Each save writes, syncs and publishes a full independent checkpoint.

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 18 full-memory checks. The running guests changed 15,149 4 KiB pages across these checks.
- BloodVM prepared passed 18 full-memory checks. The running guests changed 55,202 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (9).
- All 36 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
