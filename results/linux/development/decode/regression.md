# TachyonVM regression check

Linux KVM · tmpfs · 1 vCPU · 512 MiB · KVM lazy restore

The original runs used matching settings and guests. Host metadata has been removed. The prior binary ran alone. The candidate ran in the rotating three-monitor suite. These are separate runs, and host load can vary.

| Run | Live preparation | TachyonVM SHA-256 |
| --- | --- | --- |
| Prior | background | `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b` |
| Candidate | background | `203098590b7014d85bd20648c266267463f5dfbe9166027f57cd7a5d8d41f267` |

Each binary completed 3 rounds × 9 trials, plus one first live save per rate per round. Each passed 3 idle and 18 live memory checks and both clock probes per busy restore. Rows show upper medians in milliseconds unless marked otherwise. Nearest-rank p95 uses sample 26 of 27. Repeat includes the second save. Worst overall includes the first. Incomplete pause cells show the received/expected count. Medians and maxima use reported gaps. A pause p95 requires every report. The three-way table ranks missing reports first to match upstream. Neither report uses incomplete samples to declare a win. A missing report can mean a gap below 0.500 ms or a lost serial line.

Background preparation starts at guest readiness. The first elapsed time excludes work completed before the request. On-demand preparation starts at the first live save request. Measure these costs with `preparation.py` and `ondemand.py`.

## Competitor and pause targets

| Snapshot and restore p95 (ms) | TachyonVM | BloodVM | Firecracker | Faster than both |
| --- | ---: | ---: | ---: | --- |
| New snapshot | 18.161 | 56.792 | 331.780 | PASS |
| Overwrite | 21.113 | 34.556 | 118.391 | PASS |
| Load acknowledgement | 4.384 | 5.528 | 5.501 | PASS |
| Load to guest reply | 13.319 | 18.672 | 19.462 | PASS |
| Launch to load acknowledgement | 5.064 | 6.721 | 6.585 | PASS |
| Launch to guest reply | 14.036 | 19.864 | 20.494 | PASS |
| 800 scattered accesses | 8.660 | 40.227 | 40.552 | PASS |
| Write 16 MiB of old memory | 2.741 | 78.762 | 79.209 | PASS |
| First write to 256 MiB of free memory | 137.177 | 199.353 | 1438.624 | PASS |

| Maximum writes | Below 2 ms | Median (ms) | Worst (ms) | Every pause below 2 ms |
| --- | ---: | ---: | ---: | --- |
| First | 3/3 | 0.788 | 0.878 | PASS |
| Repeat | 27/27 | 1.156 | 1.664 | PASS |

## Comparison with the previous executable

