# What background preparation costs

The [three-way benchmark](summary.md) starts the live stopwatch at the request, after a 200 ms settling period. The new monitor starts preparing at the guest ready signal. The previous executable began preparing on its first request. The difference matters for a short-lived guest or a host running many sandboxes.

## Cold boot and preparation

| Before any save request | Previous executable | Current executable |
| --- | ---: | ---: |
| Launch to ready (ms) | 1070.228 | 1060.551 |
| CPU time to ready (s) | 1.060 | 1.050 |
| CPU time in next 300 ms (s) | 0.300 | 0.480 |
| Resident memory after 300 ms (MiB) | 248.254 | 498.457 |
| Largest reported gap per window, median (ms) | Unreported | 1.452 |

The [preparation test](preparation.json) alternated binaries over three fresh starts each on the benchmark host, using the same maximum-write guest. It never requested a snapshot. The ready signal follows the initial 200 MiB fill. We sampled process CPU and RSS from Linux, including all monitor threads. CPU time includes guest execution. The extra resident memory was 250.2 MiB and the extra CPU time in the 300 ms window was 0.18 CPU seconds. RAM use can grow further if the guest touches more pages. A missing serial report cannot establish a zero pause.

## Including preparation in the first request

| Maximum writes (ms) | Background preparation | On demand |
| --- | ---: | ---: |
| First elapsed | 64.219 | 127.325 |
| Repeat elapsed | 79.074 | 78.703 |
| First guest pause | 1.137 | 1.234 |
| Repeat guest pause | 0.996 | 1.032 |

The largest maximum-write pause in this separate on-demand test was 1.639 ms. All 30 reported pauses are included.

The [on-demand test](on-demand.json) used the identical executable with `TACHYON_ON_DEMAND=1`. The guest kernel and initramfs hashes match the main run. The first request includes turning on KVM dirty logging, building the mirror, classifying memory and saving a full checkpoint. Repeat saves reuse the mirror. This separate test ran three fresh guests, nine repeats per guest, two full verification saves each and fresh-process restore probes. Its trials are excluded from the main comparison.

## Checking short pauses

| Zero writes, 100 µs probe | Prior | Current |
| --- | ---: | ---: |
| First pause (ms) | 7.786 | 0.327 |
| Repeat pause (ms) | 0.512 | 0.241 |
| Worst observed (ms) | 10.539 | 0.521 |
| Missing out of 30 | 0 | 0 |

The original guest only prints gaps of at least 500 µs. To investigate missing reports, [a separate diagnostic](gap-probe.json) changed just its reporting threshold to 100 µs in a temporary initramfs. Both TachyonVM executables used that same modified guest, rotating order across three rounds. Each performed three first saves and 27 repeats at zero writes. This auxiliary run cannot fill missing values in the [official results](results.json).

[Measurement scripts and commands](../../../linux/README.md#recheck-the-timings) · [Raw prior run](prior.json) · [Strict timing comparison](regression.md)

## Alternating the two builds

The [strict regression report](regression.md) compares the earlier executable run alone with the current executable in the rotating three-way benchmark. To check whether test order affected that comparison, a [separate experiment](paired.json) alternated both TachyonVM binaries for 55 restores each on the same VM. Each round used a new verified checkpoint from each binary. None of these trials enter the three-way comparison. Values are upper medians in milliseconds.

| Measure | Previous | Current | Change |
| --- | ---: | ---: | ---: |
| New snapshot | 16.308 | 16.438 | +0.79% |
| Overwrite | 19.443 | 19.337 | -0.55% |
| Load acknowledgement | 3.110 | 3.164 | +1.74% |
| Launch to acknowledgement | 4.031 | 3.861 | -4.22% |
| Load to guest reply | 14.307 | 14.189 | -0.83% |
| Launch to guest reply | 15.037 | 14.891 | -0.97% |
| Scattered accesses | 8.534 | 8.540 | +0.06% |
| Write 16 MiB | 2.847 | 2.715 | -4.61% |
| Write 256 MiB | 159.244 | 160.675 | +0.90% |

## Rechecking the first save at zero writes

The main comparison has only three first saves per write rate. This [separate check](paired-zero.json) used the original guest at zero writes, with nine new guests per executable. The order alternated between rounds. Each guest made a first save, nine repeats and two verification saves. A new process restored each last timed checkpoint and passed both clock probes. The results stay separate from the main comparison.

| Build | Median first save (ms) | First-save range (ms) | Median repeat (ms) |
| --- | ---: | ---: | ---: |
| Previous | 70.210 | 67.239–71.037 | 73.784 |
| Current | 46.344 | 45.743–48.775 | 63.093 |

## Rechecking load latency

This [separate run](load-tail.json) rotated four executables through 120 restores each. Four rounds used fresh checkpoint files and 30 fresh processes per executable per round. Each executable ran in each order position 30 times. All processes used ordinary KVM access. Each trial ended after the first guest reply and, for TachyonVM, a restore-mode check. The three subsequent memory commands are covered in the [complete suite](summary.md). No observations from this run were added to that suite.

The p95 is sample 114 of 120. All figures are milliseconds.

| Monitor | Acknowledgement median | Acknowledgement p95 | Launch to acknowledgement p95 | First reply median | First reply p95 |
| --- | ---: | ---: | ---: | ---: | ---: |
| TachyonVM | 2.956 | 3.830 | 4.532 | 13.560 | 14.567 |
| BloodVM | 4.558 | 5.579 | 6.756 | 17.073 | 18.293 |
| Firecracker | 4.074 | 5.296 | 6.304 | 17.386 | 18.585 |
| Previous TachyonVM | 2.924 | 5.345 | 6.074 | 13.472 | 14.688 |

[Earlier builds and their full results](../development/README.md)
