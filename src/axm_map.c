#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <time.h>

#define MAX_MAPS 128
static char g_t[MAX_MAPS][512];
static char g_r[MAX_MAPS][512];
static int  g_n = -1;

/* bionic 的 environ 在 LD_PRELOAD 的 .so 里是 NULL，
   从 /proc/self/environ 读（用 syscall 绕过自身 hook） */
static const char *axm_getenv(const char *name) {
    static char buf[8192];
    static char *envp[128];
    static int nenv = -1;
    if (nenv < 0) {
        nenv = 0;
        int fd = (int)syscall(SYS_openat, AT_FDCWD, "/proc/self/environ", O_RDONLY, 0);
        if (fd >= 0) {
            long n = syscall(SYS_read, fd, buf, sizeof(buf) - 1);
            syscall(SYS_close, fd);
            if (n > 0) {
                buf[n] = 0;
                char *p = buf, *end = buf + n;
                while (p < end && nenv < 128) {
                    envp[nenv++] = p;
                    p += strlen(p) + 1;
                }
            }
        }
    }
    size_t nl = strlen(name);
    for (int i = 0; i < nenv; i++) {
        if (strncmp(envp[i], name, nl) == 0 && envp[i][nl] == '=')
            return envp[i] + nl + 1;
    }
    return NULL;
}

static void load_map(void) {
    if (g_n >= 0) return;
    g_n = 0;
    const char *p = axm_getenv("AXM_MAP");
    if (!p) p = "/data/local/tmp/axm/map.txt";
    FILE *f = fopen(p, "r");
    if (!f) return;
    char line[1100];
    while (fgets(line, sizeof line, f) && g_n < MAX_MAPS) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        if (!line[0] || line[0] == '#') continue;
        char *sp = strchr(line, ' ');
        if (!sp) continue;
        *sp = 0;
        snprintf(g_t[g_n], 512, "%s", line);
        snprintf(g_r[g_n], 512, "%s", sp + 1);
        /* 归一去尾斜杠：/a/b/ 与 /a/b 视为同一前缀 */
        size_t tl = strlen(g_t[g_n]);
        while (tl > 1 && g_t[g_n][tl - 1] == '/') g_t[g_n][--tl] = 0;
        size_t rl = strlen(g_r[g_n]);
        while (rl > 1 && g_r[g_n][rl - 1] == '/') g_r[g_n][--rl] = 0;
        g_n++;
    }
    fclose(f);
}

/* 两个参数的 hook（rename/link/symlink）会在同一个表达式里调两次 mp()。
 * 以前 mp() 只用一个 static 缓冲区 → 第二次把第一次覆盖掉，两个参数变成同一条路径
 * （实测：mv 失败、sed -i 留下临时文件、ln 报 EEXIST）。
 * 改成轮转缓冲，每次调用拿不同槽位。 */
#define AXM_BUFS 8
static char g_mpbuf[AXM_BUFS][1024];
static int g_mpi = 0;
static char g_rmpbuf[AXM_BUFS][1024];
static int g_rmpi = 0;

static const char *mp(const char *path) {
    load_map();
    if (!path || g_n <= 0 || path[0] != '/') return path;
    for (int i = 0; i < g_n; i++) {
        size_t l = strlen(g_t[i]);
        if (l == 0) continue;
        if (strncmp(path, g_t[i], l) != 0) continue;
        /* 前缀边界：/a/b 只能匹配 /a/b 或 /a/b/...，不能匹配 /a/bx */
        if (path[l] != '\0' && path[l] != '/') continue;
        char *buf = g_mpbuf[g_mpi++ & (AXM_BUFS - 1)];
        snprintf(buf, 1024, "%s%s", g_r[i], path + l);
        return buf;
    }
    return path;
}

/* 反向映射：替换路径 -> 目标路径（给 readdir 用） */
/* 反向映射：替换路径 -> 目标路径（给 readdir 用） */
static const char *rmp(const char *path) {
    load_map();
    if (!path || g_n <= 0) return path;
    for (int i = 0; i < g_n; i++) {
        size_t l = strlen(g_r[i]);
        if (l == 0) continue;
        if (strncmp(path, g_r[i], l) != 0) continue;
        if (path[l] != '\0' && path[l] != '/') continue;
        char *buf = g_rmpbuf[g_rmpi++ & (AXM_BUFS - 1)];
        snprintf(buf, 1024, "%s%s", g_t[i], path + l);
        return buf;
    }
    return path;
}

