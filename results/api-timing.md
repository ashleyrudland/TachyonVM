# Native HTTP API timing check

The C++ server and worker recorded lower medians and p95s on all 11 measures in 31 paired trials against the previous API at `198f75e`. The 256 MiB p95 difference is only 0.19 ms, small enough to treat as a tie. These are observations from one local run.

| Time in ms | Prior median | Current median | Prior p95 | Current p95 |
|---|---:|---:|---:|---:|
| API ready | 62.075 | 4.383 | 74.359 | 7.060 |
| Start to guest ready | 125.121 | 65.794 | 137.497 | 81.839 |
| Pause acknowledgement | 0.379 | 0.100 | 0.487 | 0.133 |
| Full snapshot | 14.500 | 13.764 | 18.997 | 15.105 |
| Resume acknowledgement | 0.197 | 0.066 | 0.256 | 0.108 |
| Load acknowledgement | 10.487 | 8.251 | 12.200 | 8.989 |
| First guest reply | 12.228 | 9.974 | 13.597 | 11.080 |
| Scattered access | 18.799 | 17.146 | 21.093 | 18.124 |
| 16 MiB write | 22.286 | 20.673 | 24.937 | 22.058 |
| 256 MiB write | 87.993 | 86.270 | 90.628 | 90.442 |
| CPU time | 363.693 | 227.366 | 391.837 | 242.878 |

## Method

The [harness](../tests/api_timing.py) ran the previous and current builds on the same Apple silicon host with Hypervisor.framework, one vCPU, 512 MiB, a serial guest and local files. It alternated which build ran first after a warm-up pair. All 31 measured pairs are in the [raw samples](api-timing.json). The p95 is the 30th of 31 sorted observations.

API readiness ends when the Unix socket accepts a connection. Guest readiness includes server startup. The pause, Full save and resume rows time individual HTTP requests. A fresh server loads each saved VM. The five rows from load acknowledgement through the 256 MiB write are cumulative from the load request. CPU time sums user and system time for the client and its reaped child processes over the complete trial.

Build both checkouts with `make api guest`, then run the following from the current checkout, substituting the path to the earlier one.

```sh
python3 -B tests/api_timing.py --baseline /path/to/previous --pairs 31 --samples build/api-timing.json
```

The previous release supported a single CPU and device-free saves, so the comparison uses that common workload. The new SMP and device cases have separate functional tests. This run does not measure physical KVM performance or compare the HTTP frontend against other monitors. The [Linux timing results](linux/summary.md) use the separate benchmark binary.
