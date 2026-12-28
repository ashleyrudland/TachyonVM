IO_DRIVER = io/main.cpp io/driver.cpp src/hvf.cpp src/boot.cpp

build/rv-io: $(IO_DRIVER) io/driver.hpp src/hvf.hpp src/boot.hpp scripts/hypervisor.entitlements | build
	$(CXX) $(CXXFLAGS) -DTACHYON_IO -Isrc $(IO_DRIVER) -framework Hypervisor -o $@
	codesign -s - -f --entitlements scripts/hypervisor.entitlements $@
