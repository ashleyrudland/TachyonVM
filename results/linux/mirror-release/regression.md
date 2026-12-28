# TachyonVM regression check

Linux KVM · tmpfs · 1 vCPU · 512 MiB · KVM lazy restore

The original runs used matching settings and guests. Host metadata has been removed. The prior binary ran alone. The candidate ran in the rotating three-monitor suite. These are separate runs, and host load can vary.

| Run | TachyonVM SHA-256 |
| --- | --- |
| Prior | `d5f2db00f86670603830bf1334e706f844fd0e7852201b03efbbc376cf09e83b` |
| Candidate | `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b` |

Each binary completed 3 rounds × 9 trials, plus one first live save per rate per round. Each passed 3 idle and 18 live memory checks and both clock probes per busy restore. Rows show upper medians in milliseconds unless marked otherwise. Nearest-rank p95 uses sample 26 of 27. Repeat includes the second save. Worst overall includes the first. Incomplete pause cells summarize only reported gaps and show the received/expected count. The three-way table ranks missing reports first to match upstream. Neither report uses incomplete samples to declare a win. A missing report can mean a gap below 0.500 ms or a lost serial line.

The candidate starts preparing its RAM mirror at guest readiness. The first elapsed time excludes work completed before the request. The preceding release starts its first live copy at the request. Measure startup and the alternative with preparation deferred using `preparation.py` and `ondemand.py`.

## Competitor and pause targets

| Load p95 (ms) | TachyonVM | BloodVM | Firecracker | Faster than both |
| --- | ---: | ---: | ---: | --- |
| Request to acknowledgement | 3.747 | 5.552 | 4.779 | PASS |
| Launch to acknowledgement | 4.397 | 6.712 | 5.653 | PASS |

| Maximum writes | Below 2 ms | Median (ms) | Worst (ms) | Every pause below 2 ms |
| --- | ---: | ---: | ---: | --- |
| First | 3/3 | 1.137 | 1.172 | PASS |
| Repeat | 27/27 | 0.996 | 1.640 | PASS |

## Comparison with the previous executable

| Measure | Samples each | Prior | Candidate | Change | Result |
| --- | ---: | ---: | ---: | ---: | --- |
| New snapshot | 27 | 16.629667 | 16.110789 | -3.120% | PASS |
| Overwrite | 27 | 19.515722 | 18.687918 | -4.242% | PASS |
| Load acknowledgement | 27 | 3.928480 | 2.876240 | -26.785% | PASS |
| Load acknowledgement p95 | 27 | 5.827683 | 3.747191 | -35.700% | PASS |
| Launch to load acknowledgement | 27 | 4.665005 | 3.650312 | -21.751% | PASS |
| Launch to load acknowledgement p95 | 27 | 6.488804 | 4.396540 | -32.244% | PASS |
| Load to guest reply | 27 | 14.524989 | 14.200053 | -2.237% | PASS |
| Launch to guest reply | 27 | 15.274844 | 14.945537 | -2.156% | PASS |
| 800 scattered accesses | 27 | 8.431660 | 8.675844 | +2.896% | FAIL |
| Write 16 MiB of old memory | 27 | 2.886062 | 2.916081 | +1.040% | FAIL |
| First write to 256 MiB of free memory | 27 | 161.735101 | 162.737290 | +0.620% | FAIL |
| 0 writes/ms · First elapsed | 3 | 69.813329 | 78.626201 | +12.623% | FAIL |
| 0 writes/ms · Second elapsed | 3 | 78.247101 | 67.912074 | -13.208% | PASS |
| 0 writes/ms · Repeat elapsed | 27 | 75.369055 | 63.546412 | -15.686% | PASS |
| 0 writes/ms · First pause median | 3 | 1.438000 | 0.738000 | -48.679% | PASS |
| 0 writes/ms · Repeat pause median | 27 | 0.906000 | 0.550000 (1/27) | — | INCOMPLETE |
| 0 writes/ms · Worst first pause | 3 | 8.597000 | 1.647000 | -80.842% | PASS |
| 0 writes/ms · Worst repeat pause | 27 | 1.714000 | 0.550000 (1/27) | — | INCOMPLETE |
| 0 writes/ms · Worst overall pause | 30 | 8.597000 | 1.647000 (4/30) | — | INCOMPLETE |
| 5 writes/ms · First elapsed | 3 | 70.839447 | 53.282926 | -24.784% | PASS |
| 5 writes/ms · Second elapsed | 3 | 84.313738 | 68.450610 | -18.814% | PASS |
| 5 writes/ms · Repeat elapsed | 27 | 83.498955 | 68.215947 | -18.303% | PASS |
| 5 writes/ms · First pause median | 3 | 8.982000 | 0.939000 | -89.546% | PASS |
| 5 writes/ms · Repeat pause median | 27 | 1.259000 | 0.722000 | -42.653% | PASS |
| 5 writes/ms · Worst first pause | 3 | 9.157000 | 1.328000 | -85.497% | PASS |
| 5 writes/ms · Worst repeat pause | 27 | 3.297000 | 2.951000 | -10.494% | PASS |
| 5 writes/ms · Worst overall pause | 30 | 9.157000 | 2.951000 | -67.773% | PASS |
| Unlimited · First elapsed | 3 | 70.934741 | 64.219383 | -9.467% | PASS |
| Unlimited · Second elapsed | 3 | 112.163483 | 88.237421 | -21.331% | PASS |
| Unlimited · Repeat elapsed | 27 | 102.319673 | 79.073801 | -22.719% | PASS |
| Unlimited · First pause median | 3 | 8.904000 | 1.137000 | -87.230% | PASS |
| Unlimited · Repeat pause median | 27 | 3.361000 | 0.996000 | -70.366% | PASS |
| Unlimited · Worst first pause | 3 | 8.972000 | 1.172000 | -86.937% | PASS |
| Unlimited · Worst repeat pause | 27 | 6.805000 | 1.640000 | -75.900% | PASS |
| Unlimited · Worst overall pause | 30 | 8.972000 | 1.640000 | -81.721% | PASS |

**FAIL** · 28 no worse, 4 regressions, 3 incomplete. Every timing must be complete and no higher than the prior value. No tolerance or significance threshold is applied.

## Allocated storage

Upper median of allocated bytes across rounds. Storage is excluded from the timing verdict.

| Snapshot | Samples each | Prior | Candidate | Change (bytes) |
| --- | ---: | ---: | ---: | ---: |
| New snapshot | 3 | 35258368 | 35336192 | +77824 |
| Overwrite | 3 | 35303424 | 35381248 | +77824 |
| 0 writes/ms | 3 | 178135040 | 178216960 | +81920 |
| 5 writes/ms | 3 | 178741248 | 178688000 | -53248 |
| Unlimited | 3 | 178233344 | 178802688 | +569344 |
