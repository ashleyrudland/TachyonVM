# Linux guest image comparison

The previous build was [65b023f](https://github.com/ashleyrudland/TachyonVM/commit/65b023fe70f36780cfed2f1897950f004ab80e04). Its default image bundled Node.js. The current build offers a Linux base image and a separate Node.js example. Both builds ran as an unprivileged user on the same x86-64 KVM host. Every guest used one vCPU and 512 MiB of RAM, with networking disabled.

The native KVM workers and standalone monitor binaries matched byte for byte. Both builds used the same kernels. The Node example retained the previous boot archive and read-only runtime contents. The new base image uses a separate 16 MiB read-only filesystem for the Linux tools. The self-contained initramfs remains available through `initrdPath`.

Timings are in milliseconds. Positive changes are slower. Differences are calculated before rounding.

Across the 134 SDK and 11 HTTP comparisons, 87 p95 values fell and 58 rose. One increase had a pointwise 95% interval entirely above zero. A 512-byte file write in a cold base guest rose from 0.832 to 0.877 ms, a change of +0.045 ms (interval +0.015 to +0.268 ms). The other three SDK file-write series were slightly faster. These intervals are exploratory across 145 comparisons.

## Starting from an empty store

Each pair started two fresh SDK controllers in alternating order. Each controller used a separate empty store. Both cold and automatic starts verified a fresh Linux boot. Automatic mode may prepare a template in a second VM in the background. The timer starts immediately before `Sandbox.start()`. It excludes host process launch and module imports. Each row uses 100 pairs.

| Operation | Previous p95 | Current p95 | Change |
| --- | ---: | ---: | ---: |
| Forced cold, base guest ready | 46.439 | 46.120 | -0.319 |
| Forced cold, first shell reply in the base guest | 48.490 | 48.276 | -0.214 |
| Forced cold, first JavaScript reply in the example guest | 91.977 | 91.620 | -0.358 |
| Automatic, base guest ready | 48.197 | 47.869 | -0.328 |
| Automatic, first shell reply in the base guest | 50.329 | 50.246 | -0.083 |
| Automatic, first JavaScript reply in the example guest | 95.814 | 94.259 | -1.555 |

## Reusing the SDK controller

Each series used 160 pairs, alternating the execution order. For the cold base guest we ran 160 additional pairs with the starting order reversed. Those rows pool all 320 pairs. The first JavaScript command is `node -p '6*7'`. The first shell command is `echo hi`. The lifecycle workload verifies guest files and executes a copied script after a durable resume. A durable pause saves a full checkpoint and releases the process. In-memory suspension keeps guest RAM allocated.

| Operation | Previous p95 | Current p95 | Change |
| --- | ---: | ---: | ---: |
| Cold, first JavaScript reply | 86.301 | 87.332 | +1.030 |
| Cold, base, first shell reply | 45.202 | 44.212 | -0.990 |
| Cold, base, 512-byte file write | 0.832 | 0.877 | +0.045 |
| Cold, base, durable pause | 78.686 | 76.100 | -2.586 |
| Cold, base, durable resume | 18.519 | 19.780 | +1.261 |
| Cold, base, resume through first reply | 20.133 | 21.541 | +1.408 |
| Cold, base, in-memory pause | 0.375 | 0.357 | -0.017 |
| Cold, base, in-memory resume | 0.289 | 0.287 | -0.002 |
| Cold, Node example, first shell reply | 45.005 | 44.605 | -0.400 |
| Cold, Node example, durable pause | 112.131 | 111.332 | -0.800 |
| Cold, Node example, durable resume | 17.645 | 17.849 | +0.204 |
| Cold, Node example, resume through first reply | 19.352 | 19.486 | +0.134 |
| Cold, Node example, in-memory pause | 0.378 | 0.403 | +0.025 |
| Cold, Node example, in-memory resume | 0.291 | 0.309 | +0.018 |
| Template, first JavaScript reply | 62.585 | 61.210 | -1.375 |
| Template, base, first shell reply | 20.268 | 18.080 | -2.188 |
| Template, base, durable pause | 94.586 | 82.996 | -11.589 |
| Template, base, durable resume | 17.974 | 18.500 | +0.526 |
| Template, base, resume through first reply | 19.086 | 19.523 | +0.437 |
| Template, base, in-memory pause | 0.351 | 0.327 | -0.024 |
| Template, base, in-memory resume | 0.331 | 0.306 | -0.025 |
| Template, Node example, first shell reply | 19.097 | 18.423 | -0.674 |
| Template, Node example, durable pause | 112.675 | 113.267 | +0.591 |
| Template, Node example, durable resume | 19.634 | 18.085 | -1.549 |
| Template, Node example, resume through first reply | 21.086 | 20.037 | -1.049 |
| Template, Node example, in-memory pause | 0.392 | 0.378 | -0.014 |
| Template, Node example, in-memory resume | 0.295 | 0.271 | -0.024 |

The cold base guest's durable resume was slower in the first run (17.914 to 20.558 ms) and faster in the repeat (19.924 to 19.407 ms). The pooled change was +1.261 ms, with a 95% interval from −0.373 to +3.434 ms. Time through the first reply after resume also changed direction. Its pooled change was +1.408 ms, with an interval from −0.776 to +3.849 ms.

## HTTP lifecycle

The HTTP comparison uses the general-purpose Linux kernel and the small serial test guest, independent of the managed SDK images. It includes two 100-pair runs. Each run alternates revisions and excludes one warmup pair. The second run reverses which revision goes first. The table pools all 200 measured pairs. Restore timings from load acknowledgement through the 256 MiB write are cumulative from the load request. CPU time includes the client and reaped monitor processes.

| Operation | Previous p95 | Current p95 | Change |
| --- | ---: | ---: | ---: |
| API ready | 1.354 | 1.339 | -0.015 |
| Start to guest ready | 553.745 | 553.398 | -0.347 |
| Pause acknowledgement | 0.335 | 0.329 | -0.006 |
| Full snapshot | 111.673 | 111.794 | +0.122 |
| Resume acknowledgement | 0.223 | 0.225 | +0.002 |
| Load acknowledgement | 5.487 | 5.060 | -0.427 |
| First guest reply | 15.755 | 15.433 | -0.322 |
| Scattered access | 27.484 | 27.805 | +0.321 |
| 16 MiB write | 30.133 | 30.715 | +0.581 |
| 256 MiB write | 185.207 | 185.851 | +0.644 |
| CPU time | 581.983 | 582.862 | +0.879 |

## Checks before the startup fix

The [first SDK comparison](sdk-images-before.json) showed a delay when a new controller started a sandbox with an empty store. It repeated when the order was reversed. On x86-64, the SDK now starts Linux immediately if there is no template directory and fingerprints the files while the guest boots. If a template directory exists it still checks for a matching template before launch. The tables above use a full rerun after that change.

We also reversed the order to recheck the external command (`uname -s`) and HTTP write results. The HTTP binaries did not change between SDK tests. The HTTP table above pools both runs.

| Operation | Previous p95 | Current p95 | Change |
| --- | ---: | ---: | ---: |
| 256 MiB write, first run | 183.936 | 186.598 | +2.661 |
| 256 MiB write, repeat | 186.487 | 184.838 | -1.650 |
| External command, first run | 3.073 | 3.214 | +0.140 |
| External command, repeat | 3.171 | 3.146 | -0.025 |
| Automatic start through JavaScript, fresh controller, first run | 92.580 | 95.899 | +3.319 |
| Automatic start through JavaScript, fresh controller, repeat | 93.895 | 97.220 | +3.325 |
| Automatic start through JavaScript, fresh controller, after fix | 95.814 | 94.259 | -1.555 |

## Reproduce and inspect

[SDK samples](sdk-images.json) · [HTTP samples](api-images.json) · [Run both comparisons](../../sdk/bench/README.md#compare-both-guest-images)

The SDK uses exclusive p95 and the HTTP comparison uses nearest rank. Inspect every timing, including slower results, with the following commands.

```sh
python3 -B linux/verify_results.py
python3 -B sdk/bench/p95.py results/linux/sdk-images.json --intervals
python3 -B sdk/bench/p95.py results/linux/api-images.json --intervals
```

The intervals estimate uncertainty in each change separately by resampling paired rounds. An interval that crosses zero leaves the direction uncertain. Across this many comparisons, some differences can appear by chance. A single host cannot establish performance on every machine.
