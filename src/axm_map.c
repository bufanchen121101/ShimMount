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

/* ============================================================================
 * 真写模式（21 号方案 §1.3）
 * ----------------------------------------------------------------------------
 * 背景：VFS 映射只对注入了 .so 的进程可见；模块在映射前缀下创建的文件落在
 *       overlay，普通 shell / 文件管理器看不到（真实路径没有文件）。
 *
 * 开关：环境变量 AXM_WRITE=real（由注入端传入；没设 / 其它值 = 旧 overlay 语义）。
 *
 * 语义（real 模式，只对 mp() 命中的前缀生效）：
 *   创建（目标原不存在） → 直接写真实路径，成功后记 `A <path>`
 *   修改（目标存在且要写） → 首次改前把原文件备份到
 *                            $SM/backup/<id>/<encoded>，记 `M <path>`，再真写
 *   删除 unlink           → 先备份原文件，再真删，记 `D <path>`
 *   rename/mkdir/rmdir/truncate 同理
 *   真实路径不可写（EACCES/EROFS/ENOENT，如 /system 只读分区）→ 退回旧 overlay 路径
 *   读：真写清单里的路径只看真实路径；其它按「旧 overlay 目标存在就看 overlay，
 *       否则看真实路径」——保留原「模块替换系统文件」的语义
 *
 * 清单：<SM>/files/<id>.list       一行一个 `A|M|D <虚拟路径>`
 * 备份：<SM>/backup/<id>/<encoded> encoded = 路径里的 '/' 全换成 '_'（与 sm_del 一致）
 * 其中 <SM> 与 <id> 从 AXM_MAP 推导：AXM_MAP = <SM>/rules/<id>.map
 *
 * 所有清单 / 备份 / 读写都用 raw syscall（openat/read/write/mkdirat/unlinkat…），
 * 不经过本 .so 的 hook，避免递归。
 * ========================================================================== */
static char g_sm_base[512];
static char g_sm_id[128];
static int  g_sm_ready = -1;

static int axm_sm_info(void) {
    if (g_sm_ready >= 0) return g_sm_ready == 0 ? 0 : -1;
    const char *map = axm_getenv("AXM_MAP");
    if (!map) return -1;
    const char *p = NULL, *q = map;
    while ((q = strstr(q, "/rules/")) != NULL) { p = q; q += 7; }
    if (!p) return -1;
    size_t bl = (size_t)(p - map);
    if (bl == 0 || bl >= sizeof g_sm_base) return -1;
    memcpy(g_sm_base, map, bl);
    g_sm_base[bl] = 0;
    const char *id = p + 7;
    const char *dot = strstr(id, ".map");
    if (!dot) return -1;
    size_t il = (size_t)(dot - id);
    if (il == 0 || il >= sizeof g_sm_id || memchr(id, '/', il) != NULL) return -1;
    memcpy(g_sm_id, id, il);
    g_sm_id[il] = 0;
    g_sm_ready = 0;
    return 0;
}

static int axm_real_mode(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    cached = 0;
    const char *w = axm_getenv("AXM_WRITE");
    if (w && strcmp(w, "real") == 0 && axm_sm_info() == 0) cached = 1;
    return cached;
}

static int axm_sys_open(const char *path, int flags, int mode) {
    return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
}

static int axm_exists(const char *path) {
    return syscall(SYS_faccessat, AT_FDCWD, path, F_OK) == 0;
}

static int axm_mkdir_p(const char *path) {
    char tmp[640];
    if (!path || strlen(path) >= sizeof tmp) return -1;
    strcpy(tmp, path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            syscall(SYS_mkdirat, AT_FDCWD, tmp, 0777);
            *p = '/';
        }
    }
    syscall(SYS_mkdirat, AT_FDCWD, tmp, 0777);
    return 0;
}

static void axm_enc(const char *path, char *out, size_t n) {
    if (n == 0) return;
    size_t i = 0;
    for (; path[i] && i + 1 < n; i++) out[i] = (path[i] == '/') ? '_' : path[i];
    out[i] = 0;
}

