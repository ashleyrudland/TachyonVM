# Controlling TachyonVM with Firecracker clients

The [HTTP server](firecracker.py) accepts 36 operations on 25 paths in the [Firecracker v1.19 API](https://github.com/firecracker-microvm/firecracker/blob/v1.19.0/src/firecracker/swagger/firecracker.yaml). Each server manages one local VM. The Python 3.9+ standard library handles HTTP and validation. The [native C++ worker](../src/api_devices.cpp) handles guest memory, interrupts and device I/O. Linux builds it with FTLC. The Apple build links the monitor with Hypervisor.framework and uses FTLC for the snapshot store.

## Run an example

Run these commands from the repository root on Linux with KVM or on an Apple silicon Mac. The example uses the test kernel and initramfs downloaded by `make guest`. The guest accepts one-byte commands on the serial console. It does not provide a shell.

```sh
make api guest
set -eu
run_dir=$(mktemp -d /tmp/tachyon.XXXXXXXX)
sock="$run_dir/vm.sock"
assets=.assets
if [ "$(uname -s)" = Linux ]; then
    assets=".assets/linux/$(uname -m)"
fi

start_server() {
    python3 -B scripts/firecracker.py --id demo --api-sock "$sock" \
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

The final query should report `"state": "Paused"`. Set `resume_vm` to `true` on load to run immediately. The default holds the vCPU before its first guest instruction. A successful `InstanceStart` or load acknowledges the monitor operation. Use an application-level readiness check for the guest.

## Supported requests

| Method | Path | Behaviour |
| --- | --- | --- |
| GET | `/`, `/version` | Instance ID, state and the API version with a TachyonVM suffix |
| GET, PUT, PATCH | `/machine-config` | One vCPU and 64–512 MiB of base RAM, default 128 MiB. PUT replaces the configuration. PATCH changes supplied fields. |
| PUT | `/boot-source` | Kernel, optional initrd and optional kernel arguments. Leave room for root device and x86 MMIO parameters. |
| GET | `/vm/config` | VM configuration, including the original boot source after restore. Logger and metrics sinks are process-local. |
| PUT | `/actions` | `InstanceStart`, `FlushMetrics` or `SendCtrlAltDel`. The latter injects keyboard input on x86 and a GPIO power key on Arm. |
| PATCH | `/vm` | `Paused` or `Resumed` |
| PUT | `/snapshot/create` | Paused VM, `Full` snapshot, two distinct file paths |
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

## Configuring devices

Use PUT before `InstanceStart`. For example, create an empty disk in the private directory from the example above and add these calls before starting the VM. Use a separate run for snapshots.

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
- The base memory setting controls the RAM advertised to the guest. The worker still reserves a 512 MiB backing range. Memory hotplug adds up to 2 GiB with a default 2 MiB block and 128 MiB slot. The guest must bring the new memory online.
- On Linux, use a TAP already accessible to the monitor. The server does not configure host networking. Guest MMDS supports up to 32 connections and 256 cached V2 tokens per eligible interface, with a 16 KiB request header limit. Keep metadata and host sockets private.

## Compatibility limits

- The optional server and its separately built workers leave the native benchmark executables unchanged. The published timings use the native protocol. They do not measure Python startup, socket handling or HTTP-to-worker communication.
- A VM with optional virtio devices rejects snapshot creation. Saving queue state, tracking device writes and restoring external connections remain open work. The serial console and power input are included in supported snapshots.
- This board lacks multiple vCPUs, huge pages, custom CPU templates, PCI passthrough, enclaves and a jailer. Error text, metrics and some configuration details differ from Firecracker. BloodVM's extra snapshot preparation and working-set requests are unavailable.
- Snapshot files use TachyonVM’s own format. The memory file contains CPU, device and compressed RAM data. The JSON state file records the board, file length and a checksum of the first 64 KiB to catch accidental mismatches. Use both files from the same save on a compatible host and build. A pair of renames cannot be atomic across a crash. Use new paths to retain an earlier checkpoint.
- The server accepts dirty-tracking flags for client compatibility. Only self-contained Full saves are available. Diff, Uffd, SharedMemfd and device overrides are unsupported. The worker always syncs the native image. With `sync_snapshot_files: false`, the server skips the extra metadata and directory syncs.
- The private state file includes client-supplied boot paths and kernel arguments. Restore reports them without reopening the original images. Do not put secrets in the command line. Anyone with access to the API socket can control a VM and request file operations with your permissions. Use only trusted clients, guests, images and snapshots. The checksum does not authenticate an image.

## Tests

| Command | What it checks |
| --- | --- |
| `make api-test` | Python HTTP, configuration, rejection and snapshot tests without a hypervisor |
| `make api-unit-test` | FTLC C++ virtio rings, malformed descriptors, real files and local sockets without a hypervisor |
| `make api-guest-test` | [Linux guest](../tests/api_guest.py) serial replies, paused save, both restore modes and another save after guest writes |
| `make api-device-test` | Guest driver checks on KVM or Apple silicon. The test reports the devices supported by the kernel. |
| `make api-network-test TAP=tap0` | Linux only. Requires an isolated, accessible TAP already up with `192.0.2.1/24`. The test guest uses `192.0.2.2`. |
| `make api-compare` | Linux KVM only. Run [identical requests](../tests/api_compare.py) against Firecracker, BloodVM and TachyonVM. See the [recorded comparison](../results/linux/api.md). |
