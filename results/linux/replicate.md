# Paired snapshot timings · live only

Linux KVM · tmpfs · 1 vCPU · 512 MiB · anonymized host

48 rounds × 9 repeats per build, plus one first save per live guest. Second elapsed uses the first repeat of each guest. Repeat includes the second save. Each workload uses adjacent fresh guests with alternating build order. Both builds use background preparation. Live timings exclude preparation before the request. Each live guest had 2 extra memory checks and a fresh restore with two clock probes.

Timings are in milliseconds. Pooled upper medians and nearest-rank p95 use all trials. A p95 needs at least 20 trials. A missing gap can mean less than 0.500 ms or lost serial output. Missing counts are prior / candidate. Incomplete pause distributions have no estimate. Paired Δ is the median of candidate minus prior round medians. Negative favors the candidate.

| Measure | N each | Missing | Prior median | Prior p95 | Candidate median | Candidate p95 | Paired Δ | Faster rounds |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 5 writes/ms · First elapsed | 48 | 0 / 0 | 52.819593 | 57.083483 | 53.260697 | 57.486108 | 0.116051 | 24/48 |
| 5 writes/ms · Second elapsed | 48 | 0 / 0 | 72.744467 | 85.717704 | 72.138614 | 84.045085 | -1.618024 | 26/48 |
| 5 writes/ms · Repeat elapsed | 432 | 0 / 0 | 72.061308 | 85.924684 | 72.530624 | 85.937280 | 1.082801 | 21/48 |
| 5 writes/ms · First pause | 48 | 0 / 0 | 1.000000 | 1.573000 | 0.916000 | 1.640000 | -0.163000 | 29/48 |
| 5 writes/ms · Repeat pause | 432 | 0 / 0 | 0.769000 | 1.231000 | 0.804000 | 1.468000 | 0.042000 | 15/48 |
| 5 writes/ms · Without snapshot | 48 | 48 / 46 | — | — | — | — | — | — |

Prior SHA-256 `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b`

Candidate SHA-256 `78787afd9b8b650dd871796d02589016d79d0d0358df0926c60a2426fb4efa43`

## Paired differences between pooled statistics

Each difference is the candidate's pooled statistic minus the prior build's in milliseconds. Negative values favor the candidate. Only complete rows appear here.

The bootstrap drew 48 matched rounds with replacement 5,000 times (seed 20261228). Each draw kept both builds and all repeats of each guest together. Pointwise 95% confidence intervals use the 2.5th and 97.5th percentiles of the differences. Estimates can be imprecise with few rounds. An interval containing zero does not establish equivalence.

| Measure | Median difference | 95% CI | p95 difference | 95% CI |
|---|---:|---:|---:|---:|
| 5 writes/ms · First elapsed | +0.441104 | [-0.377593, +1.847705] | +0.402625 | [-2.104985, +2.661300] |
| 5 writes/ms · Second elapsed | -0.605853 | [-7.875228, +4.003584] | -1.672619 | [-3.232821, +2.094946] |
| 5 writes/ms · Repeat elapsed | +0.469316 | [-1.779181, +3.643103] | +0.012596 | [-1.490505, +2.088704] |
| 5 writes/ms · First pause | -0.084000 | [-0.298000, +0.005000] | +0.067000 | [-0.309000, +0.472000] |
| 5 writes/ms · Repeat pause | +0.035000 | [+0.006000, +0.073000] | +0.237000 | [-0.636000, +0.471000] |
