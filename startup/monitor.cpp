// A single-use bare-metal boot monitor for the three requests in instance.c.
// The API accepts the benchmark's canonical JSON, in order, on a private socket.
#include "hvf.hpp"

#include <charconv>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using namespace tachyon;
using namespace std::literals;
static_assert(UartBase == 0x40002000 && RamSize == (128ull << 20) && UartSpi == 32);

static void require(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

static int connect_api(const char *path) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    require(std::strlen(path) < sizeof(addr.sun_path), "API path too long");
    std::strcpy(addr.sun_path, path);
    int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    require(sock >= 0 && bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0
            && listen(sock, 1) == 0, "cannot listen on API socket");
    int api = accept(sock, nullptr, nullptr);
    close(sock);
    require(api >= 0, "cannot accept controller");
    return api;
}

static std::string receive(int fd, std::string_view path) {
    char buf[4096];
    size_t used = 0;
    for (;;) {
        ssize_t n = read(fd, buf + used, sizeof(buf) - used);
        require(n > 0, "short or oversized API request");
        used += n;
        std::string_view text(buf, used);
        size_t end = text.find("\r\n\r\n");
        if (end == text.npos) continue;
        require(text.starts_with("PUT ") && text.substr(4).starts_with(path)
                && text.substr(4 + path.size()).starts_with(" HTTP/1.1\r\n"), "unexpected endpoint");
        constexpr auto key = "\r\nContent-Length: "sv;
        size_t pos = text.find(key);
        require(pos < end, "missing Content-Length");
        size_t size = 0;
        auto len = std::from_chars(buf + pos + key.size(), buf + end, size);
        require(len.ec == std::errc{} && size <= sizeof(buf) - end - 4, "bad Content-Length");
        if (used < end + 4 + size) continue;
        require(used == end + 4 + size, "pipelining unsupported");
        return std::string(text.substr(end + 4));
    }
}

static void acknowledge(int fd) {
    constexpr auto response = "HTTP/1.1 204 No Content\r\nConnection: keep-alive\r\n\r\n"sv;
    require(write(fd, response.data(), response.size()) == ssize_t(response.size()), "API write failed");
}

int main(int argc, char **argv) try {
    require(argc == 3 && std::strcmp(argv[1], "--api-sock") == 0, "expected --api-sock PATH");
    int api = connect_api(argv[2]);
    require(receive(api, "/machine-config") == R"({"vcpu_count":1,"mem_size_mib":128})",
            "expected one vCPU and 128 MiB");
    acknowledge(api);
    auto body = receive(api, "/boot-source");
    constexpr auto prefix = R"({"kernel_image_path":")"sv;
    constexpr auto suffix = R"(","boot_args":"console=ttyS0 quiet"})"sv;
    require(body.starts_with(prefix) && body.ends_with(suffix), "invalid boot source");
    auto path = body.substr(prefix.size(), body.size() - prefix.size() - suffix.size());
    int image = open(path.c_str(), O_RDONLY);
    struct stat st{};
    require(image >= 0 && fstat(image, &st) == 0 && st.st_size == (36 << 20), "expected 36 MiB image");
    acknowledge(api);

    // Make the entire file guest-visible via a private, writable mapping.
    // Only pages actually executed/read need to fault into physical memory.
    constexpr size_t entry = 2 << 20;
    constexpr int rw = PROT_READ | PROT_WRITE;
    void *ram = mmap(nullptr, RamSize, rw, MAP_PRIVATE | MAP_ANON, -1, 0);
    require(ram != MAP_FAILED, "allocating guest RAM failed");
    auto base = static_cast<char*>(ram) + entry;
    require(mmap(base, st.st_size, rw, MAP_PRIVATE | MAP_FIXED, image, 0) == base,
            "mapping guest image failed");
    close(image);
    require(std::memcmp(base + 56, "ARM\x64", 4) == 0, "bad arm64 header");
    Machine vm(ram);
    vm.boot(RamBase + entry, 0); // Bare-metal guest, no initrd or FDT.
    require(receive(api, "/actions") == R"({"action_type":"InstanceStart"})", "expected InstanceStart");
    acknowledge(api);
    int byte = vm.run();
    require(byte >= 0, "guest stopped without serial output");
    unsigned char output = byte;
    require(write(STDOUT_FILENO, &output, 1) == 1, "serial write failed");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "startup monitor: %s\n", e.what());
    return 1;
}
