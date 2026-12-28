# Firecracker API comparison

All three monitors booted Linux, paused, saved a Full snapshot, resumed and restored the guest in two fresh processes. Each guest acknowledged all seven serial checks. Both BloodVM and TachyonVM matched every Firecracker HTTP status in this sequence, including the two-vCPU configuration request.

| Monitor | HTTP status matches | Response body matches | Guest checks |
|---|---:|---:|---:|
| Firecracker 1.19.0 | Reference | Reference | 7/7 |
| BloodVM 0.1.0 | 41/41 | 36/41 | 7/7 |
| TachyonVM | 41/41 | 36/41 | 7/7 |

The five response body differences were all `GET /` requests. Each monitor identifies itself. All four `GET /vm/config` responses matched Firecracker, including both restore modes.

## Scope

The [Firecracker 1.19.0 specification](https://github.com/firecracker-microvm/firecracker/blob/v1.19.0/src/firecracker/swagger/firecracker.yaml) lists 45 operations on 28 paths. Counting each HTTP method and path once, [BloodVM's router](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/vmm/api/request.blood) and [TachyonVM](../../scripts/firecracker.md#supported-requests) cover the same 36 on 25 paths. This is a count of implemented entry points. The 41 requests below include repeated calls and expected errors. They sample behaviour and do not exercise every operation or setting.

- Both monitors omit GET and PUT for enclaves, PUT and DELETE for device passthrough, PUT for CPU configuration, PATCH for persistent memory, and DELETE for drives, network interfaces and persistent memory.
- The [API guide](../../scripts/firecracker.md#compatibility-limits) describes differences in settings and storage. The two Linux [snapshot extensions](../../scripts/firecracker.md#linux-snapshot-extensions) are tested separately and count toward neither the Firecracker total nor the 41 requests.
- Each monitor reloads its own files. Snapshot formats are private to each implementation. No cross-monitor restore was attempted.

## Reproduce

Run `make api-compare` on Linux with read and write access to KVM. The [comparison script](../../tests/api_compare.py) uses the [pinned monitors](../../linux/baselines.sh) and [guest assets](../../linux/assets.sh). Each monitor starts with a new temporary directory. The guest uses one vCPU and 512 MiB for the boot and restore cases. The config case starts a fresh server without booting it.

The recorded run used real KVM ioctls in a locally emulated Arm64 Linux host and the [FTLC server](api-server-builds.sha256) and [worker](api-builds.sha256). This is a functional test. The [performance results](summary.md) measure a separate native executable. The x86-64 worker was compiled but did not run a KVM guest in this check.

Bodies are compared as parsed JSON after sorting keys and replacing per-run and asset directory prefixes. Empty responses count as matches when both bodies are empty. Product names, versions and error strings are preserved. SOH denotes the serial acknowledgement byte from the Linux guest.

## Guest device checks

Separate guest tests on Apple Hypervisor.framework and locally emulated ARM64 Linux KVM verified 1–8 online vCPUs, work pinned to individual CPUs, coordinated pause, two restore modes and rejection of invalid topology. The two-vCPU device test followed three generations of saves and restores, verified hotplugged RAM contents and rejected truncated state and mismatched backing file sizes.

The guest exercised disk writes, live disk replacement and capacity changes, pmem, entropy, both directions of vsock, balloon changes, hinting, memory hotplug and power-key delivery. On Linux an isolated TAP also carried UDP traffic and MMDS V1 and V2 requests across restore. The guest observed metadata updates and a transmit rate-limit change.

Linux snapshot preparation retained the same inode through Diff completion. The [test](../../tests/api_precopy_guest.py) verified 16 MiB of changed guest pages, rejected substituted files and repeated completion, exported a working set and restored the finished snapshot both with and without the hint. The [security checks](../../tests/api_security.cpp) verified empty capabilities and on-thread syscall denials. A [sandboxed guest](../../tests/api_sandbox.py) booted, paused and saved while Landlock blocked outside reads, writes and symlink traversal. See the [test commands](../../scripts/firecracker.md#tests).

## Recorded requests

| Case | Request | Firecracker | BloodVM | TachyonVM | Bodies matching Firecracker |
|---|---|---:|---:|---:|---|
| boot | `GET /` | 200 | 200 | 200 | Neither |
| boot | `GET /version` | 200 | 200 | 200 | BloodVM, TachyonVM |
| boot | `GET /machine-config` | 200 | 200 | 200 | BloodVM, TachyonVM |
| boot | `PUT /machine-config` | 204 | 204 | 204 | BloodVM, TachyonVM |
| boot | `PATCH /machine-config` | 204 | 204 | 204 | BloodVM, TachyonVM |
| boot | `GET /machine-config` | 200 | 200 | 200 | BloodVM, TachyonVM |
| boot | `PUT /boot-source` | 204 | 204 | 204 | BloodVM, TachyonVM |
| boot | `GET /vm/config` | 200 | 200 | 200 | BloodVM, TachyonVM |
| boot | `PUT /actions` | 204 | 204 | 204 | BloodVM, TachyonVM |
| boot | `UART ready` | SOH | SOH | SOH | — |
| boot | `GET /` | 200 | 200 | 200 | Neither |
| boot | `UART p` | SOH | SOH | SOH | — |
| boot | `PATCH /vm` | 204 | 204 | 204 | BloodVM, TachyonVM |
| boot | `GET /` | 200 | 200 | 200 | Neither |
| boot | `PUT /snapshot/create` | 204 | 204 | 204 | BloodVM, TachyonVM |
| boot | `PATCH /vm` | 204 | 204 | 204 | BloodVM, TachyonVM |
| boot | `UART p` | SOH | SOH | SOH | — |
| paused | `PUT /snapshot/load` | 204 | 204 | 204 | BloodVM, TachyonVM |
| paused | `GET /` | 200 | 200 | 200 | Neither |
| paused | `GET /vm/config` | 200 | 200 | 200 | BloodVM, TachyonVM |
| paused | `PATCH /vm` | 204 | 204 | 204 | BloodVM, TachyonVM |
| paused | `UART p` | SOH | SOH | SOH | — |
| paused | `UART s` | SOH | SOH | SOH | — |
| resumed | `PUT /snapshot/load` | 204 | 204 | 204 | BloodVM, TachyonVM |
| resumed | `GET /` | 200 | 200 | 200 | Neither |
| resumed | `GET /vm/config` | 200 | 200 | 200 | BloodVM, TachyonVM |
| resumed | `UART p` | SOH | SOH | SOH | — |
| resumed | `UART s` | SOH | SOH | SOH | — |
| config | `PUT /machine-config` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `GET /machine-config` | 200 | 200 | 200 | BloodVM, TachyonVM |
| config | `PUT /machine-config` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /boot-source` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /drives/data` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /entropy` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /balloon` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `GET /balloon` | 200 | 200 | 200 | BloodVM, TachyonVM |
| config | `PUT /vsock` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /serial` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /logger` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /metrics` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PUT /mmds` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `PATCH /mmds` | 204 | 204 | 204 | BloodVM, TachyonVM |
| config | `GET /mmds` | 200 | 200 | 200 | BloodVM, TachyonVM |
| config | `GET /vm/config` | 200 | 200 | 200 | BloodVM, TachyonVM |
| config | `PUT /actions` | 400 | 400 | 400 | BloodVM, TachyonVM |
| config | `PUT /machine-config` | 400 | 400 | 400 | BloodVM, TachyonVM |
| config | `PATCH /vm` | 400 | 400 | 400 | BloodVM, TachyonVM |
| config | `PUT /snapshot/load` | 400 | 400 | 400 | BloodVM, TachyonVM |

- BloodVM matched Firecracker on 41/41 HTTP statuses and 36/41 bodies.
- TachyonVM matched Firecracker on 41/41 HTTP statuses and 36/41 bodies.
- All three monitors completed 7/7 guest checks.
