/* POSIX transfer helper for local Kitty graphics `t=f`, `t=t`, and `t=s` loads (`pkg/ui/terminal`).
 *
 * Exposes an opaque, mutex-guarded table of 16 bounded result slots keyed by monotonic
 * nonzero tokens so Blood never handles raw pointers or faces double-free races.
 * `mmap(2)` is used for `t=s` on macOS because Darwin XNU rejects `read()`/`pread()` on
 * `shm_open(3)` descriptors and prevents resizing after `ftruncate`; non-Apple POSIX uses a
 * bounded `pread(2)` loop (avoiding `SIGBUS` on concurrent peer truncation). Regular files
 * (`t=f`) and temp files (`t=t`) use `pread(2)` in 64 KiB chunks after
 * `O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_NOCTTY` + `S_ISREG` checks.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/vfs.h>
#endif
#include <unistd.h>

/* Status codes aligned with `vt.KittyTransferError` (plus `0` for OK). */
enum {
    BLOOD_KT_OK = 0,
    BLOOD_KT_UNSUPPORTED = 1,
    BLOOD_KT_NOT_FOUND = 2,
    BLOOD_KT_ACCESS_DENIED = 3,
    BLOOD_KT_TOO_LARGE = 4,
    BLOOD_KT_INVALID_PATH = 5,
    BLOOD_KT_INVALID_OFFSET = 6,
    BLOOD_KT_IO_FAILED = 7,
};

#define BLOOD_KT_SLOTS 16u
#define BLOOD_KT_MAX_PATH 4096u
#define BLOOD_KT_READ_CHUNK 65536u
#define BLOOD_KT_TEMP_MARKER "tty-graphics-protocol"

/* Short-read/EOF policy for `kt_pread_to_slot`. */
enum {
    BLOOD_KT_EOF_TRUNCATE_OK = 0,
    BLOOD_KT_EOF_INVALID_OFFSET = 1,
    BLOOD_KT_EOF_IO_FAILED = 2,
};

typedef struct {
    uint64_t token;
    uint8_t *buf;
    uint64_t len;
} blood_kt_slot;

static pthread_mutex_t g_kt_mu = PTHREAD_MUTEX_INITIALIZER;
static blood_kt_slot g_kt_slots[BLOOD_KT_SLOTS];
static uint64_t g_kt_next_token = 1u;

static int32_t kt_map_errno(int err) {
    switch (err) {
        case ENOENT:
        case ENOTDIR:
            return BLOOD_KT_NOT_FOUND;
        case EACCES:
        case EPERM:
        case ELOOP:
        case EMLINK:
        case EISDIR:
            return BLOOD_KT_ACCESS_DENIED;
        case EINVAL:
        case ENAMETOOLONG:
            return BLOOD_KT_INVALID_PATH;
        case ENOSYS:
        case ENOTSUP:
            return BLOOD_KT_UNSUPPORTED;
        case EFBIG:
            return BLOOD_KT_TOO_LARGE;
        default:
            return BLOOD_KT_IO_FAILED;
    }
}

static int32_t kt_check_range(
    uint64_t fsize,
    uint64_t offset,
    uint64_t req_size,
    uint64_t max_bytes,
    uint64_t *out_want
) {
    if (offset > fsize) {
        return BLOOD_KT_INVALID_OFFSET;
    }
    uint64_t avail = fsize - offset;
    if (req_size > 0u && req_size > avail) {
        return BLOOD_KT_INVALID_OFFSET;
    }
    uint64_t want = (req_size > 0u) ? req_size : avail;
    if (want > max_bytes || want > (uint64_t)SIZE_MAX) {
        return BLOOD_KT_TOO_LARGE;
    }
    *out_want = want;
    return BLOOD_KT_OK;
}

