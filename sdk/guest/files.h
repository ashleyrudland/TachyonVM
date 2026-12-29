// Guest-only file operations. All calls run after UID/GID and capability drop.
#pragma once

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { FILE_CHUNK = 16384, FILE_WRITE = 2048, FILE_ENTRIES = 4096 };

static unsigned char file_kind(mode_t mode) {
    return S_ISREG(mode) ? 1 : S_ISDIR(mode) ? 2 : S_ISLNK(mode) ? 3 : 4;
}

static int file_close(int fd, int result) {
    if (close(fd) < 0 && result >= 0) return -errno;
    return result;
}

// Consume exactly one absolute, NUL-terminated path from a bounded frame.
static char *file_path(unsigned char **input, size_t *length) {
    char *name = (char *)*input;
    char *end = memchr(name, 0, *length);
    if (!end || name[0] != '/') return NULL;
    for (char *p = name; p < end; ) {
        ++p;
        if (p[0] == '.' && p[1] == '.' && (!p[2] || p[2] == '/')) return NULL;
        while (*p && *p != '/') ++p;
    }
    size_t used = (size_t)(end - name) + 1;
    *input += used;
    *length -= used;
    return name;
}

// Resolve one component at a time, holding each parent open across the
// mutation. A renamed directory or swapped symlink cannot redirect the walk.
// With no leaf requested, mkdir every component (including the final one).
static int file_parent(char *name, char **leaf) {
    const int flags = O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC;
    int dir = open("/", flags);
    if (dir < 0) return -errno;
    char *part = NULL, *save;
    for (char *next = strtok_r(name, "/", &save); ; next = strtok_r(NULL, "/", &save)) {
        if (next && !strcmp(next, ".")) continue;
        if (!next && leaf) {
            if (!part) return file_close(dir, -EINVAL);
            *leaf = part;
            return dir;
        }
        if (part) {
            if (!leaf && mkdirat(dir, part, 0700) < 0 && errno != EEXIST)
                return file_close(dir, -errno);
            int child = openat(dir, part, flags);
            if (child < 0) return file_close(dir, -errno);
            close(dir);
            dir = child;
        }
        if (!next) return dir;
        part = next;
    }
}

static int file_regular(int dir, const char *name, int flags, struct stat *info) {
    int fd = openat(dir, name, flags | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    if (fstat(fd, info) < 0) return file_close(fd, -errno);
    if (!S_ISREG(info->st_mode))
        return file_close(fd, S_ISDIR(info->st_mode) ? -EISDIR : -EINVAL);
    return fd;
}

static int file_destination(char *name, int create, struct stat *info) {
    char *leaf;
    int dir = file_parent(name, &leaf);
    if (dir < 0) return dir;
    int fd = file_regular(dir, leaf, O_WRONLY | (create ? O_CREAT : 0), info);
    close(dir);
    return fd;
}

static int file_write_all(int fd, const unsigned char *data, size_t length, off_t offset) {
    while (length) {
        ssize_t n = pwrite(fd, data, length, offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? -errno : -EIO;
        data += n;
        length -= (size_t)n;
        offset += n;
    }
    return 0;
}

static int file_copy(char *from, char *to) {
    struct stat a, b;
    int src = file_regular(AT_FDCWD, from, O_RDONLY, &a);
    if (src < 0) return src;
    int dst = file_destination(to, 1, &b);
    if (dst < 0) return file_close(src, dst);
    // Do not truncate until we have checked for aliases, including hard links.
    int result = 0;
    if (a.st_dev == b.st_dev && a.st_ino == b.st_ino) result = -EINVAL;
    else if (ftruncate(dst, 0) < 0) result = -errno;
    unsigned char data[FILE_CHUNK];
    off_t offset = 0;
    while (!result) {
        ssize_t n = read(src, data, sizeof(data));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) result = -errno;
        if (n <= 0) break;
        result = file_write_all(dst, data, (size_t)n, offset);
        offset += n;
    }
    return file_close(src, file_close(dst, result));
}

static int file_list(const char *path, unsigned char *out, size_t capacity) {
    DIR *dir = opendir(path);
    if (!dir) return -errno;
    size_t used = 0;
    int count = 0, result;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { result = errno ? -errno : (int)used; break; }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        size_t bytes = strlen(name) + 1;
        if (++count > FILE_ENTRIES || bytes + 1 > capacity - used) { result = -E2BIG; break; }
        unsigned char kind;
        if (entry->d_type == DT_UNKNOWN) {
            struct stat info;
            if (fstatat(dirfd(dir), name, &info, AT_SYMLINK_NOFOLLOW) < 0) { result = -errno; break; }
            kind = file_kind(info.st_mode);
        } else {
            kind = entry->d_type == DT_REG ? 1 : entry->d_type == DT_DIR ? 2 :
                   entry->d_type == DT_LNK ? 3 : 4;
        }
        out[used++] = kind;
        memcpy(out + used, name, bytes);
        used += bytes;
    }
    closedir(dir);
    return result;
}

