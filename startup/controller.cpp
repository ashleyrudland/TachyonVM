// Out-of-process timer, adapted from BloodVM tests/instance.c (MIT).
// One invocation measures one boot. Guest stdout and the API use separate FDs.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static pid_t child = -1;
static void finish() {
    if (child > 0) {
        kill(child, SIGKILL);
        waitpid(child, nullptr, 0);
    }
}

static void check(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "controller: %s\n", what);
        finish();
        std::exit(1);
    }
}

static double now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static void put(int fd, const char *path, const char *body, bool wait = true) {
    char text[2048];
    int len = std::snprintf(text, sizeof text,
        "PUT %s HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s",
        path, std::strlen(body), body);
    check(len > 0 && len < int(sizeof text) && write(fd, text, len) == len, "write API");
    if (!wait) return;
    size_t used = 0;
    do {
        pollfd watch{fd, POLLIN, 0};
        check(poll(&watch, 1, 3000) == 1, "API timeout");
        ssize_t n = read(fd, text + used, sizeof text - 1 - used);
        check(n > 0, "short API response");
        used += n;
        text[used] = 0;
    } while (!std::strstr(text, "\r\n\r\n"));
    check(std::strstr(text, " 204 ") != nullptr, text);
}

int main(int argc, char **argv) {
    check(argc == 5, "expected MONITOR IMAGE SOCKET DELAY_US");
    int delay = std::atoi(argv[4]);
    int out[2];
    check(pipe(out) == 0, "pipe");
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    check(std::strlen(argv[3]) < sizeof(addr.sun_path), "socket path");
    std::strcpy(addr.sun_path, argv[3]);
    double start = now();
    child = fork();
    if (child == 0) {
        int null = open("/dev/null", O_RDWR);
        dup2(null, 0);
        dup2(out[1], 1);
        close(out[0]);
        close(out[1]);
        execl(argv[1], argv[1], "--api-sock", argv[3], (char*)nullptr);
        _exit(127);
    }
    check(child > 0, "fork");
    close(out[1]);
    int api = socket(AF_UNIX, SOCK_STREAM, 0);
    check(api >= 0, "socket");
    while (connect(api, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        check(now() - start < 3e6, "connect timeout");
        usleep(50);
    }
    char body[512];
    int n = std::snprintf(body, sizeof body, R"({"kernel_image_path":"%s","boot_args":"console=ttyS0 quiet"})", argv[2]);
    check(n > 0 && n < int(sizeof body), "image path");
    put(api, "/machine-config", R"({"vcpu_count":1,"mem_size_mib":128})");
    put(api, "/boot-source", body);
    if (delay) {
        usleep(delay);
        start = now();
    }
    put(api, "/actions", R"({"action_type":"InstanceStart"})", false);
    pollfd watch{out[0], POLLIN, 0};
    char buf[4096];
    while (true) {
        check(poll(&watch, 1, 3000) == 1, "serial timeout");
        ssize_t count = read(out[0], buf, sizeof buf);
        check(count > 0, "no serial byte");
        if (std::memchr(buf, 1, count)) break;
        check(now() - start < 3e6, "missing guest marker");
    }
    double elapsed = now() - start;
    finish();
    std::printf("%.3f\n", elapsed);
}