static int32_t kt_store_slot(
    uint8_t *buf,
    uint64_t len,
    uint64_t *out_token,
    uint64_t *out_len
) {
    if (pthread_mutex_lock(&g_kt_mu) != 0) {
        free(buf);
        return BLOOD_KT_IO_FAILED;
    }
    uint64_t token = 0u;
    for (size_t i = 0u; i < BLOOD_KT_SLOTS; i++) {
        if (g_kt_slots[i].token == 0u) {
            token = g_kt_next_token++;
            if (token == 0u) {
                token = g_kt_next_token++;
            }
            g_kt_slots[i].token = token;
            g_kt_slots[i].buf = buf;
            g_kt_slots[i].len = len;
            break;
        }
    }
    (void)pthread_mutex_unlock(&g_kt_mu);

    if (token == 0u) {
        free(buf);
        return BLOOD_KT_IO_FAILED;
    }

    *out_token = token;
    *out_len = len;
    return BLOOD_KT_OK;
}

static int32_t kt_pread_to_slot(
    int fd,
    uint64_t offset,
    uint64_t want,
    int eof_policy,
    uint64_t *out_token,
    uint64_t *out_len
) {
    if (want == 0u) {
        *out_token = 0u;
        *out_len = 0u;
        return BLOOD_KT_OK;
    }
    uint64_t max_off = (sizeof(off_t) >= sizeof(int64_t)) ? (uint64_t)INT64_MAX : (uint64_t)INT32_MAX;
    if (offset > max_off || want > max_off - offset) {
        return BLOOD_KT_INVALID_OFFSET;
    }
    if (want > (uint64_t)SIZE_MAX) {
        return BLOOD_KT_TOO_LARGE;
    }

    uint8_t *buf = (uint8_t *)malloc((size_t)want);
    if (buf == NULL) {
        return BLOOD_KT_IO_FAILED;
    }

    uint64_t got = 0u;
    while (got < want) {
        uint64_t rem = want - got;
        size_t step = (rem > BLOOD_KT_READ_CHUNK) ? (size_t)BLOOD_KT_READ_CHUNK : (size_t)rem;
        ssize_t r;
        do {
            r = pread(fd, buf + (size_t)got, step, (off_t)(offset + got));
        } while (r < 0 && errno == EINTR);
        if (r < 0) {
            int err = errno;
            free(buf);
            return kt_map_errno(err);
        }
        if (r == 0) {
            if (eof_policy == BLOOD_KT_EOF_IO_FAILED) {
                free(buf);
                return BLOOD_KT_IO_FAILED;
            }
            if (eof_policy == BLOOD_KT_EOF_INVALID_OFFSET) {
                free(buf);
                return BLOOD_KT_INVALID_OFFSET;
            }
            break;
        }
        got += (uint64_t)r;
    }

    if (got == 0u) {
        free(buf);
        *out_token = 0u;
        *out_len = 0u;
        return BLOOD_KT_OK;
    }
    return kt_store_slot(buf, got, out_token, out_len);
}

static int32_t kt_read_fd_to_slot(
    int fd,
    uint64_t fsize,
    uint64_t offset,
    uint64_t req_size,
    uint64_t max_bytes,
    uint64_t *out_token,
    uint64_t *out_len
) {
    uint64_t want = 0u;
    int32_t rc = kt_check_range(fsize, offset, req_size, max_bytes, &want);
    if (rc != BLOOD_KT_OK) {
        return rc;
    }
    int eof_policy = (req_size > 0u) ? BLOOD_KT_EOF_INVALID_OFFSET : BLOOD_KT_EOF_TRUNCATE_OK;
    return kt_pread_to_slot(fd, offset, want, eof_policy, out_token, out_len);
}

static bool kt_has_segment_prefix(
    const uint8_t *rest,
    uint64_t rest_len,
    const char *name,
    uint64_t name_len
) {
    if (rest_len < name_len) {
        return false;
    }
    if (memcmp(rest, name, (size_t)name_len) != 0) {
        return false;
    }
    return rest_len == name_len || rest[name_len] == (uint8_t)'/';
}

static bool kt_has_dot_segment(const uint8_t *path, uint64_t path_len) {
    uint64_t at = 0u;
    while (at < path_len) {
        const uint8_t *slash = (const uint8_t *)memchr(path + at, '/', (size_t)(path_len - at));
        uint64_t end = (slash != NULL) ? (uint64_t)(slash - path) : path_len;
        uint64_t slen = end - at;
        if ((slen == 1u && path[at] == (uint8_t)'.')
            || (slen == 2u && path[at] == (uint8_t)'.' && path[at + 1u] == (uint8_t)'.'))
        {
            return true;
        }
        if (end == path_len) {
            return false;
        }
        at = end + 1u;
    }
    return false;
}

