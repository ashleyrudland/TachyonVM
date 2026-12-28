// Configure a point-to-host test LAN with no default route.
#include <arpa/inet.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r = { .ifr_name = "eth0" };
    struct sockaddr_in *s = (void*)&r.ifr_addr;
    s->sin_family = AF_INET;
    s->sin_addr.s_addr = inet_addr("172.16.0.2");
    if (ioctl(fd, SIOCSIFADDR, &r)) goto error;
    s->sin_addr.s_addr = inet_addr("255.255.255.0");
    if (ioctl(fd, SIOCSIFNETMASK, &r)) goto error;
    r.ifr_flags = IFF_UP | IFF_BROADCAST | IFF_MULTICAST;
    if (ioctl(fd, SIOCSIFFLAGS, &r)) goto error;
    close(fd);
    if (fork() == 0) {
        execl("/io", "io", "guest", "net-ping", (char*)0);
        _exit(2);
    }
    int status;
    if (wait(&status) > 0 && status == 0) puts("guest complete");
    fflush(stdout);
    reboot(RB_AUTOBOOT);
error:
    perror("net init");
    reboot(RB_AUTOBOOT);
    return 1;
}
