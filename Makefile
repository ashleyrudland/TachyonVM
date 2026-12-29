ifeq ($(shell uname -s),Linux)
include linux/driver.mk
else
FTLC ?= .tools/ftlc
FTLC_PATH = $(if $(findstring /,$(FTLC)),$(FTLC),$(shell command -v $(FTLC)))
CXX = clang++
FTLFLAGS ?= -std=c++23 -O3 --cache=off
CXXFLAGS ?= -std=c++20 -O3 -Wall -Wextra
DRIVER = src/monitor.cpp src/hvf.cpp src/boot.cpp

.PHONY: all api guest bench test clean
all: build/tachyonvm build/rv-store
api: build/tachyonvm-api build/tachyonvm-api-worker build/rv-store-api

build/tachyonvm-api: src/api/main.cpp $(wildcard src/api/*.hpp) $(FTLC_PATH) | build
	$(FTLC) $(FTLFLAGS) $< -o $@

.tools/ftlc:
	scripts/ftlc.sh

build:
	mkdir -p $@

build/rv-store: src/worker.cpp src/shared.hpp src/codec.hpp $(FTLC_PATH) | build
	$(FTLC) $(FTLFLAGS) $< -o $@

build/rv-store-api: src/worker.cpp src/shared.hpp src/codec.hpp $(FTLC_PATH) | build
	$(FTLC) $(FTLFLAGS) -DTACHYON_API $< -o $@

build/tachyonvm: $(DRIVER) src/hvf.hpp src/boot.hpp src/shared.hpp scripts/hypervisor.entitlements | build
	$(CXX) $(CXXFLAGS) $(DRIVER) -framework Hypervisor -o $@
	codesign -s - -f --entitlements scripts/hypervisor.entitlements $@

API_DEVICES = src/api_devices.cpp src/virtio.cpp src/memory_devices.cpp src/network_devices.cpp src/vsock.cpp
API_HEADERS = src/api_devices.hpp src/virtio.hpp src/memory_devices.hpp src/network_devices.hpp src/vsock.hpp src/power.hpp
build/tachyonvm-api-worker: $(API_DEVICES) $(API_HEADERS) $(DRIVER) src/hvf.hpp src/boot.hpp src/shared.hpp scripts/hypervisor.entitlements | build
	$(CXX) $(CXXFLAGS) -DTACHYON_API $(DRIVER) $(API_DEVICES) -framework Hypervisor -o $@
	codesign -s - -f --entitlements scripts/hypervisor.entitlements $@

.PHONY: api-memory-test
api-memory-test: build/test-hvf-memory
	build/test-hvf-memory

build/test-hvf-memory: tests/hvf_memory.cpp src/hvf.cpp src/boot.cpp src/hvf.hpp src/boot.hpp $(API_DEVICES) $(API_HEADERS) scripts/hypervisor.entitlements | build
	$(CXX) $(CXXFLAGS) -DTACHYON_API -Isrc tests/hvf_memory.cpp src/hvf.cpp src/boot.cpp $(API_DEVICES) -framework Hypervisor -o $@
	codesign -s - -f --entitlements scripts/hypervisor.entitlements $@

guest:
	scripts/guest.sh

clean:
	rm -rf build

RUNS ?= 9
CHECKS ?= 3

build/test-codec: tests/codec.cpp src/shared.hpp src/codec.hpp $(FTLC_PATH) | build
	$(FTLC) $(FTLFLAGS) -Isrc $< -o $@

test: all guest build/test-codec
	build/test-codec
	python3 scripts/bench.py --runs 1 --checks 1 --output build/test.json

bench: all guest
	python3 scripts/bench.py --runs $(RUNS) --checks $(CHECKS) --output build/bench.json

.PHONY: compare
compare: all guest
	python3 scripts/bench.py --compare --runs $(RUNS) --checks $(CHECKS) --output build/compare.json

.PHONY: reproduce
reproduce: all guest build/test-codec
	build/test-codec
	mkdir -p build/results
	python3 scripts/bench.py --runs 11 --checks 3 --compare --output build/results/round-1.json
	python3 scripts/bench.py --runs 11 --checks 3 --compare --baseline-first --output build/results/round-2.json
	python3 scripts/bench.py --runs 11 --checks 3 --compare --output build/results/round-3.json
	python3 scripts/report.py build/results/round-*.json > build/results/summary.md
	cat build/results/summary.md

include startup/driver.mk
include io/driver.mk
include net/driver.mk

.PHONY: disk ping web
disk: build/rv-io guest
	io/guest.sh
	python3 scripts/baseline.py --build-only
	python3 io/bench.py --rounds 5 --output build/io.json

ping: build/rv-net guest
	net/guest.sh
	python3 net/bench.py --rounds 5 --output build/net.json

.assets/ubuntu.cpio: web/init web/client.py web/guest.sh web/root.sh | guest
	web/guest.sh

web: all .assets/ubuntu.cpio
	python3 web/bench.py --runs 25 --output build/web.json

.PHONY: node-image node-demo node-test node-bench
NODE_ZIG = $(if $(ZIG),$(ZIG),.tools/zig/zig)
build/node/init: web/node_init.c | guest
	mkdir -p build/node
	$(NODE_ZIG) cc -target aarch64-linux-musl -static -O2 -s -Wall -Werror $< -o $@

build/node/node.cpio: build/node/init web/node_agent.js web/node_image.py .assets/ubuntu.cpio
	python3 -B web/node_image.py --init $< --app web/node_agent.js --output $@

build/node/node.cpio.gz: build/node/node.cpio
	gzip -n -6 -c $< > $@.tmp && mv $@.tmp $@

node-image: build/node/node.cpio.gz
node-demo: api node-image
	python3 -B web/node_vm.py
node-test: api node-image
	python3 -B web/node_test.py
NODE_RUNS ?= 30
node-bench: api node-image
	python3 -B web/node_bench.py --runs $(NODE_RUNS)

endif

.PHONY: sdk sdk-image sdk-node-image sdk-prepare sdk-demo sdk-test
SDK_ARCH := $(shell uname -m | sed 's/^arm64$$/aarch64/')
SDK_DIR := build/sdk/$(SDK_ARCH)

# The SDK has its own x86 kernel. Keep the general-purpose KVM guest unchanged.
ifeq ($(KVM_ARCH),x86_64)
sdk-image sdk-node-image: $(SDK_DIR)/vmlinux $(SDK_DIR)/vmlinux-1
$(SDK_DIR)/vmlinux: sdk/guest/kernel.sh sdk/guest/kernel.config
	sdk/guest/kernel.sh
# Share one verified archive and keep KERNEL_JOBS as the total build limit.
$(SDK_DIR)/vmlinux-1: sdk/guest/kernel.sh sdk/guest/kernel.config | $(SDK_DIR)/vmlinux
	sdk/guest/kernel.sh single
endif

SDK_GUEST_SOURCES := sdk/guest/build.sh sdk/guest/init.c sdk/guest/agent.h sdk/guest/files.h sdk/guest/image.py \
                     sdk/guest/runtime.h sdk/guest/runtime.sh
SDK_BASE_FILES := build/sdk/%/images/base/guest.cpio
ifeq ($(SDK_ARCH),x86_64)
SDK_BASE_FILES += build/sdk/%/images/base/boot.cpio build/sdk/%/images/base/runtime.sha256
endif
$(SDK_BASE_FILES): $(SDK_GUEST_SOURCES) | guest
	sdk/guest/build.sh $* base

sdk-image: $(subst %,$(SDK_ARCH),$(SDK_BASE_FILES))
ifeq ($(SDK_ARCH),x86_64)
	@test -s "$(SDK_DIR)/runtime-$$(cat $(SDK_DIR)/images/base/runtime.sha256).ext4" || sdk/guest/build.sh $(SDK_ARCH) base
endif

# Keep the JavaScript example opt-in and its outputs separate from the base.
# A multi-output pattern rule works with the GNU make shipped on macOS.
build/sdk/%/images/node/guest.cpio build/sdk/%/images/node/boot.cpio build/sdk/%/images/node/runtime.sha256: \
        $(SDK_GUEST_SOURCES) $(wildcard sdk/guest/examples/node/*) | guest
	sdk/guest/build.sh $* node

SDK_NODE_DIR := $(SDK_DIR)/images/node
sdk-node-image: $(SDK_NODE_DIR)/guest.cpio $(SDK_NODE_DIR)/boot.cpio $(SDK_NODE_DIR)/runtime.sha256
	@test -s "$(SDK_DIR)/runtime-$$(cat $(SDK_NODE_DIR)/runtime.sha256).ext4" || sdk/guest/build.sh $(SDK_ARCH) node

sdk/node_modules/.tachyon-deps: sdk/package.json sdk/package-lock.json
	npm --prefix sdk ci --ignore-scripts --no-audit --no-fund
	touch $@

sdk: api sdk-image sdk/node_modules/.tachyon-deps
	npm --prefix sdk run build

sdk-prepare: sdk
	npm --prefix sdk run template

sdk-demo: sdk-prepare
	npm --prefix sdk run example

sdk-test: sdk sdk-node-image
	npm --prefix sdk test
	npm --prefix sdk run test:vm

.PHONY: api-test api-guest-test
api-test: $(if $(KVM_FTLC),build/linux/tachyonvm-api,build/tachyonvm-api)
	python3 -B -m unittest discover -s tests -p 'api*_test.py'

api-guest-test: api guest
	python3 -B tests/api_guest.py

.PHONY: api-unit-test api-device-test
API_COMPILER = $(if $(KVM_FTLC),$(KVM_FTLC) $(KVM_FLAGS),$(FTLC) $(FTLFLAGS)) -Isrc
api-unit-test: $(if $(KVM_FTLC),$(KVM_FTLC),$(FTLC_PATH))
	mkdir -p build
	$(API_COMPILER) -DTACHYON_VSOCK_TEST tests/virtio.cpp src/virtio.cpp src/vsock.cpp -o build/test-virtio
	$(API_COMPILER) tests/memory_devices.cpp src/virtio.cpp src/memory_devices.cpp -o build/test-memory-devices
	$(API_COMPILER) tests/network_devices.cpp src/virtio.cpp src/network_devices.cpp -o build/test-network-devices
	@d=$$(mktemp -d /tmp/tachyon.XXXXXXXX) || exit 1; trap 'rm -rf "$$d"' EXIT; build/test-virtio "$$d/a" "$$d/b"
	build/test-memory-devices
	build/test-network-devices

api-device-test: api guest
	tests/api_devices.sh
	python3 -B tests/api_devices_guest.py
	python3 -B tests/api_device_snapshot_guest.py

.PHONY: api-smp-test
api-smp-test: api guest
	tests/api_smp.sh
	python3 -B tests/api_smp_guest.py