static bool kt_is_root_only(const uint8_t *path, uint64_t path_len) {
    for (uint64_t i = 0u; i < path_len; i++) {
        if (path[i] != (uint8_t)'/') {
            return false;
        }
    }
    return true;
}

static bool kt_valid_abs_path(const uint8_t *path, uint64_t path_len) {
    return path != NULL && path_len > 0u && path_len <= BLOOD_KT_MAX_PATH
        && path[0] == (uint8_t)'/'
        && memchr(path, '\0', (size_t)path_len) == NULL
        && !kt_has_dot_segment(path, path_len);
}

static bool kt_is_blocked_file_path(const uint8_t *path, uint64_t path_len) {
    uint64_t start = 0u;
    while (start < path_len && path[start] == (uint8_t)'/') {
        start++;
    }
    const uint8_t *rest = path + start;
    uint64_t rest_len = path_len - start;
    return kt_has_segment_prefix(rest, rest_len, "dev", 3u)
        || kt_has_segment_prefix(rest, rest_len, "proc", 4u)
        || kt_has_segment_prefix(rest, rest_len, "sys", 3u);
}

/* Matches `kt_is_blocked_temp_root` in `kitty_transfer.blood`: blocks `/proc`, `/sys`, and `/dev`
 * except `/dev/shm` (a standard Kitty `t=t` temp directory on Linux). */
static bool kt_is_blocked_temp_root(const uint8_t *path, uint64_t path_len) {
    if (!kt_is_blocked_file_path(path, path_len)) {
        return false;
    }
    uint64_t start = 0u;
    while (start < path_len && path[start] == (uint8_t)'/') {
        start++;
    }
    const uint8_t *rest = path + start;
    uint64_t rest_len = path_len - start;
    if (!kt_has_segment_prefix(rest, rest_len, "dev", 3u)) {
        return true;
    }
    uint64_t after = 3u;
    while (after < rest_len && rest[after] == (uint8_t)'/') {
        after++;
    }
    return !kt_has_segment_prefix(rest + after, rest_len - after, "shm", 3u);
}

static bool kt_valid_rel_path(const uint8_t *rel, uint64_t rel_len) {
    if (rel == NULL || rel_len == 0u || rel_len > BLOOD_KT_MAX_PATH) {
        return false;
    }
    if (rel[0] == (uint8_t)'/' || rel[rel_len - 1u] == (uint8_t)'/') {
        return false;
    }
    if (memchr(rel, '\0', (size_t)rel_len) != NULL) {
        return false;
    }
    uint64_t at = 0u;
    while (at < rel_len) {
        const uint8_t *slash = (const uint8_t *)memchr(rel + at, '/', (size_t)(rel_len - at));
        uint64_t end = (slash != NULL) ? (uint64_t)(slash - rel) : rel_len;
        uint64_t slen = end - at;
        if (slen == 0u) {
            return false;
        }
        if (slen == 1u && rel[at] == (uint8_t)'.') {
            return false;
        }
        if (slen == 2u && rel[at] == (uint8_t)'.' && rel[at + 1u] == (uint8_t)'.') {
            return false;
        }
        if (end == rel_len) {
            return true;
        }
        at = end + 1u;
    }
    return false;
}

static bool kt_bytes_contains_marker(const uint8_t *buf, uint64_t len) {
    static const char marker[] = BLOOD_KT_TEMP_MARKER;
    const uint64_t marker_len = (uint64_t)(sizeof(marker) - 1u);
    if (len < marker_len) {
        return false;
    }
    uint64_t limit = len - marker_len;
    for (uint64_t i = 0u; i <= limit; i++) {
        if (memcmp(buf + i, marker, (size_t)marker_len) == 0) {
            return true;
        }
    }
    return false;
}

