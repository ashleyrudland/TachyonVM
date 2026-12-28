# Firecracker API comparison

All three monitors booted Linux, paused, saved a Full snapshot, resumed and restored the guest in two fresh processes. Each guest acknowledged all seven serial checks. The only HTTP status difference came from a request for two vCPUs. TachyonVM rejected it and kept its previous configuration.

| Monitor | HTTP status matches | Response body matches | Guest checks |
|---|---:|---:|---:|
| Firecracker 1.19.0 | Reference | Reference | 7/7 |
| BloodVM 0.1.0 | 41/41 | 36/41 | 7/7 |
| TachyonVM | 40/41 | 33/41 | 7/7 |

Six TachyonVM body differences identify the monitor or version. The other two are the two-vCPU rejection and the following configuration read. All four `GET /vm/config` responses matched Firecracker, including both restore modes.

## Scope

The [Firecracker 1.19.0 specification](https://github.com/firecracker-microvm/firecracker/blob/v1.19.0/src/firecracker/swagger/firecracker.yaml) lists 45 operations on 28 paths. Counting each HTTP method and path once, [BloodVM's router](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/vmm/api/request.blood) and [TachyonVM](../../scripts/firecracker.md#supported-requests) cover the same 36 on 25 paths. This is a count of implemented entry points. The 41 requests below include repeated calls and expected errors. They sample behaviour and do not exercise every operation or setting.

- Both monitors omit GET and PUT for enclaves, PUT and DELETE for device passthrough, PUT for CPU configuration, PATCH for persistent memory, and DELETE for drives, network interfaces and persistent memory.
- TachyonVM supports one vCPU and Full file snapshots without optional virtio devices. BloodVM also has nonstandard snapshot preparation and working-set endpoints. See the [remaining limits](../../scripts/firecracker.md#compatibility-limits).
- Each monitor reloads its own files. Snapshot formats are private to each implementation. No cross-monitor restore was attempted.

## Reproduce

Run `make api-compare` on Linux with read and write access to KVM. The [comparison script](../../tests/api_compare.py) uses the [pinned monitors](../../linux/baselines.sh) and [guest assets](../../linux/assets.sh). Each monitor starts with a new temporary directory. The guest uses one vCPU and 512 MiB for the boot and restore cases. The config case starts a fresh server without booting it.

The recorded run used real KVM ioctls in a locally emulated Arm64 Linux host and the [FTLC API worker](api-builds.sha256). This is a functional test. The [performance results](summary.md) measure a separate native executable. The x86-64 worker was compiled but did not run a KVM guest in this check.

Bodies are compared as parsed JSON after sorting keys and replacing per-run and asset directory prefixes. Empty responses count as matches when both bodies are empty. Product names, versions and error strings are preserved. SOH denotes the serial acknowledgement byte from the Linux guest.

## Guest device checks

Separate TachyonVM runs under Arm64 KVM and Apple Hypervisor.framework verified disk writes, live disk replacement and capacity changes, persistent memory, entropy, both directions of vsock, balloon changes, hinting, memory hotplug and power-key delivery after restore. Under Linux KVM an isolated TAP also carried UDP traffic and MMDS V1 and V2 requests. The guest observed metadata updates and a transmit rate-limit change. See the [test commands](../../scripts/firecracker.md#tests).

## Recorded requests

| Case | Request | Firecracker | BloodVM | TachyonVM | Bodies matching Firecracker |
|---|---|---:|---:|---:|---|
| boot | `GET /` | 200 | 200 | 200 | Neither |
| boot | `GET /version` | 200 | 200 | 200 | BloodVM |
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
| config | `PUT /machine-config` | 204 | 204 | 400 | BloodVM |
| config | `GET /machine-config` | 200 | 200 | 200 | BloodVM |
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
- TachyonVM matched Firecracker on 40/41 HTTP statuses and 33/41 bodies.
- All three monitors completed 7/7 guest checks.
