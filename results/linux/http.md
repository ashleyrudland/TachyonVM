# Three-way HTTP benchmark on Linux KVM

TachyonVM against BloodVM and Firecracker — 22/22 complete p95 rows won, 0 incomplete.
TachyonVM against BloodVM with preparation and Diff — 11/12 complete p95 rows won, 0 incomplete.

All monitors used the same x86-64 Linux KVM host, tmpfs storage, one vCPU, 512 MiB and HTTP over Unix sockets. The controller and 1096 monitor and worker processes ran without root or effective capabilities. The harness checked for disabled vm.unprivileged_userfaultfd and no access to /dev/userfaultfd.

Cells show the **upper median / nearest-rank p95 in milliseconds**. N is the number of attempts per monitor. A win requires a strictly lower unrounded p95 than every other monitor in that comparison. Incomplete rows, CPU time and the additional host pause window are unscored. Several measures share a trial, so these counts describe the rows in this run.

## Idle snapshots and fresh restores

Each monitor ran 4 idle rounds with 15 saves of each kind and as many fresh-process restores per round. The harness rotated the order. The load clock starts just before the queued serial ping and HTTP load request, sent immediately after connecting. Socket readiness means the client connected. The first guest reply clock stops once the client has both the HTTP 204 and the guest's serial reply. Launch rows include the entire interval from process creation. The three memory operations are timed individually, with 5 ms between guest commands.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| Fresh Full snapshot | 60 | 11.932 / 14.847 | 45.685 / 48.945 | 150.495 / 271.398 | TachyonVM |
| Overwrite Full snapshot | 60 | 15.143 / 18.186 | 29.056 / 32.051 | 88.761 / 99.816 | TachyonVM |
| API socket ready | 60 | 0.630 / 0.743 | 1.106 / 1.300 | 0.865 / 1.022 | TachyonVM |
| Load acknowledgement | 60 | 4.097 / 4.975 | 4.652 / 5.648 | 4.115 / 5.248 | TachyonVM |
| First guest reply | 60 | 13.651 / 14.998 | 18.950 / 20.271 | 19.208 / 20.342 | TachyonVM |
| Launch to load acknowledgement | 60 | 4.753 / 5.650 | 5.882 / 6.968 | 5.035 / 6.152 | TachyonVM |
| Launch to first guest reply | 60 | 14.322 / 15.700 | 20.108 / 21.477 | 20.102 / 21.248 | TachyonVM |
| 800 scattered accesses | 60 | 3.244 / 5.052 | 41.142 / 45.503 | 42.238 / 45.178 | TachyonVM |
| Write 16 MiB of used memory | 60 | 2.897 / 3.772 | 80.779 / 85.437 | 81.145 / 84.067 | TachyonVM |
| Write 256 MiB of free memory | 60 | 128.641 / 137.083 | 175.633 / 185.156 | 1457.178 / 1480.580 | TachyonVM |

## Process CPU

CPU milliseconds cover startup, the complete restore workload and shutdown, including reaped worker processes. They exclude the client.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| Restore sequence CPU | 60 | 185.460 / 200.223 | 324.027 / 339.919 | 1626.193 / 1651.956 | TachyonVM |

## Busy guest with Full snapshots

Each write rate used 20 fresh guests per mode. The guest fills 200 MiB and writes within 64 MiB. Max means unlimited writes. First covers each guest’s first save. Repeat pools the next 1 per guest. Elapsed time runs from pause request to resume acknowledgement. The guest gap is the largest clock gap reported since the previous serial drain through 100 ms after resume. This can include removing a prior image, which is outside the elapsed timer. The guest reports only gaps of at least 0.500 ms. A shorter gap or lost serial report leaves a missing sample. The harness checks a restored guest separately after the timed saves.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| 0 writes/ms, first guest gap | 20 | 45.180 / 49.321 | 100.297 / 103.780 | 258.607 / 268.441 | TachyonVM |
| 0 writes/ms, first elapsed | 20 | 45.288 / 49.395 | 91.188 / 97.717 | 251.373 / 259.971 | TachyonVM |
| 0 writes/ms, repeat guest gap | 20 | 43.494 / 47.363 | 93.305 / 98.690 | 161.973 / 172.057 | TachyonVM |
| 0 writes/ms, repeat elapsed | 20 | 43.506 / 47.368 | 92.388 / 97.745 | 160.944 / 171.170 | TachyonVM |
| 5 writes/ms, first guest gap | 20 | 44.855 / 50.530 | 101.512 / 105.409 | 255.955 / 261.764 | TachyonVM |
| 5 writes/ms, first elapsed | 20 | 44.903 / 50.585 | 92.734 / 97.614 | 248.791 / 252.911 | TachyonVM |
| 5 writes/ms, repeat guest gap | 20 | 45.046 / 50.727 | 91.947 / 98.314 | 163.672 / 174.255 | TachyonVM |
| 5 writes/ms, repeat elapsed | 20 | 44.866 / 50.804 | 90.342 / 96.670 | 162.093 / 172.380 | TachyonVM |
| Max, first guest gap | 20 | 43.869 / 48.428 | 99.490 / 102.211 | 258.915 / 265.127 | TachyonVM |
| Max, first elapsed | 20 | 43.892 / 48.484 | 91.286 / 92.910 | 250.476 / 261.258 | TachyonVM |
| Max, repeat guest gap | 20 | 45.025 / 47.073 | 95.107 / 105.276 | 166.636 / 170.309 | TachyonVM |
| Max, repeat elapsed | 20 | 44.245 / 47.077 | 92.258 / 102.430 | 163.814 / 167.571 | TachyonVM |