static bool kt_basename_contains_marker(const uint8_t *rel, uint64_t rel_len) {
    uint64_t start = rel_len;
    while (start > 0u && rel[start - 1u] != (uint8_t)'/') {
        start--;
    }
    return kt_bytes_contains_marker(rel + start, rel_len - start);
}

#if defined(__linux__)
/* Linux statfs.f_type constants (avoid <linux/magic.h> for musl sysroots without kernel headers). */
#define BLOOD_KT_PROC_SUPER_MAGIC   UINT64_C(0x9fa0)
#define BLOOD_KT_SYSFS_MAGIC        UINT64_C(0x62656572)
#define BLOOD_KT_DEVPTS_SUPER_MAGIC UINT64_C(0x1cd1)
#define BLOOD_KT_DEBUGFS_MAGIC      UINT64_C(0x64626720)
#define BLOOD_KT_TRACEFS_MAGIC      UINT64_C(0x74726163)
#define BLOOD_KT_SECURITYFS_MAGIC   UINT64_C(0x73636673)

static int32_t kt_check_allowed_fs(int fd) {
    struct statfs sfs;
    int rc;
    do {
        rc = fstatfs(fd, &sfs);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        return kt_map_errno(errno);
    }
    uint64_t ftype = (uint64_t)(unsigned long)sfs.f_type;
    if (ftype == BLOOD_KT_PROC_SUPER_MAGIC
        || ftype == BLOOD_KT_SYSFS_MAGIC
        || ftype == BLOOD_KT_DEVPTS_SUPER_MAGIC
        || ftype == BLOOD_KT_DEBUGFS_MAGIC
        || ftype == BLOOD_KT_TRACEFS_MAGIC
        || ftype == BLOOD_KT_SECURITYFS_MAGIC)
    {
        return BLOOD_KT_ACCESS_DENIED;
    }
    return BLOOD_KT_OK;
}
#endif

/* Traverse intermediate directories with search-only rights so execute-only (0111/0711) parents work. */
#if defined(__linux__)
#define BLOOD_KT_DIR_OPEN_FLAGS (O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#elif defined(__APPLE__)
#define BLOOD_KT_DIR_OPEN_FLAGS (O_SEARCH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#else
#define BLOOD_KT_DIR_OPEN_FLAGS (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY)
#endif

