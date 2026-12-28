# Full guest restore series

Linux KVM · tmpfs · 1 vCPU · 512 MiB · anonymized host

Each monitor ran 4 rounds × 30 fresh restores. Each round used one fresh snapshot and overwrite per monitor. The starting order rotated each round and trial. All restores ran the full p/s/w/f sequence without warmups or discards.

Cells show upper median / nearest-rank p95 in milliseconds over 120 samples (p95 rank 114). Launch times exclude the measured wait before the load request.

| Measure | Candidate | BloodVM | Prior | Firecracker |
|---|---:|---:|---:|---:|
| Load acknowledgement | 2.595978 / 3.140271 | 4.710032 / 5.923187 | 3.012781 / 3.951202 | 4.336982 / 5.471694 |
| Load to guest reply | 12.836195 / 15.021466 | 17.608004 / 19.048438 | 14.485717 / 16.905706 | 18.163935 / 19.553180 |
| Launch to acknowledgement | 3.380794 / 3.924117 | 5.982090 / 7.128490 | 3.767611 / 4.685382 | 5.455644 / 6.492214 |
| Launch to reply | 13.617982 / 15.797944 | 18.926880 / 20.334585 | 15.252468 / 17.716681 | 19.160067 / 20.582947 |
| 800 scattered accesses | 8.607091 / 10.902926 | 40.530942 / 42.978227 | 9.794077 / 11.807753 | 40.591312 / 42.355890 |
| Write 16 MiB of old memory | 3.075966 / 3.777842 | 80.812840 / 85.391340 | 2.996074 / 3.787993 | 80.992974 / 84.523033 |
| First write to 256 MiB of free memory | 148.758188 / 159.206698 | 208.608618 / 220.635631 | 165.917076 / 177.227789 | 1480.014316 / 1516.032720 |

Child CPU time includes process startup, guest execution, all worker threads and shutdown. It is measured separately from wall latency.

| CPU ms, median / p95 | Candidate | BloodVM | Prior | Firecracker |
|---|---:|---:|---:|---:|
| Full restore sequence | 259.113 / 278.529 | 357.004 / 373.577 | 234.061 / 250.413 | 1650.876 / 1690.007 |

All 496 monitor processes ran without root or effective capabilities. Binary and guest hashes were checked after every round.

| Monitor | Restore mode | SHA-256 |
|---|---|---|
| Candidate | kvm-lazy | `78787afd9b8b650dd871796d02589016d79d0d0358df0926c60a2426fb4efa43` |
| BloodVM | file | `4e977448ddef67aebe19e31d3d6eb7988fe2cd1c0500cc960fad219b50395b0c` |
| prior | kvm-lazy | `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b` |
| Firecracker | file | `2f356bb4eeb6b2a2d7985825f68d88025a15d61b3018143c641c692de9da7c7a` |

## Paired differences between candidate and prior

Differences subtract the prior build's pooled statistic from the candidate's, in milliseconds. Negative values favor the candidate. The JSON preserves each individual trial difference in microseconds.

The paired bootstrap resampled matching trial indices with replacement within each round 5,000 times (seed 20261228). Each draw kept all rounds at their original sizes and recomputed both builds' upper medians and p95s. The pointwise 95% confidence intervals use the 2.5th and 97.5th percentiles of the differences. They describe variation within these rounds. An interval containing zero does not establish equivalence. This diagnostic leaves the comparison verdict unchanged.

| Measure | Median difference | 95% CI | p95 difference | 95% CI |
|---|---:|---:|---:|---:|
| Load acknowledgement | -0.416803 | [-0.481772, -0.350899] | -0.810931 | [-1.056545, -0.173539] |
| Load to guest reply | -1.649522 | [-1.891244, -1.222398] | -1.884240 | [-3.008697, -1.024040] |
| Launch to acknowledgement | -0.386817 | [-0.510469, -0.305639] | -0.761265 | [-1.092736, +0.034951] |
| Launch to reply | -1.634486 | [-1.891379, -1.231035] | -1.918737 | [-2.979158, -1.051588] |
| 800 scattered accesses | -1.186986 | [-1.561178, -0.776517] | -0.904827 | [-1.714769, -0.425547] |
| Write 16 MiB of old memory | +0.079892 | [-0.008896, +0.187607] | -0.010151 | [-0.225335, +0.283888] |
| First write to 256 MiB of free memory | -17.158888 | [-18.736523, -15.346456] | -18.021091 | [-20.523107, -11.698883] |