## Busy guest with preparation and Diff

Firecracker lacks this preparation API. Elapsed time includes the running pre-copy, pause, Diff completion and resume. Guest gaps use the same reporting threshold as Full.

| Measure | N | TachyonVM | BloodVM | Lowest p95 |
|---|---:|---:|---:|---|
| 0 writes/ms, first guest gap | 20 | 2.389 / 2.843 | 9.819 / 10.879 | TachyonVM |
| 0 writes/ms, first elapsed | 20 | 76.175 / 82.534 | 103.526 / 112.379 | TachyonVM |
| 0 writes/ms, repeat guest gap | 20 | 0.761 / 1.256 | 1.257 / 2.704 | TachyonVM |
| 0 writes/ms, repeat elapsed | 20 | 64.978 / 69.387 | 93.506 / 103.058 | TachyonVM |
| 5 writes/ms, first guest gap | 20 | 2.766 / 3.575 | 9.864 / 10.718 | TachyonVM |
| 5 writes/ms, first elapsed | 20 | 77.977 / 83.564 | 102.825 / 112.377 | TachyonVM |
| 5 writes/ms, repeat guest gap | 20 | 0.851 / 3.388 | 2.276 / 2.473 | BloodVM |
| 5 writes/ms, repeat elapsed | 20 | 67.362 / 76.934 | 96.341 / 100.989 | TachyonVM |
| Max, first guest gap | 20 | 2.329 / 2.856 | 10.116 / 12.782 | TachyonVM |
| Max, first elapsed | 20 | 83.976 / 88.232 | 121.543 / 127.044 | TachyonVM |
| Max, repeat guest gap | 20 | 1.264 / 2.678 | 3.634 / 3.957 | TachyonVM |
| Max, repeat elapsed | 20 | 78.174 / 83.626 | 117.860 / 123.735 | TachyonVM |

## Prepared pause requests

The host clock runs from the pause request through the resume acknowledgement, excluding preparation. This overlaps elapsed time. For Full saves this window equals elapsed time.

| Measure | N | TachyonVM | BloodVM | Lowest p95 |
|---|---:|---:|---:|---|
| 0 writes/ms, first pause to resume | 20 | 0.886 / 1.096 | 1.254 / 1.681 | TachyonVM |
| 0 writes/ms, repeat pause to resume | 20 | 0.766 / 0.955 | 1.016 / 1.155 | TachyonVM |
| 5 writes/ms, first pause to resume | 20 | 0.852 / 1.093 | 1.109 / 1.390 | TachyonVM |
| 5 writes/ms, repeat pause to resume | 20 | 0.711 / 0.824 | 1.106 / 1.298 | TachyonVM |
| Max, first pause to resume | 20 | 0.974 / 1.210 | 1.263 / 1.758 | TachyonVM |
| Max, repeat pause to resume | 20 | 0.871 / 1.103 | 1.084 / 1.370 | TachyonVM |

## Executables and guest assets

| File | SHA-256 |
|---|---|
| tachyonvm-api | 35d24def22b27459019587f35365c51dbb1e54bec9affcab260cb84fecba9247 |
| tachyonvm-api-worker | 21285b4d327b2d2cb40714d5adc8e09b05d76fb44952f3668ce96fbfebe23eaa |
| bloodvm | 4e977448ddef67aebe19e31d3d6eb7988fe2cd1c0500cc960fad219b50395b0c |
| firecracker | 2f356bb4eeb6b2a2d7985825f68d88025a15d61b3018143c641c692de9da7c7a |
| Image | 9cb9fd35172f639bbdf0ccde6274e0a13175efb8278117fc5d1b0db1f039afef |
| restored.cpio | 49ab8d3fab3de6e3e34e778dc599686bc50ccb05cd46ce7442e2c710851e46cf |
| busy.cpio | 8a39fe071221d4984fdf7f0ebfd9856cda8ca71fa6f3e0d789017833da033eb7 |
