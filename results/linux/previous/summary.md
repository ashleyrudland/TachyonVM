# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

Each monitor used the same guest images for 3 rounds and 27 timed samples per workload. Tables use the upper median. First pauses and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used demand restore. All three monitors used the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 17.798 ms | 57.080 ms | 198.347 ms | 3.21× | 11.14× |
| Overwrite | 20.669 ms | 34.254 ms | 118.220 ms | 1.66× | 5.72× |
| Fresh allocation | 33.699 MiB | 113.691 MiB | 512.000 MiB | 3.37× | 15.19× |
| Allocation after overwrite | 33.742 MiB | 113.691 MiB | 512.000 MiB | 3.37× | 15.17× |
| Overwrite including separate state | 33.742 MiB | 113.707 MiB | 512.016 MiB | 3.37× | 15.17× |
| Load acknowledgement | 7.664 ms | 4.753 ms | 4.457 ms | 0.62× | 0.58× |
| Load to guest reply | 12.515 ms | 18.127 ms | 19.240 ms | 1.45× | 1.54× |
| 800 scattered accesses | 2.039 ms | 40.422 ms | 40.135 ms | 19.82× | 19.68× |
| Write 16 MiB of old memory | 2.837 ms | 79.113 ms | 79.585 ms | 27.88× | 28.05× |
| First write to 256 MiB of free memory | 160.832 ms | 204.336 ms | 1467.335 ms | 1.27× | 9.12× |

Allocation uses the blocks assigned by the filesystem. BloodVM and Firecracker keep CPU and device state separately. Restore starts in a new monitor process and uses a warm file cache. The first two restore times overlap. Each remaining command is timed separately, with a 5 ms wait before sending it.

## Busy guest

The guest fills 200 MiB, then writes to a 64 MiB window. It reports clock gaps of at least 0.5 ms. A smaller or unreported gap appears as &lt;0.500. Elapsed time includes completing the snapshot. All values are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full |
| ---: | --- | ---: | ---: | ---: | ---: |
| 0 | First pause | 2.032 | 12.424 | 123.479 | 316.105 |
| 0 | Later pause | 1.467 | 1.154 | 111.653 | 208.101 |
| 0 | Worst later pause | 4.822 | 3.209 | 116.267 | 210.843 |
| 0 | First elapsed | 135.701 | 126.191 | 113.108 | 310.348 |
| 0 | Later elapsed | 153.946 | 142.358 | 133.772 | 254.617 |
| 0 | Without snapshot | &lt;0.500 | &lt;0.500 | &lt;0.500 | &lt;0.500 |
| 5 | First pause | 1.965 | 13.461 | 120.628 | 312.613 |
| 5 | Later pause | 1.446 | 2.481 | 113.534 | 205.685 |
| 5 | Worst later pause | 5.014 | 5.641 | 116.867 | 216.436 |
| 5 | First elapsed | 157.259 | 129.923 | 111.240 | 302.041 |
| 5 | Later elapsed | 175.955 | 141.491 | 135.798 | 249.177 |
| 5 | Without snapshot | &lt;0.500 | &lt;0.500 | &lt;0.500 | &lt;0.500 |
| Unlimited | First pause | 1.768 | 13.281 | 122.592 | 314.312 |
| Unlimited | Later pause | 1.933 | 4.500 | 114.743 | 210.080 |
| Unlimited | Worst later pause | 5.702 | 5.575 | 118.349 | 214.755 |
| Unlimited | First elapsed | 163.665 | 161.930 | 112.259 | 302.788 |
| Unlimited | Later elapsed | 185.554 | 179.224 | 135.584 | 254.807 |
| Unlimited | Without snapshot | &lt;0.500 | &lt;0.500 | &lt;0.500 | &lt;0.500 |

BloodVM prepared copies memory while the guest runs and finishes with a differential snapshot into the same file. Full mode pauses the guest for the save. TachyonVM uses its control pipe. The other monitors use their HTTP APIs over Unix sockets.

## Verification

- TachyonVM passed 9 full-memory checks. The running guests changed 15,855 4 KiB pages across these checks.
- BloodVM prepared passed 9 full-memory checks. The running guests changed 28,374 4 KiB pages across these checks.
- 3 paused TachyonVM checkpoints passed verification. All 36 restored busy guests reported a deliberately induced pause.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
