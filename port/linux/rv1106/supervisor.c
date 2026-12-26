#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Fixed product paths; this supervisor never executes shell command strings. */
#ifndef RUN_DIR
#define RUN_DIR "/run/luckfox-tirtc"
#endif
#ifndef STATE_DIR
#define STATE_DIR "/userdata/tirtc"
#endif
#ifndef LOG_DIR
#define LOG_DIR "/userdata/tirtc/logs"
#endif
#define LOG_LIMIT (1024u * 1024u)
static volatile sig_atomic_t stop_requested;
static int log_dir = -1, log_fd = -1;
static size_t log_bytes;
static long long log_retry_ms;
static void stop_signal(int sig) { (void)sig; stop_requested = 1; }
static long long monotonic_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static int private_directory(const char *path) {
    if (mkdir(path, 0700) && errno != EEXIST) return -1;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 077)) { close(fd); return -1; }
    return fd;
}
static int open_log(void) {
    log_fd = openat(log_dir, "current.log", O_CREAT | O_APPEND | O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW, 0600);
    struct stat st;
    if (log_fd < 0) return -1;
    if (fstat(log_fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) {
        close(log_fd); log_fd = -1; errno = EACCES; return -1;
    }
    log_bytes = (size_t)st.st_size;
    return 0;
}
static int append_log(const char *data, size_t size) {
    if (log_bytes + size > LOG_LIMIT) {
        if (log_fd >= 0) close(log_fd);
        log_fd = -1;
        if (unlinkat(log_dir, "previous-2.log", 0) && errno != ENOENT) return -1;
        if (renameat(log_dir, "previous-1.log", log_dir, "previous-2.log") && errno != ENOENT) return -1;
        if (renameat(log_dir, "current.log", log_dir, "previous-1.log") && errno != ENOENT) return -1;
        if (open_log()) return -1;
    }
    while (size) {
        ssize_t n = write(log_fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        data += n; size -= (size_t)n; log_bytes += (size_t)n;
    }
    return 0;
}
/* Keep draining the child pipe during storage failures. Retry the private log
 * on the next message after the delay, without interrupting a live call. */
static void log_message(const char *data, size_t size) {
    if (log_retry_ms && monotonic_ms() < log_retry_ms) return;
    if ((log_fd < 0 && open_log()) || append_log(data, size)) {
        if (log_fd >= 0) close(log_fd);
        log_fd = -1;
        log_retry_ms = monotonic_ms() + 5000;
        return;
    }
    log_retry_ms = 0;
}
static void note(const char *message, int code) {
    char text[192];
    int n = snprintf(text, sizeof(text), "[supervisor] epoch=%lld %s code=%d\n", (long long)time(NULL), message, code);
    if (n > 0 && (size_t)n < sizeof(text)) log_message(text, (size_t)n);
}

int main(int argc, char **argv) {
    if (argc < 2 || argv[1][0] != '/') {
        fprintf(stderr, "usage: tirtc-supervisor /absolute/path/luckfox-tirtc [args...]\n"); return 2;
    }
    umask(0077);
    int run_dir = private_directory(RUN_DIR);
    int state_dir = private_directory(STATE_DIR);
    if (run_dir < 0 || state_dir < 0) return 78;
    close(state_dir);
    int lock = openat(run_dir, "supervisor.lock", O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) return 78;
    if (ftruncate(lock, 0)) return 78;
    dprintf(lock, "%ld\n", (long)getpid());
    log_dir = private_directory(LOG_DIR);
    if (log_dir < 0) return 78;
    if (open_log() && errno != ENOSPC && errno != EDQUOT && errno != EROFS && errno != EIO) return 78;
    void (*old_xfsz)(int) = signal(SIGXFSZ, SIG_IGN);
    if (old_xfsz == SIG_ERR) return 78;
    signal(SIGTERM, stop_signal); signal(SIGINT, stop_signal); signal(SIGPIPE, SIG_IGN);
    unsigned delay = 3;
    while (!stop_requested) {
        int pipefd[2];
        if (pipe2(pipefd, O_CLOEXEC)) { note("pipe failed", errno); break; }
        long long start = monotonic_ms();
        pid_t supervisor_pid = getpid();
        pid_t child = fork();
        if (child < 0) { close(pipefd[0]); close(pipefd[1]); note("fork failed", errno); break; }
        if (child == 0) {
            /* The only app owner must not outlive a killed/OOM supervisor.
             * Recheck the parent after prctl to close the fork/prctl race. */
            if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != supervisor_pid) _exit(75);
            setpgid(0, 0);
            signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL);
            signal(SIGXFSZ, old_xfsz);
            close(pipefd[0]);
            if (dup2(pipefd[1], STDOUT_FILENO) < 0 || dup2(pipefd[1], STDERR_FILENO) < 0) _exit(78);
            /* dup2(fd, fd) leaves the pipe's close-on-exec bit set. */
            if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
            else if (fcntl(pipefd[1], F_SETFD, 0) < 0) _exit(78);
            int nullfd = open("/dev/null", O_RDONLY);
            if (nullfd < 0 || dup2(nullfd, STDIN_FILENO) < 0) _exit(78);
            if (nullfd != STDIN_FILENO) close(nullfd);
            execv(argv[1], argv + 1);
            perror("exec application"); _exit(78);
        }
        setpgid(child, child);
        close(pipefd[1]);
        fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
        note("application started", (int)child);
        int status = 0, finished = 0, eof = 0, sent_term = 0;
        long long deadline = 0, drain_deadline = 0;
        while (!finished || !eof) {
            if (stop_requested && !sent_term && !finished) {
                kill(-child, SIGTERM); sent_term = 1; deadline = monotonic_ms() + 20000;
            }
            if (sent_term && !finished && monotonic_ms() >= deadline) {
                kill(-child, SIGKILL); deadline = monotonic_ms() + 20000;
            }
            struct pollfd fd = {pipefd[0], POLLIN | POLLHUP, 0};
            if (poll(eof ? NULL : &fd, eof ? 0 : 1, 200) > 0) {
                char buffer[4096]; ssize_t n;
                unsigned chunks = 0;
                while ((n = read(pipefd[0], buffer, sizeof(buffer))) > 0) {
                    log_message(buffer, (size_t)n);
                    if (++chunks == 64) break;
                }
                if (n == 0) eof = 1;
            }
            if (!finished) {
                pid_t result = waitpid(child, &status, WNOHANG);
                if (result == child) finished = 1;
                else if (result < 0 && errno != EINTR) { finished = 1; status = 78 << 8; }
            }
            /* A restored camera process must not keep this pipe open forever. */
            if (finished && !eof) {
                if (!drain_deadline) drain_deadline = monotonic_ms() + 1000;
                if (monotonic_ms() >= drain_deadline) break;
            }
        }
        close(pipefd[0]);
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        note("application exited", code);
        if (stop_requested || code == 0 || code == 78) break;
        if (monotonic_ms() - start > 300000) delay = 3;
        note("retry delay seconds", (int)delay);
        for (unsigned i = 0; i < delay * 5 && !stop_requested; ++i) poll(NULL, 0, 200);
        if (delay < 60) delay = delay * 2 > 60 ? 60 : delay * 2;
    }
    if (log_fd >= 0) close(log_fd);
    close(log_dir); close(lock); close(run_dir);
    return 0;
}
