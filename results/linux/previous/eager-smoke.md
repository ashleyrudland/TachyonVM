# Linux KVM snapshot comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB

BloodVM v0.1.0 (Firecracker API v1.19.0) · Firecracker v1.19.0

Each monitor used the same guest images for 1 round and 1 timed sample per workload. Tables use the upper median. First pauses and allocations have one sample per round. Lower is better for times and sizes.

TachyonVM used eager restore. All three monitors used the same host CPU pool. Timings include the controller round trip.

## Full snapshot and restore

| Measure | TachyonVM | BloodVM | Firecracker | BloodVM ÷ TachyonVM | Firecracker ÷ TachyonVM |
| --- | ---: | ---: | ---: | ---: | ---: |
| New snapshot | 19.297 ms | 54.049 ms | 332.796 ms | 2.80× | 17.25× |
| Overwrite | 21.907 ms | 32.617 ms | 118.224 ms | 1.49× | 5.40× |
| Fresh allocation | 33.902 MiB | 113.668 MiB | 512.000 MiB | 3.35× | 15.10× |
| Allocation after overwrite | 33.945 MiB | 113.668 MiB | 512.000 MiB | 3.35× | 15.08× |
| Overwrite including separate state | 33.945 MiB | 113.684 MiB | 512.016 MiB | 3.35× | 15.08× |
| Load acknowledgement | 19.034 ms | 4.313 ms | 5.398 ms | 0.23× | 0.28× |
| Load to guest reply | 20.653 ms | 17.428 ms | 18.903 ms | 0.84× | 0.92× |
| 800 scattered accesses | 1.769 ms | 39.382 ms | 40.025 ms | 22.26× | 22.63× |
| Write 16 MiB of old memory | 3.071 ms | 80.444 ms | 78.927 ms | 26.20× | 25.70× |
| First write to 256 MiB of free memory | 161.495 ms | 205.924 ms | 1464.304 ms | 1.28× | 9.07× |

Allocation uses the blocks assigned by the filesystem. BloodVM and Firecracker keep CPU and device state separately. Restore starts in a new monitor process and uses a warm file cache. The first two restore times overlap. Each remaining command is timed separately, with a 5 ms wait before sending it.

## Busy guest

The guest fills 200 MiB, then writes to a 64 MiB window. It reports clock gaps of at least 0.5 ms. A smaller or unreported gap appears as &lt;0.500. Elapsed time includes completing the snapshot. All values are in milliseconds.

| Writes/ms | Measure | TachyonVM | BloodVM prepared | BloodVM Full | Firecracker Full |
| ---: | --- | ---: | ---: | ---: | ---: |
| 0 | First pause | 1.753 | 12.305 | 121.563 | 312.769 |
| 0 | Later pause | 1.026 | 1.485 | 106.734 | 205.445 |
| 0 | Worst later pause | 1.026 | 1.485 | 106.734 | 205.445 |
| 0 | First elapsed | 135.016 | 123.960 | 111.478 | 303.184 |
| 0 | Later elapsed | 154.204 | 138.852 | 131.970 | 255.743 |
| 0 | Without snapshot | &lt;0.500 | &lt;0.500 | &lt;0.500 | &lt;0.500 |
| 5 | First pause | 4.456 | 11.937 | 122.519 | 314.670 |
| 5 | Later pause | 1.271 | 3.215 | 112.329 | 202.601 |
| 5 | Worst later pause | 1.271 | 3.215 | 112.329 | 202.601 |
| 5 | First elapsed | 160.644 | 129.208 | 112.851 | 305.426 |
| 5 | Later elapsed | 171.225 | 153.487 | 131.825 | 245.013 |
| 5 | Without snapshot | &lt;0.500 | &lt;0.500 | &lt;0.500 | &lt;0.500 |
| Unlimited | First pause | 5.156 | 12.167 | 119.265 | 319.306 |
| Unlimited | Later pause | 3.146 | 3.968 | 113.129 | 206.881 |
| Unlimited | Worst later pause | 3.146 | 3.968 | 113.129 | 206.881 |
| Unlimited | First elapsed | 168.201 | 166.898 | 109.781 | 316.240 |
| Unlimited | Later elapsed | 182.509 | 179.027 | 149.664 | 252.545 |
| Unlimited | Without snapshot | &lt;0.500 | &lt;0.500 | &lt;0.500 | &lt;0.500 |

BloodVM prepared copies memory while the guest runs and finishes with a differential snapshot into the same file. Full mode pauses the guest for the save. TachyonVM uses its control pipe. The other monitors use their HTTP APIs over Unix sockets.

## Verification

- TachyonVM passed 3 full-memory checks. The running guests changed 5,585 4 KiB pages across these checks.
- BloodVM prepared passed 3 full-memory checks. The running guests changed 9,260 4 KiB pages across these checks.
- 1 paused TachyonVM checkpoint passed verification. All 12 restored busy guests reported a deliberately induced pause.
- The untimed pause probes needed 0 additional attempts. Timed samples were never retried.