| Measure | Samples each | Prior | Candidate | Change | Result |
| --- | ---: | ---: | ---: | ---: | --- |
| New snapshot | 27 | 15.858817 | 16.002472 | +0.906% | FAIL |
| New snapshot p95 | 27 | 16.343094 | 18.160686 | +11.121% | FAIL |
| Overwrite | 27 | 18.724753 | 18.883745 | +0.849% | FAIL |
| Overwrite p95 | 27 | 19.277965 | 21.112666 | +9.517% | FAIL |
| Load acknowledgement | 27 | 2.862249 | 2.871815 | +0.334% | FAIL |
| Load acknowledgement p95 | 27 | 3.764976 | 4.383521 | +16.429% | FAIL |
| Load to guest reply | 27 | 13.953978 | 12.181641 | -12.701% | PASS |
| Load to guest reply p95 | 27 | 14.619984 | 13.318504 | -8.902% | PASS |
| Launch to load acknowledgement | 27 | 3.550741 | 3.616110 | +1.841% | FAIL |
| Launch to load acknowledgement p95 | 27 | 4.495381 | 5.063588 | +12.640% | FAIL |
| Launch to guest reply | 27 | 14.631788 | 12.852479 | -12.161% | PASS |
| Launch to guest reply p95 | 27 | 15.346362 | 14.035739 | -8.540% | PASS |
| 800 scattered accesses | 27 | 7.758043 | 7.784796 | +0.345% | FAIL |
| 800 scattered accesses p95 | 27 | 8.452846 | 8.660195 | +2.453% | FAIL |
| Write 16 MiB of old memory | 27 | 2.512572 | 2.563758 | +2.037% | FAIL |
| Write 16 MiB of old memory p95 | 27 | 2.623986 | 2.741333 | +4.472% | FAIL |
| First write to 256 MiB of free memory | 27 | 149.593349 | 135.119187 | -9.676% | PASS |
| First write to 256 MiB of free memory p95 | 27 | 151.721965 | 137.177489 | -9.586% | PASS |
| 0 writes/ms · First elapsed | 3 | 45.890277 | 45.222671 | -1.455% | PASS |
| 0 writes/ms · Second elapsed | 3 | 59.760925 | 63.416883 | +6.118% | FAIL |
| 0 writes/ms · Repeat elapsed | 27 | 61.114207 | 63.323929 | +3.616% | FAIL |
| 0 writes/ms · Repeat elapsed p95 | 27 | 63.672570 | 78.658652 | +23.536% | FAIL |
| 0 writes/ms · First pause median | 3 | Unreported (0/3) | Unreported (0/3) | — | INCOMPLETE |
| 0 writes/ms · Repeat pause median | 27 | 0.717000 (1/27) | Unreported (0/27) | — | INCOMPLETE |
| 0 writes/ms · Repeat pause p95 | 27 | Unreported (1/27) | Unreported (0/27) | — | INCOMPLETE |
| 0 writes/ms · Worst first pause | 3 | Unreported (0/3) | Unreported (0/3) | — | INCOMPLETE |
| 0 writes/ms · Worst repeat pause | 27 | 0.717000 (1/27) | Unreported (0/27) | — | INCOMPLETE |
| 0 writes/ms · Worst overall pause | 30 | 0.717000 (1/30) | Unreported (0/30) | — | INCOMPLETE |
| 5 writes/ms · First elapsed | 3 | 50.150840 | 49.723564 | -0.852% | PASS |
| 5 writes/ms · Second elapsed | 3 | 64.940276 | 65.357087 | +0.642% | FAIL |
| 5 writes/ms · Repeat elapsed | 27 | 65.067051 | 66.703973 | +2.516% | FAIL |
| 5 writes/ms · Repeat elapsed p95 | 27 | 66.310850 | 77.221381 | +16.454% | FAIL |
| 5 writes/ms · First pause median | 3 | 1.014000 | 0.971000 | -4.241% | PASS |
| 5 writes/ms · Repeat pause median | 27 | 0.766000 | 0.733000 | -4.308% | PASS |
| 5 writes/ms · Repeat pause p95 | 27 | 0.936000 | 0.944000 | +0.855% | FAIL |
| 5 writes/ms · Worst first pause | 3 | 1.247000 | 1.315000 | +5.453% | FAIL |
| 5 writes/ms · Worst repeat pause | 27 | 2.127000 | 0.959000 | -54.913% | PASS |
| 5 writes/ms · Worst overall pause | 30 | 2.127000 | 1.315000 | -38.176% | PASS |
| Unlimited · First elapsed | 3 | 61.265375 | 62.082587 | +1.334% | FAIL |
| Unlimited · Second elapsed | 3 | 76.078407 | 84.253400 | +10.745% | FAIL |
| Unlimited · Repeat elapsed | 27 | 76.335174 | 77.138196 | +1.052% | FAIL |
| Unlimited · Repeat elapsed p95 | 27 | 83.552464 | 84.841773 | +1.543% | FAIL |
| Unlimited · First pause median | 3 | 1.017000 | 0.788000 | -22.517% | PASS |
| Unlimited · Repeat pause median | 27 | 1.138000 | 1.156000 | +1.582% | FAIL |
| Unlimited · Repeat pause p95 | 27 | 1.535000 | 1.602000 | +4.365% | FAIL |
| Unlimited · Worst first pause | 3 | 1.412000 | 0.878000 | -37.819% | PASS |
| Unlimited · Worst repeat pause | 27 | 1.636000 | 1.664000 | +1.711% | FAIL |
| Unlimited · Worst overall pause | 30 | 1.636000 | 1.664000 | +1.711% | FAIL |

**FAIL** · 14 no worse, 28 regressions, 6 incomplete. Every timing must be complete and no higher than the prior value. No tolerance or significance threshold is applied.

## Allocated storage

Upper median of allocated bytes across rounds. Storage is excluded from the timing verdict.

| Snapshot | Samples each | Prior | Candidate | Change (bytes) |
| --- | ---: | ---: | ---: | ---: |
| New snapshot | 3 | 35135488 | 35082240 | -53248 |
| Overwrite | 3 | 35180544 | 35127296 | -53248 |
| 0 writes/ms | 3 | 177971200 | 178098176 | +126976 |
| 5 writes/ms | 3 | 178348032 | 178266112 | -81920 |
| Unlimited | 3 | 178315264 | 178266112 | -49152 |
