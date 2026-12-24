#ifndef PERSEPHONE_H
#define PERSEPHONE_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PERSEPHONE_VERSION 0x010000
#define PERSEPHONE_STATE_SIZE (1024*1024) /* 1MiB */
#define PERSEPHONE_SECTION_MAGIC "persephone_by_transmia\0" /* yes double NUL ik */
#define PERSEPHONE_PROTO_MAGIC 0x50535031u /* "PSP1" */

typedef struct {
    char     magic[sizeof(PERSEPHONE_SECTION_MAGIC)];
    uint32_t version; /* 0 = not initialized */
    uint32_t size;
    uint8_t  state[PERSEPHONE_STATE_SIZE];
} PersephoneSection;

#define PERSEPHONE_SECTION_SIZE sizeof(PersephoneSection)

/* Status enum for ALL the possible statuses by every function */
typedef enum {
    /* OK Statuses */
    PSTATUS_INITIALIZED,
    PSTATUS_ALREADY_INITIALIZED,
    PSTATUS_WATCHER_UPDATED,
    PSTATUS_WATCHER_SUMMONED,
    PSTATUS_STATE_READ,

    /* Errors */
    PSTATUS_STATE_TOO_BIG,        /* n > PERSEPHONE_STATE_SIZE */
    PSTATUS_COULDNT_SPAWN_WATCHER,
    PSTATUS_READ_ERROR,
    PSTATUS_WRITE_ERROR,
    PSTATUS_NOT_INITIALIZED,
    PSTATUS_NO_WATCHER_RUNNING,
    PSTATUS_UNKNOWN_FLAG,
    PSTATUS_SYSTEM_ERROR,
} PersephoneStatus;

/* Shorthand macros */
#define PSTATUS_IS_OK(pstatus)  (((pstatus)) <= PSTATUS_STATE_READ)
#define PSTATUS_IS_ERR(pstatus) (((pstatus)) >= PSTATUS_STATE_TOO_BIG)

typedef enum {
    PMSG_SAVE = 1,
    PMSG_FLAG,
    PMSG_ACK,
} PersephoneMsgType;

typedef struct {
    uint32_t magic;
    PersephoneMsgType type;
    uint32_t flag;    /* PMSG_FLAG: which flag */
    int32_t  status;  /* PMSG_ACK: PersephoneStatus */
    uint64_t stamp;   /* PMSG_SAVE: CLOCK_REALTIME nanoseconds */
    int64_t  value;   /* PMSG_FLAG: flag value */
    uint32_t len;     /* PMSG_SAVE: state bytes that follow */
} PersephoneMsg;

/* Watcher binary, generated from watcher.c built with -static -O3. Define it in exactly one .c file. */
extern const uint8_t WATCHER_BYTES[];
extern const size_t  WATCHER_BYTES_LEN;

/*
  Must be called before any persephone_get() or persephone_save().
  If the executable is not initialized yet, copies 'default_state' into the
  executable's section, saves it through the watcher (summoning it), and
  returns PSTATUS_INITIALIZED. Otherwise returns PSTATUS_ALREADY_INITIALIZED.
  */
PersephoneStatus persephone_init(const void* default_state, size_t n);

/*
  Gets the state stored in the executable as it was when the process started.
  'state' points into the executable's mapped section, DO NOT FREE.
  */
PersephoneStatus persephone_get(const void** state, size_t* n);

/*
  Sends 'state' to the watcher and returns PSTATUS_WATCHER_UPDATED.
  If no watcher is running, summons one and returns PSTATUS_WATCHER_SUMMONED.
  'state' is copied, you can reuse right away.

  The watcher writes the state to disk only when the executable exits.
  */
PersephoneStatus persephone_save(const void* state, size_t n);

typedef enum {
    WATCHER_FLAG_EXIT = 0,
    WATCHER_FLAG_WRITE_ONLY_ON_ONE_EXIT_CODE,
    WATCHER_FLAG_IGNORE_SEGFAULTS,
} PersephoneWatcherFlag;

/*
  Talks to the watcher and updates its flags.
  If no watcher running, returns PSTATUS_NO_WATCHER_RUNNING.
  Unknown flags return PSTATUS_UNKNOWN_FLAG.

  WATCHER_FLAG_EXIT:
    Exits the watcher without writing. 'value' is ignored.
  WATCHER_FLAG_WRITE_ONLY_ON_ONE_EXIT_CODE:
    When the main program exits, it compares with this code and only if they match it writes the state.
    If the program was killed by a signal, nothing is written.
  WATCHER_FLAG_IGNORE_SEGFAULTS:
    When set, if the main program dies from SIGSEGV it doesn't write.
  */
