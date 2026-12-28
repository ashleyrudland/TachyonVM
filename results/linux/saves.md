# Paired snapshot timings

Linux KVM · tmpfs · 1 vCPU · 512 MiB · anonymized host

24 rounds × 9 repeats per build, plus one first save per live guest. Second elapsed uses the first repeat of each guest. Repeat includes the second save. Each workload uses adjacent fresh guests with alternating build order. Both builds use background preparation. Live timings exclude preparation before the request. Each live guest had 2 extra memory checks and a fresh restore with two clock probes.

Timings are in milliseconds. Pooled upper medians and nearest-rank p95 use all trials. A p95 needs at least 20 trials. A missing gap can mean less than 0.500 ms or lost serial output. Missing counts are prior / candidate. Incomplete pause distributions have no estimate. Paired Δ is the median of candidate minus prior round medians. Negative favors the candidate.

| Measure | N each | Missing | Prior median | Prior p95 | Candidate median | Candidate p95 | Paired Δ | Faster rounds |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Idle · New snapshot | 216 | 0 / 0 | 16.951420 | 19.353165 | 16.758854 | 18.552441 | -0.424781 | 15/24 |
| Idle · Overwrite | 216 | 0 / 0 | 19.875371 | 22.419269 | 19.618189 | 21.433398 | -0.362922 | 15/24 |
| 0 writes/ms · First elapsed | 24 | 0 / 0 | 49.296177 | 52.838374 | 49.099444 | 51.438025 | -0.007166 | 12/24 |
| 0 writes/ms · Second elapsed | 24 | 0 / 0 | 65.818558 | 79.863994 | 67.555671 | 83.511207 | 1.262803 | 10/24 |
| 0 writes/ms · Repeat elapsed | 216 | 0 / 0 | 65.684340 | 73.593285 | 66.423084 | 84.294403 | 0.247397 | 11/24 |
| 0 writes/ms · First pause | 24 | 17 / 16 | — | — | — | — | — | — |
| 0 writes/ms · Repeat pause | 216 | 207 / 206 | — | — | — | — | — | — |
| 0 writes/ms · Without snapshot | 24 | 23 / 24 | — | — | — | — | — | — |
| 5 writes/ms · First elapsed | 24 | 0 / 0 | 53.684561 | 59.049197 | 54.683531 | 60.743039 | 1.057028 | 3/24 |
| 5 writes/ms · Second elapsed | 24 | 0 / 0 | 71.182673 | 86.089742 | 76.235260 | 82.529709 | 1.424987 | 11/24 |
| 5 writes/ms · Repeat elapsed | 216 | 0 / 0 | 71.330991 | 87.100813 | 73.058846 | 85.805747 | 2.493256 | 8/24 |
| 5 writes/ms · First pause | 24 | 0 / 0 | 1.073000 | 1.778000 | 0.959000 | 1.511000 | -0.270000 | 18/24 |
| 5 writes/ms · Repeat pause | 216 | 0 / 0 | 0.760000 | 1.441000 | 0.777000 | 1.314000 | 0.013500 | 7/24 |
| 5 writes/ms · Without snapshot | 24 | 22 / 22 | — | — | — | — | — | — |
| Unlimited · First elapsed | 24 | 0 / 0 | 64.332312 | 71.807920 | 64.087581 | 69.344444 | 0.036422 | 10/24 |
| Unlimited · Second elapsed | 24 | 0 / 0 | 83.924632 | 94.186164 | 80.700686 | 93.759393 | -0.286743 | 13/24 |
| Unlimited · Repeat elapsed | 216 | 0 / 0 | 84.256317 | 97.599303 | 81.868623 | 95.690978 | -1.244867 | 15/24 |
| Unlimited · First pause | 24 | 0 / 0 | 1.086000 | 1.409000 | 1.024000 | 1.392000 | -0.025500 | 12/24 |
| Unlimited · Repeat pause | 216 | 0 / 0 | 0.982000 | 1.524000 | 0.998000 | 1.586000 | 0.000000 | 12/24 |
| Unlimited · Without snapshot | 24 | 0 / 0 | 0.971000 | 1.243000 | 0.970000 | 1.357000 | 0.008500 | 10/24 |

Prior SHA-256 `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b`

Candidate SHA-256 `78787afd9b8b650dd871796d02589016d79d0d0358df0926c60a2426fb4efa43`

## Paired differences between pooled statistics

Each difference is the candidate's pooled statistic minus the prior build's in milliseconds. Negative values favor the candidate. Only complete rows appear here.

The bootstrap drew 24 matched rounds with replacement 5,000 times (seed 20261228). Each draw kept both builds and all repeats of each guest together. Pointwise 95% confidence intervals use the 2.5th and 97.5th percentiles of the differences. Estimates can be imprecise with few rounds. An interval containing zero does not establish equivalence.

| Measure | Median difference | 95% CI | p95 difference | 95% CI |
|---|---:|---:|---:|---:|
| Idle · New snapshot | -0.192566 | [-0.793575, +0.053433] | -0.800724 | [-1.511688, -0.062272] |
| Idle · Overwrite | -0.257182 | [-0.856775, +0.048682] | -0.985871 | [-1.887341, -0.159544] |
| 0 writes/ms · First elapsed | -0.196733 | [-1.783366, +1.479737] | -1.400349 | [-4.037536, +1.896928] |
| 0 writes/ms · Second elapsed | +1.737113 | [-0.666876, +10.278460] | +3.647213 | [-2.565029, +14.436054] |
| 0 writes/ms · Repeat elapsed | +0.738744 | [-0.708137, +2.190653] | +10.701118 | [+5.540741, +13.018955] |
| 5 writes/ms · First elapsed | +0.998970 | [+0.008731, +2.850111] | +1.693842 | [-2.132153, +18.643178] |
| 5 writes/ms · Second elapsed | +5.052587 | [-0.874006, +9.777268] | -3.560033 | [-4.601633, +2.720023] |
| 5 writes/ms · Repeat elapsed | +1.727855 | [-0.637187, +6.516169] | -1.295066 | [-5.355429, +2.979755] |
| 5 writes/ms · First pause | -0.114000 | [-0.397000, +0.014000] | -0.267000 | [-0.648000, -0.020000] |
| 5 writes/ms · Repeat pause | +0.017000 | [-0.004000, +0.033000] | -0.127000 | [-0.860000, +0.244000] |
| Unlimited · First elapsed | -0.244731 | [-1.690879, +2.179211] | -2.463476 | [-3.565385, +2.265194] |
| Unlimited · Second elapsed | -3.223946 | [-5.770457, +1.655753] | -0.426771 | [-6.836228, +6.105839] |
| Unlimited · Repeat elapsed | -2.387694 | [-5.543000, +1.076433] | -1.908325 | [-8.866121, +1.440499] |
| Unlimited · First pause | -0.062000 | [-0.207000, +0.286000] | -0.017000 | [-0.276000, +0.256000] |
| Unlimited · Repeat pause | +0.016000 | [-0.142000, +0.166000] | +0.062000 | [-0.164000, +0.359000] |
| Unlimited · Without snapshot | -0.001000 | [-0.110000, +0.238000] | +0.114000 | [-0.148000, +0.359000] |
