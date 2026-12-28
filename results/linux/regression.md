# TachyonVM regression check

Linux KVM · tmpfs · 1 vCPU · 512 MiB · KVM lazy restore

The archived runs share a publication group, guest hashes and recorded privilege status. Host configuration and load averages were omitted. The prior binary ran alone. The candidate ran in the rotating three-monitor suite. These are separate runs, and host load can vary.

| Run | Live preparation | TachyonVM SHA-256 |
| --- | --- | --- |
| Prior | background | `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b` |
| Candidate | background | `78787afd9b8b650dd871796d02589016d79d0d0358df0926c60a2426fb4efa43` |

Each binary completed 3 rounds × 9 trials, plus one first live save per rate per round. Each passed 3 idle and 18 live memory checks and both clock probes per busy restore. Rows show upper medians in milliseconds unless marked otherwise. Nearest-rank p95 uses sample 26 of 27. Repeat includes the second save. Worst overall includes the first. Incomplete pause cells show the received/expected count. Medians and maxima use reported gaps. A pause p95 requires every report. The three-way table ranks missing reports first to match upstream. Neither report uses incomplete samples to declare a win. A missing report can mean a gap below 0.500 ms or a lost serial line.

Background preparation starts at guest readiness. The first elapsed time excludes work completed before the request. On-demand preparation starts at the first live save request. Measure these costs with `preparation.py` and `ondemand.py`.

## Competitor and pause targets

| Snapshot and restore p95 (ms) | TachyonVM | BloodVM | Firecracker | Faster than both |
| --- | ---: | ---: | ---: | --- |
| New snapshot | 18.416 | 62.805 | 366.651 | PASS |
| Overwrite | 21.463 | 36.117 | 130.083 | PASS |
| Load acknowledgement | 3.084 | 5.690 | 5.536 | PASS |
| Load to guest reply | 19.959 | 19.769 | 20.456 | FAIL |
| Launch to load acknowledgement | 3.894 | 6.962 | 6.648 | PASS |
| Launch to guest reply | 20.918 | 20.987 | 21.886 | PASS |
| 800 scattered accesses | 20.517 | 42.431 | 43.879 | PASS |
| Write 16 MiB of old memory | 4.517 | 84.562 | 83.956 | PASS |
| First write to 256 MiB of free memory | 294.883 | 252.404 | 1542.776 | FAIL |

| Maximum writes | Below 2 ms | Median (ms) | Worst (ms) | Every pause below 2 ms |
| --- | ---: | ---: | ---: | --- |
| First | 3/3 | 0.861 | 0.997 | PASS |
| Repeat | 26/27 | 1.144 | 2.146 | FAIL |

## Comparison with the previous executable

