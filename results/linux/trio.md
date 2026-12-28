# TachyonVM restore comparison

Linux KVM · tmpfs · 1 vCPU · 512 MiB · anonymized host

Each build ran 4 rounds × 30 fresh processes through p/s/w/f. Each round used one verified snapshot and overwrite per build. Trial order rotated without warmups or discards. Launch times exclude the measured wait before load. CPU time includes startup, guest execution, all threads and shutdown.

Cells show upper median / nearest-rank p95 in milliseconds.

| Measure | Prior | Previous | Candidate |
|---|---:|---:|---:|
| Load acknowledgement | 3.095890 / 3.972415 | 2.591934 / 3.101170 | 2.603646 / 3.038155 |
| Load to guest reply | 14.185841 / 15.929665 | 12.735753 / 14.626531 | 12.786271 / 13.857942 |
| Launch to acknowledgement | 3.875361 / 4.725752 | 3.359537 / 3.972128 | 3.388886 / 3.990141 |
| Launch to reply | 14.947017 / 16.833282 | 13.457881 / 15.467901 | 13.577808 / 14.840119 |
| 800 scattered accesses | 9.408748 / 11.697349 | 8.283494 / 9.989553 | 8.244894 / 10.092847 |
| Write 16 MiB of old memory | 2.793472 / 3.448419 | 2.943259 / 3.472258 | 2.936923 / 3.495107 |
| First write to 256 MiB of free memory | 158.267652 / 168.352256 | 141.585370 / 148.316163 | 142.361213 / 149.939252 |
| Full process CPU time | 222.555000 / 238.149000 | 251.398000 / 264.400000 | 248.393000 / 263.918000 |

All processes ran without root or effective capabilities. Binary and guest hashes were checked after each round.

| Build | Restore mode | SHA-256 |
|---|---|---|
| Prior | kvm-lazy | `b4f7100ecb626a7e0c4626cad7fbbd779372fe190b36b0a0ae996ea69384170b` |
| Previous | kvm-lazy | `b255fe557dde101565907397e70b6b7960d766dedc10209d9832d3b588a98470` |
| Candidate | kvm-lazy | `78787afd9b8b650dd871796d02589016d79d0d0358df0926c60a2426fb4efa43` |

## Paired differences

Negative differences favor the candidate. Each difference compares pooled statistics in milliseconds. The paired bootstrap resampled matching trials within each round 5,000 times (seed 20261228). The pointwise 95% intervals use the 2.5th and 97.5th percentiles. An interval containing zero does not establish equivalence.

### Candidate minus prior

| Measure | Median difference | 95% CI | p95 difference | 95% CI |
|---|---:|---:|---:|---:|
| Load acknowledgement | -0.492244 | [-0.624302, -0.389856] | -0.934260 | [-1.132724, -0.323377] |
| Load to guest reply | -1.399570 | [-1.591536, -1.225126] | -2.071723 | [-3.311144, -0.928772] |
| Launch to acknowledgement | -0.486475 | [-0.615189, -0.368052] | -0.735611 | [-1.202104, -0.302735] |
| Launch to reply | -1.369209 | [-1.563526, -1.192130] | -1.993163 | [-3.393924, -0.755558] |
| 800 scattered accesses | -1.163854 | [-1.425929, -0.910237] | -1.604502 | [-2.458066, -0.627001] |
| Write 16 MiB of old memory | +0.143451 | [-0.010697, +0.228199] | +0.046688 | [-0.130632, +0.213719] |
| First write to 256 MiB of free memory | -15.906439 | [-17.107434, -14.554806] | -18.413004 | [-24.257451, -15.683693] |
| Full process CPU time | +25.838000 | [+24.063000, +27.721000] | +25.769000 | [+18.953000, +29.545000] |

### Candidate minus previous

| Measure | Median difference | 95% CI | p95 difference | 95% CI |
|---|---:|---:|---:|---:|
| Load acknowledgement | +0.011712 | [-0.063738, +0.074530] | -0.063015 | [-0.631008, +0.498393] |
| Load to guest reply | +0.050518 | [-0.145263, +0.292081] | -0.768589 | [-1.027899, +0.382418] |
| Launch to acknowledgement | +0.029349 | [-0.058983, +0.103495] | +0.018013 | [-0.454143, +0.393770] |
| Launch to reply | +0.119927 | [-0.110747, +0.310602] | -0.627782 | [-0.981141, +0.482878] |
| 800 scattered accesses | -0.038600 | [-0.285119, +0.205231] | +0.103294 | [-0.709921, +1.212431] |
| Write 16 MiB of old memory | -0.006336 | [-0.101834, +0.105126] | +0.022849 | [-0.233999, +0.204137] |
| First write to 256 MiB of free memory | +0.775843 | [-0.106069, +1.951804] | +1.623089 | [-2.955711, +4.196985] |
| Full process CPU time | -3.005000 | [-4.690000, -1.144000] | -0.482000 | [-6.021000, +3.817000] |