/* 把 readlink 系列的输出从替换路径反向映射回虚拟路径；就地改写 buf */
static ssize_t axm_revmap_buf(char *buf, ssize_t n, size_t bufsiz) {
    if (n <= 0) return n;
    char tmp[1024];
    if ((size_t)n >= sizeof tmp) return n;
    memcpy(tmp, buf, (size_t)n);
    tmp[n] = 0;
    const char *r = rmp(tmp);
    if (r != tmp) {
        size_t l = strlen(r);
        if (l <= bufsiz) { memcpy(buf, r, l); return (ssize_t)l; }
    }
    return n;
}

int open(const char *path, int flags, ...) {
    static int (*real)(const char*, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "open");
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        mode_t m = (mode_t)va_arg(ap, int); va_end(ap);
        return real(mp(path), flags, m);
    }
    return real(mp(path), flags);
}

int open64(const char *path, int flags, ...) {
    static int (*real)(const char*, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "open64");
    if (!real) real = dlsym(RTLD_NEXT, "open");
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        mode_t m = (mode_t)va_arg(ap, int); va_end(ap);
        return real(mp(path), flags, m);
    }
    return real(mp(path), flags);
}

int openat(int dirfd, const char *path, int flags, ...) {
    static int (*real)(int, const char*, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "openat");
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        mode_t m = (mode_t)va_arg(ap, int); va_end(ap);
        return real(dirfd, mp(path), flags, m);
    }
    return real(dirfd, mp(path), flags);
}

int stat(const char *path, struct stat *buf) {
    static int (*real)(const char*, struct stat*);
    if (!real) real = (int (*)(const char*, struct stat*))dlsym(RTLD_NEXT, "stat");
    if (!real) return -1;
    return real(mp(path), buf);
}

int lstat(const char *path, struct stat *buf) {
    static int (*real)(const char*, struct stat*);
    if (!real) real = (int (*)(const char*, struct stat*))dlsym(RTLD_NEXT, "lstat");
    if (!real) return -1;
    return real(mp(path), buf);
}

int access(const char *path, int mode) {
    static int (*real)(const char*, int);
    if (!real) real = dlsym(RTLD_NEXT, "access");
    return real(mp(path), mode);
}

int faccessat(int dirfd, const char *path, int mode, int flags) {
    static int (*real)(int, const char*, int, int);
    if (!real) real = dlsym(RTLD_NEXT, "faccessat");
    return real(dirfd, mp(path), mode, flags);
}

FILE *fopen(const char *path, const char *mode) {
    static FILE* (*real)(const char*, const char*);
    if (!real) real = dlsym(RTLD_NEXT, "fopen");
    return real(mp(path), mode);
}

DIR *opendir(const char *path) {
    static DIR* (*real)(const char*);
    if (!real) real = dlsym(RTLD_NEXT, "opendir");
    return real(mp(path));
}

char *realpath(const char *path, char *resolved) {
    static char* (*real)(const char*, char*);
    if (!real) real = (char* (*)(const char*, char*))dlsym(RTLD_NEXT, "realpath");
    if (!real) return NULL;
    char *r = real(mp(path), resolved);
    if (r) {
        const char *m = rmp(r);
        if (m != r) {
            if (resolved) { size_t lm = strlen(m); memcpy(resolved, m, lm + 1); }
        }
    }
    return r;
}

int execve(const char *path, char *const argv[], char *const envp[]) {
    static int (*real)(const char*, char *const[], char *const[]);
    if (!real) real = dlsym(RTLD_NEXT, "execve");
    return real(mp(path), argv, envp);
}
int statx(int dirfd, const char *path, int flags, unsigned int mask, struct statx *buf) {
    static int (*real)(int, const char*, int, unsigned int, struct statx*);
    if (!real) real = dlsym(RTLD_NEXT, "statx");
    return real(dirfd, mp(path), flags, mask, buf);
}
int fstatat(int dirfd, const char *path, struct stat *buf, int flags) {
    static int (*real)(int, const char*, struct stat*, int);
    if (!real) real = (int (*)(int, const char*, struct stat*, int))dlsym(RTLD_NEXT, "fstatat");
    if (!real) return -1;
    return real(dirfd, mp(path), buf, flags);
}

