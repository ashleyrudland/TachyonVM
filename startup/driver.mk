# The startup guest uses BloodVM's ARM64 UART and a 128 MiB board.
# Recompile the normal HVF implementation with just these two constants changed.
build/startup/monitor: startup/monitor.cpp src/hvf.cpp src/hvf.hpp scripts/hypervisor.entitlements
	mkdir -p build/startup
	$(CXX) $(CXXFLAGS) -DTACHYON_STARTUP -Isrc startup/monitor.cpp src/hvf.cpp -framework Hypervisor -o $@
	codesign -s - -f --entitlements scripts/hypervisor.entitlements $@

build/startup/controller: startup/controller.cpp $(FTLC_PATH)
	mkdir -p build/startup
	$(FTLC) $(FTLFLAGS) $< -o $@

STARTUP_RUNS ?= 40
.PHONY: startup
startup: build/startup/monitor build/startup/controller
	python3 scripts/baseline.py --build-only
	python3 startup/run.py --runs $(STARTUP_RUNS) --output build/startup.json
