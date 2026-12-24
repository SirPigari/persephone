#define _GNU_SOURCE

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "persephone.h"

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif

#define DEBUG_LOGGING 0

static void debug_log(const char* fmt, ...) {
    if (!DEBUG_LOGGING) return;
    FILE* f = fopen("/mnt/c/Users/Ja/Desktop/projects/persephone/watcher.log", "a");
    if (!f) return;
    fprintf(f, "[PID %ld] ", (long)getpid());
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fflush(f);
    fclose(f);
}


static pid_t    g_pid;
static uint8_t  g_state[PERSEPHONE_STATE_SIZE];
static uint32_t g_state_len;
static int      g_have_state;
static uint64_t g_stamp;
static uint8_t  g_incoming[PERSEPHONE_STATE_SIZE];

static int     g_exit_now;
static int     g_only_on_code;
static int64_t g_wanted_code;
static int     g_ignore_segv;

static int g_attach_tried;
static int g_traced;
static int g_exit_known;
static int g_exit_status;

static int read_full(int fd, void* buf, size_t n) {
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

static int write_full(int fd, const void* buf, size_t n) {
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

static int pread_full(int fd, void* buf, size_t n, off_t off) {
    uint8_t* p = buf;
    while (n) {
        ssize_t r = pread(fd, p, n, off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        off += r;
        n -= (size_t)r;
    }
    return 0;
}

static int pwrite_full(int fd, const void* buf, size_t n, off_t off) {
    const uint8_t* p = buf;
    while (n) {
        ssize_t w = pwrite(fd, p, n, off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w;
        off += w;
        n -= (size_t)w;
    }
    return 0;
}

static inline socklen_t persephone_socket_addr(const char* exe, struct sockaddr_un* a) {
    uint32_t h = 2166136261u;
    for (const char* p = exe; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "persephone-%08x", h);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}

static void trace_attach(void) {
    g_attach_tried = 1;
    
    for (int attempts = 0; attempts < 10; attempts++) {
        int ptrace_result = ptrace(PTRACE_ATTACH, g_pid, 0, 0);
        if (ptrace_result == 0) {
            debug_log("[trace_attach] PTRACE_ATTACH succeeded on attempt %d\n", attempts + 1);
            break;
        }
        if (attempts < 9) {
            usleep(1000);  /* 1ms delay, then retry */
        } else {
            debug_log("[trace_attach] PTRACE_ATTACH failed after retries: %d\n", errno);
            return;
        }
    }

    int st;
    for (;;) {
        pid_t r = waitpid(g_pid, &st, __WALL);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 || !WIFSTOPPED(st)) {
            debug_log("[trace_attach] waitpid failed or not stopped\n");
            return; /* target already gone */
        }
        break;
    }
    /* Resume. The SIGSTOP from ATTACH is swallowed (sig 0). */
    ptrace(PTRACE_CONT, g_pid, 0, 0);
    debug_log("[trace_attach] Attached and resumed\n");
    g_traced = 1;
}

static int reap(void) {
    for (;;) {
        int st;
        pid_t r = waitpid(g_pid, &st, WNOHANG | WUNTRACED | __WALL);
        debug_log("[reap] waitpid returned r=%d, errno=%d\n", r, r < 0 ? errno : 0);
        if (r == 0) return 0;
        if (r < 0) return errno == ECHILD ? 1 : 0;

        if (WIFEXITED(st) || WIFSIGNALED(st)) {
            g_exit_known = 1;
            g_exit_status = st;
            if (WIFEXITED(st)) {
                debug_log("[reap] process exited with code %d, status=0x%x\n", WEXITSTATUS(st), st);
            } else if (WIFSIGNALED(st)) {
                debug_log("[reap] process killed by signal %d, status=0x%x\n", WTERMSIG(st), st);
            }
            return 1;
        }
        if (WIFSTOPPED(st)) {
            int sig = WSTOPSIG(st);
            debug_log("[reap] process stopped by signal %d\n", sig);
            int deliver = (sig == SIGSTOP || sig == SIGTRAP) ? 0 : sig;
            debug_log("[reap] continuing with signal %d to deliver\n", deliver);
            int ptrace_result = ptrace(PTRACE_CONT, g_pid, 0, deliver);
            debug_log("[reap] ptrace result: %d (errno: %d)\n", ptrace_result, errno);
        }
    }
}

static void collect_exit(void) {
    if (!g_traced || g_exit_known) return;
    int st;
    pid_t r;
    do r = waitpid(g_pid, &st, __WALL);
    while (r < 0 && errno == EINTR);
    if (r == g_pid && (WIFEXITED(st) || WIFSIGNALED(st))) {
        g_exit_known = 1;
        g_exit_status = st;
    }
}

static void trace_detach(void) {
    if (g_traced) {
        ptrace(PTRACE_DETACH, g_pid, 0, 0);
        g_traced = 0;
    }
}

static int should_write(void) {
    if (!g_have_state) return 0;

    if (g_only_on_code) {
        if (!g_exit_known || !WIFEXITED(g_exit_status)) return 0;
        if (WEXITSTATUS(g_exit_status) != g_wanted_code) return 0;
    }
    debug_log("[should_write] g_ignore_segv=%d, g_exit_known=%d, status_raw=0x%x\n", g_ignore_segv, g_exit_known, g_exit_status);
    if (g_ignore_segv) {
        if (!g_exit_known) {
            debug_log("[should_write] ignoring: exit not known\n");
            return 0;
        }
        if (WIFSIGNALED(g_exit_status)) {
            int sig = WTERMSIG(g_exit_status);
            debug_log("[should_write] process killed by signal %d (SIGSEGV=%d)\n", sig, SIGSEGV);
            if (sig == SIGSEGV) {
                debug_log("[should_write] ignoring: killed by SIGSEGV\n");
                return 0;
            }
        } else if (WIFEXITED(g_exit_status)) {
            debug_log("[should_write] process exited with code %d\n", WEXITSTATUS(g_exit_status));
        } else {
            debug_log("[should_write] unknown exit status\n");
        }
    }
    debug_log("[should_write] returning 1 - WRITING STATE\n");
    return 1;
}

static int resolve_exe(pid_t pid, char* out, size_t cap) {
    char link[64];
    snprintf(link, sizeof link, "/proc/%ld/exe", (long)pid);
    ssize_t n = readlink(link, out, cap - 1);
    if (n < 0) return -1;
    out[n] = '\0';
    return 0;
}

static int find_section(const char* path, off_t* off_out, off_t* size_out) {
    int rc = -1;
    char* strtab = NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    Elf64_Ehdr eh;
    if (pread_full(fd, &eh, sizeof eh, 0) < 0) goto out;
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64) goto out;
    if (eh.e_shentsize != sizeof(Elf64_Shdr) || eh.e_shnum == 0 || eh.e_shstrndx >= eh.e_shnum) goto out;

    Elf64_Shdr strsh;
    if (pread_full(fd, &strsh, sizeof strsh,
                   eh.e_shoff + (off_t)eh.e_shstrndx * sizeof strsh) < 0) goto out;
    if (strsh.sh_size == 0 || strsh.sh_size > (1u << 20)) goto out;

    strtab = malloc(strsh.sh_size + 1);
    if (!strtab) goto out;
    if (pread_full(fd, strtab, strsh.sh_size, strsh.sh_offset) < 0) goto out;
    strtab[strsh.sh_size] = '\0';

    for (unsigned i = 0; i < eh.e_shnum; i++) {
        Elf64_Shdr sh;
        if (pread_full(fd, &sh, sizeof sh, eh.e_shoff + (off_t)i * sizeof sh) < 0) goto out;
        if (sh.sh_name >= strsh.sh_size) continue;
        if (strcmp(strtab + sh.sh_name, ".persephone") != 0) continue;

        if (sh.sh_size < sizeof(PersephoneSection)) goto out;
        *off_out = (off_t)sh.sh_offset;
        *size_out = (off_t)sh.sh_size;
        rc = 0;
        break;
    }

out:
    free(strtab);
    close(fd);
    return rc;
}

static void finalize(const char* exe, ino_t want_ino, off_t sec_off) {
    int fd = open(exe, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;

    struct stat sb;
    if (fstat(fd, &sb) < 0 || sb.st_ino != want_ino) { close(fd); return; }

    uint32_t size = g_state_len;
    uint32_t version = PERSEPHONE_VERSION;
    if (pwrite_full(fd, g_state, size, sec_off + offsetof(PersephoneSection, state)) == 0 &&
        pwrite_full(fd, &size, sizeof size, sec_off + offsetof(PersephoneSection, size)) == 0 &&
        pwrite_full(fd, &version, sizeof version, sec_off + offsetof(PersephoneSection, version)) == 0) {
        fsync(fd);
    }
    close(fd);
}

static void reply(int cfd, int32_t status) {
    PersephoneMsg r;
    memset(&r, 0, sizeof r);
    r.magic = PERSEPHONE_PROTO_MAGIC;
    r.type = PMSG_ACK;
    r.status = status;
    write_full(cfd, &r, sizeof r);
}

static void drain(int cfd, uint32_t left) {
    uint8_t junk[4096];
    while (left) {
        size_t chunk = left < sizeof junk ? left : sizeof junk;
        if (read_full(cfd, junk, chunk) < 0) return;
        left -= (uint32_t)chunk;
    }
}

static void handle_client(int cfd) {
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    if (!g_attach_tried) {
        debug_log("[handle_client] First contact, attaching\n");
        trace_attach();
    }

    PersephoneMsg m;
    if (read_full(cfd, &m, sizeof m) < 0) {
        debug_log("[handle_client] Failed to read message\n");
        return;
    }
    if (m.magic != PERSEPHONE_PROTO_MAGIC) {
        debug_log("[handle_client] Bad magic\n");
        return;
    }

    debug_log("[handle_client] Processing message type %d\n", m.type);
    switch (m.type) {
    case PMSG_SAVE:
        if (m.len > PERSEPHONE_STATE_SIZE) {
            drain(cfd, m.len);
            reply(cfd, PSTATUS_STATE_TOO_BIG);
            return;
        }
        if (read_full(cfd, g_incoming, m.len) < 0) return;

        int32_t state_val = *(int32_t*)g_incoming;
        debug_log("[SAVE] received state=%d, len=%u, stamp=%lu, g_stamp=%lu, have_state=%d\n", 
                  state_val, m.len, (unsigned long)m.stamp, (unsigned long)g_stamp, g_have_state);
        
        if (!g_have_state || m.stamp >= g_stamp) {
            memcpy(g_state, g_incoming, m.len);
            g_state_len = m.len;
            g_stamp = m.stamp;
            g_have_state = 1;
            debug_log("[SAVE] state saved, len=%u, ignore_segv=%d\n", m.len, g_ignore_segv);
        } else {
            debug_log("[SAVE] IGNORED (old stamp)\n");
        }
        reply(cfd, PSTATUS_WATCHER_UPDATED);
        break;

    case PMSG_FLAG:
        switch ((PersephoneWatcherFlag)m.flag) {
        case WATCHER_FLAG_EXIT:
            g_exit_now = 1;
            break;
        case WATCHER_FLAG_WRITE_ONLY_ON_ONE_EXIT_CODE:
            g_only_on_code = 1;
            g_wanted_code = m.value;
            break;
        case WATCHER_FLAG_IGNORE_SEGFAULTS:
            debug_log("[FLAG] IGNORE_SEGFAULTS set\n");
            g_ignore_segv = 1;
            break;
        default:
            reply(cfd, PSTATUS_UNKNOWN_FLAG);
            return;
        }
        reply(cfd, PSTATUS_WATCHER_UPDATED);
        break;

    default:
        debug_log("[handle_client] Unknown message type: %d\n", m.type);
        reply(cfd, PSTATUS_UNKNOWN_FLAG);
        break;
    }
}

static void serve_one(int lfd) {
    int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
    if (cfd < 0) return;
    debug_log("[serve_one] accepted connection\n");
    handle_client(cfd);
    debug_log("[serve_one] closed connection\n");
    close(cfd);
}

int main(int argc, char** argv) {
    if (argc != 4) return 1;

    long pid_l = strtol(argv[1], NULL, 10);
    unsigned long long ino_l = strtoull(argv[2], NULL, 10);
    int lfd = atoi(argv[3]);
    if (pid_l <= 0 || lfd < 0) return 1;
    g_pid = (pid_t)pid_l;
    ino_t want_ino = (ino_t)ino_l;

    debug_log("[WATCHER] Started, target PID: %ld\n", pid_l);

    signal(SIGPIPE, SIG_IGN);

    sigset_t ss;
    sigemptyset(&ss);
    sigaddset(&ss, SIGCHLD);
    sigprocmask(SIG_BLOCK, &ss, NULL);
    int sfd = signalfd(-1, &ss, SFD_CLOEXEC);
    if (sfd < 0) return 1;

    char exe[4096];
    if (resolve_exe(g_pid, exe, sizeof exe) < 0) return 1;

    char exe_link[64];
    snprintf(exe_link, sizeof exe_link, "/proc/%ld/exe", (long)g_pid);
    struct stat sb;
    if (stat(exe_link, &sb) < 0 || sb.st_ino != want_ino) return 1;

    off_t sec_off, sec_size;
    if (find_section(exe, &sec_off, &sec_size) < 0) return 1;

    int pfd = (int)syscall(SYS_pidfd_open, g_pid, 0);
    if (pfd < 0) return 1;

    struct pollfd fds[3] = {
        { .fd = lfd, .events = POLLIN },
        { .fd = sfd, .events = POLLIN },
        { .fd = pfd, .events = POLLIN },
    };

    for (;;) {
        if (poll(fds, 3, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        
        debug_log("[main_loop] poll returned, checking fds[0]=%d fds[1]=%d fds[2]=%d\n", 
                  fds[0].revents, fds[1].revents, fds[2].revents);
        
        if (fds[0].revents & POLLIN) {
            serve_one(lfd);
            if (g_exit_now) {
                trace_detach();
                close(lfd);
                close(pfd);
                close(sfd);
                return 0;
            }
        }

        if (fds[1].revents & POLLIN) {
            struct signalfd_siginfo si;
            if (read(sfd, &si, sizeof si) < 0) {}
            debug_log("[main_loop] SIGCHLD event\n");
            if (g_traced) reap();
        }

        if (fds[2].revents) {
            debug_log("[main_loop] pidfd event (process exited)\n");
            if (g_traced) reap();
            break;
        }
    }

    collect_exit();
    debug_log("[collect_exit done] g_exit_known=%d, g_exit_status checked in should_write\n", g_exit_known);
    if (should_write()) finalize(exe, want_ino, sec_off);

    trace_detach();
    close(lfd);
    close(pfd);
    close(sfd);
    debug_log("[WATCHER] Exiting\n");
    return 0;
}
