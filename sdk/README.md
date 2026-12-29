# TachyonVM TypeScript SDK

Boot a Linux VM on your machine, run Bash and Node.js, move files and save a running session. Each running sandbox owns a TachyonVM process and has a persistent ID. The SDK uses a private Unix socket for VM control and the guest console for commands and file transfers. It needs no API key, SSH server or cloud service.

## Run the examples

Use Apple silicon with [Hypervisor.framework](../README.md#run-on-apple-silicon) or a [Linux KVM host](../linux/README.md) on x86-64 or ARM64. On Linux, run `make kvm-check` to verify access to `/dev/kvm`. Install the host build tools, Python 3, Node.js 22+, npm, curl and Docker. Start Docker before the first build.

On x86-64 Linux, install the kernel build dependencies too. On Debian or Ubuntu use `apt install build-essential bc bison flex libelf-dev libssl-dev xz-utils`. The first build compiles [two SDK kernels](guest/kernel.sh) from one checksum-pinned Linux source archive. Allow several minutes and several GiB of temporary build space. Set `KERNEL_JOBS` to limit build parallelism.

From the TachyonVM checkout, run any of these commands.

```sh
make sdk-prepare                         # Build the SDK and prepare a clean VM on this host
make sdk-demo                            # Start, copy, pause, resume and print 42
npm --prefix sdk run example:files       # Sort a host file in Linux and download the result
npm --prefix sdk run example:snapshot    # Restore a file's earlier contents in a fresh process
make sdk-test                            # Run unit tests and real VM tests
```

Run `make sdk` first if you skip the demo. The build downloads pinned tools, a Linux kernel, development dependencies, a Debian-based Node.js 22 image and Debian's static Bash package. Once built, the SDK runs offline without Docker or any npm runtime dependencies.

The SDK build writes the following files to `build/sdk/<arch>/`, where `<arch>` is `x86_64` or `aarch64`.

| File | Purpose |
| --- | --- |
| `vmlinux-1` | One-vCPU x86-64 guests skip multiprocessor setup with a single-CPU build of the same Linux source. |
| `vmlinux` | The [multiprocessor kernel](guest/kernel.config) supports 2–8 vCPUs and serves as the fallback for older x86-64 builds. ARM64 and custom launches keep the general-purpose kernel unless you supply your own. |
| `boot.cpio` | On x86-64 the 4.3 MiB initramfs contains the native agent, Bash, the dynamic loader and libc. On ARM64 the 13 MiB initramfs also holds the utilities and other libraries. |
| `node-<sha256>.ext4` | The [image builder](guest/build.sh) places Node.js in one contiguous, 2 MiB-aligned extent. Linux can map the executable on demand from the read-only 128 MiB image. On x86-64 it also supplies the command-line tools and secondary libraries. |
| `runtime.sha256` | Identifies the Node image for new stock guests. |
| `guest.cpio` | A self-contained initramfs for custom launches and compatibility with older builds. It includes Node.js. |

## Prepare a Linux worker

On a new worker, `await Sandbox.start()` returns once the stock guest's first Bash process is ready to accept a command. A separate clean VM boots in the background and saves a reusable template. You can immediately use or delete the first sandbox. Its files and commands never enter the template.

For a one-off job, use `await Sandbox.start({ bootMode: "cold" })` to skip both template lookup and preparation. For repeated jobs, `await Sandbox.prepare(options)` creates the template or waits for a matching build to finish. Use it before accepting requests if the first job must start from a template.

Build the guest on a Linux KVM worker and run `make sdk-prepare` as the account that will start VMs. Keep `TACHYONVM_HOME` on private local storage. Docker supplies the binaries at build time. A running sandbox needs only the built assets, Node.js and access to the host hypervisor. Keep the controller on the worker. Its control socket is local to that machine.

For a different configuration, call `Sandbox.prepare()` once at worker startup, before accepting jobs.

```ts
import { Sandbox } from "@tachyonvm/sdk";

const size = { vcpus: 2, memoryMiB: 512 };
await Sandbox.prepare(size);

const vm = await Sandbox.start({ ...size, bootMode: "template" });
try {
  console.log(vm.sandboxId, vm.bootSource);
  console.log((await vm.run("uname -sm")).stdout);
} finally {
  await vm.delete();
}
```

Each start gets a new ID, a private copy of guest state and fresh kernel randomness before the first command. Templates contain no tenant commands or files. The SDK checks the OS, architecture, kernel release, vCPU count, RAM size and local build inputs before reuse. Prepare again after updating the build. Never distribute a running tenant's checkpoint as a template. Keep the templates directory private and remove obsolete templates only when no workers are using them.

| `bootMode` | Behavior |
| --- | --- |
| `"auto"` (default) | Use a matching template if available. Otherwise boot fresh, including while another request is preparing it. A stock guest schedules background preparation on a cache miss. |
| `"template"` | Require a matching prepared template. The request fails if preparation has not finished. |
| `"cold"` | Boot Linux directly. Skip template lookup and creation. |

Concurrent requests for the same template share one build. Each controller runs at most one automatic builder at a time. Budget for one additional VM of the requested size and its checkpoint. Normal Node.js exit waits for the builder to finish. A failed background build emits a warning and leaves the caller's VM running. Call `await Sandbox.prepare(options)` to retry and see any error.

`vm.bootSource` reports `"template"`, `"cold"`, or `"snapshot"` for an explicit restore or resume. Only use trusted local images and checkpoints. Sandbox deletion leaves the shared, pristine boot template available.

## Use it from another project

In a Node.js ESM project with a sibling TachyonVM checkout, install the local package after running `make sdk` in the checkout.

```sh
npm install ../TachyonVM/sdk
```

```ts
import { Sandbox } from "@tachyonvm/sdk";

const vm = await Sandbox.start({ rootDir: "../TachyonVM", vcpus: 2, memoryMiB: 512 });
try {
  await vm.files.write("/tmp/input.txt", "hello from Linux\n");
  await vm.files.copy("/tmp/input.txt", "/tmp/copy.txt");
  await vm.pause();
  console.log(vm.state); // paused
  await vm.resume();

  const result = await vm.commands.run("tr a-z A-Z < copy.txt", { cwd: "/tmp" });
  if (result.exitCode !== 0) throw new Error(result.stderr);
  console.log(result.stdout); // HELLO FROM LINUX
  console.log((await vm.run("node -p '6 * 7'")).stdout); // 42
} finally {
  await vm.delete();
}
```

The package is local to this repository. `rootDir` points to a built checkout and defaults to the one containing the SDK. Relative host paths resolve from the calling process's working directory. The package alone has no hypervisor binaries or guest images.

## Keep a sandbox and resume it by ID

A running sandbox has **no idle deadline by default**. Save `vm.sandboxId` if you plan to come back. Either `pause()` or a graceful `stop()` writes its state to disk, releases the process and frees guest RAM. A later Node.js process on the same host can resume that ID. For a short interruption use `await vm.pause({ mode: "memory" })` and `await vm.resume()`. This keeps the same VM process and RAM allocated and requires the same live handle. The ordinary `pause()` includes saving a complete checkpoint and releasing the VM.

```ts
import { Sandbox } from "@tachyonvm/sdk";

const vm = await Sandbox.start({ timeoutMs: 60_000, cleanupOnTimeout: false });
console.log(vm.sandboxId);
await vm.run("echo saved > /tmp/message");
await vm.pause();
```

In a later script, pass the printed ID as a command-line argument.

```ts
import { Sandbox } from "@tachyonvm/sdk";

const vm = await Sandbox.resume(process.argv[2]);
try {
  console.log(await vm.files.read("/tmp/message")); // saved
} finally {
  await vm.delete(); // Permanently remove this sandbox when finished
}
```

- `timeoutMs` (or `timeout`) is the idle period in milliseconds. Set it to 0 or omit it on creation for no time limit. The clock starts once boot or resume is ready, stops while work is queued or in progress, and restarts when the final SDK operation finishes. A long command has its own separate deadline. Use foreground commands.
- With `cleanupOnTimeout: false` (the default), idle expiry saves a checkpoint and stops the VM. With `true`, expiry permanently deletes the sandbox, including its previous managed checkpoint. An explicit pause always retains state. A failed idle save leaves the live VM available when possible and reports `vm.lastTimeoutError`.
- `Sandbox.resume(id, { timeoutMs: 0, cleanupOnTimeout: false })` overrides the saved policy. A resume without overrides inherits the last saved settings. Only one process may own a running ID. Pause or stop it before another process resumes or deletes it.
- The default private store is `~/.tachyonvm/sandboxes`. Set `TACHYONVM_HOME` before use to move the store under another directory. Use the same location in both processes. Checkpoints include VM memory and can contain secrets. Keep the store outside source control.
- The controller process stays alive while the VM is running. Save with `pause()` or `stop()` before exiting. A process crash can lose changes since the latest checkpoint. There is no automatic expiry for saved sandboxes.

## Lifecycle and commands

| Call | Behavior |
| --- | --- |
| `await Sandbox.start(options)` | Boot and wait for the guest agent. `Sandbox.create(options)` and the exported `start(options)` do the same. |
| `await Sandbox.prepare(options)` | Wait until a clean template is available for this configuration. |
| `new Sandbox(options)` | Construct without booting. Call `await vm.start()` when ready. |
| `vm.run(command, options)` | Run a fresh Bash shell in Linux. `vm.commands.run()` is equivalent. |
| `vm.pause()`, `vm.resume()` | Save and release the VM, then restore it on the same handle. Commands and files reject while paused. |
| `Sandbox.resume(id, options?)` | Restore the saved sandbox in a new process, keeping the same ID. |
| `vm.snapshot(directory)` | Save a full checkpoint into a new private host directory, preserving the previous running or paused state. |
| `Sandbox.restore(directory, options?)` | Start a separate VM from a trusted SDK checkpoint and wait for a guest reply. |
| `vm.stop()` | Finish queued work, save the sandbox and shut down. Calling it during startup cancels the boot. |
| `vm.kill()` | Interrupt immediately. Only an earlier checkpoint can be recovered. |
| `vm.delete()`, `Sandbox.delete(id)` | Interrupt a local VM and permanently delete its managed state. Safe to call more than once. |
| `vm.state`, `vm.pid` | Inspect the lifecycle state and local API process ID. |

The default is 1 vCPU, 512 MiB of RAM and a 30-second startup deadline. Set `vcpus` (1–8), `memoryMiB` (64–512) and `bootTimeoutMs` (1–300000). Keep 512 MiB for the supplied image. The initramfs must fit into half of RAM and Linux still needs space to unpack and run it. Smaller configurations may need a smaller guest.

`memoryMiB` limits guest RAM. When sizing the host, also allow for the monitor, the separate read-only Node mapping and any temporary template builder. On x86-64 KVM, a restore with read-only persistent memory can back up to eight partly used regions with transparent huge pages. This can make up to 16 MiB more of the configured guest RAM resident. It never increases the guest RAM limit.

For a stock x86-64 cold boot the SDK passes the complete configuration to the bundled monitor at launch. The monitor validates the requested CPU and RAM limits and the one read-only runtime before starting the guest. The SDK waits for the guest agent to identify its architecture and unprivileged user. Custom boots and snapshot restores use the local HTTP API for setup. Rebuild the monitor and SDK together with `make sdk`.

Override `apiPath`, `kernelPath` or `initrdPath` only with trusted files that implement the same protocol. Any of these overrides disables automatic template use and the separate Node image. Use a self-contained initramfs for custom boots. The SDK defaults to `guest.cpio` for these launches and for older builds without `runtime.sha256`. Setting only `rootDir` still selects that checkout's stock images.

```ts
const result = await vm.run('printf "%s" "$MESSAGE"', {
  cwd: "/tmp",
  env: { MESSAGE: "a value with spaces" },
  timeoutMs: 2_000,
});
console.log(result.stdout, result.stderr, result.exitCode, result.signal);
```

Each command starts in `/tmp` by default. Guest files persist across commands. Shell variables and changes of working directory end with that shell. Pass values through `env` and quote their expansions in Bash. The agent does not inherit the host environment.

The native guest agent prepares a fresh, single-use Bash process for the next command. On x86 KVM it can start this shell while a long command runs. It sends the script through a pipe or a local socket pair. Bash closes the script descriptor before evaluating the command. Commands with custom environment variables or a different working directory launch a new shell with those settings. Node starts only when a command runs it.

- A nonzero exit is a result. A timeout sets `timedOut` and exit code 124. The default is 30 seconds and the maximum is 5 minutes. The agent terminates the shell process group at timeout or shell exit. Use foreground jobs.
- The combined stdout and stderr capture limit is 64 KiB. Check `truncated`. A request including the command, environment, working directory and framing must fit in 4096 bytes. For longer scripts use `files.write()` followed by `bash /tmp/script.sh`.
- Operations run in order per VM. A pause waits for earlier commands and transfers. Use `kill()` to interrupt work, including boot. Guest errors such as missing files reject with a `GuestError` and a `code`. A lost serial reply can stop the sandbox.
- Use `try/finally` to release resources. A forced host process kill such as SIGKILL can prevent cleanup.

## Files

Plain strings always name absolute Linux guest paths. Only an explicit `{ host: path }` requests a transfer across the VM boundary. The [files example](examples/files.ts) uses a temporary host directory.

```ts
await vm.files.mkdir("/tmp/work");
await vm.files.copy({ host: "./input.txt" }, "/tmp/work/input.txt");
await vm.files.copy("/tmp/work/input.txt", "/tmp/work/copy.txt");
const text = await vm.files.read("/tmp/work/copy.txt");
const bytes = await vm.files.read("/tmp/work/copy.txt", { format: "bytes" });
await vm.files.write("/tmp/work/data.bin", bytes);
await vm.files.copy("/tmp/work/data.bin", { host: "./new-output.bin" });
console.log(text, await vm.files.list("/tmp/work"), await vm.files.stat("/tmp/work/data.bin"));
await vm.files.remove("/tmp/work/data.bin");
```

Downloads create a new private host file and fail if it exists. Uploads read a regular host file. A guest write can replace an existing file. Create parent directories with `mkdir()` first. `remove()` accepts a file or empty directory. Transfers and SDK reads and writes are capped at 8 MiB each. The serial link is best for small files. Interrupted writes can leave a partial destination.

## Snapshots and isolation

See the [snapshot example](examples/snapshot.ts) for automatic cleanup. Use a new directory below an existing host directory. A snapshot includes RAM, guest files, process state and SDK metadata. Treat it as sensitive, keep it outside source control and restore only trusted checkpoints on the same platform, architecture and TachyonVM build. Keep the checkpoint available while using the restored VM. Deleting a sandbox leaves separately exported checkpoints on disk. Remove those exports yourself when finished.

**Keep the original Node image with your build.** Stock templates, durable pauses and exported snapshots record the image digest in `sdk.json` as `nodeImage`. The checkpoint does not copy the image. Resume and restore need the matching read-only `build/sdk/<arch>/node-<sha256>.ext4` under the selected `rootDir`. Keep older images as long as any saved VM uses them, even if a rebuild changes `runtime.sha256`. Back them up before cleaning the build directory.

The stock guest agent and commands run as UID/GID 65534 with no new privileges, a syscall filter, read-only procfs and a 32 MiB temporary filesystem at `/tmp`. The guest has no virtual NIC, vsock, mounted host folder, writable disk or metadata service. Guest init mounts the read-only runtime through virtio-pmem, then hides the staging directory and block device. Commands see `/usr/bin/node` on both architectures. The x86-64 guest also mounts the tools and libraries read-only under `/usr/bin` and `/lib/x86_64-linux-gnu`. A separate, syscall-restricted helper inside the VM reseeds the Linux kernel on restore. It adds no host privileges. A restored program may still retain its own userspace random state. The guest agent and shell share one trust boundary. This is a development tool for trusted workloads. It has no production jailer or independent isolation audit. See the [VM trust model](../scripts/firecracker.md#isolation-and-trust).

The [guest agent](guest/agent.h) and [SDK](src/protocol.ts) exchange bounded binary messages. The SDK also accepts the original JSON protocol for older guest images. On x86 KVM the agent can transfer batches through an emulated console port. It checks for queued input before sleeping on the serial port. When a shell is already available, the single-vCPU monitor can wait up to 250 µs for another request. This wait blocks on the control pipe and a pause can interrupt it. Other guest work can be delayed during the wait. Use the updated monitor for checkpoints saved in direct mode. Guest init grants access inside the VM and the agent revokes it in each child before executing Bash. This requires no host I/O privileges. Other guests use the serial port.

## Tests

`npm --prefix sdk test` type-checks the examples and runs unit and Unix-socket tests without a hypervisor. `npm --prefix sdk run test:vm` requires the native VM build and image. It exercises command output, timeouts, unprivileged execution, socket denial, file boundaries, template isolation, in-memory suspension, two-vCPU restore, resume across Node.js processes, timeout behavior and deletion against real guests.

See the [benchmark guide](bench/README.md) to compare fresh boots, prepared starts, command execution and durable pause and resume against another checkout or Bloodbox on the same host.
