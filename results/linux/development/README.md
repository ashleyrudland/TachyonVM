# Three-way development runs

Each row is a different executable on the same temporary host. Each benchmark rotated all monitors and timed 27 restores. Only the final row is in the previous release summary. A p95 comparison with this sample size can change with a single slow restore. The individual reports and raw measurements are preserved here to show that variation.

| Revision | TachyonVM p95 (ms) | BloodVM p95 (ms) | Firecracker p95 (ms) | First pause (ms) | Repeat pause (ms) | Worst pause (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| [Initial mirror](1/summary.md) | 5.457 | 5.561 | 5.538 | 0.992 | 0.890 | 1.606 |
| [CPU placement](2/summary.md) | 5.043 | 6.014 | 4.777 | 1.063 | 1.068 | 1.619 |
| [Memory slot order](3/summary.md) | 3.745 | 5.843 | 5.344 | 1.191 | 0.967 | 1.562 |
| [Fault waiting](../mirror-release/summary.md) | 3.747 | 5.552 | 4.779 | 1.137 | 0.996 | 1.640 |

Pauses are guest clock gaps at maximum writes. First and repeat are upper medians. Worst covers all 30 saves.

- **Initial mirror.** Initial background mirror and guarded restore. [Raw samples](1/results.json)
- **CPU placement.** Kept the vCPU on its current permitted CPU and delayed copying small dirty sets until the final pause. [Raw samples](2/results.json)
- **Memory slot order.** Created the vCPU before registering RAM. Spaced out initial write protection and preserved acknowledgement order. [120-restore check](3/load-tail.json) [Raw samples](3/results.json)
- **Fault waiting.** Let the vCPU sleep on the publication counter when KVM omits the guest address from a memory fault. [Raw samples](../mirror-release/results.json)

## Sparse restore experiments

The next series ran separately. Compare binaries only within each run. The [initial decoder](decode/summary.md) won all nine p95 rows in the three-way snapshot and restore table. Its [matched comparison](decode/series.md) showed a 0.443 ms increase in p95 load acknowledgement against the prior build. The subsequent revision deferred bulk decoding until CPU and device restore completed, reused sparse and dense staging areas, and prefaulted fully occupied regions. The controller and guest workloads stayed unchanged.

[Initial raw data](decode/results.json) · [Strict comparison](decode/regression.md) · [Matched samples](decode/series.json)

## Restore CPU and sparse live pauses

The [growth policy trials](pacing/README.md) compare seven revisions against the same two controls. The [three-build comparison](../trio.md) records the selected revision. The [paired save tests](../saves.md) and [five-write replication](../replicate.md) check the sparse copy order separately.
