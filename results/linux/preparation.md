# Restore costs and live preparation

## CPU time across the full restore sequence

Each [fresh-process restore](series.md) ran through the first reply, 800 scattered accesses, the 16 MiB overwrite and the 256 MiB first write. The controller read child CPU usage before launch and after process exit. CPU milliseconds include the vCPU, workers and teardown. Workers can run concurrently, so CPU time can exceed wall time.

| Upper median | TachyonVM | Prior | BloodVM | Firecracker |
| --- | ---: | ---: | ---: | ---: |
| CPU ms | 259.113 | 234.061 | 357.004 | 1650.876 |

The worker spaces memory hints by 610 µs and skips the first of each five empty extents. The [three-build study](trio.md) includes the previous candidate and the release. Compare within each run because host conditions change.

## Before the first live request

Both builds start a mirror at guest readiness. The [preparation check](preparation.json) alternated three fresh boots of each build at maximum writes. It recorded resources after a 300 ms observation window with no save request. RSS covers the entire process, including the guest. CPU seconds include guest execution.

| Upper median | TachyonVM | Prior |
| --- | ---: | ---: |
| Launch to ready (ms) | 1080.555 | 1073.430 |
| CPU to readiness (s) | 1.070 | 1.060 |
| Observation window CPU (s) | 0.470 | 0.470 |
| Total CPU (s) | 1.540 | 1.530 |
| Resident memory (MiB) | 498.457 | 498.453 |
| Largest reported gap per window (ms) | **1.150** | 1.352 |

## Including preparation in the first request

The [on-demand run](on-demand.json) sets `TACHYON_ON_DEMAND=1` on the same binary. It starts tracking dirty pages and building the mirror at the first request. Both columns use upper medians over three guests at maximum writes with nine repeats per guest. The default results come from the [three-way comparison](summary.md).

| Maximum writes (ms) | Background | On demand |
| --- | ---: | ---: |
| First elapsed | **67.828** | 141.539 |
| Repeat elapsed | **82.466** | 89.134 |
| First pause | **0.861** | 2.696 |
| Repeat pause | 1.144 | 0.882 |

## Short zero-write pauses

The standard guest prints gaps starting at 500 µs. The [separate probe](gaps.json) lowers only this threshold to 100 µs in a temporary guest shared by all monitors. Across five rounds it rotates the two builds, BloodVM prepared, BloodVM Full and Firecracker Full. Each had five first saves and 45 repeats. A missing report leaves the affected statistic blank. These samples stay separate from the main comparison.

| Zero writes (ms) | TachyonVM | Prior | BloodVM prepared | BloodVM Full | Firecracker Full |
| --- | ---: | ---: | ---: | ---: | ---: |
| First median | 0.535 | 0.499 | 12.534 | 121.330 | 315.529 |
| Repeat median | 0.277 | 0.277 | 1.079 | 112.044 | 206.471 |
| Repeat p95 | **0.451** | 0.474 | 2.958 | 116.624 | 219.137 |
| Worst overall | **0.744** | 1.110 | 15.713 | 123.939 | 330.921 |

[Reproduction commands](../../linux/README.md#recheck-the-timings) · [Strict comparison](regression.md) · [Paired saves](saves.md) · [Paired restores](series.md)

## Checking the earlier timing increases

The [strict report](regression.md) compares two sequential sessions. A positive difference of any size fails that row. The [paired restores](series.md) and [paired saves](saves.md) place the builds next to one another on the same machine. Their bootstrap intervals measure sampling variation within each test. A wide interval that includes zero can still admit a slowdown.

| Workload and independent test | Prior p95 (ms) | TachyonVM p95 (ms) |
| --- | ---: | ---: |
| 16 MiB write, 120 restores each | 3.788 | 3.778 |
| 16 MiB write, 55 more restores each | 3.838 | 3.910 |
| Five writes/ms, 216 repeat pauses each | 1.441 | 1.314 |
| Five writes/ms, 432 more repeat pauses each | 1.231 | 1.468 |

The [55-restore run](pairs.json) used five rounds of eleven trials. The [48-pair follow-up](replicate.md) kept the same build hashes, nine repeat saves per guest, two verification saves and both restore-clock probes. The tests remain separate to show whether each difference repeated.

### Maximum-write pauses

Guest pauses include scheduling delays. Every reported pause is retained. These observations do not support a hard 2 ms upper bound.

| Test | Pauses | At least 2 ms | Maximum (ms) |
| --- | ---: | ---: | ---: |
| Three-way suite | 30 | 1 | 2.146 |
| First and second saves | 40 | 2 | 3.304 |
| Paired saves, candidate | 240 | 2 | 3.346 |
| Paired saves, prior | 240 | 2 | 2.810 |