static int32_t kt_open_abs_file_nofollow(
    const uint8_t *path_ptr,
    uint64_t path_len,
    int *out_fd
) {
    uint64_t at = 0u;
    while (at < path_len && path_ptr[at] == (uint8_t)'/') {
        at++;
    }
    if (at == path_len) {
        return BLOOD_KT_ACCESS_DENIED;
    }

    const char *root = "/";
#if defined(__APPLE__)
    /* macOS exposes `/tmp` and `/var` as symlinks into `/private`; anchor directly at `/private`
     * so every component beneath it is opened with `O_NOFOLLOW`. */
    const uint8_t *rest = path_ptr + at;
    uint64_t rest_len = path_len - at;
    if (kt_has_segment_prefix(rest, rest_len, "tmp", 3u)
        || kt_has_segment_prefix(rest, rest_len, "var", 3u))
    {
        root = "/private";
    }
#endif

    int cur;
    do {
        cur = open(root, BLOOD_KT_DIR_OPEN_FLAGS);
    } while (cur < 0 && errno == EINTR);
    if (cur < 0) {
        return kt_map_errno(errno);
    }

    char seg[BLOOD_KT_MAX_PATH + 1u];
    for (;;) {
        const uint8_t *slash = (const uint8_t *)memchr(path_ptr + at, '/', (size_t)(path_len - at));
        uint64_t end = (slash != NULL) ? (uint64_t)(slash - path_ptr) : path_len;
        uint64_t slen = end - at;
        memcpy(seg, path_ptr + at, (size_t)slen);
        seg[slen] = '\0';

        if (slash == NULL) {
            int fd;
            do {
                fd = openat(cur, seg, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
            } while (fd < 0 && errno == EINTR);
            int err = errno;
            (void)close(cur);
            if (fd < 0) {
                return kt_map_errno(err);
            }
            *out_fd = fd;
            return BLOOD_KT_OK;
        }

        uint64_t next_at = end;
        while (next_at < path_len && path_ptr[next_at] == (uint8_t)'/') {
            next_at++;
        }

        int next;
        do {
            next = openat(cur, seg, BLOOD_KT_DIR_OPEN_FLAGS);
        } while (next < 0 && errno == EINTR);
        if (next < 0) {
            int err = errno;
            (void)close(cur);
            return kt_map_errno(err);
        }
        (void)close(cur);
        if (next_at == path_len) {
            (void)close(next);
            return BLOOD_KT_ACCESS_DENIED;
        }
        cur = next;
        at = next_at;
    }
}

/* Distinct error codes (`NotFound` / `InvalidOffset` / `TooLarge` / `AccessDenied`) expose a
 * path's size and existence; callers must explicitly opt into `allow_file` (`t=f`) to use this
 * entry point. */
int32_t blood_ui_terminal_kt_file_take(
    const uint8_t *path_ptr,
    uint64_t path_len,
    uint64_t offset,
    uint64_t req_size,
    uint64_t max_bytes,
    uint64_t *out_token,
    uint64_t *out_len
) {
    if (out_token == NULL || out_len == NULL || out_token == out_len) {
        return BLOOD_KT_IO_FAILED;
    }
    *out_token = 0u;
    *out_len = 0u;

    if (!kt_valid_abs_path(path_ptr, path_len)) {
        return BLOOD_KT_INVALID_PATH;
    }
    if (kt_is_blocked_file_path(path_ptr, path_len)) {
        return BLOOD_KT_ACCESS_DENIED;
    }

    int fd = -1;
    int32_t open_rc = kt_open_abs_file_nofollow(path_ptr, path_len, &fd);
    if (open_rc != BLOOD_KT_OK) {
        return open_rc;
    }

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        (void)close(fd);
        return kt_map_errno(err);
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        (void)close(fd);
        return BLOOD_KT_ACCESS_DENIED;
    }
#if defined(__linux__)
    int32_t fs_rc = kt_check_allowed_fs(fd);
    if (fs_rc != BLOOD_KT_OK) {
        (void)close(fd);
        return fs_rc;
    }
#endif

    int32_t rc = kt_read_fd_to_slot(
        fd,
        (uint64_t)st.st_size,
        offset,
        req_size,
        max_bytes,
        out_token,
        out_len
    );
    (void)close(fd);
    return rc;
}

