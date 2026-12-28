# First serial byte

Run `make startup` from the repository root. Set `STARTUP_RUNS=60` to change the default of 40 paired trials per metric. The command writes `build/startup.json`. The recorded run is in [results/startup.json](../results/startup.json).

The [upstream startup benchmark](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/bench.sh) times a tiny bare-metal ARM64 program padded with random bytes to 36 MiB. Both monitors use the same file, one vCPU and 128 MiB of RAM. The program writes byte 1 to the 16550 UART at `0x40002000` and spins. It never boots Linux or reads the random padding.

The C++23 controller, compiled with FTLC, forks a fresh process for each trial. It configures both monitors over a Unix socket, checks the HTTP 204 replies and reads the guest marker from a separate pipe. With 50 ms of lead time, timing starts just before sending `InstanceStart`. With no lead time, timing starts just before fork. Both end on receipt of the serial marker. Order flips on every pair. Summary statistics use the same sorted indices as [instance.c](https://github.com/Deepam02/bloodvm/blob/da15244a9f85af3a433de4ce1bbb3e2601c53dc9/tests/instance.c).

The dedicated startup monitor supports only these three ordered API requests and the bare-metal image layout. Apple Clang links the normal HVF driver against the benchmark's RAM size and UART base selected at compile time. The monitor maps the entire file privately into guest RAM, so unreferenced pages need no eager copy. It creates the VM and vCPU after configuration and waits for the start request before executing any instructions. This guest needs no device tree or initrd. The upstream monitor is unmodified. Its loader copies the image and it provides a broader API and device model.

The guest generator and controller adapt BloodVM's tests under the [MIT license](../LICENSES/BloodVM.txt).
