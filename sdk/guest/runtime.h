#if defined(__x86_64__)
static void bind_runtime(const char *source, const char *target, int directory) {
    struct stat src, dst;
    if (lstat(source, &src) || lstat(target, &dst) || src.st_uid || src.st_gid ||
        dst.st_uid || dst.st_gid || (directory ? !S_ISDIR(src.st_mode) || !S_ISDIR(dst.st_mode)
            : !S_ISREG(src.st_mode) || !S_ISREG(dst.st_mode) || !src.st_size || dst.st_size))
        die("runtime path");
    if (mount(source, target, NULL, MS_BIND | (directory ? MS_REC : 0), NULL) ||
        mount(NULL, target, NULL, MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV, NULL))
        die("runtime tree");
}
#endif

// Give jobs the same commands as the self-contained initramfs. Only PID 1
// ever sees the block device. The mounted file remains executable but cannot
// be written, used as a device or used to gain privileges.
static void mount_runtime(void) {
    const char *device = "/dev/pmem0";
    const char *source = "/runtime/" TACHYON_PROGRAM;
    const char *target = "/usr/bin/" TACHYON_PROGRAM;
    const int program = sizeof(TACHYON_PROGRAM) > 1;
    if (mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID | MS_NOEXEC, "mode=0700"))
        die("runtime devtmpfs");
    struct stat media, exe, bound;
    for (int attempt = 0; stat(device, &media); ++attempt) {
        if (errno != ENOENT || attempt >= 3000) die("runtime pmem");
        usleep(1000);
    }
    if (!S_ISBLK(media.st_mode)) die("runtime device type");
    const unsigned long flags = MS_RDONLY | MS_NOSUID | MS_NODEV;
    // Some kernels support virtio-pmem without filesystem DAX.
    if (mount(device, "/runtime", "ext4", flags, "noload,dax=always") &&
        mount(device, "/runtime", "ext4", flags, "noload")) die("runtime mount");
    if (program && (lstat(source, &exe) || !S_ISREG(exe.st_mode) || exe.st_uid || exe.st_gid ||
                    (exe.st_mode & 07777) != 0555 || exe.st_size <= 0)) die("runtime " TACHYON_PROGRAM);
#if defined(__x86_64__)
    // Keep Bash and libc RAM-backed. Recursive binds carry those two
    // submounts to the final directories before detaching the staging tree.
    bind_runtime("/usr/bin/bash", "/runtime/bin/bash", 0);
    bind_runtime("/lib/x86_64-linux-gnu/libc.so.6", "/runtime/lib/libc.so.6", 0);
    if (program) bind_runtime(source, "/runtime/bin/" TACHYON_PROGRAM, 0);
    bind_runtime("/runtime/bin", "/usr/bin", 1);
    bind_runtime("/runtime/lib", "/lib/x86_64-linux-gnu", 1);
#else
    if (mount(source, target, NULL, MS_BIND, NULL) ||
        mount(NULL, target, NULL, MS_BIND | MS_REMOUNT | flags, NULL)) die("runtime bind");
#endif
    if (umount2("/runtime", MNT_DETACH) || umount2("/dev", MNT_DETACH) ||
        rmdir("/runtime")) die("runtime detach");
    if (lstat(device, &media) == 0 || errno != ENOENT ||
        (program && (lstat(target, &bound) || bound.st_dev != exe.st_dev ||
                     bound.st_ino != exe.st_ino))) die("runtime isolation");
}