int chdir(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "chdir");
    if (!real) return (int)-1;
    return real(mp(path));
}

int mkdir(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "mkdir");
    if (!real) return (int)-1;
    return real(mp(path), mode);
}

int mkdirat(int dirfd, const char *path, mode_t mode) {
    static int (*real)(int, const char *, mode_t);
    if (!real) real = (int (*)(int, const char *, mode_t))dlsym(RTLD_NEXT, "mkdirat");
    if (!real) return (int)-1;
    return real(dirfd, mp(path), mode);
}

int rmdir(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "rmdir");
    if (!real) return (int)-1;
    return real(mp(path));
}

int unlink(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "unlink");
    if (!real) return (int)-1;
    return real(mp(path));
}

int unlinkat(int dirfd, const char *path, int flags) {
    static int (*real)(int, const char *, int);
    if (!real) real = (int (*)(int, const char *, int))dlsym(RTLD_NEXT, "unlinkat");
    if (!real) return (int)-1;
    return real(dirfd, mp(path), flags);
}

int rename(const char *oldpath, const char *newpath) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    if (!real) return -1;
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(a, b);
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    static int (*real)(int, const char *, int, const char *);
    if (!real) real = (int (*)(int, const char *, int, const char *))dlsym(RTLD_NEXT, "renameat");
    if (!real) return -1;
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(olddirfd, a, newdirfd, b);
}

int chmod(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "chmod");
    if (!real) return (int)-1;
    return real(mp(path), mode);
}

int fchmodat(int dirfd, const char *path, mode_t mode, int flags) {
    static int (*real)(int, const char *, mode_t, int);
    if (!real) real = (int (*)(int, const char *, mode_t, int))dlsym(RTLD_NEXT, "fchmodat");
    if (!real) return (int)-1;
    return real(dirfd, mp(path), mode, flags);
}

int chown(const char *path, uid_t uid, gid_t gid) {
    static int (*real)(const char *, uid_t, gid_t);
    if (!real) real = (int (*)(const char *, uid_t, gid_t))dlsym(RTLD_NEXT, "chown");
    if (!real) return (int)-1;
    return real(mp(path), uid, gid);
}

int truncate(const char *path, off_t length) {
    static int (*real)(const char *, off_t);
    if (!real) real = (int (*)(const char *, off_t))dlsym(RTLD_NEXT, "truncate");
    if (!real) return (int)-1;
    return real(mp(path), length);
}

int link(const char *oldpath, const char *newpath) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "link");
    if (!real) return -1;
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(a, b);
}

int symlink(const char *target, const char *linkpath) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "symlink");
    if (!real) return -1;
    const char *a = mp(target);
    const char *b = mp(linkpath);
    return real(a, b);
}

ssize_t readlink(const char *path, char *buf, size_t bufsiz) {
    static ssize_t (*real)(const char *, char *, size_t);
    if (!real) real = (ssize_t (*)(const char *, char *, size_t))dlsym(RTLD_NEXT, "readlink");
    if (!real) return (ssize_t)-1;
    ssize_t n = real(mp(path), buf, bufsiz);
    return axm_revmap_buf(buf, n, bufsiz);
}

int statfs(const char *path, struct statfs *buf) {
    static int (*real)(const char *, struct statfs *);
    if (!real) real = (int (*)(const char *, struct statfs *))dlsym(RTLD_NEXT, "statfs");
    if (!real) return (int)-1;
    return real(mp(path), buf);
}