static int axm_path_list(char *out, size_t n) {
    return snprintf(out, n, "%s/files/%s.list", g_sm_base, g_sm_id) < (int)n ? 0 : -1;
}

static int axm_path_backup(const char *path, char *out, size_t n) {
    char enc[640];
    axm_enc(path, enc, sizeof enc);
    return snprintf(out, n, "%s/backup/%s/%s", g_sm_base, g_sm_id, enc) < (int)n ? 0 : -1;
}

static int axm_line_match(const char *line, const char *path, char *flag_out) {
    if ((line[0] == 'A' || line[0] == 'M' || line[0] == 'D') && line[1] == ' ' &&
        strcmp(line + 2, path) == 0) {
        if (flag_out) *flag_out = line[0];
        return 1;
    }
    return 0;
}

/* 清单里是否已有该路径的记录（每条路径只记一次，保持首次记录语义） */
static int axm_list_find(const char *path, char *flag_out) {
    char lp[720];
    if (axm_path_list(lp, sizeof lp) != 0) return 0;
    int fd = axm_sys_open(lp, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return 0;
    char chunk[1024], line[1400];
    size_t ll = 0;
    long r;
    int hit = 0;
    while (!hit && (r = syscall(SYS_read, fd, chunk, sizeof chunk)) > 0) {
        for (long i = 0; i < r; i++) {
            char c = chunk[i];
            if (c == '\n') {
                line[ll] = 0;
                if (ll > 0 && axm_line_match(line, path, flag_out)) hit = 1;
                ll = 0;
                if (hit) break;
            } else if (ll + 1 < sizeof line) {
                line[ll++] = c;
            }
        }
    }
    if (!hit && ll > 0) {
        line[ll] = 0;
        if (axm_line_match(line, path, flag_out)) hit = 1;
    }
    syscall(SYS_close, fd);
    return hit;
}

static void axm_list_append(char flag, const char *path) {
    if (axm_list_find(path, NULL)) return;
    char lp[720], fdir[640];
    if (axm_path_list(lp, sizeof lp) != 0) return;
    snprintf(fdir, sizeof fdir, "%s/files", g_sm_base);
    axm_mkdir_p(fdir);
    int fd = axm_sys_open(lp, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return;
    char line[1400];
    int n = snprintf(line, sizeof line, "%c %s\n", flag, path);
    if (n > 0 && n < (int)sizeof line) syscall(SYS_write, fd, line, (size_t)n);
    syscall(SYS_close, fd);
}

/* 备份原文件到 $SM/backup/<id>/<encoded>（已存在则跳过）；0=成功 */
static int axm_backup_copy(const char *path) {
    char bk[720];
    if (axm_path_backup(path, bk, sizeof bk) != 0) return -1;
    if (axm_exists(bk)) return 0;
    int in = axm_sys_open(path, O_RDONLY | O_CLOEXEC, 0);
    if (in < 0) return -1;
    char bdir[680];
    snprintf(bdir, sizeof bdir, "%s/backup/%s", g_sm_base, g_sm_id);
    axm_mkdir_p(bdir);
    int out = axm_sys_open(bk, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out < 0) { syscall(SYS_close, in); return -1; }
    char buf[8192];
    long r;
    int ok = 0;
    while ((r = syscall(SYS_read, in, buf, sizeof buf)) > 0) {
        long off = 0;
        while (off < r) {
            long w = syscall(SYS_write, out, buf + off, (size_t)(r - off));
            if (w <= 0) { ok = -1; break; }
            off += w;
        }
        if (ok < 0) break;
    }
    if (r < 0) ok = -1;
    syscall(SYS_close, in);
    syscall(SYS_close, out);
    if (ok < 0) syscall(SYS_unlinkat, AT_FDCWD, bk, 0);
    return ok;
}

/* 写前：已有记录就跳过；真实路径存在 → 备份 + 记 M */
static void axm_before_modify(const char *path) {
    if (axm_list_find(path, NULL)) return;
    if (!axm_exists(path)) return;
    if (axm_backup_copy(path) == 0) axm_list_append('M', path);
}

/* 创建成功后：没有记录就记 A（已有 D = 原文件被删后重建，还原时按 D 还原原文件） */
static void axm_after_create(const char *path) {
    if (axm_list_find(path, NULL)) return;
    axm_list_append('A', path);
}

/* 删除前：已有记录 → 按已有记录还原；否则备份原文件 + 记 D */
static void axm_before_unlink(const char *path) {
    if (axm_list_find(path, NULL)) return;
    if (!axm_exists(path)) return;
    if (axm_backup_copy(path) == 0) axm_list_append('D', path);
}

static int axm_is_mapped(const char *path) {
    if (!path || path[0] != '/') return 0;
    const char *m = mp(path);
    return m != path;
}

static int axm_open_modifies(int flags) {
    return (flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC) != 0 || (flags & O_APPEND) != 0;
}

/* real 路径失败后一律回退旧 overlay 路径（相当于旧版行为；只读分区 /system 等靠它）：
   bionic 没有 __errno_location，这里不读 errno，直接尝试回退。 */

static int axm_mode_is_write(const char *mode) {
    if (!mode) return 0;
    for (const char *p = mode; *p; p++) {
        if (*p == 'w' || *p == 'a' || *p == '+') return 1;
    }
    return 0;
}

/* 读类路径选择（real 模式）：
 *  - 真写清单里的路径 → 只看真实路径（删除后不回退旧 overlay，否则删了还能读到）
 *  - 旧 overlay 目标还在 → 保持旧语义（模块替换系统文件）
 *  - 否则 → 真实路径 */
static const char *axm_rpath(const char *path) {
    if (!path || path[0] != '/') return path;
    if (!axm_real_mode()) return mp(path);
    if (!axm_is_mapped(path)) return path;
    if (axm_list_find(path, NULL)) return path;
    const char *m = mp(path);
    if (m != path && axm_exists(m)) return m;
    return path;
}

/* rename 的前置记录：让卸载时能还原 old（移走/被覆盖）与 new（新建/被覆盖） */
static int axm_rename_prep(const char *oldp, const char *newp) {
    if (!axm_real_mode()) return 0;
    if (!axm_is_mapped(oldp) && !axm_is_mapped(newp)) return 0;
    if (!oldp || !newp || strcmp(oldp, newp) == 0) return 0;
    if (axm_is_mapped(oldp) && axm_exists(oldp) && !axm_list_find(oldp, NULL)) {
        if (axm_backup_copy(oldp) == 0) axm_list_append('D', oldp);
    }
    if (axm_is_mapped(newp)) {
        if (!axm_list_find(newp, NULL)) {
            if (axm_exists(newp)) {
                if (axm_backup_copy(newp) == 0) axm_list_append('M', newp);
            } else {
                axm_list_append('A', newp);
            }
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ hooks */

int open(const char *path, int flags, ...) {
    static int (*real)(const char*, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "open");
    mode_t m = 0;
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        m = (mode_t)va_arg(ap, int); va_end(ap);
    }
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_open_modifies(flags) && !(flags & O_CREAT))
            return real(axm_rpath(path), flags);
        int existed = axm_exists(path);
        if (existed && axm_open_modifies(flags)) axm_before_modify(path);
        int fd = (flags & O_CREAT) ? real(path, flags, m) : real(path, flags);
        if (fd >= 0) {
            if ((flags & O_CREAT) && !existed) axm_after_create(path);
            return fd;
        }
        if (1)
            return (flags & O_CREAT) ? real(mp(path), flags, m) : real(mp(path), flags);
        return fd;
    }
    if (flags & O_CREAT) return real(mp(path), flags, m);
    return real(mp(path), flags);
}

int open64(const char *path, int flags, ...) {
    static int (*real)(const char*, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "open64");
    if (!real) real = dlsym(RTLD_NEXT, "open");
    mode_t m = 0;
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        m = (mode_t)va_arg(ap, int); va_end(ap);
    }
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_open_modifies(flags) && !(flags & O_CREAT))
            return real(axm_rpath(path), flags);
        int existed = axm_exists(path);
        if (existed && axm_open_modifies(flags)) axm_before_modify(path);
        int fd = (flags & O_CREAT) ? real(path, flags, m) : real(path, flags);
        if (fd >= 0) {
            if ((flags & O_CREAT) && !existed) axm_after_create(path);
            return fd;
        }
        if (1)
            return (flags & O_CREAT) ? real(mp(path), flags, m) : real(mp(path), flags);
        return fd;
    }
    if (flags & O_CREAT) return real(mp(path), flags, m);
    return real(mp(path), flags);
}

