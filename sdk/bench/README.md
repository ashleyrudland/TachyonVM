# Compare local sandbox operations

Run from the repository root on an idle Linux x86-64 KVM host with Python 3, Node.js 22+ on the host and a [built SDK](../README.md#run-the-examples).

The shell-only `--suite exec` runs on the base guest built by `make sdk`. The direct driver's `--suite linux` also checks file transfers, durable pause and resume, in-memory suspension and execution of a copied Bash script after restore. For `--suite node` and `--suite full`, build the optional JavaScript example with `make sdk-node-image`. These suites select the `node` guest automatically. Pass `--image NAME` to override the selection for any suite. Both `direct.mjs` and `compare.py` default to `full`. The first-call checker defaults to `exec`.

For Bloodbox comparisons, use a dedicated [Bloodbox server](https://github.com/tonychang04/bloodbox/blob/main/docs/DEPLOY.md) on loopback with its Firecracker backend, default image and snapshot support. Check that the server actually launches Firecracker before collecting samples. Keep the server’s API key in the `BLOODBOX_API_KEY` environment variable.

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

Build each revision separately and keep its [guest files](../README.md#run-the-examples) together for the whole run. Current x86-64 Linux SDK images use `build/sdk/x86_64/vmlinux-1` for one vCPU and `vmlinux` for larger guests. Both x86-64 guests boot `images/<name>/boot.cpio` with a read-only `runtime-<sha256>.ext4` selected by `images/<name>/runtime.sha256`. Keep that exact file for durable resume. The 16 MiB base filesystem supplies Linux utilities. The 128 MiB example filesystem also supplies Node.js.

Earlier SDK revisions bundled Node.js in their default guest and ignore the image option. For these checkouts, run only `make sdk`. The `sdkImage` field records the image requested from TachyonVM. It does not change the Bloodbox guest. Use `--image node` for shell tests against older revisions when you want the same guest workload on both sides.

For a first-call check, `first-start.py` runs the direct driver in a new Node.js process with an empty store for every sample. It alternates forced cold boots and default starts. Both must report `bootSource === "cold"`. With the default shell suite, `--limit-ms` checks the time from just before `Sandbox.start()` until the promise resolves. With `--suite node`, it checks the entire interval through the first JavaScript reply. In that suite the first and only command is `node -p '6*7'`. The driver rejects any result other than `42` followed by a newline, an empty error stream and a successful exit. Process launch, module imports and background template completion are outside the start timer. The host filesystem cache is left intact. Omit `--limit-ms` to record results without checking a threshold.

## Staging prebuilt guest images

`make sdk` already stages the read-only filesystems. When copying guest assets between machines, use the same 2 MiB write size on Linux. This can reduce page faults when executing programs from a read-only image. For example, with the other guest files in place and the transferred filesystem in a separate directory, run the following from the repository root. Set `image=node` for the optional example. Keep the destination on the same filesystem as the rest of the benchmark.

```sh
set -eu
image=base
store=build/sdk/x86_64
digest=$(cat "$store/images/$image/runtime.sha256")
file=runtime-$digest.ext4
stage=$(mktemp -d "$store/.stage.XXXXXXXX")
trap 'rm -f "$stage/medium" && rmdir "$stage"' EXIT
dd if="/path/to/transferred/$file" of="$stage/medium" bs=2M conv=fsync status=none
printf '%s  %s\n' "$digest" "$stage/medium" | sha256sum -c -
chmod 444 "$stage/medium"
ln "$stage/medium" "$store/$file"
```

The link step requires an empty destination. Use a fresh directory to avoid replacing the backing file of a live VM or checkpoint.

## Check the release against the previous build

The [512-byte write comparison](../../results/linux/write.md) pairs the native release with [df9178b](https://github.com/ashleyrudland/TachyonVM/commit/df9178b8c0bf3121a011362963133a6c2d6ee48c). Build both revisions on one host, use the same guest files, and set `PREVIOUS` to the baseline checkout. Run the following from the release checkout.

```sh
python3 -B sdk/bench/paired.py --previous "$PREVIOUS" --current . --recheck-writes --output writes.json
python3 -B sdk/bench/p95.py writes.json --intervals
python3 -B sdk/bench/paired.py --previous "$PREVIOUS" --current . --confirm-auto --output confirm.json
python3 -B sdk/bench/p95.py confirm.json --intervals
```

The write schedule includes all the series below. It runs four 160-pair cold base lifecycles with alternating starting order. It also repeats two automatic shell workloads in reverse order, using one controller for the base guest and fresh controllers for the Node example. Each entry in `repeated` represents one extra block. The checks include readback before and after durable restore. The two HTTP commands below provide the separate native lifecycle comparison.

The separate `--confirm-auto` run checks the two automatic workloads that showed a possible slowdown. Each of four blocks includes 160 base pairs and 100 fresh-controller pairs. The previous build starts the first and fourth blocks. The new build starts the second and third. Keep these results separate from the original sample.

## Compare both guest images

See the [paired image comparison](../../results/linux/sdk-images.md), [SDK samples](../../results/linux/sdk-images.json) and [HTTP samples](../../results/linux/api-images.json). Inspect the archived measurements without starting a VM.

```sh
python3 -B sdk/bench/p95.py results/linux/sdk-images.json --intervals
python3 -B sdk/bench/p95.py results/linux/api-images.json --intervals
```

Build both checkouts on the same host. Set `PREVIOUS` to the other checkout's path. Run from the newer checkout with an empty output directory.

```sh
python3 -B sdk/bench/paired.py --previous "$PREVIOUS" --current . --repeat-base-cold --output images.json
python3 -B sdk/bench/p95.py images.json --intervals
python3 -B tests/api_timing.py --baseline "$PREVIOUS" --pairs 100 --samples http.json
python3 -B "$PREVIOUS/tests/api_timing.py" --baseline . --pairs 100 --samples reversed.json
```

The [paired driver](paired.py) alternates revisions on each round. For each image it runs 160 pairs per mode using one controller, then 100 pairs per fresh-controller series. Each fresh trial launches a separate host process with an empty store. The timer starts at the SDK call. Every successful trial is retained, and a failed assertion stops the run. A partial file contains only completed series.

The series name gives the requested image, workload and boot mode. For example, `base-linux-template` runs the full Bash lifecycle from a boot template. `node-node-cold-fresh` measures JavaScript as the first command in a new controller and a new Linux VM. A baseline that predates image selection uses its bundled guest in every series.

The final comparison uses `--repeat-base-cold` to recheck file writes and durable resume. It runs another 160 pairs of the cold Linux base lifecycle with the starting order reversed. The `repeated` list identifies repeated series, whose arrays contain both runs in order.

The [earlier test of the new images](../../results/linux/sdk-images-before.json) exposed a delay on the first automatic start. To reproduce that schedule, replace `--repeat-base-cold` with `--repeat-startups`. This repeats the automatic Node shell series and all fresh-controller series with the starting order reversed.

SDK p95 uses the exclusive quantile estimator. The optional intervals resample paired rounds 4,000 times and report the middle 95% of p95 differences in milliseconds. Positive values mean the newer build was slower. These are pointwise intervals, so a large table can include chance differences. The HTTP driver uses nearest-rank p95 and one warmup pair per run. For the second run, swap the `previous` and `current` labels back before appending its samples to the first run.

## Fresh Linux boot through the first JavaScript reply

The [archived JavaScript comparison](../../results/linux/sdk-javascript.json) measured [65b023f](https://github.com/ashleyrudland/TachyonVM/commit/65b023fe70f36780cfed2f1897950f004ab80e04) against [22314b9](https://github.com/ashleyrudland/TachyonVM/commit/22314b962ff1e48fdeef885dd88cbbcf26e4bc84). Both revisions included Node in the guest. They ran on the same x86-64 KVM host as an unprivileged user with one guest vCPU, 512 MiB of RAM and networking disabled. The comparison includes all 160 paired trials for each configuration and all 100 fresh-controller trials per mode. The host file cache was left intact.

`startToNode` measures a single interval from just before `Sandbox.start()` through the first verified reply from `node -p '6*7'`. The cold series boots Linux for every sample and bypasses templates. The paired driver reuses the controller, alternates the revisions and deletes each VM. The separate `node-first` series starts a new controller with an empty store for every trial. The default mode can prepare a template in the background. Both modes verify a cold boot.

| First JavaScript reply | Trials | Median | p95 | Under 100 ms |
| --- | ---: | ---: | ---: | ---: |
| Baseline, cold boot | 160 | 104.21 ms | 115.05 ms | 10 |
| 65b023f, cold boot | 160 | 84.30 ms | 90.28 ms | 160 |
| 65b023f, fresh controller, cold boot | 100 | 90.39 ms | 97.63 ms | 97 |
| 65b023f, fresh controller, default start | 100 | 90.64 ms | 96.93 ms | 98 |

The four p95s that increased in the original comparison all fell in this run.

| Operation | Baseline p95 | 65b023f p95 |
| --- | ---: | ---: |
| Cold guest, shell arithmetic | 2.035 ms | 1.725 ms |
| Cold guest, first command after durable resume | 2.787 ms | 2.574 ms |
| Cold guest, first command after in-memory resume | 1.393 ms | 0.787 ms |
| Template guest, Node after shell commands | 59.699 ms | 48.698 ms |

Across the five paired series, 47 of 53 p95s were lower. Six were higher. Node after shell commands in a cold guest added 3.18 ms. Node after durable resume added 1.48 ms in the cold series and 2.97 ms in the template series. The external command added 0.14 ms in the cold series. In-memory pause added 0.003 ms after cold boot and 0.062 ms after a template start. These are observed differences on one host. Small changes can vary across runs.

Run `python3 -B sdk/bench/p95.py` to see all 53 paired p95s and both fresh-controller modes. A positive change means the operation took longer. Each row in the archive follows its series’ `metrics` array. Use `python3 -B linux/verify_results.py` to check the sample counts, timing boundaries and sub-100 ms JavaScript targets offline.

To repeat the comparison with the drivers in this checkout, set `PREVIOUS` to the built baseline checkout and `CURRENT` to the built 65b023f checkout. To benchmark today's optional Node example instead, run `make sdk sdk-node-image` and set `CURRENT=.`.

```sh
for mode in cold template; do
  node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current="$CURRENT" \
    --modes "$mode" --suite node --rounds 160 > "node-$mode.json"
  node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current="$CURRENT" \
    --modes "$mode" --suite full --rounds 160 > "$mode.json"
done
node sdk/bench/direct.mjs --sdk previous="$PREVIOUS" --sdk current="$CURRENT" \
  --modes auto --suite exec --image node --rounds 160 > auto.json
python3 sdk/bench/first-start.py --sdk "$CURRENT" --rounds 100 --suite node --limit-ms 100 > node-first.json
python3 sdk/bench/first-start.py --sdk "$CURRENT" --rounds 100 --image node --limit-ms 100 > first.json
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
