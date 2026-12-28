# Full guest restore series

Linux KVM · tmpfs · 1 vCPU · 512 MiB

Each monitor ran 4 rounds × 30 fresh restores. Each round used one fresh snapshot and overwrite per monitor. The starting order rotated each round and trial. All restores ran the full p/s/w/f sequence without warmups or discards.

Cells show upper median / nearest-rank p95 in milliseconds over 120 samples (p95 rank 114). Launch times exclude the measured wait before the load request.

| Measure | Candidate | BloodVM | Prior | Firecracker |
|---|---:|---:|---:|---:|
| Load acknowledgement | 2.787822 / 3.946793 | 4.409164 / 5.587854 | 2.833707 / 3.503613 | 4.108913 / 5.405650 |
| Load to guest reply | 11.621328 / 12.448432 | 16.857462 / 18.146019 | 13.406342 / 14.189600 | 17.414285 / 18.562804 |
| Launch to acknowledgement | 3.517669 / 4.577692 | 5.586975 / 6.773215 | 3.545177 / 4.229467 | 5.069510 / 6.443085 |
| Launch to reply | 12.336238 / 13.122131 | 18.052657 / 19.325272 | 14.087923 / 14.929955 | 18.416360 / 19.717094 |
| 800 scattered accesses | 8.133945 / 9.132558 | 39.316565 / 40.379967 | 8.319261 / 9.099561 | 39.299564 / 40.411774 |
| Write 16 MiB of old memory | 2.480947 / 2.726734 | 78.153323 / 80.168364 | 2.534991 / 2.750990 | 77.854581 / 80.084781 |
| First write to 256 MiB of free memory | 133.812419 / 136.212606 | 192.172358 / 197.385866 | 149.170676 / 153.019791 | 1430.322773 / 1441.157078 |

Child CPU time includes process startup, guest execution, all worker threads and shutdown. It is measured separately from wall latency.

| CPU ms, median / p95 | Candidate | BloodVM | Prior | Firecracker |
|---|---:|---:|---:|---:|
| Full restore sequence | 236.747 / 241.623 | 334.208 / 341.455 | 208.783 / 213.904 | 1594.589 / 1610.734 |

All 496 monitor processes ran without root or effective capabilities. Binary and guest hashes were checked after every round.

| Monitor | Restore mode | SHA-256 |
|---|---|---|
| Candidate | kvm-lazy | `203098590b7014d85bd20648c266267463f5dfbe9166027f57cd7a5d8d41f267` |
| BloodVM | file | `4e977448ddef67aebe19e31d3d6eb7988fe2cd1c0500cc960fad219b50395b0c` |
| prior | kvm-lazy | `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b` |
| Firecracker | file | `2f356bb4eeb6b2a2d7985825f68d88025a15d61b3018143c641c692de9da7c7a` |

## Paired differences between candidate and prior

Differences subtract the prior build's pooled statistic from the candidate's, in milliseconds. Negative values favor the candidate. The JSON preserves each individual trial difference in microseconds.

The paired bootstrap resampled matching trial indices with replacement within each round 5,000 times (seed 20261228). Each draw kept all rounds at their original sizes and recomputed both builds' upper medians and p95s. The pointwise 95% confidence intervals use the 2.5th and 97.5th percentiles of the differences. They describe variation within these rounds. An interval containing zero does not establish equivalence. This diagnostic leaves the comparison verdict unchanged.

| Measure | Median difference | 95% CI | p95 difference | 95% CI |
|---|---:|---:|---:|---:|
| Load acknowledgement | -0.045885 | [-0.098543, +0.008702] | +0.443180 | [+0.042901, +0.621318] |
| Load to guest reply | -1.785014 | [-1.939043, -1.649429] | -1.741168 | [-2.046986, -1.230724] |
| Launch to acknowledgement | -0.027508 | [-0.101062, +0.025670] | +0.348225 | [-0.008390, +0.588980] |
| Launch to reply | -1.751685 | [-1.900925, -1.649853] | -1.807824 | [-2.083033, -1.247177] |
| 800 scattered accesses | -0.185316 | [-0.347990, -0.072401] | +0.032997 | [-0.316664, +0.416486] |
| Write 16 MiB of old memory | -0.054044 | [-0.081447, -0.010303] | -0.024256 | [-0.117644, +0.037910] |
| First write to 256 MiB of free memory | -15.358257 | [-15.859101, -14.874174] | -16.807185 | [-18.893451, -15.302229] |