int openat(int dirfd, const char *path, int flags, ...) {
    static int (*real)(int, const char*, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "openat");
    mode_t m = 0;
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        m = (mode_t)va_arg(ap, int); va_end(ap);
    }
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_open_modifies(flags) && !(flags & O_CREAT))
            return real(dirfd, axm_rpath(path), flags);
        int existed = axm_exists(path);
        if (existed && axm_open_modifies(flags)) axm_before_modify(path);
        int fd = (flags & O_CREAT) ? real(dirfd, path, flags, m) : real(dirfd, path, flags);
        if (fd >= 0) {
            if ((flags & O_CREAT) && !existed) axm_after_create(path);
            return fd;
        }
        if (1)
            return (flags & O_CREAT) ? real(dirfd, mp(path), flags, m) : real(dirfd, mp(path), flags);
        return fd;
    }
    if (flags & O_CREAT) return real(dirfd, mp(path), flags, m);
    return real(dirfd, mp(path), flags);
}

int stat(const char *path, struct stat *buf) {
    static int (*real)(const char*, struct stat*);
    if (!real) real = (int (*)(const char*, struct stat*))dlsym(RTLD_NEXT, "stat");
    if (!real) return -1;
    return real(axm_rpath(path), buf);
}

int lstat(const char *path, struct stat *buf) {
    static int (*real)(const char*, struct stat*);
    if (!real) real = (int (*)(const char*, struct stat*))dlsym(RTLD_NEXT, "lstat");
    if (!real) return -1;
    return real(axm_rpath(path), buf);
}

