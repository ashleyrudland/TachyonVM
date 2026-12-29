# Compare local sandbox operations

Run from the repository root on an idle Linux x86-64 KVM host with Python 3, Node.js 22+ and a [built SDK](../README.md#run-the-examples). Use a dedicated [Bloodbox server](https://github.com/tonychang04/bloodbox/blob/main/docs/DEPLOY.md) on loopback with its Firecracker backend, default image and snapshot support. Check that the server actually launches Firecracker before collecting samples. Keep the server’s API key in the `BLOODBOX_API_KEY` environment variable.

For a fair storage comparison, set `TMPDIR` to a private, writable directory on the same filesystem as the server’s `BLOODBOX_DATA` directory. Use a separate directory for the benchmark. The SDK stores its templates and checkpoints there. Check that the filesystem and device match, and avoid comparing a RAM-backed directory against a disk.

```sh
export TMPDIR=/path/to/private-benchmark-directory
mkdir -p -m 700 "$TMPDIR"
df -T "$TMPDIR" "${BLOODBOX_DATA:-/var/lib/bloodbox}"

python3 sdk/bench/compare.py --sdk current=. --bloodbox --rounds 30 > http.json
node sdk/bench/direct.mjs --sdk current=. --rounds 30 > direct.json
node sdk/bench/direct.mjs --sdk current=. --modes auto --suite exec --rounds 30 > first-use.json
node sdk/bench/direct.mjs --sdk current=. --modes auto --suite node --rounds 50 > first-node.json
python3 sdk/bench/first-start.py --sdk . --rounds 100 --limit-ms 100 > first-start.json
python3 sdk/bench/first-start.py --sdk . --rounds 100 --suite node > first-js.json
```

Use `--port` if Bloodbox listens on a port other than 8080. Add `--sdk baseline=/path/to/another/built/checkout` to either command to compare revisions. Each checkout needs its own built SDK, guest image, kernel and VMM. The HTTP driver can also run without `--bloodbox`. Its optional `--journal fresh.jsonl` records each completed trial.

Build each revision with `make sdk` and keep its [guest files](../README.md#run-the-examples) together for the whole run. Current stock x86-64 Linux guests use `build/sdk/x86_64/vmlinux-1` for one vCPU and `vmlinux` for larger guests. Both use `boot.cpio` and the read-only runtime selected by `runtime.sha256`. Durable resume needs the original read-only `node-<sha256>.ext4`. Earlier revisions used a general-purpose kernel with a self-contained `guest.cpio`. Record which layout each revision uses when comparing boot and Node.js latency.

For a first-call check, `first-start.py` runs the direct driver in a new Node.js process with an empty store for every sample. It alternates forced cold boots and default starts. Both must report `bootSource === "cold"`. With the default shell suite, `--limit-ms` checks the time from just before `Sandbox.start()` until the promise resolves. With `--suite node`, it checks the entire interval through the first JavaScript reply. In that suite the first and only command is `node -p '6*7'`. The driver rejects any result other than `42` followed by a newline, an empty error stream and a successful exit. Process launch, module imports and background template completion are outside the start timer. The host filesystem cache is left intact. Omit `--limit-ms` to record results without checking a threshold.

## Fresh Linux boot through the first JavaScript reply

The [JavaScript comparison](../../results/linux/sdk-javascript.json) uses [22314b9](https://github.com/ashleyrudland/TachyonVM/commit/22314b962ff1e48fdeef885dd88cbbcf26e4bc84) as the baseline. Both revisions ran on the same x86-64 KVM host as an unprivileged user with one guest vCPU, 512 MiB of RAM and networking disabled. The comparison includes all 160 paired trials for each configuration and all 100 fresh-controller trials per mode. The host file cache was left intact.

`startToNode` measures a single interval from just before `Sandbox.start()` through the first verified reply from `node -p '6*7'`. The cold series boots Linux for every sample and bypasses templates. The paired driver reuses the controller, alternates the revisions and deletes each VM. The separate `node-first` series starts a new controller with an empty store for every trial. The default mode can prepare a template in the background. Both modes verify a cold boot.

| First JavaScript reply | Trials | Median | p95 | Under 100 ms |
| --- | ---: | ---: | ---: | ---: |
| Baseline, cold boot | 160 | 104.21 ms | 115.05 ms | 10 |
| Current, cold boot | 160 | 84.30 ms | 90.28 ms | 160 |
| Current, fresh controller, cold boot | 100 | 90.39 ms | 97.63 ms | 97 |
| Current, fresh controller, default start | 100 | 90.64 ms | 96.93 ms | 98 |

The four p95s that increased in the original comparison all fell in this run.

| Operation | Baseline p95 | Current p95 |
| --- | ---: | ---: |
| Cold guest, shell arithmetic | 2.035 ms | 1.725 ms |
| Cold guest, first command after durable resume | 2.787 ms | 2.574 ms |
| Cold guest, first command after in-memory resume | 1.393 ms | 0.787 ms |
| Template guest, Node after shell commands | 59.699 ms | 48.698 ms |

Across the five paired series, 47 of 53 p95s were lower. Six were higher. Node after shell commands in a cold guest added 3.18 ms. Node after durable resume added 1.48 ms in the cold series and 2.97 ms in the template series. The external command added 0.14 ms in the cold series. In-memory pause added 0.003 ms after cold boot and 0.062 ms after a template start. These are observed differences on one host. Small changes can vary across runs.

Run `python3 -B sdk/bench/p95.py` to see all 53 paired p95s and both fresh-controller modes. A positive change means the operation took longer. Each row in the archive follows its series’ `metrics` array. Use `python3 -B linux/verify_results.py` to check the sample counts, timing boundaries and sub-100 ms JavaScript targets offline.

To repeat the comparison, build both revisions, set `PREVIOUS` to the baseline checkout and run from the new checkout.

```sh
for mode in cold template; do
  node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current=. \
    --modes "$mode" --suite node --rounds 160 > "node-$mode.json"
  node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current=. \
    --modes "$mode" --suite full --rounds 160 > "$mode.json"
done
node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current=. \
  --modes auto --suite exec --rounds 160 > auto.json
python3 sdk/bench/first-start.py --sdk . --rounds 100 --suite node --limit-ms 100 > node-first.json
python3 sdk/bench/first-start.py --sdk . --rounds 100 --limit-ms 100 > first.json
```

## Reproduce the original SDK startup comparison

The [original Linux SDK samples](../../results/linux/sdk-start.json) compare [22314b9](https://github.com/ashleyrudland/TachyonVM/commit/22314b962ff1e48fdeef885dd88cbbcf26e4bc84) with [92b9161](https://github.com/ashleyrudland/TachyonVM/commit/92b91610317ba51a28d3bd6c965c76471ce0483b) on one x86-64 KVM host. Both ran as the same unprivileged user with one guest vCPU, 512 MiB of guest RAM and the same local filesystem. Build both checkouts first. Set `PREVIOUS` to the older checkout and run these commands from the newer one.

```sh
python3 sdk/bench/first-start.py --sdk . --rounds 100 > first.json
for mode in cold template auto; do
  suite=full
  if [ "$mode" = auto ]; then suite=exec; fi
  node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current=. \
    --modes "$mode" --suite "$suite" --rounds 60 > "$mode.json"
done
for mode in template cold; do
  node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current=. \
    --modes "$mode" --suite node --rounds 60 > "node-$mode.json"
done
```

In `series.first`, each row is the first call in a new controller running the current SDK. The other series reuse the controller and alternate which revision runs first. Each row follows the corresponding `metrics` array. All samples are included, rounded to the nearest nanosecond. Calculate p95 per column with `statistics.quantiles(values, n=20, method="exclusive")[18]` in Python. Run `python3 -B linux/verify_results.py` to check the archived samples and the startup target offline.

The host filesystem and its cache affect Node.js timings. The image builder writes the runtime in 2 MiB chunks so Linux can cache it in large pages where supported. Copying that image to a different filesystem or evicting those pages can change first-execution latency even when the file digest is identical.

## Reproduce the Bloodbox comparison

The [README tables](../../README.md#bloodbox-comparison) compare the SDK at [TachyonVM 92b9161](https://github.com/ashleyrudland/TachyonVM/commit/92b91610317ba51a28d3bd6c965c76471ce0483b) with the Blood and Rust implementations at [Bloodbox cce03df](https://github.com/tonychang04/bloodbox/tree/cce03df3bc5455a9139b6724f4747fe2320fb193). Both used Firecracker 1.19.0. Run the following two commands for each implementation, switching both the server and the guest agent between implementations. Use separate output directories for the two runs. The original runs also rotated in the previous TachyonVM build at [d86a81d](https://github.com/ashleyrudland/TachyonVM/commit/d86a81d234938a87a65cb24685795c68fe47ec74).

```sh
python3 sdk/bench/compare.py --bloodbox --sdk baseline=/path/to/previous --sdk tachyon=. \
  --suite exec --warmups 1 --rounds 30 > both-modes.json
python3 sdk/bench/compare.py --bloodbox --sdk baseline=/path/to/previous --sdk tachyon=. \
  --suite exec --warmups 1 --rounds 60 --modes template > prepared-only.json
```

The [published samples](../../results/linux/bloodbox.json) contain the paired products' measured requests in milliseconds. Each row follows the order in `metrics`. Each pair has 30 fresh trials and 90 prepared trials. The first 30 prepared trials and the 60 follow-up trials are pooled before computing percentiles. Each series excludes its warmup. `startToFirst` measures the elapsed time through the first successful reply in each trial. It includes any work the guest does to prepare the shell during startup.

Run `python3 -B scripts/rankings.py` to verify the tables offline against the published samples.

## What the samples mean

- Both drivers rotate the order of builds and boot modes each round. Defaults are one vCPU, 512 MiB of guest RAM, internet disabled and no discarded warmups. Use `--warmups N` to record warmups separately.
- `cold` boots Linux directly without loading or creating a template. Host file caches may still be warm. `template` starts from a clean, previously prepared snapshot. Preparation is measured separately. Use `--modes cold` or `--modes template` for a single mode.
- The direct driver's `--modes auto` measures the first default start in an empty store. On current builds, the SDK returns when the fresh guest is ready and saves the template from a separate clean VM in the background. The driver waits for preparation after the timed operations, before deleting that store. Background work can overlap those operations. Older builds that saved a template before returning include that work in `start`.
- The direct driver's `--suite node` runs `node -p '6*7'` as the first command and checks for `42`. It measures `start`, Node execution, the full interval from launch through the reply (`startToNode`) and deletion. Pair it with `--modes cold` to skip all template work.
- The default and `--suite exec` trials run `echo hi` immediately after creation, repeat it, evaluate shell arithmetic and launch `uname`. The default suite also runs Node.js, verifies a binary file round trip in `/tmp` and checks durable pause and resume. Use `--bytes 1000000` to change the default 512-byte file size. The drivers delete the sandboxes and snapshots they create.
- `compare.py` uses the same Python client and a fresh authenticated loopback HTTP connection for every request. It measures through receipt and parsing of the reply. `adapter.mjs` is a local benchmark wrapper around the SDK. Bloodbox uses its own HTTP server, guest image, shell and storage path. These results compare complete local stacks. They do not isolate hypervisor performance or predict hosted service latency.
- `direct.mjs` measures SDK calls through promise resolution and adds guest file copy and in-memory pause and resume. Compare these samples only with other direct SDK runs.
- JSON includes raw samples, the median, Bloodbox’s exclusive percentile calculation (`p95`) and nearest rank (`p95Rank`). `first` covers the first command alone. `startToFirst` measures the complete interval from start through that command’s reply in each trial. Compare like percentiles and boot modes, and record build revisions and guest versions alongside each run.
- Use at least 30 measured trials per configuration for tail latency. With fewer than 19 observations, exclusive p95 can exceed the slowest measured sample. For quick checks, use the median and inspect the raw values.