int32_t blood_ui_terminal_kt_temp_take(
    const uint8_t *dir_ptr,
    uint64_t dir_len,
    const uint8_t *rel_ptr,
    uint64_t rel_len,
    uint64_t offset,
    uint64_t req_size,
    uint64_t max_bytes,
    uint64_t *out_token,
    uint64_t *out_len
) {
    if (out_token == NULL || out_len == NULL || out_token == out_len) {
        return BLOOD_KT_IO_FAILED;
    }
    *out_token = 0u;
    *out_len = 0u;

    if (!kt_valid_abs_path(dir_ptr, dir_len) || kt_is_root_only(dir_ptr, dir_len)) {
        return BLOOD_KT_INVALID_PATH;
    }
    if (!kt_valid_rel_path(rel_ptr, rel_len)) {
        return BLOOD_KT_INVALID_PATH;
    }
    if (dir_len + 1u + rel_len > BLOOD_KT_MAX_PATH) {
        return BLOOD_KT_INVALID_PATH;
    }
    if (!kt_basename_contains_marker(rel_ptr, rel_len)) {
        return BLOOD_KT_INVALID_PATH;
    }
    if (kt_is_blocked_temp_root(dir_ptr, dir_len)) {
        return BLOOD_KT_ACCESS_DENIED;
    }

    char seg[BLOOD_KT_MAX_PATH + 1u];
    memcpy(seg, dir_ptr, (size_t)dir_len);
    seg[dir_len] = '\0';

    /* Follow symlinks on the allowlisted root itself (e.g. `/tmp` -> `/private/tmp` on macOS). */
    int cur;
    do {
        cur = open(seg, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOCTTY);
    } while (cur < 0 && errno == EINTR);
    if (cur < 0) {
        return kt_map_errno(errno);
    }

    uint64_t at = 0u;
    for (;;) {
        const uint8_t *slash = (const uint8_t *)memchr(rel_ptr + at, '/', (size_t)(rel_len - at));
        if (slash == NULL) {
            break;
        }
        uint64_t end = (uint64_t)(slash - rel_ptr);
        uint64_t slen = end - at;
        memcpy(seg, rel_ptr + at, (size_t)slen);
        seg[slen] = '\0';

        int next;
        do {
            next = openat(cur, seg, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY);
        } while (next < 0 && errno == EINTR);
        if (next < 0) {
            int err = errno;
            (void)close(cur);
            return kt_map_errno(err);
        }
        (void)close(cur);
        cur = next;
        at = end + 1u;
    }

    uint64_t leaf_len = rel_len - at;
    memcpy(seg, rel_ptr + at, (size_t)leaf_len);
    seg[leaf_len] = '\0';

    int fd;
    do {
        fd = openat(cur, seg, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int err = errno;
        (void)close(cur);
        return kt_map_errno(err);
    }

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        (void)close(fd);
        (void)close(cur);
        return kt_map_errno(err);
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        (void)close(fd);
        (void)close(cur);
        return BLOOD_KT_ACCESS_DENIED;
    }
#if defined(__linux__)
    int32_t fs_rc = kt_check_allowed_fs(fd);
    if (fs_rc != BLOOD_KT_OK) {
        (void)close(fd);
        (void)close(cur);
        return fs_rc;
    }
#endif

    /* Unlink only after confirming a regular file opened `O_NOFOLLOW` under `dir`, even if the
     * subsequent offset, size, or read check fails (avoids leaking temp files). */
    (void)unlinkat(cur, seg, 0);
    (void)close(cur);

    int32_t rc = kt_read_fd_to_slot(
        fd,
        (uint64_t)st.st_size,
        offset,
        req_size,
        max_bytes,
        out_token,
        out_len
    );
    (void)close(fd);
    return rc;
}