int access(const char *path, int mode) {
    static int (*real)(const char*, int);
    if (!real) real = dlsym(RTLD_NEXT, "access");
    return real(axm_rpath(path), mode);
}

int faccessat(int dirfd, const char *path, int mode, int flags) {
    static int (*real)(int, const char*, int, int);
    if (!real) real = dlsym(RTLD_NEXT, "faccessat");
    return real(dirfd, axm_rpath(path), mode, flags);
}

FILE *fopen(const char *path, const char *mode) {
    static FILE* (*real)(const char*, const char*);
    if (!real) real = dlsym(RTLD_NEXT, "fopen");
    if (axm_real_mode() && axm_is_mapped(path)) {
        int wr = axm_mode_is_write(mode);
        if (!wr) return real(axm_rpath(path), mode);
        int existed = axm_exists(path);
        if (wr && existed) axm_before_modify(path);
        FILE *f = real(path, mode);
        if (f) {
            if (wr && !existed) axm_after_create(path);
            return f;
        }
        return real(mp(path), mode);
    }
    return real(mp(path), mode);
}

DIR *opendir(const char *path) {
    static DIR* (*real)(const char*);
    if (!real) real = dlsym(RTLD_NEXT, "opendir");
    return real(axm_rpath(path));
}

char *realpath(const char *path, char *resolved) {
    static char* (*real)(const char*, char*);
    if (!real) real = (char* (*)(const char*, char*))dlsym(RTLD_NEXT, "realpath");
    if (!real) return NULL;
    char *r = real(axm_rpath(path), resolved);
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
    return real(axm_rpath(path), argv, envp);
}
int statx(int dirfd, const char *path, int flags, unsigned int mask, struct statx *buf) {
    static int (*real)(int, const char*, int, unsigned int, struct statx*);
    if (!real) real = dlsym(RTLD_NEXT, "statx");
    return real(dirfd, axm_rpath(path), flags, mask, buf);
}
int fstatat(int dirfd, const char *path, struct stat *buf, int flags) {
    static int (*real)(int, const char*, struct stat*, int);
    if (!real) real = (int (*)(int, const char*, struct stat*, int))dlsym(RTLD_NEXT, "fstatat");
    if (!real) return -1;
    return real(dirfd, axm_rpath(path), buf, flags);
}

