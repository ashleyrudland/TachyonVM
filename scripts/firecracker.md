# Controlling TachyonVM with Firecracker clients

The [native C++ HTTP server](../src/api/main.cpp) accepts 36 operations on 25 paths in the [Firecracker v1.19 API](https://github.com/firecracker-microvm/firecracker/blob/v1.19.0/src/firecracker/swagger/firecracker.yaml). Each server manages one local VM. FTLC compiles the HTTP and JSON implementation on both platforms. Python is used by the test harness only. The [native C++ worker](../src/api_devices.cpp) handles guest memory, interrupts and device I/O. Linux builds it with FTLC. The Apple build links the monitor with Hypervisor.framework and uses FTLC for the snapshot store.

## Install the native monitor

The [one-line installer](../README.md#install) downloads the matching [v0.1.0 release](https://github.com/ashleyrudland/TachyonVM/releases/tag/v0.1.0) and checks its SHA-256 against the digest in the script. Set `TACHYONVM_PREFIX` to an absolute path to change the default prefix of `$HOME/.local`. The launcher lives in `bin/tachyonvm` and the versioned executables live in `lib/tachyonvm` under that prefix. Add the bin directory to your PATH to use `tachyonvm` from any directory.

For manual installation, download the archive for your platform and `SHA256SUMS` into an empty directory. Select `linux-x86_64`, `linux-aarch64` or `darwin-arm64` below. Linux needs read/write access to `/dev/kvm`. The Apple silicon build requires macOS 15 or later and is ad hoc signed with the hypervisor entitlement. It is not notarized.

```sh
set -eu
platform=linux-x86_64
archive="tachyonvm-v0.1.0-$platform.tar.gz"
grep -F "  $archive" SHA256SUMS > selected.sha256
if command -v sha256sum >/dev/null; then
    sha256sum -c selected.sha256
else
    shasum -a 256 -c selected.sha256
fi
tar -xzf "$archive"
./tachyonvm-api --version
```

Keep `tachyonvm-api` and `tachyonvm-api-worker` together. The Mac archive also includes the required `rv-store-api` snapshot helper. The archives preserve executable permissions. The displayed version describes the Firecracker API target. The release ships the monitor only, so supply your own Linux kernel and guest filesystem.

## Boot your own Linux image

Use the [prebuilt monitor](../README.md#install) or run `make api` to build it from source. It needs no TypeScript SDK, JavaScript runtime or special guest agent. Save this configuration as `vm.json` and set the paths to your kernel and raw root filesystem.

```json
{
  "machine-config": { "vcpu_count": 1, "mem_size_mib": 512 },
  "boot-source": {
    "kernel_image_path": "/path/to/vmlinux",
    "boot_args": "console=ttyS0 reboot=k panic=1"
  },
  "drives": [{
    "drive_id": "root",
    "path_on_host": "/path/to/rootfs.ext4",
    "is_root_device": true,
    "is_read_only": true
  }]
}
```

Use an uncompressed x86-64 Linux ELF kernel or ARM64 Linux `Image` matching the host. The kernel needs virtio-mmio, virtio-blk and filesystem support to boot directly from the read-only disk. The monitor supplies `root=/dev/vda ro`. For an initramfs, add `"initrd_path": "/path/to/guest.cpio"` to `boot-source`. Omit `drives` if the initramfs provides the complete guest.

```sh
run_dir=$(mktemp -d)
api="$HOME/.local/bin/tachyonvm"
# For a source build, set api=build/linux/tachyonvm-api on Linux or api=build/tachyonvm-api on macOS.
"$api" --api-sock "$run_dir/vm.sock" --config-file vm.json
```

The guest's serial console uses standard input and output. Use the Unix socket for VM controls. What runs at startup and how it handles serial input are up to the guest.

## Run an example

Run these commands from the repository root on Linux with KVM or on an Apple silicon Mac. The example uses the test kernel and initramfs downloaded by `make guest`. The guest accepts one-byte commands on the serial console. It does not provide a shell.

```sh
make api guest
set -eu
run_dir=$(mktemp -d /tmp/tachyon.XXXXXXXX)
sock="$run_dir/vm.sock"
assets=.assets
api=build/tachyonvm-api
if [ "$(uname -s)" = Linux ]; then
    assets=".assets/linux/$(uname -m)"
    api=build/linux/tachyonvm-api
fi

start_server() {
    "$api" --id demo --api-sock "$sock" \
        </dev/null >"$run_dir/console" &
    server=$!
    until [ -S "$sock" ]; do
        kill -0 "$server" || return 1
        sleep 0.01
    done
}
stop_server() {
    kill "$server"
    wait "$server"
}
request() {
    curl --fail --silent --show-error --unix-socket "$sock" \
        -X "$1" -H 'Content-Type: application/json' "http://localhost$2" -d "$3"
}
start_server
trap 'kill "$server" 2>/dev/null || true' EXIT
request PUT /machine-config '{"vcpu_count":1,"mem_size_mib":512}'
request PUT /boot-source "{
    \"kernel_image_path\":\"$assets/Image\",
    \"initrd_path\":\"$assets/restored.cpio\",
    \"boot_args\":\"console=ttyS0 quiet reboot=k panic=1\"}"
request PUT /actions '{"action_type":"InstanceStart"}'
# This test init writes one byte when ready.
until [ -s "$run_dir/console" ]; do
    kill -0 "$server" || exit 1
    sleep 0.01
done
request PATCH /vm '{"state":"Paused"}'
request PUT /snapshot/create "{
    \"snapshot_type\":\"Full\",
    \"snapshot_path\":\"$run_dir/state\",
    \"mem_file_path\":\"$run_dir/ram\"}"
request PATCH /vm '{"state":"Resumed"}'
stop_server

start_server
request PUT /snapshot/load "{
    \"snapshot_path\":\"$run_dir/state\",
    \"mem_backend\":{\"backend_type\":\"File\",\"backend_path\":\"$run_dir/ram\"}}"
curl --silent --show-error --unix-socket "$sock" http://localhost/
request PATCH /vm '{"state":"Resumed"}'
stop_server
trap - EXIT
echo "Snapshot files are in $run_dir"
```

The final query should report `"state": "Paused"`. Set `resume_vm` to `true` on load to run immediately. The default holds every vCPU until resume. A successful `InstanceStart` or load acknowledges the monitor operation. Use an application-level readiness check for the guest.

## Supported requests

| Method | Path | Behaviour |
| --- | --- | --- |
| GET | `/`, `/version` | `/` identifies the instance, monitor and state. `/version` reports the Firecracker protocol version. |
| GET, PUT, PATCH | `/machine-config` | 1–8 vCPUs and 64–512 MiB of base RAM, default 128 MiB. PUT replaces the configuration. PATCH changes supplied fields. |
| PUT | `/boot-source` | Kernel, optional initrd and optional kernel arguments. Leave room for root device and x86 MMIO parameters. |
| GET | `/vm/config` | VM configuration, including the original boot source after restore. Logger and metrics sinks are process-local. |
| PUT | `/actions` | `InstanceStart`, `FlushMetrics` or `SendCtrlAltDel`. The latter injects keyboard input on x86 and a GPIO power key on Arm. |
| PATCH | `/vm` | `Paused` or `Resumed` |
| PUT | `/snapshot/create` | Paused VM, two distinct file paths. Use `Full` or a prepared `Diff` on Linux. |
| PUT | `/snapshot/load` | Fresh instance, `File` memory backend or legacy `mem_file_path`, optional `resume_vm` |
| PUT | `/serial` | Redirect guest output via `serial_out_path` before boot. Input comes from standard input. |
| PUT | `/logger`, `/metrics` | API request logs and explicit metrics flushes with TachyonVM request and error counts |
| GET, PUT, PATCH | `/mmds` | Metadata store with JSON Merge Patch, up to 50 KiB of compact UTF-8 JSON |
| PUT | `/mmds/config` | Select guest interfaces, V1 or token-based V2, link-local IPv4 address and host read policy |
| PUT, PATCH | `/drives/{drive_id}` | Synchronous block I/O. Replace a running drive's backing file or update its rate limits. |
| PUT | `/pmem/{id}` | File-backed persistent memory, read-only or writable, with guest flushes |
| PUT | `/entropy` | Host randomness with optional bandwidth and operation limits |
| PUT | `/vsock` | Bidirectional stream connections over a local Unix socket |
| PUT, PATCH | `/network-interfaces/{iface_id}` | Linux TAP, guest MAC, MTU and runtime receive and transmit rate limits |
| GET, PUT, PATCH | `/balloon` | Configure and resize the balloon |
| GET, PATCH | `/balloon/statistics` | Read guest statistics and change an enabled polling interval |
| PATCH | `/balloon/hinting/start`, `/balloon/hinting/stop` | Start or stop free-page hinting |
| GET | `/balloon/hinting/status` | Host command and the guest command when available |
| GET, PUT, PATCH | `/hotplug/memory` | Configure virtio-mem, change requested memory and read the guest's plugged size |

Clients can reuse an HTTP/1.1 connection. Send JSON with a Content-Length of at most 51,200 bytes. Successful reads return 200 and JSON. Successful changes return 204. Invalid requests return a JSON object with a `fault_message`. Use `--config-file` with `boot-source` and optional `machine-config` to start a configured VM at launch. The server also accepts `--log-path`, `--level`, `--show-level`, `--show-log-origin` and `--metrics-path`.

## CPU and memory limits

Set `vcpu_count` and `mem_size_mib` with `PUT /machine-config` before starting the VM. The default is one vCPU and 128 MiB. The [API validator](../src/api/checkpoint.hpp) accepts 1–8 vCPUs and 64–512 MiB of base memory. An invalid update returns HTTP 400 and leaves the previous settings intact. Changing the base configuration after boot also returns HTTP 400. Restoring a snapshot uses its saved configuration.

- Linux schedules runnable threads across the configured vCPUs. Saturation makes work wait for CPU time. The count sets parallelism, without reserving physical cores or limiting the CPU time of host helpers.
- The [Apple hypervisor](../src/hvf.cpp), [x86 KVM](../linux/kvm.cpp) and [ARM KVM](../linux/arm.cpp) map the configured base RAM. Linux reserves some RAM for itself. Applications may see failed allocations or the guest kernel may kill a process under memory pressure. Critical task failures can stop the guest.
- Optional [memory hotplug](../src/api/devices.hpp) adds a separately configured region of up to 2,048 MiB. The guest needs a supported driver and must bring the requested memory online. Leave this device out when base RAM should be the only system RAM.
- Budget host resources separately. The monitor has a fixed-capacity backing region, snapshot buffers and worker processes. Guest limits do not put a hard ceiling on the host's total resident memory or CPU use. On Apple silicon, `make api-memory-test` checks the actual boundary of the base RAM mapping.

## Configuring devices

Use PUT before `InstanceStart`. For example, create an empty disk in the private directory from the example above and add these calls before starting the VM. The same VM can be paused and snapshotted with these devices attached.

```sh
dd if=/dev/zero of="$run_dir/data" bs=1048576 count=8
request PUT /drives/data "{
    \"drive_id\":\"data\",\"path_on_host\":\"$run_dir/data\",
    \"is_root_device\":false,\"is_read_only\":false,\"cache_type\":\"Writeback\"}"
request PUT /entropy '{}'
request PUT /balloon '{"amount_mib":0,"deflate_on_oom":true,"stats_polling_interval_s":1}'
```

The guest needs the corresponding virtio-mmio drivers. After boot, send `request PATCH /balloon '{"amount_mib":16}'` and read `/balloon/statistics` to see whether the guest has reached the target. The [device test](../tests/api_devices_guest.py) shows both directions of vsock, a running disk replacement and live memory changes.

- Use at most 16 optional devices. Block devices require regular files in 512-byte multiples. The worker supports a single queue, 512-byte sectors, `Unsafe` or `Writeback` caching, and no discard. Persistent memory requires 2 MiB multiples up to 2 GiB per file.
- A root disk or root pmem device can supply the filesystem instead of an initrd. Include the filesystem and device drivers in the kernel when booting without an initrd.
- The x86 API exposes secondary CPUs and virtio devices through ACPI. With `acpi=off`, Linux needs legacy MP parsing and virtio-mmio command-line support. The base memory setting controls the RAM advertised to the guest. The worker still reserves a 512 MiB backing range. Memory hotplug adds up to 2 GiB with a default 2 MiB block and 128 MiB slot. The guest must bring the new memory online.
- On Linux, use a TAP already accessible to the monitor. The server does not configure host networking. Guest MMDS supports up to 32 connections and 256 cached V2 tokens per eligible interface, with a 16 KiB request header limit. Keep metadata and host sockets private.

## Snapshots and attached devices

Pause the VM before saving. The worker stops every vCPU, completes pending I/O, flushes storage and records queue positions, interrupts, device configuration and hotplugged memory. Both files of a Full save are needed. The memory image holds CPU state and base RAM. The state file includes a versioned JSON board description, an exact copy of up to 64 KiB from the image prefix to detect mismatched pairs, and binary device state. The prefix check cannot authenticate a snapshot or detect arbitrary payload corruption.

- Keep the external disk and pmem files consistent with the snapshot. Copy them while the VM is paused if you intend to resume the source. Loading validates capacities. A file with the right size can still have the wrong contents.
- On load, `drive_overrides` accepts an array of objects with `drive_id` and `path_on_host`. For `pmem_overrides` use `id` and `path_on_host`. For `network_overrides` use `iface_id` and `host_dev_name`. Set `vsock_override` to an object containing `uds_path`.
- Existing vsock streams, TAP descriptors, MMDS values and tokens are not transferred. Reconnect clients and supply metadata again. The guest's memory can contain credentials and other sensitive data. Keep snapshots private.
- Use fresh output paths. Full saves stage both files and roll back a failed second rename, but a crash between renames can still split the pair. The worker always syncs its memory image. With `sync_snapshot_files` false, the controller skips extra metadata and directory syncs.

### Linux snapshot extensions

The Linux API also accepts [BloodVM's two extra requests](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/docs/architecture.md). These are outside the Firecracker operation count.

1. Set `track_dirty_pages` to true before boot or on load. While the guest runs, send `PUT /snapshot/prepare` with `{"mem_file_path":"ram"}`. Use a fresh regular-file path. The initial copy runs alongside the guest. This file is incomplete until the next step. Keep it private and leave its contents and metadata untouched until completion. The worker checks the inode, size and header. An mtime change forces a full comparison on the fast path, but timestamps cannot detect every external edit.
2. Pause, then send `PUT /snapshot/create` with `{"snapshot_type":"Diff","mem_file_path":"ram","snapshot_path":"state"}`. The worker requires the prepared inode. On x86-64 without optional devices, KVM dirty logging tracks changes during the running copy. The worker copies dirty pages again before pausing, then writes the last changes and CPU state while stopped. On ARM64, with attached devices, or when the fast path is unavailable, it compares stopped RAM in 128 KiB blocks to include device writes. Both paths produce a standalone snapshot. The sparse, fixed-offset memory file reserves a 512 MiB logical RAM range. A prepared image can be completed once. Copy any disks before resuming.
3. After a restore, send `PUT /snapshot/working-set` with `{"path":"pages"}` to a new path. Supply `"working_set_path":"pages"` in a future load to prefault those ranges. This optional profile records the host memory footprint, which may include decoded and huge pages the guest never touched. A nonempty valid profile waits for RAM reconstruction. Missing or malformed hints are ignored.

## Isolation and trust

Run under an unprivileged user with access to KVM on Linux. Give each VM a private directory and restrict access to its Unix socket. Anyone who can reach the API can control the guest and request host file operations. Use trusted clients, guest images and checkpoints. Avoid putting secrets in boot arguments, which are stored in snapshot metadata.

Linux API workers drop capabilities, disable core dumps, set `no_new_privs` and install a [seccomp filter](https://docs.kernel.org/userspace-api/seccomp_filter.html) across worker threads before guest execution. The filter blocks launching programs, creating Internet sockets and signalling other processes. Workers still need system calls for KVM, local sockets, guest memory and file I/O.

For additional Linux filesystem restrictions, start the server with `--sandbox-dir "$run_dir"`. Use a directory owned by the launching user with mode 0700. Put the API socket, configuration, guest images, disks, logs and checkpoints inside it. The server fails closed if [Landlock](https://docs.kernel.org/userspace-api/landlock.html) ABI 3 or newer is unavailable. The policy permits the worker executable and specific device files. It does not hide file metadata, confine all Unix socket connections or revoke inherited descriptors.

There is no production jailer, namespace setup or tenant resource management. The macOS build uses Hypervisor.framework and has no Linux worker filters. Neither build has been independently audited for hostile multi-tenancy.

## Compatibility limits

- The 36 implemented Firecracker operations cover a subset of each API's settings. Huge pages, SMT, custom CPU templates, PCI passthrough, enclaves, shared memory and userfaultfd backends are unsupported. Error strings and metrics can differ.
- Use version 2 checkpoint pairs from the same TachyonVM build and architecture. The older Python frontend's files, Firecracker snapshots and BloodVM snapshots are incompatible. Differential saves require the Linux preparation step above.
- The [x86 HTTP comparison](../results/linux/http.md) uses the same HTTP requests for all monitors. The [Apple silicon timing check](../results/api-timing.md) compares the C++ and Python frontends. The [older Linux tables](../results/linux/summary.md) measure the separate native control protocol.

## Tests

| Command | What it checks |
| --- | --- |
| `make api-test` | Native HTTP, configuration, rejection and snapshot tests without a hypervisor |
| `make api-unit-test` | FTLC C++ virtio rings, malformed descriptors, real files and local sockets without a hypervisor |
| `make api-guest-test` | [Linux guest](../tests/api_guest.py) serial replies, paused save, both restore modes and another save after guest writes |
| `make api-smp-test` | Pinned guest computation, coordinated pause, two restores and topology rejection at 2 and 8 vCPUs |
| `make api-device-test` | Guest driver checks and three generations of two-vCPU snapshots with devices and hotplugged memory |
| `make api-prepare-unit-test` | Linux file identity, failed completion, exact RAM and CPU round trips without a hypervisor |
| `make api-precopy-test` | Linux KVM pre-copy, 16 MiB of later writes, prepared Diff, working-set export and fresh restores |
| `make api-security-test` | Linux seccomp denials, capability removal and Landlock with a real two-vCPU guest |
| `make api-network-test TAP=tap0` | Linux only. Requires an isolated, accessible TAP already up with `192.0.2.1/24`. The test guest uses `192.0.2.2`. |
| `make api-compare` | Linux KVM only. Run [identical requests](../tests/api_compare.py) against Firecracker, BloodVM and TachyonVM. See the [recorded comparison](../results/linux/api.md). |
