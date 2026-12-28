# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

The controller and 162 monitor processes ran without root or effective capabilities.

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median unless marked p95 or worst. The p95 rows use nearest rank (26 of 27 pooled samples per monitor). First pauses and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used KVM lazy restore. All monitors shared the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 16.339 ms | 54.415 ms | 195.704 ms | 3.33× | 11.98× |
| Overwrite | 19.243 ms | 32.778 ms | 117.826 ms | 1.70× | 6.12× |
| Fresh allocation | 33.680 MiB | 113.688 MiB | 512.000 MiB | 3.38× | 15.20× |
| Allocation after overwrite | 33.723 MiB | 113.688 MiB | 512.000 MiB | 3.37× | 15.18× |
| Overwrite including separate state | 33.723 MiB | 113.703 MiB | 512.016 MiB | 3.37× | 15.18× |
| Load acknowledgement | 2.964 ms | 4.412 ms | 4.156 ms | 1.49× | 1.40× |
| Load acknowledgement p95 | 5.457 ms | 5.561 ms | 5.538 ms | 1.02× | 1.01× |
| Load to guest reply | 15.049 ms | 17.812 ms | 18.331 ms | 1.18× | 1.22× |
| Process launch to load acknowledgement | 3.705 ms | 5.520 ms | 5.048 ms | 1.49× | 1.36× |
| Process launch to load acknowledgement p95 | 6.104 ms | 6.811 ms | 6.624 ms | 1.12× | 1.09× |
| Process launch to guest reply | 15.871 ms | 18.994 ms | 19.271 ms | 1.20× | 1.21× |
| 800 scattered accesses | 9.002 ms | 40.074 ms | 40.124 ms | 4.45× | 4.46× |
| Write 16 MiB of old memory | 3.046 ms | 78.951 ms | 79.362 ms | 25.92× | 26.05× |
| First write to 256 MiB of free memory | 167.904 ms | 206.110 ms | 1465.799 ms | 1.23× | 8.73× |

Allocation uses filesystem blocks. BloodVM and Firecracker keep CPU and device state separately. Every restore starts a fresh process with a warm file cache. The acknowledgement and guest response overlap. The controller waits 5 ms before each guest command.

The load rows start at the restore request. The process launch rows start immediately before launching the monitor, include connection and initialization, and subtract only the measured sleep before the first command.

## Busy guest

The guest fills 200 MiB and writes within 64 MiB. It reports clock gaps of at least 0.500 ms. An unreported gap could be &lt;0.500 ms or its serial line could be lost. The raw zero is a missing-report marker. Counts in parentheses show received samples out of all trials when coverage is incomplete. First pause covers the first save per round. Later pauses exclude that save. Worst overall includes every save. Elapsed time includes finishing the save. Second elapsed uses the second save of each round. Later elapsed includes every save after the first. All times are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full | Lower than TachyonVM |
| ---: | --- | ---: | ---: | ---: | ---: | --- |
| 0 | First pause | 1.036 | 12.524 | 121.444 | 315.508 | — |
| 0 | Later pause | 1.036 | 1.143 | 111.390 | 205.676 | — |
| 0 | Worst later pause | 1.868 | 3.003 | 121.339 | 211.953 | — |
| 0 | Worst overall pause | 1.868 | 16.286 | 123.104 | 334.906 | — |
| 0 | First elapsed | 49.482 | 126.953 | 112.353 | 305.585 | — |
| 0 | Second elapsed | 60.224 | 151.623 | 135.274 | 260.884 | — |
| 0 | Later elapsed | 61.919 | 144.798 | 132.830 | 251.534 | — |
| 0 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| 5 | First pause | 1.261 | 11.686 | 126.024 | 319.147 | — |
| 5 | Later pause | 0.813 | 2.394 | 112.140 | 207.145 | — |
| 5 | Worst later pause | 2.990 | 3.148 | 118.897 | 217.465 | — |
| 5 | Worst overall pause | 2.990 | 12.006 | 134.021 | 324.502 | — |
| 5 | First elapsed | 54.904 | 125.838 | 116.116 | 315.028 | — |
| 5 | Second elapsed | 65.933 | 157.083 | 135.453 | 255.934 | — |
| 5 | Later elapsed | 69.115 | 137.667 | 131.844 | 252.776 | — |
| 5 | Without snapshot | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |
| Unlimited | First pause | 0.992 | 11.281 | 122.823 | 314.999 | — |
| Unlimited | Later pause | 0.890 | 4.041 | 112.508 | 208.468 | — |
| Unlimited | Worst later pause | 1.606 | 5.149 | 120.895 | 216.323 | — |
| Unlimited | Worst overall pause | 1.606 | 12.346 | 124.094 | 317.913 | — |
| Unlimited | First elapsed | 62.070 | 157.728 | 112.091 | 308.123 | — |
| Unlimited | Second elapsed | 82.684 | 174.659 | 136.743 | 254.630 | — |
| Unlimited | Later elapsed | 78.077 | 174.886 | 132.058 | 252.030 | — |
| Unlimited | Without snapshot | 0.875 | Unreported (1/3) | Unreported (0/3) | Unreported (0/3) | Incomplete |

TachyonVM starts a RAM mirror and caches block layouts after the guest ready signal. The first elapsed time starts at the save request and excludes earlier background work. Each save writes, syncs and publishes a full independent checkpoint.

BloodVM prepared copies memory while the guest runs and finishes with a differential save to the same file. The Full modes pause for the entire save. Comparisons with missing reports are marked incomplete. The upper median ranks missing reports first, as in the upstream benchmark. TachyonVM uses a control pipe. The other monitors use HTTP over Unix sockets.

## Verification

- TachyonVM passed 18 full-memory checks. The running guests changed 15,285 4 KiB pages across these checks.
- BloodVM prepared passed 18 full-memory checks. The running guests changed 52,995 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification.
- TachyonVM busy restores used KVM lazy (9).
- All 36 busy guests restored the last timed save in a fresh process and reported both independent control pauses of 25 and 55 ms.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