int chroot(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "chroot");
    if (!real) return (int)-1;
    return real(mp(path));
}
struct dirent *readdir(DIR *dirp) {
    static struct dirent *(*real)(DIR*);
    if (!real) real = dlsym(RTLD_NEXT, "readdir");
    if (!real) return NULL;
    struct dirent *d = real(dirp);
    if (!d) return d;
    load_map();
    if (g_n <= 0) return d;
    int fd = dirfd(dirp);
    if (fd < 0) return d;
    char procfd[64], dirpath[512];
    snprintf(procfd, sizeof procfd, "/proc/self/fd/%d", fd);
    long n = syscall(SYS_readlinkat, AT_FDCWD, procfd, dirpath, sizeof dirpath - 1);
    if (n <= 0) return d;
    dirpath[n] = 0;
    char full[1024];
    snprintf(full, sizeof full, "%s/%s", dirpath, d->d_name);
    const char *mapped = rmp(full);
    if (mapped != full) {
        const char *base = strrchr(mapped, '/');
        base = base ? base + 1 : mapped;
        snprintf(d->d_name, 256, "%s", base);
    }
    return d;
}

struct dirent64 *readdir64(DIR *dirp) {
    static struct dirent64 *(*real)(DIR*);
    if (!real) real = dlsym(RTLD_NEXT, "readdir64");
    if (!real) return NULL;
    struct dirent64 *d = real(dirp);
    if (!d) return d;
    load_map();
    if (g_n <= 0) return d;
    int fd = dirfd(dirp);
    if (fd < 0) return d;
    char procfd[64], dirpath[512];
    snprintf(procfd, sizeof procfd, "/proc/self/fd/%d", fd);
    long n = syscall(SYS_readlinkat, AT_FDCWD, procfd, dirpath, sizeof dirpath - 1);
    if (n <= 0) return d;
    dirpath[n] = 0;
    char full[1024];
    snprintf(full, sizeof full, "%s/%s", dirpath, d->d_name);
    const char *mapped = rmp(full);
    if (mapped != full) {
        const char *base = strrchr(mapped, '/');
        base = base ? base + 1 : mapped;
        snprintf(d->d_name, 256, "%s", base);
    }
    return d;
}

/* fortify 版本的 openat / open —— RTLD_NEXT 找不到，必须 dlopen libc 直接查 */
static void *axm_libc(void) {
    static void *h = NULL;
    if (!h) h = dlopen("libc.so", RTLD_NOW | RTLD_GLOBAL);
    return h;
}

int __openat_2(int dirfd, const char *path, int flags) {
    static int (*real)(int, const char *, int);
    if (!real) {
        void *h = axm_libc();
        if (h) real = (int (*)(int, const char *, int))dlsym(h, "__openat_2");
        if (!real) real = (int (*)(int, const char *, int))dlsym(RTLD_NEXT, "__openat_2");
    }
    if (!real) return -1;
    return real(dirfd, mp(path), flags);
}

int __open_2(const char *path, int flags) {
    static int (*real)(const char *, int);
    if (!real) {
        void *h = axm_libc();
        if (h) real = (int (*)(const char *, int))dlsym(h, "__open_2");
    }
    if (!real) return -1;
    return real(mp(path), flags);
}

FILE *__fopen_internal(const char *path, const char *mode, int is32) {
    static FILE *(*real)(const char *, const char *, int);
    if (!real) {
        void *h = axm_libc();
        if (h) real = (FILE *(*)(const char *, const char *, int))dlsym(h, "__fopen_internal");
    }
    if (!real) return NULL;
    return real(mp(path), mode, is32);
}

