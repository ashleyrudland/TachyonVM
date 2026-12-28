#pragma once
// API-only Linux advice. BloodVM v1 working sets are a little-endian
// 28-byte header and two lists of (first 4 KiB page, count) pairs. All
// offsets are relative to guest RAM, even when its snapshot is compressed.
#include "store.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/mman.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace tachyon {
class WorkingSet {
    static constexpr unsigned Page = 4096, Header = 7, MaxBytes = 1u << 20;
    using Words = std::vector<uint32_t>;
    struct File {
        int fd;
        ~File() { if (fd >= 0) close(fd); }
    };
    static bool read_at(int fd, void* buffer, size_t n, off_t offset) {
        auto* data = static_cast<uint8_t*>(buffer);
        while (n) {
            auto got = pread(fd, data, n, offset);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return false;
            data += got;
            n -= got;
            offset += got;
        }
        return true;
    }
    static bool read_profile(const char* path, uint32_t pages, Words& words) {
        File in{open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW)};
        struct stat st{};
        if (in.fd < 0 || fstat(in.fd, &st) || !S_ISREG(st.st_mode) ||
            st.st_size < 4 * Header || st.st_size > MaxBytes || st.st_size % 4) return false;
        words.resize(st.st_size / 4);
        if (!read_at(in.fd, words.data(), st.st_size, 0) ||
            std::memcmp(words.data(), "BLOODWS", 8) || words[2] != 1 ||
            words[3] != pages || words[4] != 0 ||
            Header + 2 * (uint64_t(words[5]) + words[6]) != words.size()) return false;
        // Validate both run lists before populating even the first page.
        unsigned i = Header;
        for (unsigned list : {5u, 6u}) {
            uint32_t end = 0;
            for (unsigned j = 0; j < words[list]; ++j) {
                uint32_t first = words[i++], count = words[i++];
                if (!count || first < end || first >= pages || count > pages - first) return false;
                end = first + count;
            }
        }
        return true;
    }

    enum : uint8_t { Absent, Private, Shared };
    static bool footprint(uint8_t* ram, size_t host, std::vector<uint8_t>& kind) {
        // The compressed decoder also materializes anonymous RAM. This is a
        // conservative footprint including those pages, not a trace of guest
        // stores. A shared zero mapping only needs read-side population.
        File map{open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC)};
        std::vector<uint64_t> entries(kind.size());
        if (map.fd >= 0 && read_at(map.fd, entries.data(), entries.size() * 8,
                                  uintptr_t(ram) / host * 8)) {
            constexpr uint64_t present = 1ull << 63, swapped = 1ull << 62, exclusive = 1ull << 56;
            for (size_t i = 0; i < kind.size(); ++i) {
                auto flags = entries[i];
                if (flags & swapped) kind[i] = Private;
                else if (flags & present) kind[i] = flags & exclusive ? Private : Shared;
            }
            return true;
        }
        // Without procfs, mincore can report residency but not exclusivity.
        if (mincore(ram, kind.size() * host, kind.data())) return false;
        for (auto& value : kind) value = value & 1 ? Private : Absent;
        return true;
    }

public:
    static std::string record(const std::string& path, uint8_t* ram, size_t bytes) {
        if (path.empty() || path.front() != '/' || path.find_first_of("\n\x1f") != std::string::npos ||
            path.find('\0') != std::string::npos) return "-Invalid working set path";
        size_t host = getpagesize();
        if (host < Page || host % Page || bytes % host) return "-Unsupported host page size";
        std::vector<uint8_t> kind(bytes / host);
        if (!footprint(ram, host, kind)) return "-Cannot inspect guest RAM residency";
        Words words(Header);
        std::memcpy(words.data(), "BLOODWS", 8);
        words[2] = 1;
        words[3] = bytes / Page;
        for (unsigned list : {5u, 6u}) {
            const auto wanted = list == 5 ? Private : Shared;
            for (unsigned i = 0; i < kind.size() && (words.size() + 2) * 4 <= MaxBytes;) {
                if (kind[i] != wanted) { ++i; continue; }
                auto first = i++;
                while (i < kind.size() && kind[i] == wanted) ++i;
                words.push_back(first * (host / Page));
                words.push_back((i - first) * (host / Page));
                ++words[list];
            }
        }
        File out{open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)};
        if (out.fd < 0) return "-Cannot create working set";
        auto* data = reinterpret_cast<const uint8_t*>(words.data());
        size_t left = words.size() * 4;
        while (left) {
            auto n = write(out.fd, data, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return "-Cannot write working set";
            left -= n;
            data += n;
        }
        while (fsync(out.fd)) if (errno != EINTR) return "-Cannot sync working set";
        return "+";
    }

    static void apply(uint8_t* ram, size_t bytes, Loader& loader) {
        const char* path = std::getenv("TACHYON_WORKING_SET");
        if (!path || !*path) return;
        Words words;
        size_t host = getpagesize();
        if (host < Page || host % Page || bytes % host || !read_profile(path, bytes / Page, words)) {
            std::fprintf(stderr, "tachyonvm: ignoring the working set (invalid or unavailable)\n");
            return;
        }
        if (words.size() == Header) return;
        // x86 may still have inaccessible extents awaiting atomic publication.
        // Only a valid, nonempty profile opts into waiting for reconstruction.
        loader.finish();
        unsigned i = Header;
        for (unsigned list : {5u, 6u}) {
#if defined(MADV_POPULATE_READ) && defined(MADV_POPULATE_WRITE)
            int advice = list == 5 ? MADV_POPULATE_WRITE : MADV_POPULATE_READ;
#else
            int advice = MADV_WILLNEED;
#endif
            for (unsigned j = 0; j < words[list]; ++j) {
                size_t first = words[i++] * Page, length = words[i++] * Page;
                size_t begin = first / host * host;
                size_t end = (first + length + host - 1) / host * host;
                // Never write the guest's bytes, even for a write hint.
                if (madvise(ram + begin, end - begin, advice) && errno == EINVAL)
                    madvise(ram + begin, end - begin, MADV_WILLNEED);
            }
        }
    }
};
} // namespace tachyon
