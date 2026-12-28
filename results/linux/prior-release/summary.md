# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The controller and 162 monitor processes ran without root or effective capabilities.

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median. First pauses and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. All monitors shared the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.573 ms | 53.977 ms | 196.709 ms | 3.26× | 11.87× |
| Overwrite | 19.359 ms | 32.827 ms | 117.951 ms | 1.70× | 6.09× |
| Fresh allocation | 33.609 MiB | 113.688 MiB | 512.000 MiB | 3.38× | 15.23× |
| Allocation after overwrite | 33.652 MiB | 113.688 MiB | 512.000 MiB | 3.38× | 15.21× |
| Overwrite including separate state | 33.652 MiB | 113.703 MiB | 512.016 MiB | 3.38× | 15.21× |
| Load acknowledgement | 3.592 ms | 4.512 ms | 4.352 ms | 1.26× | 1.21× |
| Load to guest reply | 14.310 ms | 17.772 ms | 18.593 ms | 1.24× | 1.30× |
| Process launch to load acknowledgement | 4.575 ms | 5.661 ms | 5.326 ms | 1.24× | 1.16× |
| Process launch to guest reply | 15.161 ms | 18.924 ms | 19.618 ms | 1.25× | 1.29× |
| 800 scattered accesses | 9.816 ms | 40.156 ms | 40.154 ms | 4.09× | 4.09× |
| Write 16 MiB of old memory | 3.423 ms | 79.102 ms | 79.356 ms | 23.11× | 23.18× |
| First write to 256 MiB of free memory | 168.711 ms | 212.158 ms | 1459.792 ms | 1.26× | 8.65× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples when coverage is incomplete. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | 8.705 | 12.204 | 123.736 | 313.671 | — |
| 0 | Later pause | 0.964 | 1.154 | 111.787 | 206.192 | — |
| 0 | Worst later pause | 1.637 | 3.627 | 114.793 | 212.222 | — |
| 0 | First elapsed | 72.020 | 126.370 | 114.332 | 305.451 | — |
| 0 | Second elapsed | 88.917 | 142.327 | 136.299 | 255.520 | — |
| 0 | Later elapsed | 76.739 | 142.327 | 134.507 | 250.839 | — |
| 0 | Without snapshot | Unreported | Unreported | Unreported | Unreported | Incomplete |
| 5 | First pause | 9.327 | 12.133 | 125.203 | 320.399 | — |
| 5 | Later pause | 1.221 | 2.562 | 112.937 | 207.749 | — |
| 5 | Worst later pause | 2.690 | 3.574 | 116.967 | 212.759 | — |
| 5 | First elapsed | 71.051 | 129.817 | 115.167 | 311.559 | — |
| 5 | Second elapsed | 93.213 | 148.222 | 135.960 | 258.797 | — |
| 5 | Later elapsed | 86.521 | 144.866 | 133.830 | 253.104 | — |
| 5 | Without snapshot | Unreported (1/3) | Unreported | Unreported | Unreported | Incomplete |
| Unlimited | First pause | 9.066 | 12.591 | 120.666 | 313.613 | — |
| Unlimited | Later pause | 3.516 | 4.063 | 113.568 | 209.858 | — |
| Unlimited | Worst later pause | 6.344 | 8.025 | 119.518 | 223.186 | — |
| Unlimited | First elapsed | 75.592 | 158.765 | 111.472 | 303.280 | — |
| Unlimited | Second elapsed | 119.327 | 178.573 | 136.951 | 252.913 | — |
| Unlimited | Later elapsed | 107.490 | 173.412 | 132.782 | 252.913 | — |
| Unlimited | Without snapshot | Unreported | Unreported | Unreported | Unreported | Incomplete |

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 18 full-memory checks. The running guests changed 19,092 4 KiB pages across these checks.
- BloodVM prepared passed 18 full-memory checks. The running guests changed 54,345 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (9).
- All 36 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 1 additional attempt. Timed samples were never retried.
