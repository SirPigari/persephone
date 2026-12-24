#ifndef PERSEPHONE_H
#define PERSEPHONE_H

#include <stddef.h>
#include <stdint.h>

#define PERSEPHONE_VERSION 0x010000
#define PERSEPHONE_STATE_SIZE (1024*1024) /* 1MiB */
#define PERSEPHONE_SECTION_MAGIC "persephone_by_transmia\0" /* yes double NUL ik */
#define PERSEPHONE_SECTION_SIZE (PERSEPHONE_STATE_SIZE + sizeof(PERSEPHONE_SECTION_MAGIC) + 8)

/* Status enum for ALL the possible statuses by every function */
typedef enum {
    /* OK Statuses */
    PSTATUS_INITIALIZED,
    PSTATUS_ALREADY_INITIALIZED,
    PSTATUS_WATCHER_UPDATED,
    PSTATUS_WATCHER_SUMMONED,

    /* Errors */
    PSTATUS_STATE_TOO_BIG, /* n > PERSEPHONE_SECTION_SIZE */
    PSTATUS_COULDNT_SPAWN_WATCHER,
    PSTATUS_READ_ERROR,
    PSTATUS_WRITE_ERROR,
    PSTATUS_NOT_INITIALIZED,
    PSTATUS_NO_WATCHER_RUNNING,
} PersephoneStatus;

/* Shorthand macros */
#define PSTATUS_IS_OK(pstatus)  (((pstatus)) <= PSTATUS_WATCHER_SUMMONED)
#define PSTATUS_IS_ERR(pstatus) (((pstatus)) >= PSTATUS_STATE_TOO_BIG)

/*
  When called, checks if the executable has the section initialized,
  if not initializes with 'default_state' and returns with PSTATUS_INITIALIZED.
  Otherwise if already initialized returns with PSTATUS_ALREADY_INITIALIZED
  Must be called before any persephone_get() or persephone_save()
  */
PersephoneStatus persephone_init(const void* default_state, size_t n);

/*
  Gets the currently written state. Recommended to call only once after initialization.
  The 'state' argument points to a static buffer inside the library, DO NOT FREE.
  */
PersephoneStatus persephone_get(const void** state, size_t* n);

/*
  Checks if a watcher is present, if yes it uploads the 'state' to it and returns PSTATUS_WATCHER_UPDATED.
  If not, summons the watcher and returns PSTATUS_WATCHER_SUMMONED.
  'state' is copied, you can reuse right away.

  Watcher writes the save only when the executable dies, not right away.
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

  WATCHER_FLAG_EXIT:
    Exits the watcher. 'value' is ignored.
  WATCHER_FLAG_WRITE_ONLY_ON_ONE_EXIT_CODE:
    When the main program exits, it compares with this code and only if they match it writes the state.
  WATCHER_FLAG_IGNORE_SEGFAULTS:
    When set, if the main program segfaults it doesnt write.
  */
PersephoneStatus persephone_watcher_set(PersephoneWatcherFlag flag, int64_t value);

#endif /* PERSEPHONE_H */

#if defined(PERSEPHONE_IMPLEMENTATION) && !defined(PERSEPHONE_IMPLEMENTATION_DEFINED)
#define PERSEPHONE_IMPLEMENTATION_DEFINED

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define PERSEPHONE_PROTO_MAGIC 0x50535031u /* "PSP1" */

typedef struct {
    char     magic[sizeof(PERSEPHONE_SECTION_MAGIC)];
    uint32_t version;
    uint32_t size;
    uint8_t  state[PERSEPHONE_STATE_SIZE];
} PersephoneSection;

typedef enum { PMSG_SAVE = 1, PMSG_FLAG, PMSG_ACK } PersephoneMsgType;

typedef struct {
    uint32_t magic;
    PersephoneMsgType type;
    uint32_t flag;    /* PMSG_FLAG: which flag */
    int32_t  status;  /* PMSG_ACK: PersephoneStatus */
    uint64_t stamp;   /* PMSG_SAVE: save time */
    int64_t  value;   /* PMSG_FLAG: flag value */
    uint32_t len;     /* PMSG_SAVE: state bytes that follow */
} PersephoneMsg;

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

PersephoneStatus persephone_init(const void* default_state, size_t n);
PersephoneStatus persephone_get(const void** state, size_t* n);
PersephoneStatus persephone_save(const void* state, size_t n);

const uint8_t WATCHER_BYTES[] = {0};

static char g_exe[4096];

static int persephone_spawn_watcher(void) {
    char pid_s[32], inode_s[32], path[64];
    struct stat sb;
    if (stat("/proc/self/exe", &sb) < 0) return -1;

    snprintf(pid_s, sizeof pid_s, "%ld", (long)getpid());
    snprintf(inode_s, sizeof inode_s, "%lu", (unsigned long)sb.st_ino);

    int fd = memfd_create("persephone-watcher", 0);
    if (fd < 0) return -1;
    if (write_all(fd, WATCHER_BYTES, sizeof WATCHER_BYTES) < 0) { close(fd); return -1; }
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);

    char* const argv[] = { "persephone-watcher", pid_s, inode_s, NULL };
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDWR, 0);
    posix_spawn_file_actions_adddup2(&fa, 0, 1);
    posix_spawn_file_actions_adddup2(&fa, 0, 2);

    pid_t child;
    int rc = posix_spawn(&child, path, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fd);
    return rc == 0 ? 0 : -1;
}

static inline socklen_t persephone_socket_addr(const char* exe, struct sockaddr_un* a) {
    uint32_t h = 2166136261u;
    for (const char* p = exe; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "persephone-%08x", h);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}

static int persephone_send_msg(const PersephoneMsg* m, const void* payload, size_t payload_len) {
    struct sockaddr_un a;
    socklen_t alen = persephone_socket_addr(g_exe, &a);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr*)&a, alen) < 0) { close(fd); return -1; }

    const uint8_t* parts[2] = { (const uint8_t*)m, (const uint8_t*)payload };
    size_t lens[2] = { sizeof *m, payload_len };
    for (int i = 0; i < 2; i++) {
        const uint8_t *p = parts[i];
        size_t n = lens[i];
        while (n) {
            ssize_t w = write(fd, p, n);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { close(fd); return -1; }
            p += w;
            n -= (size_t)w;
        }
    }

    PersephoneMsg r;
    uint8_t* rp = (uint8_t *)&r;
    size_t rn = sizeof r;
    while (rn) {
        ssize_t got = read(fd, rp, rn);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) { close(fd); return -1; }
        rp += got;
        rn -= (size_t)got;
    }
    close(fd);

    if (r.magic != PERSEPHONE_PROTO_MAGIC || r.type != PMSG_ACK) return -1;
    return r.status;
}

#endif /* PERSEPHONE_IMPLEMENTATION && !PERSEPHONE_IMPLEMENTATION_DEFINED */
