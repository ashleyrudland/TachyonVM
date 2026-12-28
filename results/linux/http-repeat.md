# Three-way HTTP benchmark on Linux KVM

TachyonVM against BloodVM and Firecracker — 10/10 complete p95 rows won, 0 incomplete.

All monitors used the same x86-64 Linux KVM host, tmpfs storage, one vCPU, 512 MiB and HTTP over Unix sockets. The controller and 256 monitor and worker processes ran without root or effective capabilities. The harness checked for disabled vm.unprivileged_userfaultfd and no access to /dev/userfaultfd.

Cells show the **upper median / nearest-rank p95 in milliseconds**. N is the number of attempts per monitor. A win requires a strictly lower unrounded p95 than every other monitor in that comparison. Incomplete rows, CPU time and the additional host pause window are unscored. Several measures share a trial, so these counts describe the rows in this run.

## Idle snapshots and fresh restores

Each monitor ran 4 idle rounds with 15 saves of each kind and as many fresh-process restores per round. The harness rotated the order. The load clock starts just before the queued serial ping and HTTP load request, sent immediately after connecting. Socket readiness means the client connected. The first guest reply clock stops once the client has both the HTTP 204 and the guest's serial reply. Launch rows include the entire interval from process creation. The three memory operations are timed individually, with 5 ms between guest commands.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| Fresh Full snapshot | 60 | 11.969 / 13.759 | 46.765 / 49.969 | 152.122 / 267.521 | TachyonVM |
| Overwrite Full snapshot | 60 | 14.918 / 16.169 | 30.120 / 32.600 | 90.175 / 96.487 | TachyonVM |
| API socket ready | 60 | 0.621 / 0.713 | 1.134 / 1.338 | 0.864 / 1.026 | TachyonVM |
| Load acknowledgement | 60 | 4.075 / 5.066 | 4.757 / 5.991 | 4.330 / 5.320 | TachyonVM |
| First guest reply | 60 | 13.927 / 15.195 | 19.148 / 20.961 | 19.454 / 21.916 | TachyonVM |
| Launch to load acknowledgement | 60 | 4.712 / 5.716 | 5.956 / 7.206 | 5.171 / 6.227 | TachyonVM |
| Launch to first guest reply | 60 | 14.541 / 15.818 | 20.274 / 22.053 | 20.401 / 22.810 | TachyonVM |
| 800 scattered accesses | 60 | 2.920 / 5.246 | 41.227 / 44.485 | 42.704 / 45.562 | TachyonVM |
| Write 16 MiB of used memory | 60 | 2.884 / 3.529 | 81.124 / 85.092 | 81.250 / 83.521 | TachyonVM |
| Write 256 MiB of free memory | 60 | 129.269 / 137.123 | 173.951 / 184.475 | 1461.662 / 1491.031 | TachyonVM |

## Process CPU

CPU milliseconds cover startup, the complete restore workload and shutdown, including reaped worker processes. They exclude the client.

| Measure | N | TachyonVM | BloodVM | Firecracker | Lowest p95 |
|---|---:|---:|---:|---:|---|
| Restore sequence CPU | 60 | 186.328 / 197.147 | 322.161 / 334.940 | 1631.851 / 1661.341 | TachyonVM |

## Executables and guest assets

| File | SHA-256 |
|---|---|
| tachyonvm-api | b1282a4e820948af58344313c3f909f03028dc3438e341ed7ae6031a6f10b18c |
| tachyonvm-api-worker | 21285b4d327b2d2cb40714d5adc8e09b05d76fb44952f3668ce96fbfebe23eaa |
| bloodvm | 4e977448ddef67aebe19e31d3d6eb7988fe2cd1c0500cc960fad219b50395b0c |
| firecracker | 2f356bb4eeb6b2a2d7985825f68d88025a15d61b3018143c641c692de9da7c7a |
| Image | 9cb9fd35172f639bbdf0ccde6274e0a13175efb8278117fc5d1b0db1f039afef |
| restored.cpio | 49ab8d3fab3de6e3e34e778dc599686bc50ccb05cd46ce7442e2c710851e46cf |
| busy.cpio | 8a39fe071221d4984fdf7f0ebfd9856cda8ca71fa6f3e0d789017833da033eb7 |
