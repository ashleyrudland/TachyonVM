# Three-way HTTP benchmark on Linux KVM

TachyonVM against BloodVM and Firecracker — 12/14 complete p95 rows won, 0 incomplete.

All monitors used the same x86-64 Linux KVM host, tmpfs storage, one vCPU, 512 MiB and HTTP over Unix sockets. The controller and 416 monitor and worker processes ran without root or effective capabilities. The harness checked for disabled vm.unprivileged_userfaultfd and no access to /dev/userfaultfd.

Cells show the **upper median / nearest-rank p95 in milliseconds**. N is the number of attempts per monitor. A win requires a strictly lower unrounded p95 than every other monitor in that comparison. Incomplete rows, CPU time and the additional host pause window are unscored. Several measures share a trial, so these counts describe the rows in this run.

## Idle snapshots and fresh restores

Each monitor ran 4 idle rounds with 15 saves of each kind and as many fresh-process restores per round. The harness rotated the order. The load clock starts just before the queued serial ping and HTTP load request, sent immediately after connecting. Socket readiness means the client connected. The first guest reply clock stops once the client has both the HTTP 204 and the guest's serial reply. Launch rows include the entire interval from process creation. The three memory operations are timed individually, with 5 ms between guest commands.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| Fresh Full snapshot | 60 | 18.308 / 20.844 | 57.167 / 63.382 | 202.469 / 339.353 | TachyonVM |
| Overwrite Full snapshot | 60 | 21.715 / 23.885 | 35.102 / 38.253 | 124.008 / 130.262 | TachyonVM |
| API socket ready | 60 | 0.727 / 0.846 | 1.333 / 1.476 | 1.097 / 1.315 | TachyonVM |
| Load acknowledgement | 60 | 5.262 / 6.329 | 5.349 / 6.928 | 4.597 / 5.523 | Firecracker |
| First guest reply | 60 | 17.708 / 19.653 | 19.485 / 21.482 | 19.511 / 21.193 | TachyonVM |
| Launch to load acknowledgement | 60 | 6.034 / 7.137 | 6.632 / 8.164 | 5.710 / 6.751 | Firecracker |
| Launch to first guest reply | 60 | 18.420 / 20.586 | 20.769 / 22.877 | 20.603 / 22.463 | TachyonVM |
| 800 scattered accesses | 60 | 5.582 / 6.860 | 40.358 / 42.099 | 41.442 / 43.726 | TachyonVM |
| Write 16 MiB of used memory | 60 | 2.804 / 3.057 | 80.231 / 83.134 | 80.915 / 84.082 | TachyonVM |
| Write 256 MiB of free memory | 60 | 158.323 / 169.756 | 200.306 / 211.555 | 1482.752 / 1511.202 | TachyonVM |

## Process CPU

CPU milliseconds cover startup, the complete restore workload and shutdown, including reaped worker processes. They exclude the client.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| Restore sequence CPU | 60 | 232.499 / 247.216 | 349.774 / 365.294 | 1664.958 / 1693.955 | TachyonVM |

## Busy guest with Full snapshots

Each write rate used 20 fresh guests per mode. The guest fills 200 MiB and writes within 64 MiB. Max means unlimited writes. First covers each guest’s first save. Repeat pools the next 1 per guest. Elapsed time runs from pause request to resume acknowledgement. The guest gap is the largest clock gap reported since the previous serial drain through 100 ms after resume. This can include removing a prior image, which is outside the elapsed timer. The guest reports only gaps of at least 0.500 ms. A shorter gap or lost serial report leaves a missing sample. The harness checks a restored guest separately after the timed saves.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| Max, first guest gap | 20 | 69.232 / 71.490 | 127.403 / 134.623 | 321.210 / 327.122 | TachyonVM |
| Max, first elapsed | 20 | 69.104 / 71.040 | 115.401 / 121.663 | 309.622 / 320.388 | TachyonVM |
| Max, repeat guest gap | 20 | 68.077 / 72.881 | 116.992 / 121.811 | 214.910 / 219.955 | TachyonVM |
| Max, repeat elapsed | 20 | 68.150 / 72.840 | 113.507 / 118.384 | 211.178 / 216.600 | TachyonVM |

## Executables and guest assets

| File | SHA-256 |
|---|---|
| tachyonvm-api | c1d4c493596dab8183acdacaa571ba3928c82e565f1ffaf9908a39b54f207b80 |
| tachyonvm-api-worker | 0f8995677349a31f3c90fde41f49f83459a546b902c1918d8355851ef6dabf29 |
| bloodvm | 4e977448ddef67aebe19e31d3d6eb7988fe2cd1c0500cc960fad219b50395b0c |
| firecracker | 2f356bb4eeb6b2a2d7985825f68d88025a15d61b3018143c641c692de9da7c7a |
| Image | 9cb9fd35172f639bbdf0ccde6274e0a13175efb8278117fc5d1b0db1f039afef |
| restored.cpio | 49ab8d3fab3de6e3e34e778dc599686bc50ccb05cd46ce7442e2c710851e46cf |
| busy.cpio | 8a39fe071221d4984fdf7f0ebfd9856cda8ca71fa6f3e0d789017833da033eb7 |
