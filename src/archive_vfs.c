#define FUSE_USE_VERSION 31
#define _GNU_SOURCE
#include <fuse.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdatomic.h>
#include <signal.h>
#include <poll.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/stat.h>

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
static atomic_uint handles;
static atomic_llong last_use;
static atomic_int stopping;
static volatile sig_atomic_t cancel_requested;
static int wake_pipe[2] = {-1, -1};
static pthread_t watchdog;
static int watchdog_started;
static long long monotonic_seconds(void) {
    struct timespec ts;
    return clock_gettime(CLOCK_MONOTONIC, &ts) == 0 ? ts.tv_sec : 0;
}
static void touch(void) { atomic_store(&last_use, monotonic_seconds()); }
static void wake(void) {
    int saved = errno;
    if (wake_pipe[1] >= 0) (void)write(wake_pipe[1], "x", 1);
    errno = saved;
}
static void cancel_signal(int sig) { (void)sig; cancel_requested = 1; wake(); }
static int reserve_handle(void) {
    unsigned current = atomic_load(&handles);
    do {
        if (current & RETIRING) return -ESTALE;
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
        if (cancel_requested) atomic_fetch_or(&handles, RETIRING);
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
        fi->direct_io = 1;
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
    (void)conn;
    cfg->entry_timeout = 0;
    cfg->attr_timeout = 0;
    cfg->negative_timeout = 0;
    touch();
    if (pthread_create(&watchdog, NULL, lease_watch, NULL) != 0) {
        kill(getpid(), SIGTERM);
    } else {
        watchdog_started = 1;
        puts("READY"); fflush(stdout);
    }
    return state();
}
int myfm_archive_fuse(const char *mount, void *data) {
    // No mandatory runtime dependency; installations without fuse3 can fall
    // back to the existing bounded export mechanism.
    #if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
    void *lib = dlopen("libfuse3.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libfuse3.so.3", RTLD_NOW | RTLD_LOCAL);
    #else
    void *lib = dlopen("libfuse3.so.3", RTLD_NOW | RTLD_LOCAL);
    #endif
    if (!lib) return -ENOSYS;
    #if FUSE_VERSION >= FUSE_MAKE_VERSION(3,17)
    int (*main_fn)(int, char **, const struct fuse_operations *, size_t, struct libfuse_version *, void *);
    *(void **)(&main_fn) = dlsym(lib, "fuse_main_real_versioned");
    #else
    int (*main_fn)(int, char **, const struct fuse_operations *, size_t, void *);
    *(void **)(&main_fn) = dlsym(lib, "fuse_main_real");
    #endif
    *(void **)(&context_fn) = dlsym(lib, "fuse_get_context");
    if (!main_fn || !context_fn) { dlclose(lib); return -ENOSYS; }
    if (pipe2(wake_pipe, O_NONBLOCK | O_CLOEXEC) != 0) { dlclose(lib); return -errno; }
    struct sigaction cancel = {0}, previous;
    cancel.sa_handler = cancel_signal;
    sigemptyset(&cancel.sa_mask);
    if (sigaction(SIGUSR1, &cancel, &previous) != 0) {
        close(wake_pipe[0]); close(wake_pipe[1]); dlclose(lib); return -errno;
    }
    struct fuse_operations ops = {
        .getattr = getattr_cb, .readdir = readdir_cb,
        .open = open_cb, .read = read_cb, .release = release_cb, .init = init_cb
    };
    char *argv[] = {"myfm-archive-stream", "-f", "-s", "-o",
        "ro,nodev,nosuid,noexec,default_permissions,auto_unmount", (char *)mount, NULL};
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
    sigaction(SIGUSR1, &previous, NULL);
    close(wake_pipe[0]); close(wake_pipe[1]);
    wake_pipe[0] = wake_pipe[1] = -1;
    context_fn = NULL;
    dlclose(lib);
    return result;
}
