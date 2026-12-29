# FTLC uses the system Linux UAPI definitions for the host architecture.
KVM_ARCH := $(shell uname -m)
ifeq ($(KVM_ARCH),aarch64)
KVM_BACKEND = linux/arm.cpp src/boot.cpp
KVM_CPU = a64
else ifeq ($(KVM_ARCH),x86_64)
KVM_BACKEND = linux/kvm.cpp
KVM_CPU = x64
else
$(error Linux KVM currently supports x86_64 and aarch64)
endif
KVM_FTLC ?= .tools/linux/ftlc-$(KVM_CPU)
KVM_FLAGS = -std=c++23 --cache=off -O3 -Ilinux -I/usr/include/$(KVM_ARCH)-linux-gnu -I/usr/include
KVM_HEADERS = linux/packed.hpp linux/uapi.hpp linux/kvm.hpp linux/kvm_uart.inc linux/uart.hpp linux/arm.hpp src/boot.hpp linux/store.hpp src/codec.hpp src/shared.hpp
KVM_SOURCES = $(KVM_BACKEND) linux/store.cpp linux/main.cpp
RUNS ?= 9
ROUNDS ?= 3
CHECKS ?= 1
SNAPDIR ?= /dev/shm

.PHONY: all api test clean guest compare bench reproduce kvm kvm-test kvm-compare kvm-assets kvm-check
all: kvm
kvm: build/linux/tachyonvm
api: build/linux/tachyonvm-api build/linux/tachyonvm-api-worker

build/linux/tachyonvm-api: src/api/main.cpp $(wildcard src/api/*.hpp) $(KVM_FTLC) | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) $< -o $@

build/linux/test-api-security: tests/api_security.cpp linux/restrict.hpp $(KVM_FTLC) | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) $< -o $@

.PHONY: api-security-test
api-security-test: api guest build/linux/test-api-security
	build/linux/test-api-security
	python3 -B tests/api_sandbox.py

build/linux:
	mkdir -p $@

.tools/linux/ftlc-$(KVM_CPU): linux/ftlc.sh
	linux/ftlc.sh

build/linux/tachyonvm: $(KVM_SOURCES) $(KVM_HEADERS) $(KVM_FTLC) linux/driver.mk | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) $(KVM_SOURCES) -o $@

API_DEVICES = src/api_devices.cpp src/virtio.cpp src/memory_devices.cpp src/network_devices.cpp src/vsock.cpp
API_HEADERS = src/api_devices.hpp src/virtio.hpp src/memory_devices.hpp src/network_devices.hpp src/vsock.hpp src/power.hpp linux/keyboard.hpp linux/restrict.hpp linux/smp.hpp linux/smp.inc linux/workingset.hpp linux/acpi.hpp
build/linux/tachyonvm-api-worker: $(API_DEVICES) $(API_HEADERS) $(KVM_SOURCES) $(KVM_HEADERS) $(KVM_FTLC) linux/driver.mk | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) -DTACHYON_API $(KVM_SOURCES) $(API_DEVICES) -o $@

build/linux/test-codec: tests/codec.cpp src/codec.hpp src/shared.hpp $(KVM_FTLC) | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) -Isrc tests/codec.cpp -o $@

build/linux/test-store: linux/store.cpp linux/store_test.cpp $(KVM_HEADERS) $(KVM_FTLC) | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) linux/store.cpp linux/store_test.cpp -o $@

build/linux/test-acpi: linux/acpi_test.cpp linux/acpi.hpp src/api_devices.hpp $(KVM_FTLC) | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) linux/acpi_test.cpp -o $@

build/linux/test-uart: linux/uart_test.cpp linux/uart.hpp linux/kvm_uart.inc $(KVM_FTLC) | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) -DTACHYON_API linux/uart_test.cpp -o $@

guest:
	linux/assets.sh
kvm-assets: guest
	linux/baselines.sh
.PHONY: api-compare api-network-test api-precopy-test
build/linux/test-prepare: linux/store.cpp linux/prepare_test.cpp $(API_HEADERS) $(KVM_HEADERS) $(KVM_FTLC) | build/linux
	$(KVM_FTLC) $(KVM_FLAGS) -DTACHYON_API linux/store.cpp linux/prepare_test.cpp -o $@

.PHONY: api-prepare-unit-test
api-prepare-unit-test: build/linux/test-prepare
	@d=$$(mktemp -d); test -n "$$d" || exit 1; trap 'rm -rf "$$d"' EXIT; build/linux/test-prepare "$$d/prepared"

api-precopy-test: api guest api-prepare-unit-test
	python3 -B tests/api_precopy_guest.py

api-compare: api kvm-assets
	python3 -B tests/api_compare.py

api-network-test: api guest
	@test -n "$(TAP)" || { echo 'Specify TAP for an isolated, preconfigured test interface'; exit 1; }
	tests/api_net.sh
	python3 -B tests/api_net_guest.py "$(TAP)"

kvm-check:
	python3 linux/check.py

kvm-test: kvm build/linux/test-codec build/linux/test-store build/linux/test-acpi build/linux/test-uart
	build/linux/test-codec
	build/linux/test-acpi
	build/linux/test-uart
	@d=$$(mktemp -d); test -n "$$d" || exit 1; trap 'rm -rf "$$d"' EXIT; build/linux/test-store "$$d/image"
	python3 -B -m unittest discover -s linux -p '*_test.py'
test: kvm-test

kvm-compare: kvm-check kvm-test kvm-assets
	python3 linux/bench.py --runs $(RUNS) --rounds $(ROUNDS) --checks $(CHECKS) --dir "$(SNAPDIR)" --output build/linux/results.json
	python3 linux/report.py --score build/linux/results.json --output build/linux/summary.md
	cat build/linux/summary.md

compare bench reproduce: kvm-compare
clean:
	rm -rf build/linux