// Both supported guest architectures use little-endian integers. Frame fields
// can be unaligned, so load and store them with memcpy.
static int file_request(unsigned char op, unsigned char *input, size_t length,
                        unsigned char *output, size_t capacity) {
    if (length > 4096) return -E2BIG;
    char *name = file_path(&input, &length);
    if (!name) return -EINVAL;
    struct stat info;
    if (op == 'C') {
        char *to = file_path(&input, &length);
        if (!to || length) return -EINVAL;
        return file_copy(name, to);
    }
    if (op == 'W') {
        if (length < 4 || length - 4 > FILE_WRITE) return -EINVAL;
        if (capacity < 4) return -E2BIG;
        uint32_t offset, bytes = (uint32_t)length - 4;
        memcpy(&offset, input, 4);
        int fd = file_destination(name, !offset, &info);
        if (fd < 0) return fd;
        if (!offset && ftruncate(fd, 0) < 0) return file_close(fd, -errno);
        if (offset && info.st_size != offset) return file_close(fd, -ESTALE);
        int result = file_write_all(fd, input + 4, bytes, offset);
        memcpy(output, &bytes, 4);
        return file_close(fd, result < 0 ? result : 4);
    }
    if (op == 'R') {
        if (length != 8) return -EINVAL;
        uint32_t offset, size;
        memcpy(&offset, input, 4);
        memcpy(&size, input + 4, 4);
        if (!size || size > FILE_CHUNK) return -EINVAL;
        if (capacity <= size) return -E2BIG;
        int fd = file_regular(AT_FDCWD, name, O_RDONLY, &info);
        if (fd < 0) return fd;
        ssize_t n;
        do { n = pread(fd, output + 1, size, offset); } while (n < 0 && errno == EINTR);
        if (n < 0) return file_close(fd, -errno);
        output[0] = n < size || (info.st_size > 0 && (off_t)offset + n >= info.st_size);
        return file_close(fd, 1 + (int)n);
    }
    if (length) return -EINVAL;
    if (op == 'L') return file_list(name, output, capacity);
    if (op == 'S') {
        if (capacity < 9) return -E2BIG;
        if (lstat(name, &info) < 0) return -errno;
        uint64_t size = (uint64_t)info.st_size;
        output[0] = file_kind(info.st_mode);
        memcpy(output + 1, &size, 8);
        return 9;
    }
    if (op == 'M') {
        int dir = file_parent(name, NULL);
        return dir < 0 ? dir : file_close(dir, 0);
    }
    if (op == 'D') {
        char *leaf;
        int dir = file_parent(name, &leaf);
        if (dir < 0) return dir;
        if (fstatat(dir, leaf, &info, AT_SYMLINK_NOFOLLOW) < 0) return file_close(dir, -errno);
        int flags = S_ISDIR(info.st_mode) ? AT_REMOVEDIR : 0;
        return file_close(dir, unlinkat(dir, leaf, flags) < 0 ? -errno : 0);
    }
    return -ENOSYS;
}
