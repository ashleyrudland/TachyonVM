// Linux PID 1. Only the guest's own interface and routes are configured here.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/route.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <unistd.h>

static void check(int ok, int line) {
    if (!ok) {
        printf("not ok networking at line %d (errno %d)\n", line, errno);
        fflush(stdout);
        for (;;) pause();
    }
}
#define CHECK(x) check((x), __LINE__)
static struct sockaddr_in address(const char *ip, unsigned port) {
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
    CHECK(inet_pton(AF_INET, ip, &addr.sin_addr) == 1);
    return addr;
}

static int setup(unsigned port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(fd >= 0);
    struct ifreq nic = {.ifr_name = "eth0"};
    for (int i = 0; i < 100 && ioctl(fd, SIOCGIFFLAGS, &nic) < 0; ++i) usleep(20000);
    CHECK(ioctl(fd, SIOCGIFHWADDR, &nic) == 0);
    CHECK(memcmp(nic.ifr_hwaddr.sa_data, "\x02\x01\x02\x03\x04\x05", 6) == 0);
    struct sockaddr_in guest = address("192.0.2.2", 0), mask = address("255.255.255.0", 0);
    memcpy(&nic.ifr_addr, &guest, sizeof(guest));
    CHECK(ioctl(fd, SIOCSIFADDR, &nic) == 0);
    memcpy(&nic.ifr_netmask, &mask, sizeof(mask));
    CHECK(ioctl(fd, SIOCSIFNETMASK, &nic) == 0);
    CHECK(ioctl(fd, SIOCGIFFLAGS, &nic) == 0);
    nic.ifr_flags |= IFF_UP;
    CHECK(ioctl(fd, SIOCSIFFLAGS, &nic) == 0);
    struct rtentry rt = {.rt_flags = RTF_UP | RTF_HOST, .rt_dev = "eth0"};
    struct sockaddr_in dest = address("169.254.169.254", 0);
    mask = address("255.255.255.255", 0);
    memcpy(&rt.rt_dst, &dest, sizeof(dest));
    memcpy(&rt.rt_genmask, &mask, sizeof(mask));
    CHECK(ioctl(fd, SIOCADDRT, &rt) == 0);
    struct sockaddr_in host = address("192.0.2.1", port);
    CHECK(connect(fd, (struct sockaddr *)&host, sizeof(host)) == 0);
    return fd;
}

static const char *request(const char *request, unsigned status) {
    struct sockaddr_in service = address("169.254.169.254", 80);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0 && connect(fd, (struct sockaddr *)&service, sizeof(service)) == 0);
    CHECK(send(fd, request, strlen(request), MSG_NOSIGNAL) == (ssize_t)strlen(request));
    static char data[8192];
    size_t count = 0;
    for (;;) {
        ssize_t got = read(fd, data + count, sizeof(data) - count - 1);
        CHECK(got > 0);
        count += got;
        data[count] = 0;
        char *body = strstr(data, "\r\n\r\n");
        if (!body) continue;
        unsigned actual, length = 0;
        const char *header = strstr(data, "Content-Length: ");
        CHECK(sscanf(data, "HTTP/1.1 %u", &actual) == 1 && actual == status);
        CHECK(header && sscanf(header, "Content-Length: %u", &length) == 1);
        body += 4;
        if (strlen(body) == length) {
            close(fd);
            return body;
        }
    }
}

static void expect_byte(int fd, char expected) {
    char reply[2];
    CHECK(recv(fd, reply, sizeof(reply), 0) == 1 && reply[0] == expected);
}

int main(void) {
    CHECK(mount("proc", "/proc", "proc", 0, NULL) == 0);
    char args[4096] = {0};
    int proc = open("/proc/cmdline", O_RDONLY);
    CHECK(proc >= 0 && read(proc, args, sizeof(args) - 1) > 0);
    close(proc);
    char *param = strstr(args, "t.port=");
    unsigned port = 0;
    CHECK(param && sscanf(param, "t.port=%u", &port) == 1 && port && port <= 65535);
    int udp = setup(port);
    CHECK(send(udp, "a", 1, 0) == 1);
    expect_byte(udp, 'b');
    puts("ok host TAP exchange");
    char get[512] = "GET /message HTTP/1.1\r\nHost: 169.254.169.254\r\n\r\n";
    for (int restored = 0; restored <= 1; ++restored) {
        if (strstr(args, "t.v2=1")) {
            // First a missing token, then the original instance's token.
            // Both must be unauthorized. Obtain a fresh token after restore.
            request(get, 401);
            const char *token = request("PUT /latest/api/token HTTP/1.1\r\nHost: 169.254.169.254\r\n"
                                        "X-metadata-token-ttl-seconds: 120\r\n\r\n", 200);
            CHECK(*token && strlen(token) < 256);
            snprintf(get, sizeof(get), "GET /message HTTP/1.1\r\nHost: 169.254.169.254\r\n"
                     "X-metadata-token: %s\r\n\r\n", token);
        }
        CHECK(!strcmp(request(get, 200), restored ? "reloaded" : "before"));
        puts(restored ? "ok restored guest metadata" : "ok guest metadata");
        fflush(stdout);
        // The same connected UDP socket waits across the full VM restore.
        CHECK(send(udp, restored ? "r" : "c", 1, 0) == 1);
        expect_byte(udp, restored ? 'd' : 's');
    }
    CHECK(send(udp, "1", 1, 0) == 1 && send(udp, "2", 1, 0) == 1);
    expect_byte(udp, 'e');
    CHECK(!strcmp(request(get, 200), "after"));
    puts("ok live metadata update");
    fflush(stdout);
    for (;;) pause();
}
