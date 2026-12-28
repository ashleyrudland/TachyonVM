# Controlling TachyonVM with Firecracker clients

The [HTTP server](firecracker.py) accepts the [Firecracker v1.19 lifecycle requests](https://github.com/firecracker-microvm/firecracker/blob/v1.19.0/src/firecracker/swagger/firecracker.yaml) listed below. Each server manages one local VM. Use Python 3.9 or newer and the same host permissions as the native C++ monitor. The API has no third-party Python dependencies.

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
| GET, PUT, PATCH | `/machine-config` | One vCPU and 512 MiB. PUT replaces the configuration. PATCH changes only supplied fields. |
| PUT | `/boot-source` | Kernel and initrd paths, optional kernel arguments of at most 2,047 UTF-8 bytes |
| GET | `/vm/config` | Current configuration. A restored VM has no boot source. |
| PUT | `/actions` | `InstanceStart` or `FlushMetrics` |
| PATCH | `/vm` | `Paused` or `Resumed` |
| PUT | `/snapshot/create` | Paused VM, `Full` snapshot, two distinct file paths |
| PUT | `/snapshot/load` | Fresh instance, `File` memory backend or legacy `mem_file_path`, optional `resume_vm` |
| PUT | `/serial` | Redirect guest output via `serial_out_path` before boot. Input comes from standard input. |
| PUT | `/logger`, `/metrics` | API request logs and explicit metrics flushes with TachyonVM request and error counts |
| GET, PUT, PATCH | `/mmds` | Host-side metadata store with JSON Merge Patch. There is no guest network endpoint. |

Clients can reuse an HTTP/1.1 connection. Send JSON with a Content-Length of at most 51,200 bytes. Successful reads return 200 and JSON. Successful changes return 204. Invalid requests return a JSON object with a `fault_message`. Use `--config-file` with `boot-source` and optional `machine-config` to start a configured VM at launch. The server also accepts `--log-path`, `--level`, `--show-level`, `--show-log-origin` and `--metrics-path`.

## Compatibility limits

- The optional server and its separately built workers leave the native benchmark executables unchanged. The published timings use the native protocol. They do not measure Python startup, socket handling or HTTP-to-worker communication.
- This board requires an initramfs and a serial console. It has no virtio drives, TAP interfaces, vsock, balloon, hotplug, custom CPU templates, guest MMDS, PCI or jailer. Unsupported device requests fail.
- Snapshot files use TachyonVM’s own format. The memory file contains CPU, device and compressed RAM data. The JSON state file records the board, file length and a checksum of the first 64 KiB to catch accidental mismatches. Use both files from the same save on a compatible host and build. A pair of renames cannot be atomic across a crash. Use new paths to retain an earlier checkpoint.
- The server accepts dirty-tracking flags for client compatibility. Only self-contained Full saves are available. Diff, Uffd, SharedMemfd and device overrides are unsupported. The worker always syncs the native image. With `sync_snapshot_files: false`, the server skips the extra metadata and directory syncs.
- Run with a private socket directory. Anyone with access to the socket can control a VM and request file operations with your permissions. Use only trusted clients, kernels, initramfs images and snapshots. The checksum does not authenticate an image.

## Tests

`make api-test` exercises the HTTP and snapshot contracts without a hypervisor. `make api-guest-test` runs the [real guest test](../tests/api_guest.py) using the comparison suite’s HTTP requests. It verifies serial replies, a paused save, both restore modes and a second save after guest writes.