/* ---- 补充：创建/修改挂钩（bionic 导出、toybox 常用） ---- */
int creat(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "creat");
    if (!real) return -1;
    return real(mp(path), mode);
}
int creat64(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "creat64");
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "creat");
    if (!real) return -1;
    return real(mp(path), mode);
}
int openat64(int dirfd, const char *path, int flags, ...) {
    static int (*real)(int, const char*, int, ...);
    if (!real) real = (int (*)(int, const char *, int, ...))dlsym(RTLD_NEXT, "openat64");
    if (!real) real = (int (*)(int, const char *, int, ...))dlsym(RTLD_NEXT, "openat");
    if (!real) return -1;
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        mode_t m = (mode_t)va_arg(ap, int); va_end(ap);
        return real(dirfd, mp(path), flags, m);
    }
    return real(dirfd, mp(path), flags);
}
int truncate64(const char *path, off64_t length) {
    static int (*real)(const char *, off64_t);
    if (!real) real = (int (*)(const char *, off64_t))dlsym(RTLD_NEXT, "truncate64");
    if (!real) return -1;
    return real(mp(path), length);
}
int linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags) {
    static int (*real)(int, const char*, int, const char*, int);
    if (!real) real = (int (*)(int, const char*, int, const char*, int))dlsym(RTLD_NEXT, "linkat");
    if (!real) return -1;
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(olddirfd, a, newdirfd, b, flags);
}
int symlinkat(const char *target, int newdirfd, const char *linkpath) {
    static int (*real)(const char*, int, const char*);
    if (!real) real = (int (*)(const char*, int, const char*))dlsym(RTLD_NEXT, "symlinkat");
    if (!real) return -1;
    const char *a = mp(target);
    const char *b = mp(linkpath);
    return real(a, newdirfd, b);
}
int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    static int (*real)(int, const char*, int, const char*, unsigned int);
    if (!real) real = (int (*)(int, const char*, int, const char*, unsigned int))dlsym(RTLD_NEXT, "renameat2");
    if (!real) return -1;
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(olddirfd, a, newdirfd, b, flags);
}
int fchownat(int dirfd, const char *path, uid_t owner, gid_t group, int flags) {
    static int (*real)(int, const char*, uid_t, gid_t, int);
    if (!real) real = (int (*)(int, const char*, uid_t, gid_t, int))dlsym(RTLD_NEXT, "fchownat");
    if (!real) return -1;
    return real(dirfd, mp(path), owner, group, flags);
}
int lchown(const char *path, uid_t owner, gid_t group) {
    static int (*real)(const char*, uid_t, gid_t);
    if (!real) real = (int (*)(const char*, uid_t, gid_t))dlsym(RTLD_NEXT, "lchown");
    if (!real) return -1;
    return real(mp(path), owner, group);
}

FILE *freopen(const char *path, const char *mode, FILE *stream) {
    static FILE *(*real)(const char*, const char*, FILE*);
    if (!real) real = (FILE *(*)(const char*, const char*, FILE*))dlsym(RTLD_NEXT, "freopen");
    if (!real) return NULL;
    return real(mp(path), mode, stream);
}
int remove(const char *path) {
    static int (*real)(const char*);
    if (!real) real = (int (*)(const char*))dlsym(RTLD_NEXT, "remove");
    if (!real) return -1;
    return real(mp(path));
}
int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags) {
    static int (*real)(int, const char*, const struct timespec*, int);
    if (!real) real = (int (*)(int, const char*, const struct timespec*, int))dlsym(RTLD_NEXT, "utimensat");
    if (!real) return -1;
    if (!path) return real(dirfd, path, times, flags);
    return real(dirfd, mp(path), times, flags);
}
char *getcwd(char *buf, size_t size) {
    static char *(*real)(char*, size_t);
    if (!real) real = (char *(*)(char*, size_t))dlsym(RTLD_NEXT, "getcwd");
    if (!real) return NULL;
    char *r = real(buf, size);
    if (r) {
        const char *m = rmp(r);
        if (m != r) snprintf(r, size, "%s", m);
    }
    return r;
}

ssize_t readlinkat(int dirfd, const char *path, char *buf, size_t bufsiz) {
    static ssize_t (*real)(int, const char*, char*, size_t);
    if (!real) real = (ssize_t (*)(int, const char*, char*, size_t))dlsym(RTLD_NEXT, "readlinkat");
    if (!real) return (ssize_t)-1;
    ssize_t n = real(dirfd, mp(path), buf, bufsiz);
    return axm_revmap_buf(buf, n, bufsiz);
}
ssize_t __readlinkat_chk(int dirfd, const char *path, char *buf, size_t bufsiz, size_t bufsize_actual) {
    (void)bufsize_actual;
    return readlinkat(dirfd, path, buf, bufsiz);
}
ssize_t __readlink_chk(const char *path, char *buf, size_t bufsiz, size_t bufsize_actual) {
    (void)bufsize_actual;
    return readlink(path, buf, bufsiz);
}
