#define FUSE_USE_VERSION 31
#define _GNU_SOURCE
#include <fuse.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <signal.h>
#include <poll.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/socket.h>

extern int myfm_vfs_attr(void *, const char *, struct stat *);
extern int myfm_vfs_list(void *, const char *, void *, fuse_fill_dir_t, off_t);
extern int myfm_vfs_open(void *, const char *, uint64_t *);
extern int myfm_vfs_read(void *, uint64_t, char *, size_t, off_t);
extern int myfm_vfs_release(void *, uint64_t);
static struct fuse_context *(*context_fn)(void);
static void *state(void) { return context_fn()->private_data; }
// One helper process per private mount. A parked watchdog expires abandoned
// leases, but never revokes an already-open file merely because a timer fired.
#define RETIRING (1u << 31)
#define LEASE_SECONDS 1800
#define TOTAL_OPEN_LIMIT 64
static atomic_uint handles;
static atomic_llong last_use;
static atomic_int stopping;
static atomic_int cancel_requested;
static int wake_pipe[2] = {-1, -1};
static pthread_mutex_t wake_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t watchdog;
static int watchdog_started;
static int control_fd = -1;
static int direct_mmap;
#if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
static bool (*set_feature)(struct fuse_conn_info *, uint64_t);
#endif
static long long monotonic_seconds(void) {
    struct timespec ts;
    return clock_gettime(CLOCK_MONOTONIC, &ts) == 0 ? ts.tv_sec : 0;
}
static void touch(void) { atomic_store(&last_use, monotonic_seconds()); }
static void wake(void) {
    int saved = errno;
    pthread_mutex_lock(&wake_mutex);
    if (wake_pipe[1] >= 0) (void)write(wake_pipe[1], "x", 1);
    pthread_mutex_unlock(&wake_mutex);
    errno = saved;
}
void myfm_archive_fuse_cancel(void) {
    atomic_store(&cancel_requested, 1);
    atomic_fetch_or(&handles, RETIRING);
    wake();
}
void myfm_archive_fuse_accept(void) { touch(); wake(); }
static int reserve_handle(void) {
    unsigned current = atomic_load(&handles);
    do {
        if (current & RETIRING) return -ESTALE;
        if (current >= TOTAL_OPEN_LIMIT) return -EMFILE;
    } while (!atomic_compare_exchange_weak(&handles, &current, current + 1));
    return 0;
}
static void drop_handle(void) {
    touch();
    unsigned old = atomic_fetch_sub(&handles, 1);
    if ((old & ~RETIRING) == 1) wake();
}
static void *lease_watch(void *unused) {
    (void)unused;
    while (!atomic_load(&stopping)) {
        unsigned current = atomic_load(&handles);
        long long left = LEASE_SECONDS - (monotonic_seconds() - atomic_load(&last_use));
        if (atomic_load(&cancel_requested)) atomic_fetch_or(&handles, RETIRING);
        else if (left <= 0 && current == 0)
            atomic_compare_exchange_strong(&handles, &current, RETIRING);
        current = atomic_load(&handles);
        if (current == RETIRING) {
            // libfuse owns SIGTERM and performs its normal unmount path.
            kill(getpid(), SIGTERM);
            break;
        }
        int timeout = left > 0 && !(current & RETIRING) ? (int)(left * 1000) : -1;
        struct pollfd p = { wake_pipe[0], POLLIN, 0 };
        if (poll(&p, 1, timeout) > 0) {
            char buf[64]; while (read(wake_pipe[0], buf, sizeof(buf)) > 0) {}
        }
    }
    return NULL;
}