int chdir(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "chdir");
    if (!real) return (int)-1;
    return real(axm_rpath(path));
}

int mkdir(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "mkdir");
    if (!real) return (int)-1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        int existed = axm_exists(path);
        int r = real(path, mode);
        if (r == 0) {
            if (!existed) axm_after_create(path);
            return 0;
        }
        if (1) return real(mp(path), mode);
        return r;
    }
    return real(mp(path), mode);
}

int mkdirat(int dirfd, const char *path, mode_t mode) {
    static int (*real)(int, const char *, mode_t);
    if (!real) real = (int (*)(int, const char *, mode_t))dlsym(RTLD_NEXT, "mkdirat");
    if (!real) return (int)-1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        int existed = axm_exists(path);
        int r = real(dirfd, path, mode);
        if (r == 0) {
            if (!existed) axm_after_create(path);
            return 0;
        }
        if (1) return real(dirfd, mp(path), mode);
        return r;
    }
    return real(dirfd, mp(path), mode);
}

int rmdir(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "rmdir");
    if (!real) return (int)-1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_exists(path)) return real(mp(path));
        int had = axm_list_find(path, NULL);
        int r = real(path);
        if (r == 0) {
            if (!had) axm_list_append('D', path);
            return 0;
        }
        if (1) return real(mp(path));
        return r;
    }
    return real(mp(path));
}

int unlink(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "unlink");
    if (!real) return (int)-1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_exists(path)) return real(mp(path));
        axm_before_unlink(path);
        int r = real(path);
        if (r < 0) return real(mp(path));
        return r;
    }
    return real(mp(path));
}

int unlinkat(int dirfd, const char *path, int flags) {
    static int (*real)(int, const char *, int);
    if (!real) real = (int (*)(int, const char *, int))dlsym(RTLD_NEXT, "unlinkat");
    if (!real) return (int)-1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_exists(path)) return real(dirfd, mp(path), flags);
        axm_before_unlink(path);
        int r = real(dirfd, path, flags);
        if (r < 0) return real(dirfd, mp(path), flags);
        return r;
    }
    return real(dirfd, mp(path), flags);
}

int rename(const char *oldpath, const char *newpath) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    if (!real) return -1;
    if (axm_rename_prep(oldpath, newpath)) {
        int r = real(oldpath, newpath);
        if (r < 0) return real(mp(oldpath), mp(newpath));
        return r;
    }
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(a, b);
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    static int (*real)(int, const char *, int, const char *);
    if (!real) real = (int (*)(int, const char *, int, const char *))dlsym(RTLD_NEXT, "renameat");
    if (!real) return -1;
    if (axm_rename_prep(oldpath, newpath)) {
        int r = real(olddirfd, oldpath, newdirfd, newpath);
        if (r < 0) return real(olddirfd, mp(oldpath), newdirfd, mp(newpath));
        return r;
    }
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(olddirfd, a, newdirfd, b);
}

int chmod(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "chmod");
    if (!real) return (int)-1;
    return real(axm_rpath(path), mode);
}

