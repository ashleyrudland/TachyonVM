#pragma once
#include "json.hpp"
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

namespace api {
inline volatile sig_atomic_t stopped = 0;
inline string executable;
inline string scratch_root = "/tmp";
inline int64_t millis(clockid_t clock = CLOCK_MONOTONIC) {
    timespec t{};
    clock_gettime(clock, &t);
    return t.tv_sec*1000 + t.tv_nsec/1000000;
}
inline void syscheck(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(string(what) + ": " + std::strerror(errno));
}
struct Fd {
    int fd = -1;
    explicit Fd(int f = -1) : fd(f) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    void reset(int f = -1) { if (fd >= 0) close(fd); fd = f; }
    void open_file(const string& path, int flags) {
        int f = open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW, 0600);
        syscheck(f >= 0, "open");
        reset(f);
    }
    void rewind() const { syscheck(lseek(fd, 0, SEEK_SET) == 0, "seek"); }
    uint64_t size() const {
        struct stat s{};
        syscheck(!fstat(fd, &s), "stat");
        check(S_ISREG(s.st_mode) && s.st_size >= 0, "Expected regular file");
        return s.st_size;
    }
    void sync() const { syscheck(!fsync(fd), "sync"); }
};
inline void write_all(int fd, const void* bytes, size_t size) {
    auto p = static_cast<const char*>(bytes);
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        syscheck(n > 0, "write");
        p += n; size -= n;
    }
}
inline void put(int fd, const string& bytes) { write_all(fd, bytes.data(), bytes.size()); }
inline void read_all(int fd, void* data, size_t size, bool timed = false) {
    auto p = static_cast<char*>(data);
    int64_t end = millis() + 90000;
    while (size) {
        if (timed) {
            pollfd item{fd, POLLIN, 0};
            int rc = poll(&item, 1, 200);
            check(!stopped && millis() < end, "Worker stopped or timed out");
            if (!rc || (rc < 0 && errno == EINTR)) continue;
            syscheck(rc > 0, "poll");
        }
        auto n = read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        check(n > 0, "Unexpected end of file or worker exit");
        size -= n; p += n;
    }
}
inline string bytes(int fd, size_t count) {
    string data(count, '\0');
    read_all(fd, data.data(), count);
    return data;
}
inline void copy_bytes(int in, int out, uint64_t count) {
    char buffer[65536];
    while (count) {
        auto n = std::min<uint64_t>(sizeof(buffer), count);
        read_all(in, buffer, n); write_all(out, buffer, n);
        count -= n;
    }
}
inline string filename(const J& value) {
    const auto& s = value.str();
    check(!s.empty() && s.find('\0') == string::npos && s.find('\n') == string::npos &&
          s.find('\x1f') == string::npos && s.size() < 4096, "Invalid file path");
    return s;
}
inline string absolute(const string& path) {
    if (!path.empty() && path[0] == '/') return path;
    char buf[4096];
    syscheck(getcwd(buf, sizeof(buf)) != nullptr, "working directory");
    return string(buf) + "/" + path;
}
inline string parent(const string& path) {
    auto i = path.rfind('/');
    return i == string::npos ? "." : i == 0 ? "/" : path.substr(0, i);
}
inline string leaf(const string& path) {
    auto s = path.substr(path.rfind('/') + 1);
    check(!s.empty() && s != "." && s != "..", "Invalid file name");
    return s;
}
inline struct stat file_info(const string& path, bool missing = false) {
    struct stat st{};
    if (lstat(path.c_str(), &st)) {
        if (missing && errno == ENOENT) return {};
        syscheck(false, "file info");
    }
    check(S_ISREG(st.st_mode), "Expected regular file");
    return st;
}
struct TempDir {
    string path;
    explicit TempDir(const string& parent) : path(parent + "/.tachyon-XXXXXX") {
        syscheck(mkdtemp(path.data()) != nullptr, "create staging directory");
    }
    ~TempDir() { rmdir(path.c_str()); }
    void scratch(Fd& fd, const char* name) {
        string file = path + "/" + name;
        fd.open_file(file, O_RDWR | O_CREAT | O_EXCL);
        syscheck(!unlink(file.c_str()), "unlink scratch");
    }
};
struct Link {
    string path;
    Link(const string& link, const string& to) {
        if (!to.empty()) {
            syscheck(!symlink(absolute(to).c_str(), link.c_str()), "link staging directory");
            path = link;
        }
    }
    ~Link() { if (!path.empty()) unlink(path.c_str()); }
};
inline string encode(const vector<string>& parts) {
    string data;
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto& v = parts[i];
        check(v.find_first_of("\x1f\n") == string::npos && v.find('\0') == string::npos,
              "Invalid device field");
        if (i) data += '\x1f';
        data += v;
    }
    return data;
}
struct Worker {
    TempDir dir{scratch_root};
    Fd state, board, command_fd, reply_fd;
    pid_t pid = -1;
    string name = "image";
    Worker() { dir.scratch(state, "devices"); }
    ~Worker() { shutdown(); }
    void shutdown() {
        command_fd.reset(); reply_fd.reset();
        if (pid <= 0) return;
        // Reap the monitor promptly after releasing a paused guest. Keep
        // the same two-second grace period for a worker still decoding RAM.
        const auto deadline = millis() + 2000;
        while (millis() < deadline) {
            pid_t r = waitpid(pid, nullptr, WNOHANG);
            if (r == pid || (r < 0 && errno == ECHILD)) { pid = -1; return; }
            usleep(500);
        }
        kill(pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        pid = -1;
    }
    bool ack(bool serial = false) {
        char ch;
        read_all(reply_fd.fd, &ch, 1, true);
        if (serial && ch == 'F') return false;
        check(ch == 'K', "Worker rejected command");
        return true;
    }
    bool command(const string& cmd) {
        try { put(command_fd.fd, cmd); return ack(cmd.front() == 'T'); }
        catch (...) { shutdown(); throw; }
    }
#ifdef __APPLE__
    static constexpr size_t SerialRead = 256;
    static constexpr size_t SerialBatch = 16; // One HVF hardware FIFO.
#else
    static constexpr size_t SerialRead = 4096; // One KVM input window.
    static constexpr size_t SerialBatch = SerialRead;
#endif
    // Only drop the prefix queued by the worker. A short or zero reply
    // keeps the remaining bytes ahead of any new console input.
    size_t serial_batch(const string& pending) {
        const auto count = std::min(pending.size(), SerialBatch);
        try {
            // W widens both counts to 16 bits for large Linux batches.
            // Keep the small A frame for commands and the HVF worker.
            const bool wide = count > 255;
            char frame[3 + SerialBatch];
            frame[0] = wide ? 'W' : 'A';
            frame[1] = static_cast<char>(count);
            if (wide) frame[2] = static_cast<char>(count >> 8);
            const size_t header = wide ? 3 : 2;
            std::memcpy(frame + header, pending.data(), count);
            write_all(command_fd.fd, frame, header + count);
            unsigned char reply[2] = {};
            read_all(reply_fd.fd, reply, wide ? 2 : 1, true);
            const size_t accepted = reply[0] | (reply[1] << 8);
            check(accepted <= count, "Invalid serial acknowledgement");
            return accepted;
        } catch (...) { shutdown(); throw; }
    }
    vector<uint64_t> device(const vector<string>& args) {
        string msg = encode(args);
        check(!msg.empty() && msg.size() <= 65536, "Invalid device command length");
        uint32_t n = msg.size();
        string reply;
        try {
            put(command_fd.fd, "D" + string(reinterpret_cast<const char*>(&n), 4) + msg);
            read_all(reply_fd.fd, &n, 4, true);
            check(n && n <= 4096, "Invalid device reply");
            reply.resize(n);
            read_all(reply_fd.fd, reply.data(), n, true);
        } catch (...) { shutdown(); throw; }
        check(reply[0] == '+', reply.substr(1));
        vector<uint64_t> result;
        const char* s = reply.c_str()+1;
        while (*s) {
            char* end = nullptr;
            auto value = std::strtoull(s, &end, 10);
            check(end != s, "Invalid device statistics");
            result.push_back(value); s = end;
        }
        return result;
    }
    void start(const J& machine, const J& boot, const string& args, const string& records,
               int output, int log, const string& ram, bool paused,
               const string& advice = {}, bool standby = false) {
        bool restore = !ram.empty();
        if (restore) name = leaf(ram);
        const string link = dir.path + "/target";
        Link target(link, restore ? parent(ram) : "");
        string image = link + "/" + name;
        if (board.fd < 0) dir.scratch(board, "board");
        put(board.fd, records); board.rewind(); state.rewind();
        string kernel, initrd;
        if (!restore && !standby) {
            kernel = absolute(filename(boot.at("kernel_image_path")));
            if (!boot.at("initrd_path").absent()) initrd = absolute(filename(boot.at("initrd_path")));
        }
        if (pid > 0) {
            // The waiting worker has inherited only the two empty scratch
            // files. Send the board after validation, before any guest runs.
            string data;
            for (const auto& field : vector<string>{name,machine.at("vcpu_count").value,
                     machine.at("mem_size_mib").value,machine.at("track_dirty_pages").flag() ? "1" : "0",
                     advice,kernel,initrd,args}) {
                data += field;
                data += '\0';
            }
            uint32_t n = data.size();
            check(n <= 65536, "Oversized worker configuration");
            board.reset();
            ack();
            command(string(restore ? paused ? "H" : "L" : "B") +
                    string(reinterpret_cast<const char*>(&n),sizeof(n)) + data);
            return;
        }
        int fds[2];
        syscheck(!pipe(fds), "command pipe");
        Fd input(fds[0]); command_fd.reset(fds[1]);
        syscheck(!pipe(fds), "reply pipe");
        reply_fd.reset(fds[0]); Fd reply(fds[1]);
        auto cfg_fd = to_string(board.fd), state_fd = to_string(state.fd), tx = to_string(reply.fd);
        pid = fork();
        syscheck(pid >= 0, "fork worker");
        if (!pid) {
            if (dup2(input.fd, 0) < 0 || (output >= 0 && dup2(output, 1) < 0) ||
                (log >= 0 && dup2(log, 2) < 0)) _exit(126);
            command_fd.reset(); reply_fd.reset(); input.reset();
            if (fcntl(board.fd, F_SETFD, 0) || fcntl(state.fd, F_SETFD, 0)) _exit(126);
#ifdef __linux__
            if (setenv("TACHYON_WORKING_SET",advice.c_str(),1) ||
                setenv("TACHYON_TRACK_DIRTY",machine.at("track_dirty_pages").flag() ? "1" : "0",1)) _exit(126);
#else
            (void)advice;
#endif
            if (setenv("TACHYON_CONFIG_FD", cfg_fd.c_str(), 1) ||
                setenv("TACHYON_DEVICE_STATE_FD", state_fd.c_str(), 1) ||
                setenv("TACHYON_VCPUS", machine.at("vcpu_count").value.c_str(), 1) ||
                setenv("TACHYON_RAM_MIB", machine.at("mem_size_mib").value.c_str(), 1) ||
                setenv("TACHYON_ON_DEMAND", "1", 1)) _exit(126);
            if (standby) {
                execl(executable.c_str(), executable.c_str(), link.c_str(), tx.c_str(),
                      "--standby", (char*)nullptr);
                _exit(127);
            }
            execl(executable.c_str(), executable.c_str(), image.c_str(), tx.c_str(),
                  restore ? nullptr : kernel.c_str(), initrd.c_str(), args.c_str(), (char*)nullptr);
            _exit(127);
        }
        reply.reset(); input.reset();
        if (standby) return;
        board.reset();
        ack();
        command(restore ? paused ? "H" : "L" : "B");
    }
    string save(const string& staging) {
        Link target(dir.path + "/target", staging);
        command("S");
        return staging + "/" + name;
    }
};
} // namespace api