| Measure | Samples each | Prior | Candidate | Change | Result |
| --- | ---: | ---: | ---: | ---: | --- |
| New snapshot | 27 | 16.505602 | 16.871007 | +2.214% | FAIL |
| New snapshot p95 | 27 | 18.279597 | 18.415834 | +0.745% | FAIL |
| Overwrite | 27 | 19.521202 | 19.737135 | +1.106% | FAIL |
| Overwrite p95 | 27 | 20.471698 | 21.462504 | +4.840% | FAIL |
| Load acknowledgement | 27 | 3.131303 | 2.616189 | -16.450% | PASS |
| Load acknowledgement p95 | 27 | 3.881451 | 3.084331 | -20.537% | PASS |
| Load to guest reply | 27 | 14.831948 | 13.518611 | -8.855% | PASS |
| Load to guest reply p95 | 27 | 17.931381 | 19.959026 | +11.308% | FAIL |
| Launch to load acknowledgement | 27 | 3.869292 | 3.377827 | -12.702% | PASS |
| Launch to load acknowledgement p95 | 27 | 4.692990 | 3.893856 | -17.028% | PASS |
| Launch to guest reply | 27 | 15.656341 | 14.206508 | -9.260% | PASS |
| Launch to guest reply p95 | 27 | 18.936521 | 20.917713 | +10.462% | FAIL |
| 800 scattered accesses | 27 | 8.385273 | 8.814184 | +5.115% | FAIL |
| 800 scattered accesses p95 | 27 | 10.713709 | 20.517379 | +91.506% | FAIL |
| Write 16 MiB of old memory | 27 | 2.775482 | 3.251804 | +17.162% | FAIL |
| Write 16 MiB of old memory p95 | 27 | 3.491309 | 4.517494 | +29.393% | FAIL |
| First write to 256 MiB of free memory | 27 | 157.665942 | 152.991668 | -2.965% | PASS |
| First write to 256 MiB of free memory p95 | 27 | 170.667698 | 294.882919 | +72.782% | FAIL |
| 0 writes/ms · First elapsed | 3 | 47.575632 | 47.847020 | +0.570% | FAIL |
| 0 writes/ms · Second elapsed | 3 | 62.585403 | 65.293303 | +4.327% | FAIL |
| 0 writes/ms · Repeat elapsed | 27 | 65.504903 | 65.570458 | +0.100% | FAIL |
| 0 writes/ms · Repeat elapsed p95 | 27 | 95.055423 | 70.522164 | -25.809% | PASS |
| 0 writes/ms · First pause median | 3 | 0.563000 (1/3) | 0.531000 (2/3) | — | INCOMPLETE |
| 0 writes/ms · Repeat pause median | 27 | 0.585000 (5/27) | 0.698000 (5/27) | — | INCOMPLETE |
| 0 writes/ms · Repeat pause p95 | 27 | Unreported (5/27) | Unreported (5/27) | — | INCOMPLETE |
| 0 writes/ms · Worst first pause | 3 | 0.563000 (1/3) | 0.531000 (2/3) | — | INCOMPLETE |
| 0 writes/ms · Worst repeat pause | 27 | 0.637000 (5/27) | 0.970000 (5/27) | — | INCOMPLETE |
| 0 writes/ms · Worst overall pause | 30 | 0.637000 (6/30) | 0.970000 (7/30) | — | INCOMPLETE |
| 5 writes/ms · First elapsed | 3 | 55.204734 | 52.387148 | -5.104% | PASS |
| 5 writes/ms · Second elapsed | 3 | 70.708971 | 66.740855 | -5.612% | PASS |
| 5 writes/ms · Repeat elapsed | 27 | 79.998749 | 70.731599 | -11.584% | PASS |
| 5 writes/ms · Repeat elapsed p95 | 27 | 84.033564 | 75.922859 | -9.652% | PASS |
| 5 writes/ms · First pause median | 3 | 1.575000 | 0.591000 | -62.476% | PASS |
| 5 writes/ms · Repeat pause median | 27 | 0.727000 | 0.947000 | +30.261% | FAIL |
| 5 writes/ms · Repeat pause p95 | 27 | 0.904000 | 1.688000 | +86.726% | FAIL |
| 5 writes/ms · Worst first pause | 3 | 1.721000 | 0.599000 | -65.195% | PASS |
| 5 writes/ms · Worst repeat pause | 27 | 0.910000 | 1.813000 | +99.231% | FAIL |
| 5 writes/ms · Worst overall pause | 30 | 1.721000 | 1.813000 | +5.346% | FAIL |
| Unlimited · First elapsed | 3 | 65.418661 | 67.827520 | +3.682% | FAIL |
| Unlimited · Second elapsed | 3 | 94.995369 | 81.386172 | -14.326% | PASS |
| Unlimited · Repeat elapsed | 27 | 80.909032 | 82.465858 | +1.924% | FAIL |
| Unlimited · Repeat elapsed p95 | 27 | 94.995369 | 87.531367 | -7.857% | PASS |
| Unlimited · First pause median | 3 | 1.413000 | 0.861000 | -39.066% | PASS |
| Unlimited · Repeat pause median | 27 | 0.979000 | 1.144000 | +16.854% | FAIL |
| Unlimited · Repeat pause p95 | 27 | 1.528000 | 1.684000 | +10.209% | FAIL |
| Unlimited · Worst first pause | 3 | 1.459000 | 0.997000 | -31.666% | PASS |
| Unlimited · Worst repeat pause | 27 | 1.666000 | 2.146000 | +28.812% | FAIL |
| Unlimited · Worst overall pause | 30 | 1.666000 | 2.146000 | +28.812% | FAIL |

**FAIL** · 18 no worse, 24 regressions, 6 incomplete. Every timing must be complete and no higher than the prior value. No tolerance or significance threshold is applied.

## Allocated storage

Upper median of allocated bytes across rounds. Storage is excluded from the timing verdict.

| Snapshot | Samples each | Prior | Candidate | Change (bytes) |
| --- | ---: | ---: | ---: | ---: |
| New snapshot | 3 | 35299328 | 35250176 | -49152 |
| Overwrite | 3 | 35344384 | 35295232 | -49152 |
| 0 writes/ms | 3 | 178094080 | 178049024 | -45056 |
| 5 writes/ms | 3 | 178020352 | 178397184 | +376832 |
| Unlimited | 3 | 178053120 | 178282496 | +229376 |