int fchmodat(int dirfd, const char *path, mode_t mode, int flags) {
    static int (*real)(int, const char *, mode_t, int);
    if (!real) real = (int (*)(int, const char *, mode_t, int))dlsym(RTLD_NEXT, "fchmodat");
    if (!real) return (int)-1;
    return real(dirfd, axm_rpath(path), mode, flags);
}

int chown(const char *path, uid_t uid, gid_t gid) {
    static int (*real)(const char *, uid_t, gid_t);
    if (!real) real = (int (*)(const char *, uid_t, gid_t))dlsym(RTLD_NEXT, "chown");
    if (!real) return (int)-1;
    return real(axm_rpath(path), uid, gid);
}

int truncate(const char *path, off_t length) {
    static int (*real)(const char *, off_t);
    if (!real) real = (int (*)(const char *, off_t))dlsym(RTLD_NEXT, "truncate");
    if (!real) return (int)-1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (axm_exists(path)) axm_before_modify(path);
        int r = real(path, length);
        if (r < 0) return real(mp(path), length);
        return r;
    }
    return real(mp(path), length);
}

int link(const char *oldpath, const char *newpath) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "link");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(newpath)) {
        int existed = axm_exists(newpath);
        int r = real(axm_rpath(oldpath), newpath);
        if (r == 0) {
            if (!existed) axm_after_create(newpath);
            return 0;
        }
        if (1) return real(axm_rpath(oldpath), mp(newpath));
        return r;
    }
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(a, b);
}

int symlink(const char *target, const char *linkpath) {
    static int (*real)(const char *, const char *);
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "symlink");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(linkpath)) {
        int existed = axm_exists(linkpath);
        int r = real(axm_rpath(target), linkpath);
        if (r == 0) {
            if (!existed) axm_after_create(linkpath);
            return 0;
        }
        if (1) return real(axm_rpath(target), mp(linkpath));
        return r;
    }
    const char *a = mp(target);
    const char *b = mp(linkpath);
    return real(a, b);
}

ssize_t readlink(const char *path, char *buf, size_t bufsiz) {
    static ssize_t (*real)(const char *, char *, size_t);
    if (!real) real = (ssize_t (*)(const char *, char *, size_t))dlsym(RTLD_NEXT, "readlink");
    if (!real) return (ssize_t)-1;
    ssize_t n = real(axm_rpath(path), buf, bufsiz);
    return axm_revmap_buf(buf, n, bufsiz);
}

int statfs(const char *path, struct statfs *buf) {
    static int (*real)(const char *, struct statfs *);
    if (!real) real = (int (*)(const char *, struct statfs *))dlsym(RTLD_NEXT, "statfs");
    if (!real) return (int)-1;
    return real(axm_rpath(path), buf);
}

int chroot(const char *path) {
    static int (*real)(const char *);
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "chroot");
    if (!real) return (int)-1;
    return real(axm_rpath(path));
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
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_open_modifies(flags) && !(flags & O_CREAT))
            return real(dirfd, axm_rpath(path), flags);
        int existed = axm_exists(path);
        if (existed && axm_open_modifies(flags)) axm_before_modify(path);
        int fd = real(dirfd, path, flags);
        if (fd >= 0) {
            if ((flags & O_CREAT) && !existed) axm_after_create(path);
            return fd;
        }
        if (1) return real(dirfd, mp(path), flags);
        return fd;
    }
    return real(dirfd, mp(path), flags);
}

int __open_2(const char *path, int flags) {
    static int (*real)(const char *, int);
    if (!real) {
        void *h = axm_libc();
        if (h) real = (int (*)(const char *, int))dlsym(h, "__open_2");
    }
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_open_modifies(flags) && !(flags & O_CREAT))
            return real(axm_rpath(path), flags);
        int existed = axm_exists(path);
        if (existed && axm_open_modifies(flags)) axm_before_modify(path);
        int fd = real(path, flags);
        if (fd >= 0) {
            if ((flags & O_CREAT) && !existed) axm_after_create(path);
            return fd;
        }
        if (1) return real(mp(path), flags);
        return fd;
    }
    return real(mp(path), flags);
}