int32_t blood_ui_terminal_kt_shm_take(
    const uint8_t *name_ptr,
    uint64_t name_len,
    uint64_t offset,
    uint64_t req_size,
    uint64_t max_bytes,
    uint64_t *out_token,
    uint64_t *out_len
) {
    if (out_token == NULL || out_len == NULL || out_token == out_len) {
        return BLOOD_KT_IO_FAILED;
    }
    *out_token = 0u;
    *out_len = 0u;

    if (name_ptr == NULL || name_len == 0u || name_len > 255u) {
        return BLOOD_KT_INVALID_PATH;
    }
    uint64_t start = (name_ptr[0] == (uint8_t)'/') ? 1u : 0u;
    uint64_t rem_len = name_len - start;
    if (rem_len == 0u) {
        return BLOOD_KT_INVALID_PATH;
    }
    if ((rem_len == 1u && name_ptr[start] == (uint8_t)'.')
        || (rem_len == 2u && name_ptr[start] == (uint8_t)'.' && name_ptr[start + 1u] == (uint8_t)'.'))
    {
        return BLOOD_KT_INVALID_PATH;
    }
    for (uint64_t i = start; i < name_len; i++) {
        if (name_ptr[i] == (uint8_t)'/' || name_ptr[i] == 0u) {
            return BLOOD_KT_INVALID_PATH;
        }
    }
    char name[256];
    memcpy(name, name_ptr, (size_t)name_len);
    name[name_len] = '\0';

#if defined(__linux__)
    int open_flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY;
#elif defined(__APPLE__)
    /* macOS XNU rejects `O_CLOEXEC` in `shm_open` with `EINVAL`; apply `FD_CLOEXEC` via `fcntl`. */
    int open_flags = O_RDONLY;
#else
    int open_flags = O_RDONLY | O_CLOEXEC;
#endif
    int fd;
    do {
        fd = shm_open(name, open_flags, 0);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return kt_map_errno(errno);
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        (void)close(fd);
        return kt_map_errno(err);
    }
#if defined(__linux__)
    /* On Linux, `shm_open` opens `/dev/shm/<name>`; verify a regular file before unlinking. */
    if (!S_ISREG(st.st_mode)) {
        (void)close(fd);
        return BLOOD_KT_ACCESS_DENIED;
    }
#endif
    if (st.st_size < 0) {
        (void)close(fd);
        return BLOOD_KT_IO_FAILED;
    }

    uint64_t fsize = (uint64_t)st.st_size;
    uint64_t want = 0u;
    int32_t rc = kt_check_range(fsize, offset, req_size, max_bytes, &want);
    if (rc != BLOOD_KT_OK) {
        (void)close(fd);
        return rc;
    }
#if defined(__APPLE__)
    if (fsize > (uint64_t)SIZE_MAX) {
        (void)close(fd);
        return BLOOD_KT_TOO_LARGE;
    }
#endif

    /* Per Kitty graphics protocol, unlink only after every validation above passed so rejected
     * requests leave the peer's shared-memory object intact; `fd` stays valid. */
    (void)shm_unlink(name);

    if (want == 0u) {
        (void)close(fd);
        *out_token = 0u;
        *out_len = 0u;
        return BLOOD_KT_OK;
    }

#if defined(__APPLE__)
    /* macOS XNU rejects `pread` on `shm_open` descriptors with `ESPIPE`, sets `S_IFMT == 0`, and
     * rejects any second `ftruncate` with `EINVAL`, so a peer cannot truncate an already-sized
     * POSIX shm object to trigger `SIGBUS`; mapping the object is safe here. */
    void *map = mmap(NULL, (size_t)fsize, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        (void)close(fd);
        return BLOOD_KT_IO_FAILED;
    }

    uint8_t *buf = (uint8_t *)malloc((size_t)want);
    if (buf == NULL) {
        (void)munmap(map, (size_t)fsize);
        (void)close(fd);
        return BLOOD_KT_IO_FAILED;
    }

    memcpy(buf, (const uint8_t *)map + (size_t)offset, (size_t)want);
    (void)munmap(map, (size_t)fsize);
    (void)close(fd);
    return kt_store_slot(buf, want, out_token, out_len);
#else
    /* Linux and other POSIX: read with `pread` so a peer concurrently truncating /dev/shm/<name>
     * yields a short read instead of `SIGBUS` from a stale mapping. */
    rc = kt_pread_to_slot(fd, offset, want, BLOOD_KT_EOF_IO_FAILED, out_token, out_len);
    (void)close(fd);
    return rc;
#endif
}

int32_t blood_ui_terminal_kt_copy(uint64_t token, uint8_t *dst, uint64_t dst_len) {
    if (token == 0u || dst == NULL || dst_len == 0u) {
        return 1;
    }
    if (pthread_mutex_lock(&g_kt_mu) != 0) {
        return 1;
    }
    int32_t rc = 1;
    for (size_t i = 0u; i < BLOOD_KT_SLOTS; i++) {
        if (g_kt_slots[i].token == token) {
            if (g_kt_slots[i].buf != NULL && g_kt_slots[i].len == dst_len) {
                memcpy(dst, g_kt_slots[i].buf, (size_t)dst_len);
                rc = 0;
            }
            break;
        }
    }
    (void)pthread_mutex_unlock(&g_kt_mu);
    return rc;
}

void blood_ui_terminal_kt_free(uint64_t token) {
    if (token == 0u) {
        return;
    }
    if (pthread_mutex_lock(&g_kt_mu) != 0) {
        return;
    }
    uint8_t *buf = NULL;
    for (size_t i = 0u; i < BLOOD_KT_SLOTS; i++) {
        if (g_kt_slots[i].token == token) {
            buf = g_kt_slots[i].buf;
            g_kt_slots[i].token = 0u;
            g_kt_slots[i].buf = NULL;
            g_kt_slots[i].len = 0u;
            break;
        }
    }
    (void)pthread_mutex_unlock(&g_kt_mu);
    free(buf);
}