PersephoneStatus persephone_watcher_set(PersephoneWatcherFlag flag, int64_t value);

/*
  Converts a PersephoneStatus code into a human-readable string.
  Returns a human-readable string describing the status.
  NULL if the status is unknown.
  */
const char* persephone_strstatus(PersephoneStatus status);

#endif /* PERSEPHONE_H */

#if defined(PERSEPHONE_IMPLEMENTATION) && !defined(PERSEPHONE_IMPLEMENTATION_DEFINED)
#define PERSEPHONE_IMPLEMENTATION_DEFINED

#include <fcntl.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

extern char** environ;

#if !defined(PERSEPHONE_SECTION_ATTR)
    #if defined(_MSC_VER)
        #pragma section(".persephone", read, write)
        #define PERSEPHONE_SECTION_ATTR __declspec(allocate(".persephone"))
    #elif defined(__GNUC__) || defined(__clang__)
        #define PERSEPHONE_SECTION_ATTR __attribute__((section(".persephone"), used, aligned(64)))
    #else
        #error "persephone: unsupported compiler, add a section attribute for it"
    #endif
#endif

PERSEPHONE_SECTION_ATTR
static PersephoneSection persephone_section = {
    .magic = PERSEPHONE_SECTION_MAGIC,
};

#ifndef PERSEPHONE_WATCHER_BYTES_H
    #error "persephone: watcher bytes header not included. Please include the generated watcher bytes header for your platform"
#endif /* PERSEPHONE_WATCHER_BYTES_H */

static char g_exe[4096];

/* Abstract unix socket name for an executable path. Shared by target and watcher. */
static inline socklen_t persephone_socket_addr(const char* exe, struct sockaddr_un* a) {
    uint32_t h = 2166136261u;
    for (const char* p = exe; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "persephone-%08x", h);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}

static int ps_read_full(int fd, void* buf, size_t n) {
    uint8_t* p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int ps_write_full(int fd, const void* buf, size_t n) {
    const uint8_t* p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int ps_load_exe(void) {
    ssize_t len = readlink("/proc/self/exe", g_exe, sizeof g_exe - 1);
    if (len < 0) return -1;
    g_exe[len] = '\0';
    return 0;
}

static uint64_t ps_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int ps_summon(void) {
    struct stat sb;
    if (stat("/proc/self/exe", &sb) < 0) return -1;

    struct sockaddr_un a;
    socklen_t alen = persephone_socket_addr(g_exe, &a);

    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) return -1;
    if (bind(lfd, (struct sockaddr*)&a, alen) < 0) {
        int e = errno;
        close(lfd);
        return e == EADDRINUSE ? 0 : -1;
    }
    if (listen(lfd, 8) < 0) { close(lfd); return -1; }

    int fd = (int)syscall(SYS_memfd_create, "persephone-watcher", 1u /* MFD_CLOEXEC */);
    if (fd < 0) { close(lfd); return -1; }
    if (ps_write_full(fd, WATCHER_BYTES, WATCHER_BYTES_LEN) < 0) {
        close(fd);
        close(lfd);
        return -1;
    }

    char path[64], pid_s[32], ino_s[32], fd_s[16];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    snprintf(pid_s, sizeof pid_s, "%ld", (long)getpid());
    snprintf(ino_s, sizeof ino_s, "%lu", (unsigned long)sb.st_ino);
    snprintf(fd_s, sizeof fd_s, "%d", lfd);
    char* const argv[] = { "persephone-watcher", pid_s, ino_s, fd_s, NULL };

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDWR, 0);
    posix_spawn_file_actions_adddup2(&fa, 0, 1);
    posix_spawn_file_actions_adddup2(&fa, 0, 2);

    pid_t child;
    int rc = posix_spawn(&child, path, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fd);
    close(lfd);
    if (rc != 0) return -1;

    /* Under Yama ptrace_scope=1 only descendants can be traced. The watcher is our
       child, not our ancestor, so we grant it trace permission explicitly. Failure
       here (Yama off, or no prctl support) is harmless. */
    prctl(PR_SET_PTRACER, (unsigned long)child, 0, 0, 0);
    return 0;
}

