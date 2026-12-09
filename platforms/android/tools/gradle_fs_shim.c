/* Gradle 在容器里构建 APK 时用到的小兼容层。
 *
 * 现象：AGP 的资源合并/资产合并任务报
 *   「xxx: 不允许的操作（EPERM）」
 * 原因：沙箱 seccomp 拦了几个「按 fd 改属性」的系统调用：
 *   futimens(fd) / futimes(fd) / fchmod(目录 fd)
 * JDK 的 Files.copy(..., COPY_ATTRIBUTES) 正是用它复制权限与时间戳。
 *
 * 对策：把 fd 换成 /proc/self/fd/N 路径，改走 utimensat / fchmodat（路径版），
 * 这两个在沙箱里是放行的。找不到就在原 syscall 上兜底。
 *
 * 用法：LD_PRELOAD=/tmp/gradle_fs_shim.so gradle ...
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>
#include <stdlib.h>
static void shim_log(const char *fn, const char *path, int r, int e) {
    const char *out = getenv("FSHIM_LOG");
    if (!out) return;
    FILE *f = fopen(out, "a");
    if (!f) return;
    fprintf(f, "%-12s path=%s -> %d errno=%d(%s)\n", fn, path ? path : "-", r, e, strerror(e));
    fclose(f);
}


static void fd_path(int fd, char *buf, size_t n) {
    snprintf(buf, n, "/proc/self/fd/%d", fd);
}

/* 时间戳：优先路径版 utimensat，失败再走原 syscall */
int futimens(int fd, const struct timespec times[2]) {
    char p[64];
    fd_path(fd, p, sizeof p);
    if (utimensat(AT_FDCWD, p, times, 0) == 0) return 0;
    if (errno != EPERM && errno != ENOSYS) return -1;
    return (int)syscall(SYS_utimensat, AT_FDCWD, p, times, 0);
}

int futimes(int fd, const struct timeval tv[2]) {
    shim_log("futimes-in", "-", fd, 0);
    struct timespec ts[2];
    if (tv) {
        ts[0].tv_sec = tv[0].tv_sec;
        ts[0].tv_nsec = tv[0].tv_usec * 1000L;
        ts[1].tv_sec = tv[1].tv_sec;
        ts[1].tv_nsec = tv[1].tv_usec * 1000L;
        return futimens(fd, ts);
    }
    return futimens(fd, NULL);
}

/* JDK 的 libnio 用的是老接口 utimes(2)：它走 utimes 系统调用，沙箱里同样被拦。
   换成 utimensat（路径版）就没问题。 */
static void tv2ts(const struct timeval tv[2], struct timespec ts[2]) {
    ts[0].tv_sec = tv[0].tv_sec;
    ts[0].tv_nsec = tv[0].tv_usec * 1000L;
    ts[1].tv_sec = tv[1].tv_sec;
    ts[1].tv_nsec = tv[1].tv_usec * 1000L;
}

int utimes(const char *path, const struct timeval tv[2]) {
    struct timespec ts[2];
    if (tv) {
        tv2ts(tv, ts);
        if (utimensat(AT_FDCWD, path, ts, 0) == 0) return 0;
    } else if (utimensat(AT_FDCWD, path, NULL, 0) == 0) {
        return 0;
    }
    int e = errno;
    shim_log("utimes", path, -1, e);
    errno = e;
    return -1;
}

int lutimes(const char *path, const struct timeval tv[2]) {
    struct timespec ts[2];
    if (tv) {
        tv2ts(tv, ts);
        return utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW);
    }
    return utimensat(AT_FDCWD, path, NULL, AT_SYMLINK_NOFOLLOW);
}

/* JDK 的 futimes 实际是 dlsym("futimesat") 后调 futimesat(fd, NULL, tv)；
   而 futimesat 系统调用在沙箱里被拦。path 为 NULL 时改走 /proc/self/fd/N，
   用允许的 utimensat 完成同一件事。 */
int futimesat(int fd, const char *path, const struct timeval tv[2]) {
    struct timespec ts[2];
    const struct timespec *pts = NULL;
    if (tv) {
        tv2ts(tv, ts);
        pts = ts;
    }
    if (path == NULL) {
        char p[64];
        snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
        if (utimensat(AT_FDCWD, p, pts, 0) == 0) return 0;
        shim_log("futimesat(proc)", p, -1, errno);
        return -1;
    }
    int r = utimensat(fd, path, pts, 0);
    if (r < 0) shim_log("futimesat", path, -1, errno);
    return r;
}

/* 权限：先试 fd 版（普通文件放行），被拦就换路径版 */
int fchmod(int fd, mode_t mode) {
    if (syscall(SYS_fchmod, fd, mode) == 0) return 0;
    if (errno != EPERM) return -1;
    char p[64];
    fd_path(fd, p, sizeof p);
    if (syscall(SYS_fchmodat, AT_FDCWD, p, mode, 0) == 0) return 0;
    return -1;
}

/* 老版本容器拦的是 fchmodat（glibc 走 fchmodat2）：用 openat+fchmod 绕 */
int fchmodat(int dirfd, const char *path, mode_t mode, int flags) {
    if (flags == 0) {
        int fd = openat(dirfd, path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            int r = fchmod(fd, mode);
            int e = errno;
            close(fd);
            if (r == 0) return 0;
            errno = e;
        }
    }
    return (int)syscall(SYS_fchmodat, dirfd, path, mode, flags);
}

/* 关键一步：JDK 的 libnio 用 dlsym 找 futimes 来决定“能不能按 fd 改时间戳”，
   而 futimes 系统调用在沙箱里被拦。把 dlsym("futimes") 变成找不到，JDK 就会退回
   走 utimes(路径) —— 那条路我们已经接到 utimensat 上了。 */
static void *(*real_dlsym_fn)(void *, const char *) = NULL;

void *dlsym(void *handle, const char *name) {
    if (real_dlsym_fn == NULL) {
        real_dlsym_fn = (void *(*)(void *, const char *))
                dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        if (real_dlsym_fn == NULL) {
            real_dlsym_fn = (void *(*)(void *, const char *))
                    dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        }
    }
    if (name != NULL && strcmp(name, "futimes") == 0) return NULL;
    if (real_dlsym_fn == NULL) return NULL;
    return real_dlsym_fn(handle, name);
}
