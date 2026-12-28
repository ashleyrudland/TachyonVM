// Linux PID 1 for the disk benchmark. Verify actual guest data before timing.
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

enum { Page = 4096, MiB = 1 << 20 };
static unsigned char data[MiB] __attribute__((aligned(Page)));

// Adler-32 in request order, including a different offset for the small read.
static int probe(void) {
    int fd = open("/dev/vda", O_DIRECT | O_RDWR);
    if (fd < 0) return 1;
    struct iovec vec[256];
    for (int i = 0; i < 256; ++i)
        vec[i] = (struct iovec){ data + ((i * 97) % 256) * Page, Page };
    unsigned a = 1, b = 0;
    for (int pass = 0; pass < 2; ++pass) {
        int n = pass ? 256 : 1;
        off_t pos = pass ? 2 * MiB : 8 * MiB + Page;
        if (preadv(fd, vec, n, pos) != n * Page) return 1;
        for (int i = 0; i < n; ++i) {
            const unsigned char *p = vec[i].iov_base;
            for (int j = 0; j < Page; ++j) {
                a = (a + p[j]) % 65521;
                b = (b + a) % 65521;
            }
        }
    }
    close(fd);
    printf("probe %08x\n", (b << 16) | a);
    return 0;
}

int main(void) {
    int status = 1;
    if (mount("dev", "/dev", "devtmpfs", 0, 0) || probe()) {
        perror("disk probe");
    } else {
        pid_t pid = fork();
        if (!pid) {
            execl("/io", "io", "guest", "disk-read-4k", "disk-read-1m-scattered", (char *)0);
            perror("exec /io");
            _exit(1);
        }
        if (pid > 0 && waitpid(pid, &status, 0) == pid && status == 0)
            puts("guest complete");
    }
    fflush(stdout);
    reboot(RB_AUTOBOOT);
    for (;;) pause();
}