static int ps_send(const PersephoneMsg* m, const void* payload, size_t plen) {
    struct sockaddr_un a;
    socklen_t alen = persephone_socket_addr(g_exe, &a);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -2;
    if (connect(fd, (struct sockaddr*)&a, alen) < 0) { close(fd); return -1; }

    int rc = -2;
    PersephoneMsg r;
    if (ps_write_full(fd, m, sizeof *m) == 0 &&
        (plen == 0 || ps_write_full(fd, payload, plen) == 0) &&
        ps_read_full(fd, &r, sizeof r) == 0 &&
        r.magic == PERSEPHONE_PROTO_MAGIC && r.type == PMSG_ACK) {
        rc = r.status;
    }
    close(fd);
    return rc;
}

PersephoneStatus persephone_init(const void* default_state, size_t n) {
    if (n > PERSEPHONE_STATE_SIZE) return PSTATUS_STATE_TOO_BIG;
    if (ps_load_exe() < 0) return PSTATUS_SYSTEM_ERROR;
    
    int was_initialized = persephone_section.version != 0;
    if (!was_initialized) {
        if (n) memcpy(persephone_section.state, default_state, n);
        persephone_section.size = (uint32_t)n;
        persephone_section.version = PERSEPHONE_VERSION;
    }

    PersephoneStatus st = persephone_save(persephone_section.state, persephone_section.size);
    if (PSTATUS_IS_ERR(st)) {
        if (!was_initialized) {
            persephone_section.version = 0;
        }
        return st;
    }
    
    return was_initialized ? PSTATUS_ALREADY_INITIALIZED : PSTATUS_INITIALIZED;
}

PersephoneStatus persephone_get(const void** state, size_t* n) {
    if (persephone_section.version == 0) return PSTATUS_NOT_INITIALIZED;
    *state = persephone_section.state;
    *n = persephone_section.size;
    return PSTATUS_STATE_READ;
}

PersephoneStatus persephone_save(const void* state, size_t n) {
    if (n > PERSEPHONE_STATE_SIZE) return PSTATUS_STATE_TOO_BIG;
    if (ps_load_exe() < 0) return PSTATUS_SYSTEM_ERROR;

    PersephoneMsg m;
    memset(&m, 0, sizeof m);
    m.magic = PERSEPHONE_PROTO_MAGIC;
    m.type = PMSG_SAVE;
    m.stamp = ps_now_ns();
    m.len = (uint32_t)n;

    int rc = ps_send(&m, state, n);
    if (rc >= 0) return (PersephoneStatus)rc;
    if (rc == -2) return PSTATUS_WRITE_ERROR;

    if (ps_summon() < 0) return PSTATUS_COULDNT_SPAWN_WATCHER;
    rc = ps_send(&m, state, n);
    if (rc >= 0) return PSTATUS_WATCHER_SUMMONED;
    return PSTATUS_COULDNT_SPAWN_WATCHER;
}

PersephoneStatus persephone_watcher_set(PersephoneWatcherFlag flag, int64_t value) {
    if (ps_load_exe() < 0) return PSTATUS_SYSTEM_ERROR;

    PersephoneMsg m;
    memset(&m, 0, sizeof m);
    m.magic = PERSEPHONE_PROTO_MAGIC;
    m.type = PMSG_FLAG;
    m.flag = (uint32_t)flag;
    m.value = value;

    int rc = ps_send(&m, NULL, 0);
    if (rc == -1) return PSTATUS_NO_WATCHER_RUNNING;
    if (rc == -2) return PSTATUS_WRITE_ERROR;
    return (PersephoneStatus)rc;
}

const char* persephone_strstatus(PersephoneStatus status) {
    switch (status) {
        case PSTATUS_INITIALIZED: return "initialized";
        case PSTATUS_ALREADY_INITIALIZED: return "already initialized";
        case PSTATUS_NOT_INITIALIZED: return "not initialized";
        case PSTATUS_STATE_READ: return "state read";
        case PSTATUS_STATE_TOO_BIG: return "state too big";
        case PSTATUS_SYSTEM_ERROR: return "system error";
        case PSTATUS_WRITE_ERROR: return "write error";
        case PSTATUS_NO_WATCHER_RUNNING: return "no watcher running";
        case PSTATUS_COULDNT_SPAWN_WATCHER: return "couldn't spawn watcher";
        case PSTATUS_UNKNOWN_FLAG: return "unknown watcher flag";
        case PSTATUS_WATCHER_SUMMONED: return "watcher summoned";
        default: return NULL;
    }
}

#endif /* PERSEPHONE_IMPLEMENTATION && !PERSEPHONE_IMPLEMENTATION_DEFINED */
