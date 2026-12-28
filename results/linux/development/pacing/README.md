# Growth policy trials

This development series used the same x86-64 KVM host. Each row comes from a separate three-build run of 120 full restores per build. Each run rotated all six process orders. The guest, kernel, boot arguments, snapshot format and timing boundaries stayed fixed. For each row compare with its own controls. These were tuning trials, so the intervals do not account for selection. The [independent four-way run](../../series.md) compares the selected build against the release, BloodVM and Firecracker.

The units are milliseconds. CPU is the upper median for a whole process, including its workers and exit. All other columns report p95. A negative change favors the tested build. The reference for the changes is the [previous candidate](../../trio.md). The raw files also contain the GitHub release control, the full hashes, every sample and the bootstrap calculations.

| Trial and samples | CPU | CPU change | 16 MiB | 16 MiB change | 256 MiB change | First reply change |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| [C1](c1.json) | 243.068 | -7.489 | 3.545 | -0.027 | +3.287 | -0.155 |
| [C2](../../trio.json) | 248.393 | -3.005 | 3.495 | +0.023 | +1.623 | -0.769 |
| [C3](c3.json) | 249.658 | -7.726 | 3.557 | -0.331 | +2.032 | +0.947 |
| [C4](c4.json) | 247.120 | -4.785 | 3.545 | +0.026 | +1.982 | -0.024 |
| [C5](c5.json) | 250.629 | -4.670 | 3.667 | -0.218 | +5.957 | +1.330 |
| [C6](c6.json) | 255.514 | -1.289 | 3.799 | +0.026 | +0.563 | -0.026 |
| [C7](c7.json) | 252.632 | -6.068 | 3.808 | +0.141 | +3.841 | +0.247 |

C2 reduced median CPU against the previous candidate with a pointwise interval below zero. For all seven wall times, the intervals for the median and p95 differences against that candidate included zero. These samples cannot rule out a slowdown. Its 16 MiB p95 was still above both controls. C1 and C3 saved more CPU but also slowed other operations. C6 gave a smaller CPU reduction with an interval spanning zero.

Each extent is 2 MiB. The worker checks that the guest has reached the next unprepared extent before starting another window. For C1–C3, the worker also skips the first extent of each window. C4–C7 space the skips evenly across the boundary. C5–C7 wait for evidence of growth before checking CPU topology.

1. 16 extents, skip one in four, 860 µs spacing and four parallel arithmetic sequences in the decoder.
2. 15 extents, skip one in five and space the hints by 610 µs. Selected for the independent runs.
3. 12 extents, skip one in three, 1,050 µs spacing and preallocate only dense regions starting with a series.
4. 15 extents with every fourth left for demand, 700 µs spacing and a separate progress check.
5. 14 extents, every third left for demand, 850 µs spacing and selective staging for literal data.
6. 14 extents, every fifth left for demand and 620 µs spacing.
7. 14 extents, every third left for demand and 930 µs spacing.

To regenerate any table, run `python3 -B linux/restore_trio.py --input results/linux/development/pacing/c1.json` from the repository root, substituting the sample file from the first column.