FILE *__fopen_internal(const char *path, const char *mode, int is32) {
    static FILE *(*real)(const char *, const char *, int);
    if (!real) {
        void *h = axm_libc();
        if (h) real = (FILE *(*)(const char *, const char *, int))dlsym(h, "__fopen_internal");
    }
    if (!real) return NULL;
    if (axm_real_mode() && axm_is_mapped(path)) {
        int wr = axm_mode_is_write(mode);
        if (!wr) return real(axm_rpath(path), mode, is32);
        int existed = axm_exists(path);
        if (wr && existed) axm_before_modify(path);
        FILE *f = real(path, mode, is32);
        if (f) {
            if (wr && !existed) axm_after_create(path);
            return f;
        }
        return real(mp(path), mode, is32);
    }
    return real(mp(path), mode, is32);
}

/* ---- 补充：创建/修改挂钩（bionic 导出、toybox 常用） ---- */
int creat(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "creat");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        int existed = axm_exists(path);
        if (existed) axm_before_modify(path);
        int fd = real(path, mode);
        if (fd >= 0) {
            if (!existed) axm_after_create(path);
            return fd;
        }
        if (1) return real(mp(path), mode);
        return fd;
    }
    return real(mp(path), mode);
}
int creat64(const char *path, mode_t mode) {
    static int (*real)(const char *, mode_t);
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "creat64");
    if (!real) real = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "creat");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        int existed = axm_exists(path);
        if (existed) axm_before_modify(path);
        int fd = real(path, mode);
        if (fd >= 0) {
            if (!existed) axm_after_create(path);
            return fd;
        }
        if (1) return real(mp(path), mode);
        return fd;
    }
    return real(mp(path), mode);
}
int openat64(int dirfd, const char *path, int flags, ...) {
    static int (*real)(int, const char*, int, ...);
    if (!real) real = (int (*)(int, const char *, int, ...))dlsym(RTLD_NEXT, "openat64");
    if (!real) real = (int (*)(int, const char *, int, ...))dlsym(RTLD_NEXT, "openat");
    if (!real) return -1;
    mode_t m = 0;
    if (flags & O_CREAT) {
        va_list ap; va_start(ap, flags);
        m = (mode_t)va_arg(ap, int); va_end(ap);
    }
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_open_modifies(flags) && !(flags & O_CREAT))
            return real(dirfd, axm_rpath(path), flags);
        int existed = axm_exists(path);
        if (existed && axm_open_modifies(flags)) axm_before_modify(path);
        int fd = (flags & O_CREAT) ? real(dirfd, path, flags, m) : real(dirfd, path, flags);
        if (fd >= 0) {
            if ((flags & O_CREAT) && !existed) axm_after_create(path);
            return fd;
        }
        if (1)
            return (flags & O_CREAT) ? real(dirfd, mp(path), flags, m) : real(dirfd, mp(path), flags);
        return fd;
    }
    if (flags & O_CREAT) return real(dirfd, mp(path), flags, m);
    return real(dirfd, mp(path), flags);
}
int truncate64(const char *path, off64_t length) {
    static int (*real)(const char *, off64_t);
    if (!real) real = (int (*)(const char *, off64_t))dlsym(RTLD_NEXT, "truncate64");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (axm_exists(path)) axm_before_modify(path);
        int r = real(path, length);
        if (r < 0) return real(mp(path), length);
        return r;
    }
    return real(mp(path), length);
}
int linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags) {
    static int (*real)(int, const char*, int, const char*, int);
    if (!real) real = (int (*)(int, const char*, int, const char*, int))dlsym(RTLD_NEXT, "linkat");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(newpath)) {
        int existed = axm_exists(newpath);
        int r = real(olddirfd, axm_rpath(oldpath), newdirfd, newpath, flags);
        if (r == 0) {
            if (!existed) axm_after_create(newpath);
            return 0;
        }
        if (1)
            return real(olddirfd, axm_rpath(oldpath), newdirfd, mp(newpath), flags);
        return r;
    }
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(olddirfd, a, newdirfd, b, flags);
}
int symlinkat(const char *target, int newdirfd, const char *linkpath) {
    static int (*real)(const char*, int, const char*);
    if (!real) real = (int (*)(const char*, int, const char*))dlsym(RTLD_NEXT, "symlinkat");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(linkpath)) {
        int existed = axm_exists(linkpath);
        int r = real(axm_rpath(target), newdirfd, linkpath);
        if (r == 0) {
            if (!existed) axm_after_create(linkpath);
            return 0;
        }
        if (1) return real(axm_rpath(target), newdirfd, mp(linkpath));
        return r;
    }
    const char *a = mp(target);
    const char *b = mp(linkpath);
    return real(a, newdirfd, b);
}
int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    static int (*real)(int, const char*, int, const char*, unsigned int);
    if (!real) real = (int (*)(int, const char*, int, const char*, unsigned int))dlsym(RTLD_NEXT, "renameat2");
    if (!real) return -1;
    if (axm_rename_prep(oldpath, newpath)) {
        int r = real(olddirfd, oldpath, newdirfd, newpath, flags);
        if (r < 0)
            return real(olddirfd, mp(oldpath), newdirfd, mp(newpath), flags);
        return r;
    }
    const char *a = mp(oldpath);
    const char *b = mp(newpath);
    return real(olddirfd, a, newdirfd, b, flags);
}
int fchownat(int dirfd, const char *path, uid_t owner, gid_t group, int flags) {
    static int (*real)(int, const char*, uid_t, gid_t, int);
    if (!real) real = (int (*)(int, const char*, uid_t, gid_t, int))dlsym(RTLD_NEXT, "fchownat");
    if (!real) return -1;
    return real(dirfd, axm_rpath(path), owner, group, flags);
}
int lchown(const char *path, uid_t owner, gid_t group) {
    static int (*real)(const char*, uid_t, gid_t);
    if (!real) real = (int (*)(const char*, uid_t, gid_t))dlsym(RTLD_NEXT, "lchown");
    if (!real) return -1;
    return real(axm_rpath(path), owner, group);
}

