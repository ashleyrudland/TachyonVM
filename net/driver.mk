NET_DRIVER = net/driver.cpp src/hvf.cpp src/boot.cpp

build/rv-net: $(NET_DRIVER) src/hvf.hpp src/boot.hpp scripts/hypervisor.entitlements | build
	$(CXX) $(CXXFLAGS) -DTACHYON_IO -Isrc $(NET_DRIVER) -framework Hypervisor -o $@
	codesign -s - -f --entitlements scripts/hypervisor.entitlements $@
