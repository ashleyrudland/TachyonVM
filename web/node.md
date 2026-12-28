# Run Node.js in a local TachyonVM

On an Apple silicon Mac, this boots a one-vCPU, 512 MiB ARM64 Linux guest using Hypervisor.framework. The C++ API controls its lifecycle over a private Unix socket. A Python client sends JavaScript to Node inside the guest over the virtual serial port. A successful response to `6 * 7` contains `"value": 42`.

## Try it

Install the [Mac build prerequisites](../README.md#apple-silicon-and-hypervisorframework). The first image build also uses Docker and the network to assemble the Ubuntu userspace. The guest runs offline. From the repository root, run the following commands.

```sh
make node-demo
python3 -B web/node_vm.py -e 'globalThis.x = 40' -e 'x + 2'
python3 -B web/node_vm.py -i
```

Use one line per request. The same process handles successive requests, so use `globalThis` to keep named values. The client waits for each result before sending another line. Results and console messages travel as JSON with a request ID. Use JSON-compatible values. Frames are limited to 4,096 bytes including framing. Direct writes to the serial port can break the protocol. EOF closes the guest. A command that exceeds the five-second client deadline ends the session.

To skip Linux and Node startup, save a guest that has accepted no commands. Use a new private directory for each snapshot. Restore it as often as needed.

```sh
python3 -B web/node_vm.py --save-ready build/node/my-template
python3 -B web/node_vm.py --restore build/node/my-template -e '6 * 7'
python3 -B web/node_vm.py --restore build/node/my-template -i
```

Use only trusted, same-build snapshots. Each new restore starts with the saved memory and an independent writable filesystem. Snapshots can duplicate secrets and random generator state. Keep them out of source control and avoid using clones to generate security credentials.

## Image formats and measured times

The ARM64 boot pair is an uncompressed Linux `Image` (17.59 MiB) and a Linux `newc` CPIO initramfs. The [image builder](node_image.py) selects Node, its required shared libraries and builtins, a [static init](node_init.c) and the [JS console](node_agent.js) from local inputs. There is no shell, package manager or disk. Use `--gzip` to boot the smaller compressed archive directly.

| Mode | Files needed | Median to first result | p95 to first result |
|---|---:|---:|---:|
| Ready Node snapshot | 135.47 MiB memory and state pair | 23.11 ms | 26.10 ms |
| Fresh process, plain CPIO | 90.05 MiB + kernel | 170.88 ms | 179.19 ms |
| Fresh process, gzip CPIO | 32.29 MiB + kernel | 368.48 ms | 383.92 ms |

The [benchmark](node_bench.py) ran `6 * 7` twice in each of 90 guests with Node v18.19.1. It rotated the three modes over 30 rounds. The clock starts immediately before launching the API process and stops after receiving and parsing the first guest result. All images were in the host file cache. Building the image and saving the ready snapshot are outside these timings. A second request on the plain CPIO guest took 2.30 ms at the median and 3.73 ms at p95, including both serial transfers.

The [raw results](../results/node.json) include each sample and SHA-256 digests. The benchmark verifies the two arithmetic results before inspecting each guest. The interactive client runs the isolation checks before accepting user code, so its launch-to-result number also includes the probes. Run `make node-bench` to repeat or `make node-test` to check communication, timeouts and independent restores.

## Isolation boundary

Only use trusted code. This demo has no network interface beyond Linux loopback, no host filesystem mount, no attached drive, no vsock and no metadata device. Node runs as UID/GID 65534 with no effective capabilities, no-new-privileges and a Linux seccomp filter that denies socket creation and connections. A private 16 MiB tmpfs provides scratch space. Node's 128 MiB old-space limit covers only part of its memory. See [VM resource limits](../scripts/firecracker.md#cpu-and-memory-limits).

The client checks the device configuration, guest mounts, routes, credentials, seccomp state, a host-only environment marker and the absence of a host file and the API socket. It requires both a loopback connection and a connection to a documentation-only IP address to fail with EPERM. The serial protocol is the intentional path to the host. These checks cover the configured interfaces. They provide no guarantee against a compromised guest kernel or a hypervisor defect. The Mac worker has no production host jail. The bundled runtime is for local measurement and should be updated before any deployment.
