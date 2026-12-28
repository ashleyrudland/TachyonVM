# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The controller and 162 monitor processes ran without root or effective capabilities.

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank (26 of 27 pooled samples per monitor). First and second live saves and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. All monitors shared the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.002 ms | 53.500 ms | 192.149 ms | 3.34× | 12.01× |
| New snapshot p95 | 18.161 ms | 56.792 ms | 331.780 ms | 3.13× | 18.27× |
| Overwrite | 18.884 ms | 32.677 ms | 116.250 ms | 1.73× | 6.16× |
| Overwrite p95 | 21.113 ms | 34.556 ms | 118.391 ms | 1.64× | 5.61× |
| Fresh allocation | 33.457 MiB | 113.629 MiB | 512.000 MiB | 3.40× | 15.30× |
| Allocation after overwrite | 33.500 MiB | 113.629 MiB | 512.000 MiB | 3.39× | 15.28× |
| Overwrite including separate state | 33.500 MiB | 113.645 MiB | 512.016 MiB | 3.39× | 15.28× |
| Load acknowledgement | 2.872 ms | 4.674 ms | 4.210 ms | 1.63× | 1.47× |
| Load acknowledgement p95 | 4.384 ms | 5.528 ms | 5.501 ms | 1.26× | 1.25× |
| Load to guest reply | 12.182 ms | 17.939 ms | 18.332 ms | 1.47× | 1.50× |
| Load to guest reply p95 | 13.319 ms | 18.672 ms | 19.462 ms | 1.40× | 1.46× |
| Process launch to load acknowledgement | 3.616 ms | 5.992 ms | 5.286 ms | 1.66× | 1.46× |
| Process launch to load acknowledgement p95 | 5.064 ms | 6.721 ms | 6.585 ms | 1.33× | 1.30× |
| Process launch to guest reply | 12.852 ms | 19.134 ms | 19.331 ms | 1.49× | 1.50× |
| Process launch to guest reply p95 | 14.036 ms | 19.864 ms | 20.494 ms | 1.42× | 1.46× |
| 800 scattered accesses | 7.785 ms | 39.389 ms | 39.296 ms | 5.06× | 5.05× |
| 800 scattered accesses p95 | 8.660 ms | 40.227 ms | 40.552 ms | 4.65× | 4.68× |
| Write 16 MiB of old memory | 2.564 ms | 77.310 ms | 77.914 ms | 30.15× | 30.39× |
| Write 16 MiB of old memory p95 | 2.741 ms | 78.762 ms | 79.209 ms | 28.73× | 28.89× |
| First write to 256 MiB of free memory | 135.119 ms | 193.552 ms | 1430.722 ms | 1.43× | 10.59× |
| First write to 256 MiB of free memory p95 | 137.177 ms | 199.353 ms | 1438.624 ms | 1.45× | 10.49× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples out of all trials when coverage is incomplete. A pause p95 requires every report. First pause covers the first save per round. Later pauses exclude that save. Worst overall includes every save. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | Unreported (0/3) | 11.718 | 119.620 | 310.857 | Incomplete |
| 0 | Later pause | Unreported (0/27) | 1.117 | 108.470 | 200.159 | Incomplete |
| 0 | Later pause p95 | Unreported (0/27) | 2.976 | 111.961 | 202.065 | Incomplete |
| 0 | Worst later pause | Unreported (0/27) | 2.988 | 112.885 | 203.497 | Incomplete |
| 0 | Worst overall pause | Unreported (0/30) | 16.727 | 120.651 | 314.686 | Incomplete |
| 0 | First elapsed | 45.223 | 120.791 | 108.933 | 300.512 | — |
| 0 | Second elapsed | 63.417 | 140.132 | 133.433 | 243.893 | — |
| 0 | Later elapsed | 63.324 | 137.918 | 129.623 | 244.036 | — |
| 0 | Later elapsed p95 | 78.659 | 148.899 | 145.254 | 248.269 | — |
| 0 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| 5 | First pause | 0.971 | 10.944 | 119.564 | 308.260 | — |
| 5 | Later pause | 0.733 | 2.381 | 110.233 | 202.638 | — |
| 5 | Later pause p95 | 0.944 | 2.998 | 111.613 | 206.392 | — |
| 5 | Worst later pause | 0.959 | 3.223 | 112.344 | 206.825 | — |
| 5 | Worst overall pause | 1.315 | 11.525 | 120.681 | 311.202 | — |
| 5 | First elapsed | 49.724 | 122.532 | 110.161 | 298.927 | — |
| 5 | Second elapsed | 65.357 | 149.970 | 136.032 | 245.670 | — |
| 5 | Later elapsed | 66.704 | 135.772 | 130.728 | 246.472 | — |
| 5 | Later elapsed p95 | 77.221 | 149.970 | 136.032 | 251.008 | — |
| 5 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| Unlimited | First pause | 0.788 | 11.029 | 118.917 | 310.188 | — |
| Unlimited | Later pause | 1.156 | 3.857 | 111.171 | 203.922 | — |
| Unlimited | Later pause p95 | 1.602 | 5.047 | 113.545 | 206.499 | — |
| Unlimited | Worst later pause | 1.664 | 5.082 | 114.376 | 208.284 | — |
| Unlimited | Worst overall pause | 1.664 | 15.686 | 120.048 | 310.817 | — |
| Unlimited | First elapsed | 62.083 | 153.423 | 109.261 | 301.086 | — |
| Unlimited | Second elapsed | 84.253 | 168.481 | 135.309 | 252.280 | — |
| Unlimited | Later elapsed | 77.138 | 167.930 | 129.275 | 246.227 | — |
| Unlimited | Later elapsed p95 | 84.842 | 206.750 | 135.309 | 252.280 | — |
| Unlimited | Without snapshot | 1.166 | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |

TachyonVM starts a RAM mirror and caches block layouts after the guest ready signal. The first elapsed time starts at the save request and excludes earlier background work. Each save writes, syncs and publishes a full independent checkpoint.

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 18 full-memory checks. The running guests changed 15,207 4 KiB pages across these checks.
- BloodVM prepared passed 18 full-memory checks. The running guests changed 54,026 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (9).
- All 36 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
