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
```

Use `--port` if Bloodbox listens on a port other than 8080. Add `--sdk baseline=/path/to/another/built/checkout` to either command to compare revisions. Each checkout needs its own built SDK, guest image, kernel and VMM. The HTTP driver can also run without `--bloodbox`. Its optional `--journal fresh.jsonl` records each completed trial.

## Reproduce the Bloodbox comparison

The [README tables](../../README.md#bloodbox-comparison) compare the SDK with the Blood and Rust implementations at [Bloodbox cce03df](https://github.com/tonychang04/bloodbox/tree/cce03df3bc5455a9139b6724f4747fe2320fb193). Both used Firecracker 1.19.0. Run the following two commands for each implementation, switching both the server and the guest agent between implementations. Use separate output directories for the two runs. The original runs also rotated in the previous TachyonVM build at [d86a81d](https://github.com/ashleyrudland/TachyonVM/commit/d86a81d234938a87a65cb24685795c68fe47ec74).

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
- `cold` starts a fresh guest. Host file caches may still be warm. `template` starts from a clean, previously prepared snapshot. Preparation is measured separately. Use `--modes cold` or `--modes template` for a single mode.
- The direct driver's `--modes auto` uses a new empty sandbox store for each trial. This measures the default first start, including the cost of saving the reusable template. For a one-off job, `bootMode: "cold"` skips that save.
- Each trial runs `echo hi` immediately after creation, repeats it, evaluates shell arithmetic and launches `uname`. The default suite also runs Node.js, verifies a binary file round trip in `/tmp` and checks durable pause and resume. Use `--suite exec` for the shorter sequence or `--bytes 1000000` to change the default 512-byte file size. The drivers delete the sandboxes and snapshots they create.
- `compare.py` uses the same Python client and a fresh authenticated loopback HTTP connection for every request. It measures through receipt and parsing of the reply. `adapter.mjs` is a local benchmark wrapper around the SDK. Bloodbox uses its own HTTP server, guest image, shell and storage path. These results compare complete local stacks. They do not isolate hypervisor performance or predict hosted service latency.
- `direct.mjs` measures SDK calls through promise resolution and adds guest file copy and in-memory pause and resume. Compare these samples only with other direct SDK runs.
- JSON includes raw samples, the median, Bloodbox’s exclusive percentile calculation (`p95`) and nearest rank (`p95Rank`). `first` covers the first command alone. `startToFirst` measures the complete interval from start through that command’s reply in each trial. Compare like percentiles and boot modes, and record build revisions and guest versions alongside each run.
- Use at least 30 measured trials per configuration for tail latency. With fewer than 19 observations, exclusive p95 can exceed the slowest measured sample. For quick checks, use the median and inspect the raw values.