static int getattr_cb(const char *path, struct stat *st, struct fuse_file_info *fi) {
    (void)fi; touch(); return myfm_vfs_attr(state(), path, st);
}
static int opendir_cb(const char *path, struct fuse_file_info *fi) {
    (void)fi;
    int admitted=reserve_handle();
    if (admitted) return admitted;
    touch();
    struct stat st;
    int result=myfm_vfs_attr(state(),path,&st);
    if (result==0 && !S_ISDIR(st.st_mode)) result=-ENOTDIR;
    if (result!=0) drop_handle();
    return result;
}
static int releasedir_cb(const char *path, struct fuse_file_info *fi) {
    (void)path; (void)fi;
    drop_handle();
    return 0;
}
static int readdir_cb(const char *path, void *buf, fuse_fill_dir_t fill, off_t off,
                      struct fuse_file_info *fi, enum fuse_readdir_flags flags) {
    (void)fi; (void)flags; touch(); return myfm_vfs_list(state(), path, buf, fill, off);
}
static int open_cb(const char *path, struct fuse_file_info *fi) {
    if ((fi->flags & O_ACCMODE) != O_RDONLY || (fi->flags & (O_TRUNC | O_APPEND))) return -EROFS;
    int admitted = reserve_handle();
    if (admitted) return admitted;
    touch();
    uint64_t handle = 0;
    int result = myfm_vfs_open(state(), path, &handle);
    if (result == 0) {
        fi->fh = handle;
        // Do not create a second unbounded decompressed page cache.
        // Older kernels cannot mmap direct-I/O FUSE files. Retain normal
        // reclaimable page caching there rather than breaking consumers.
        fi->direct_io = direct_mmap;
        fi->keep_cache = 0;
    } else drop_handle();
    return result;
}
static int read_cb(const char *path, char *buf, size_t size, off_t off, struct fuse_file_info *fi) {
    (void)path; touch(); return myfm_vfs_read(state(), fi->fh, buf, size, off);
}
static int release_cb(const char *path, struct fuse_file_info *fi) {
    (void)path; int result = myfm_vfs_release(state(), fi->fh);
    // FUSE calls release exactly once for every successful open.
    drop_handle(); return result;
}
static void *init_cb(struct fuse_conn_info *conn, struct fuse_config *cfg) {
    conn->max_read = 1024 * 1024;
    #ifdef FUSE_CAP_DIRECT_IO_ALLOW_MMAP
    #if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
    if (set_feature) direct_mmap = set_feature(conn, FUSE_CAP_DIRECT_IO_ALLOW_MMAP);
    #else
    if (conn->capable & FUSE_CAP_DIRECT_IO_ALLOW_MMAP) {
        conn->want |= FUSE_CAP_DIRECT_IO_ALLOW_MMAP; direct_mmap = 1;
    }
    #endif
    #else
    (void)conn;
    #endif
    cfg->entry_timeout = 0;
    cfg->attr_timeout = 0;
    cfg->negative_timeout = 0;
    touch();
    if (pthread_create(&watchdog, NULL, lease_watch, NULL) != 0) {
        kill(getpid(), SIGTERM);
    } else {
        watchdog_started = 1;
        if (send(control_fd, "READY\n", 6, MSG_NOSIGNAL) != 6)
            myfm_archive_fuse_cancel();
    }
    return state();
}
static void *load_fuse(void) {
    // No mandatory runtime dependency; installations without fuse3 can fall
    // back to the existing bounded export mechanism.
    #if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
    void *lib = dlopen("libfuse3.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libfuse3.so.3", RTLD_NOW | RTLD_LOCAL);
    #else
    void *lib = dlopen("libfuse3.so.3", RTLD_NOW | RTLD_LOCAL);
    #endif
    return lib;
}
int myfm_archive_fuse_available(void) {
    void *lib=load_fuse();
    if (!lib) return 0;
    #if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
    int usable=dlsym(lib,"fuse_main_real_versioned")!=NULL;
    #else
    int usable=dlsym(lib,"fuse_main_real")!=NULL;
    #endif
    usable=usable && dlsym(lib,"fuse_get_context")!=NULL;
    dlclose(lib);
    if (!usable) return 0;
    int fd=open("/dev/fuse",O_RDWR|O_CLOEXEC);
    if (fd<0) return 0;
    close(fd);
    return 1;
}
int myfm_archive_fuse(const char *mount, void *data, int control) {
    void *lib=load_fuse();
    if (!lib) return -ENOSYS;
    #if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
    int (*main_fn)(int, char **, const struct fuse_operations *, size_t, struct libfuse_version *, void *);
    *(void **)(&main_fn) = dlsym(lib, "fuse_main_real_versioned");
    *(void **)(&set_feature) = dlsym(lib, "fuse_set_feature_flag");
    #else
    int (*main_fn)(int, char **, const struct fuse_operations *, size_t, void *);
    *(void **)(&main_fn) = dlsym(lib, "fuse_main_real");
    #endif
    *(void **)(&context_fn) = dlsym(lib, "fuse_get_context");
    if (!main_fn || !context_fn) { dlclose(lib); return -ENOSYS; }
    pthread_mutex_lock(&wake_mutex);
    int pipe_result = pipe2(wake_pipe, O_NONBLOCK | O_CLOEXEC);
    pthread_mutex_unlock(&wake_mutex);
    if (pipe_result != 0) { dlclose(lib); return -errno; }
    control_fd = control;
    struct fuse_operations ops = {
        .getattr = getattr_cb, .readdir = readdir_cb,
        .opendir = opendir_cb, .releasedir = releasedir_cb,
        .open = open_cb, .read = read_cb, .release = release_cb, .init = init_cb
    };
    char *argv[] = {"myfm-archive-stream", "-f", "-s", "-o",
        "ro,nodev,nosuid,noexec,default_permissions,auto_unmount,max_read=1048576", (char *)mount, NULL};
    #if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
    struct libfuse_version version = {
        .major = FUSE_MAJOR_VERSION, .minor = FUSE_MINOR_VERSION,
        .hotfix = FUSE_HOTFIX_VERSION, .padding = 0,
    };
    int result = main_fn(6, argv, &ops, sizeof(ops), &version, data);
    #else
    int result = main_fn(6, argv, &ops, sizeof(ops), data);
    #endif
    atomic_store(&stopping, 1); wake();
    if (watchdog_started) pthread_join(watchdog, NULL);
    pthread_mutex_lock(&wake_mutex);
    close(wake_pipe[0]); close(wake_pipe[1]);
    wake_pipe[0] = wake_pipe[1] = -1;
    pthread_mutex_unlock(&wake_mutex);
    context_fn = NULL;
    dlclose(lib);
    return result;
}