FILE *freopen(const char *path, const char *mode, FILE *stream) {
    static FILE *(*real)(const char*, const char*, FILE*);
    if (!real) real = (FILE *(*)(const char*, const char*, FILE*))dlsym(RTLD_NEXT, "freopen");
    if (!real) return NULL;
    if (axm_real_mode() && axm_is_mapped(path)) {
        int wr = axm_mode_is_write(mode);
        if (!wr) return real(axm_rpath(path), mode, stream);
        int existed = axm_exists(path);
        if (wr && existed) axm_before_modify(path);
        FILE *f = real(path, mode, stream);
        if (f) {
            if (wr && !existed) axm_after_create(path);
            return f;
        }
        return real(mp(path), mode, stream);
    }
    return real(mp(path), mode, stream);
}
int remove(const char *path) {
    static int (*real)(const char*);
    if (!real) real = (int (*)(const char*))dlsym(RTLD_NEXT, "remove");
    if (!real) return -1;
    if (axm_real_mode() && axm_is_mapped(path)) {
        if (!axm_exists(path)) return real(mp(path));
        axm_before_unlink(path);
        int r = real(path);
        if (r < 0) return real(mp(path));
        return r;
    }
    return real(mp(path));
}
int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags) {
    static int (*real)(int, const char*, const struct timespec*, int);
    if (!real) real = (int (*)(int, const char*, const struct timespec*, int))dlsym(RTLD_NEXT, "utimensat");
    if (!real) return -1;
    if (!path) return real(dirfd, path, times, flags);
    return real(dirfd, axm_rpath(path), times, flags);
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
    ssize_t n = real(dirfd, axm_rpath(path), buf, bufsiz);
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
