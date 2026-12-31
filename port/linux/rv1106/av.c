// SPDX-License-Identifier: MIT
/* Integrated PCM, VI, VENC, ISP and ownership of the OEM camera service.
 * The upper media engine owns compression, timestamps and scheduling. */
#include "av_driver.h"
#include <stdbool.h>
#include "media_lease.h"
#include "oem_idle.h"
#include "annexb.h"
#include "output_pcm.h"
#include <rk_mpi_sys.h>
#include <rk_mpi_ai.h>
#include <rk_mpi_ao.h>
#include <rk_mpi_amix.h>
#include <rk_mpi_mb.h>
#include <rk_mpi_vi.h>
#include <rk_mpi_venc.h>
#include <rk_aiq_user_api2_sysctl.h>
#include <rk_aiq_user_api2_ae.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RATE 16000
#define SAMPLES 320
#define RESTORE_DIRECTORY "/run/luckfox-tirtc-media"
#define RESTORE_MARKER RESTORE_DIRECTORY "/restore-rkipc"
#define RKIPC_EXECUTABLE "/oem/usr/bin/rkipc"
#define RKIPC_IQ "/oem/usr/share/iqfiles"
#define CHECK_RK(call) do { int r_ = (call); if (r_) { \
    fprintf(stderr, "media: %s failed 0x%x\n", #call, r_); return -EIO; } } while (0)

typedef struct {
    int old[2], captured;
    unsigned pending; /* Controls possibly changed since the pre-AO snapshot. */
} AudioOutputRoute;

typedef struct {

    pthread_mutex_t lock;
    /* AI and AO run concurrently. Only device lifecycle takes the write
     * side, under lock. Never hold the video/ISP mutex in a PCM worker. */
    pthread_rwlock_t pcm;
    int lock_fd, sys, ai_dev, ai_chn, vqe, ao_dev, ao_chn, pcm_ready;
    bool opening_unprocessed; /* Only read during synchronous lease entry under lock. */
    atomic_int aed_enabled;
    int vi_dev, vi_pipe, vi_chn, vision_chn, venc, receiving, bound;
    int loopback_saved, rkipc_stopped, rkipc_pid;
    AudioOutputRoute output_route;
    char old_loopback[128], rkipc_args[2048], rkipc_exe[512];
    char *rkipc_argv[32];
    rk_aiq_sys_ctx_t *isp;
    int isp_started;
} Device;
static Device g = {.lock = PTHREAD_MUTEX_INITIALIZER, .pcm = PTHREAD_RWLOCK_INITIALIZER, .lock_fd = -1};

#define OUTPUT_HANDOFF_MS 2000u
static xt_oem_idle_t handoff;
static int return_to_oem(void);

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static const char *setting(const char *name, const char *fallback) {
    const char *value = getenv(name);
    return value && *value ? value : fallback;
}

static atomic_int user_volume = ATOMIC_VAR_INIT(-1);
static int playback_volume(void) {
    int selected = atomic_load(&user_volume);
    if (selected >= 0) return selected;
    const char *text = getenv("LUCKFOX_PLAYBACK_VOLUME");
    if (!text) return 65;
    unsigned volume = 0, digits = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p < '0' || *p > '9' || ++digits > 3) goto invalid;
        volume = volume * 10 + (*p - '0');
        if (volume > 100) goto invalid;
    }
    if (digits) return (int)volume;
invalid:
    fprintf(stderr, "media: LUCKFOX_PLAYBACK_VOLUME must be an integer from 0 to 100\n");
    return -EINVAL;
}

static int get_volume(void) { return playback_volume(); }
static int set_volume(int percent) {
    if (percent < 0 || percent > 100) return -EINVAL;
    atomic_store(&user_volume,percent);
    return 0;
}

/* Program the codec route once per open. The board's master level is
 * applied at the PCM port and never doubled by an additional SDK curve.
 * Caller holds g.lock throughout codec capture and restore. */
static const char *const output_route_controls[2] = {
    "DAC LINEOUT Volume", "DAC HPMIX Volume"
};
static int output_route_mode(void) {
    const char *mode = getenv("LUCKFOX_AUDIO_OUTPUT_ROUTE");
    if (!mode || !strcmp(mode,"speaker")) return 1;
    if (!strcmp(mode,"unity")) return 2;
    if (!strcmp(mode,"preserve")) return 0;
    fprintf(stderr,"media: LUCKFOX_AUDIO_OUTPUT_ROUTE must be speaker, unity or preserve\n");
    return -EINVAL;
}
static int output_route_read(unsigned index,int *out) {
    char text[128]={0};
    if (RK_MPI_AMIX_GetControl(0,output_route_controls[index],text) ||
        !memchr(text,0,sizeof(text))) return -EIO;
    const unsigned char *p=(const unsigned char *)text;
    while (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n') ++p;
    if (*p<'0' || *p>'9') return -EIO;
    unsigned value=0;
    do { value=value*10u+(*p++-'0'); if(value>30) return -EIO; } while(*p>='0'&&*p<='9');
    while (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n') ++p;
    if (*p || (index==1 && (value<1 || value>2))) return -EIO;
    *out=(int)value;return 0;
}
static int output_route_write(unsigned index,int value) {
    char text[16];snprintf(text,sizeof(text),"%d",value);
    int set=RK_MPI_AMIX_SetControl(0,output_route_controls[index],text),actual=-1;
    int read=output_route_read(index,&actual);
    if (set || read || actual!=value) {
        fprintf(stderr,"media: output route verify failed control=%s requested=%d set=%d read=%d actual=%d\n",
                output_route_controls[index],value,set,read,actual);
        return -EIO;
    }
    return 0;
}
static int output_route_restore(void) {
    AudioOutputRoute *route=&g.output_route;
    if (!route->captured) return 0;
    for (int i=1;i>=0;--i) {
        unsigned bit=1u<<(unsigned)i;
        if (!(route->pending&bit)) continue;
        int actual=-1;
        if (!output_route_read((unsigned)i,&actual) && actual==route->old[i])
            route->pending&=~bit;
        else if (!output_route_write((unsigned)i,route->old[i]))
            route->pending&=~bit;
    }
    if (route->pending) {
        /* Keep the original preimage. A later start must restore it before
         * taking any new snapshot, even if management is changed to preserve. */
        fprintf(stderr,"media: output route restore incomplete pending=%u; old values retained\n",route->pending);
        return -EIO;
    }
    route->captured=0;return 0;
}
static int output_route_snapshot(void) {
    int old[2];
    if (g.output_route.captured) return -EBUSY;
    for (unsigned i=0;i<2;++i) {
        if (output_route_read(i,&old[i])) {
            fprintf(stderr,"media: output route snapshot unavailable control=%s; no route writes\n",output_route_controls[i]);
            return -EIO;
        }
    }
    g.output_route.old[0]=old[0];g.output_route.old[1]=old[1];
    g.output_route.captured=1;g.output_route.pending=3;
    return 0;
}
static int output_route_apply(int mode) {
    if (!mode) return 0;
    int desired[2]={mode==1?30:26,mode==1?2:1};
    if (!g.output_route.captured) return -EIO;
    for (unsigned i=0;i<2;++i) {
        int actual=-1;
        if (output_route_read(i,&actual) ||
            (actual!=desired[i] && output_route_write(i,desired[i]))) {
            /* SetControl may change a control and still report an error.
             * Restore both saved controls, not only the successful writes. */
            (void)output_route_restore();return -EIO;
        }
    }
    return 0;
}

static int encoder_rotation(void) {
    const char *text = getenv("LUCKFOX_VOIP_ENCODER_ROTATION");
    if (!text || !strcmp(text, "0")) return ROTATION_0;
    if (!strcmp(text, "90")) return ROTATION_90;
    if (!strcmp(text, "180")) return ROTATION_180;
    if (!strcmp(text, "270")) return ROTATION_270;
    fprintf(stderr, "media: LUCKFOX_VOIP_ENCODER_ROTATION must be 0, 90, 180 or 270\n");
    return -EINVAL;
}

static int video_portrait(void)
{
    int rotation = encoder_rotation();
    if (rotation < 0) return rotation;
    return rotation == ROTATION_90 || rotation == ROTATION_270;
}

typedef struct { int pid; unsigned long long start_ticks; } RestoreLease;

static int prepare_restore_directory(void) {
    if (geteuid() != 0) return -EPERM;
    if (mkdir(RESTORE_DIRECTORY, 0700) && errno != EEXIST) return -errno;
    struct stat info;
    if (lstat(RESTORE_DIRECTORY, &info)) return -errno;
    if (!S_ISDIR(info.st_mode) || info.st_uid != 0 || (info.st_mode & 0777) != 0700) return -EPERM;
    return 0;
}

static int process_start_ticks(int pid, unsigned long long *ticks) {
    char path[64], line[2048];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *file = fopen(path, "r");
    if (!file) return -errno;
    int present = fgets(line, sizeof(line), file) != NULL;
    fclose(file);
    char *end_comm = present ? strrchr(line, ')') : NULL;
    if (!end_comm || end_comm[1] != ' ') return -EPROTO;
    char *save = NULL, *token = strtok_r(end_comm + 2, " ", &save);
    for (int field = 3; token && field < 22; ++field) token = strtok_r(NULL, " ", &save);
    if (!token) return -EPROTO;
    char *end = NULL;
    errno = 0;
    *ticks = strtoull(token, &end, 10);
    return errno || !end || *end || !*ticks ? -EPROTO : 0;
}

static int process_is_live(int pid) {
    /* Restored OEM children belong to this process until it exits. Reap only
     * the selected PID; kill(pid, 0) alone incorrectly treats zombies as live. */
    pid_t reaped;
    do { reaped = waitpid(pid, NULL, WNOHANG); } while (reaped < 0 && errno == EINTR);
    if (reaped == pid) return 0;
    char path[64], line[2048];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *file = fopen(path, "r");
    if (!file) return errno == ENOENT ? 0 : -errno;
    int present = fgets(line, sizeof(line), file) != NULL;
    fclose(file);
    char *end_comm = present ? strrchr(line, ')') : NULL;
    if (!end_comm || end_comm[1] != ' ') return -EPROTO;
    return end_comm[2] != 'Z' && end_comm[2] != 'X';
}

static int parse_lease(const char *text, size_t size, RestoreLease *lease) {
    const char prefix[] = "luckfox-media-v1 ";
    char buffer[128], expected[128];
    if (size >= sizeof(buffer) || size < sizeof(prefix) ||
        memcmp(text, prefix, sizeof(prefix) - 1)) return -EPROTO;
    memcpy(buffer, text, size); buffer[size] = 0;
    char *end = NULL;
    errno = 0;
    long pid = strtol(buffer + sizeof(prefix) - 1, &end, 10);
    if (errno || !end || *end != ' ' || pid <= 1 || pid > INT_MAX) return -EPROTO;
    const char *tick_text = end + 1;
    if (*tick_text < '0' || *tick_text > '9') return -EPROTO;
    errno = 0;
    unsigned long long ticks = strtoull(tick_text, &end, 10);
    if (errno || !end || *end != '\n' || !ticks) return -EPROTO;
    int length = snprintf(expected, sizeof(expected), "luckfox-media-v1 %ld %llu\n", pid, ticks);
    if (size != (size_t)length || memcmp(text, expected, size)) return -EPROTO;
    *lease = (RestoreLease){(int)pid, ticks};
    return 1;
}

static int lease_read(RestoreLease *lease) {
    int result = prepare_restore_directory();
    if (result) return result;
    int fd = open(RESTORE_MARKER, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return errno == ENOENT ? 0 : -errno;
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != 0 ||
        (info.st_mode & 0777) != 0600 || info.st_size <= 0 || info.st_size >= 128) {
        close(fd); return -EPERM;
    }
    char text[128] = {0};
    ssize_t size = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (size != info.st_size) return -EPROTO;
    return parse_lease(text, (size_t)size, lease);
}

static int lease_write(int pid) {
    int result = prepare_restore_directory();
    if (result) return result;
    RestoreLease lease = {.pid = pid};
    if ((result = process_start_ticks(pid, &lease.start_ticks))) return result;
    char temporary[] = RESTORE_DIRECTORY "/restore-rkipc.XXXXXX";
    int fd = mkstemp(temporary);
    if (fd < 0) return -errno;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    char text[128];
    int length = snprintf(text, sizeof(text), "luckfox-media-v1 %d %llu\n", pid, lease.start_ticks);
    result = 0;
    if (fchmod(fd, 0600) || write(fd, text, length) != length || fsync(fd)) result = -EIO;
    close(fd);
    if (!result && rename(temporary, RESTORE_MARKER)) result = -errno;
    if (result) unlink(temporary);
    if (!result) {
        int directory = open(RESTORE_DIRECTORY, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (directory < 0) return -errno;
        if (fsync(directory)) result = -errno;
        close(directory);
    }
    return result;
}

static int lease_clear(void) {
    if (unlink(RESTORE_MARKER) && errno != ENOENT) return -errno;
    return 0;
}

static int open_media_lock(void) {
    int fd = open("/tmp/luckfox-tirtc-media.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -errno;
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != 0 || (info.st_mode & 0777) != 0600) {
        close(fd); return -EPERM;
    }
    if (flock(fd, LOCK_EX | LOCK_NB)) { int result = -errno; close(fd); return result; }
    return fd;
}

static int find_rkipc(void) {
    DIR *dir = opendir("/proc");
    if (!dir) return -errno;
    struct dirent *entry;
    int found = 0;
    while ((entry = readdir(dir))) {
        char *end, path[64], comm[64];
        long pid = strtol(entry->d_name, &end, 10);
        if (*end || pid <= 1) continue;
        snprintf(path, sizeof(path), "/proc/%ld/comm", pid);
        FILE *file = fopen(path, "r");
        if (!file) continue;
        int match = fgets(comm, sizeof(comm), file) && !strcmp(comm, "rkipc\n");
        fclose(file);
        if (match) {
            int live = process_is_live((int)pid);
            if (live < 0) { found = live; break; }
            if (!live) continue;
            if (found) { found = -EBUSY; break; }
            found = (int)pid;
        }
    }
    closedir(dir);
    return found;
}

static int validate_rkipc(int pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/exe", pid);
    ssize_t n = readlink(path, g.rkipc_exe, sizeof(g.rkipc_exe) - 1);
    if (n <= 0) return -errno;
    g.rkipc_exe[n] = 0;
    if (strcmp(g.rkipc_exe, RKIPC_EXECUTABLE)) return -EPERM;
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    n = read(fd, g.rkipc_args, sizeof(g.rkipc_args) - 1);
    close(fd);
    if (n <= 0 || n == sizeof(g.rkipc_args) - 1) return -E2BIG;
    g.rkipc_args[n] = 0;
    size_t offset = 0, argc = 0;
    while (offset < (size_t)n && argc < 31) {
        g.rkipc_argv[argc++] = g.rkipc_args + offset;
        offset += strlen(g.rkipc_args + offset) + 1;
    }
    if (offset < (size_t)n) return -E2BIG;
    g.rkipc_argv[argc] = NULL;
    if (argc != 3 || (strcmp(g.rkipc_argv[0], "rkipc") && strcmp(g.rkipc_argv[0], RKIPC_EXECUTABLE) && strcmp(g.rkipc_argv[0], "/usr/bin/rkipc")) ||
        strcmp(g.rkipc_argv[1], "-a") || strcmp(g.rkipc_argv[2], RKIPC_IQ)) return -EPERM;
    return 0;
}

static int wait_for_stop(unsigned attempts)
{
    for (unsigned i = 0; ; ++i) {
        int live = process_is_live(g.rkipc_pid);
        if (live < 0) return live;
        if (!live) {
            fprintf(stderr, "media: stopped rkipc pid %d; will restore on release\n", g.rkipc_pid);
            return 0;
        }
        if (i == attempts) return -EINPROGRESS;
        usleep(50000);
    }
}

static int stop_rkipc_with_wait(unsigned attempts) {
    RestoreLease old_lease;
    int result = lease_read(&old_lease);
    if (result < 0) return result;
    int pid = find_rkipc();
    if (pid < 0) return pid;
    if (!pid) {
        /* Adopt an interrupted handoff if a caller did not run recover first. */
        g.rkipc_stopped = result == 1;
        if (g.rkipc_stopped) g.rkipc_pid = old_lease.pid;
        return 0;
    }
    if ((result = validate_rkipc(pid))) return result;
    if ((result = lease_write(pid))) return result;
    if (kill(pid, SIGTERM) && errno != ESRCH) {
        result = -errno; lease_clear(); return result;
    }
    g.rkipc_stopped = 1;
    g.rkipc_pid = pid;
    return wait_for_stop(attempts);
}

/* A fork is not a handoff. Forget the in-memory intent only after the
 * replacement passed validation and its durable marker is gone. */
static int finish_restore(void)
{
    int rc = lease_clear();
    if (!rc) g.rkipc_stopped = 0;
    return rc;
}

static int restore_rkipc(void) {
    if (!g.rkipc_stopped) return 0;
    int existing = find_rkipc();
    if (existing < 0) return existing;
    if (existing > 0 && existing != g.rkipc_pid) {
        int result = validate_rkipc(existing);
        if (result) return result;
        return finish_restore();
    }
    /* Never run libc polling in a child forked from a multithreaded app.
     * A still-terminating OEM is left to the next explicit recovery attempt. */
    if (existing > 0) return -EAGAIN;
    long fd_limit = sysconf(_SC_OPEN_MAX);
    if (fd_limit < 3 || fd_limit > INT_MAX) return -EOVERFLOW;
    char *const restore_args[] = {RKIPC_EXECUTABLE, "-a", RKIPC_IQ, NULL};
    /* Match the OEM RkEnv.sh environment, without inheriting app credentials,
     * LD_PRELOAD or the app's private library search path. */
    char *const restore_env[] = {
        "HOME=/oem",
        "PATH=/usr/bin:/usr/sbin:/bin:/sbin:/oem:/oem/bin:/oem/usr/bin:/oem/sbin:/oem/usr/sbin",
        "LD_LIBRARY_PATH=/oem/usr/lib:/oem/lib", "LANG=C", "TZ=CST-8", NULL
    };
    pid_t pid = fork();
    if (!pid) {
        setsid();
        if (chdir("/")) _exit(126);
        int fd = open("/dev/null", O_RDWR);
        if (fd < 0) _exit(126);
        if (dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0) _exit(126);
        if (fd > 2) close(fd);
        /* SDK-owned sockets are not necessarily CLOEXEC. Close all inherited
         * descriptors; the parent keeps the flock until exec is observed. */
        for (int inherited = 3; inherited < fd_limit; ++inherited) close(inherited);
        execve(RKIPC_EXECUTABLE, restore_args, restore_env);
        _exit(127);
    }
    if (pid < 0) return -errno;
    /* Confirm exec to the fixed executable before clearing persistent intent.
     * Reap failed children even though their comm never became 'rkipc'. */
    for (unsigned i = 0; i < 40; ++i) {
        int current = find_rkipc();
        if (current == pid && validate_rkipc(current) == 0) {
            fprintf(stderr, "media: restored rkipc pid %ld\n", (long)pid);
            return finish_restore();
        }
        int live = process_is_live(pid);
        if (live <= 0) return live ? live : -ECHILD;
        usleep(50000);
    }
    /* An unconfirmed child must not outlive the lease and later race a new
     * recovery. It is our own fork, not an unrelated OEM instance. */
    if (kill(pid, SIGKILL) && errno != ESRCH) return -errno;
    pid_t reaped;
    do { reaped = waitpid(pid, NULL, 0); } while (reaped < 0 && errno == EINTR);
    fprintf(stderr, "media: rkipc exec child %ld timed out; marker retained\n", (long)pid);
    return -EAGAIN;
}

static int recover(void) {
    pthread_mutex_lock(&g.lock);
    int result = -EBUSY, fd = -1;
    if (xt_oem_idle_cancel(&handoff)) { result = return_to_oem(); goto done; }
    if (g.lock_fd >= 0) goto done;
    fd = open_media_lock();
    if (fd < 0) { result = fd; goto done; }
    RestoreLease lease;
    result = lease_read(&lease);
    if (result <= 0) goto done;
    int pid = find_rkipc();
    if (pid < 0) { result = pid; goto done; }
    if (pid > 0) {
        if ((result = validate_rkipc(pid))) goto done;
        unsigned long long ticks;
        if ((result = process_start_ticks(pid, &ticks))) goto done;
        if (pid != lease.pid || ticks != lease.start_ticks) { result = finish_restore(); goto done; }
        /* Complete the recorded handoff if the owner died before TERM, or
         * wait for the already-terminating same instance. Never signal a reused PID. */
        if (kill(pid, SIGTERM) && errno != ESRCH) { result = -errno; goto done; }
        unsigned i;
        for (i = 0; i < 200; ++i) {
            int live = process_is_live(pid);
            if (live < 0) { result = live; goto done; }
            if (!live) break;
            usleep(50000);
        }
        if (i == 200) { result = -EBUSY; goto done; }
    }
    g.rkipc_pid = lease.pid; g.rkipc_stopped = 1;
    result = restore_rkipc();
done:
    if (fd >= 0) close(fd);
    pthread_mutex_unlock(&g.lock);
    return result;
}

/* The mapped address on this target is already positioned at the start
 * of the payload. Check the actual MB before touching borrowed bytes. */
static void *map_payload(MB_BLK block, size_t bytes)
{
    if (!block || !bytes || RK_MPI_MB_GetSize(block) < bytes) return NULL;
    return RK_MPI_MB_Handle2VirAddr(block);
}

static int write_pcm_locked(const int16_t *mono, unsigned count, int boost, int wait_ms)
{
    if (!mono || !count || count > 4096 || !g.ao_chn || wait_ms < 0 || wait_ms > 100) return -EINVAL;
    AUDIO_FRAME_S frame = {0};
    MB_BLK block = NULL;
    unsigned bytes = count * 2 * sizeof(int16_t);
    CHECK_RK(RK_MPI_SYS_MmzAlloc(&block, NULL, NULL, bytes));
    int16_t *stereo = map_payload(block, bytes);
    if (!stereo) {
        if (block && RK_MPI_MB_ReleaseMB(block)) return -EIO;
        return -EPROTO;
    }
    (void)boost; /* Fixed hardware echo reference, independent of the caller. */
    xt_output_stereo(stereo, mono, count, playback_volume());
    frame.pMbBlk = block;
    frame.u32Len = bytes;
    frame.enBitWidth = AUDIO_BIT_WIDTH_16;
    frame.enSoundMode = AUDIO_SOUND_MODE_STEREO;
    int64_t now = now_ms();
    frame.u64TimeStamp = (RK_U64)now * 1000;
    int result = RK_MPI_AO_SendFrame(0, 0, &frame, wait_ms);
    /* SendFrame retains a reference while AO consumes the asynchronous frame. */
    if (RK_MPI_MB_ReleaseMB(block)) return -EIO;
    if ((result == RK_ERR_AO_BUF_FULL || result == RK_ERR_AO_BUSY ||
                 result == -EAGAIN)) return -EAGAIN;
    if (result == -ETIMEDOUT) return -ETIMEDOUT;
    return result ? -EIO : 0;
}

static int flush_pcm(void)
{
    if (pthread_rwlock_tryrdlock(&g.pcm)) return -EAGAIN;
    int result = !g.pcm_ready || !g.ao_chn ? -EAGAIN :
                 (RK_MPI_AO_ClearChnBuf(0, 0) ? -EIO : 0);
    pthread_rwlock_unlock(&g.pcm);
    return result;
}

/* Only an empty or momentarily busy queue can be retried. Fatal hardware
 * failures must reach the owner instead of spinning until its deadline. */
static int capture_error(RK_S32 result, RK_S32 empty, RK_S32 busy)
{
    if (result == empty || result == busy || result == -EAGAIN || result == -ETIMEDOUT)
        return -EAGAIN;
    return -EIO;
}

static int read_pcm_locked(int16_t *pcm, size_t capacity, xt_audio_meta_t *info, int detect, int timeout_ms)
{
    if (!pcm || !info || !g.ai_chn) return -EINVAL;
    AUDIO_FRAME_S frame = {0};
    RK_S32 status = RK_MPI_AI_GetFrame(0, 0, &frame, NULL, timeout_ms);
    if (status) return capture_error(status, RK_ERR_AI_BUF_EMPTY, RK_ERR_AI_BUSY);
    const void *data = map_payload(frame.pMbBlk, frame.u32Len);
    size_t n = frame.u32Len / sizeof(int16_t);
    int rc = -EPROTO;
    if (data && n && n <= capacity && !(frame.u32Len & 1u) &&
        frame.enBitWidth == AUDIO_BIT_WIDTH_16 && frame.enSoundMode == AUDIO_SOUND_MODE_MONO) {
        memcpy(pcm, data, n * sizeof(*pcm));
        *info = (xt_audio_meta_t){.pts_us = frame.u64TimeStamp, .samples = n, .event_error = -ENOTSUP};
        if (detect && atomic_load(&g.aed_enabled)) {
            AI_AED_RESULT_S a = {0};
            if (!RK_MPI_AI_GetAedResult(0, 0, &a) && isfinite(a.lsdResult) &&
                (a.bAcousticEventDetected == 0 || a.bAcousticEventDetected == 1) &&
                (a.bLoudSoundDetected == 0 || a.bLoudSoundDetected == 1)) {
                info->event = a.bAcousticEventDetected;
                info->loud = a.bLoudSoundDetected;
                info->db = a.lsdResult;
                info->event_error = 0;
            } else info->event_error = -EIO;
        }
        rc = 0;
    }
    if (RK_MPI_AI_ReleaseFrame(0, 0, &frame, NULL)) return -EIO;
    return rc;
}

static int read_pcm(int16_t *pcm, size_t capacity, xt_audio_meta_t *info, int detect, int timeout_ms)
{
    if (pthread_rwlock_tryrdlock(&g.pcm)) return -EAGAIN;
    int result = g.pcm_ready ? read_pcm_locked(pcm, capacity, info, detect, timeout_ms) : -EAGAIN;
    pthread_rwlock_unlock(&g.pcm);
    return result;
}

static int write_pcm(const int16_t *mono, unsigned count, int boost, int wait_ms)
{
    if (pthread_rwlock_tryrdlock(&g.pcm)) return -EAGAIN;
    int result = g.pcm_ready ? write_pcm_locked(mono, count, boost, wait_ms) : -EAGAIN;
    pthread_rwlock_unlock(&g.pcm);
    return result;
}

static int enable_aed(void) {
    if(atomic_load(&g.aed_enabled))return 0;
    AI_AED_CONFIG_S aed={.fSnrDB=10.0f,.fLsdDB=-10.0f,.s32Policy=1,.fSmoothParam=0.9f};
    int rc=RK_MPI_AI_SetAedAttr(0,0,&aed);
    if(rc)return -EIO;
    rc=RK_MPI_AI_EnableAed(0,0);
    if(rc) {
        /* Channel is still disabled: cancel a partially prepared detector,
         * leaving the independently configured AI/VQE path usable. */
        int cleanup=RK_MPI_AI_DisableAed(0,0);
        fprintf(stderr,"media: optional AED enable failed=%d cleanup=%d\n",rc,cleanup);
        return -EIO;
    }
    atomic_store(&g.aed_enabled,1);return 0;
}

static int start_output(AIO_ATTR_S *attr, int route_mode)
{
    if (g.ao_chn) return 0; /* The idle reservation already owns the route. */
    if (g.output_route.captured && output_route_restore()) return -EIO;
    /* Retain the reference setting of a normal 65% session. The
     * software gain at 100% is unity and never raises the ceiling. */
    const int output_volume = 65;
    if (route_mode && output_route_snapshot()) return -EIO;
    memset(g.old_loopback, 0, sizeof(g.old_loopback));
    g.loopback_saved = !RK_MPI_AMIX_GetControl(0, "I2STDM Digital Loopback Mode", g.old_loopback)
        && g.old_loopback[0] && memchr(g.old_loopback, 0, sizeof(g.old_loopback));
    CHECK_RK(RK_MPI_AMIX_SetControl(0, "I2STDM Digital Loopback Mode", "Mode2"));
    CHECK_RK(RK_MPI_AO_SetPubAttr(0, attr));
    CHECK_RK(RK_MPI_AO_Enable(0)); g.ao_dev = 1;
    CHECK_RK(RK_MPI_AO_EnableChn(0, 0)); g.ao_chn = 1;
    CHECK_RK(RK_MPI_AO_SetTrackMode(0, AUDIO_TRACK_OUT_STEREO));
    CHECK_RK(RK_MPI_AO_SetVolume(0, output_volume));
    int actual_volume = -1;
    CHECK_RK(RK_MPI_AO_GetVolume(0, &actual_volume));
    if (actual_volume != output_volume) return -EIO;
    if (output_route_apply(route_mode)) return -EIO;
    return 0;
}

static int start_audio(void)
{
    int route_mode=output_route_mode();
    if (route_mode<0) return route_mode;
    if (playback_volume() < 0) return -EINVAL;
    const char *vqe_file = setting("LUCKFOX_VQE_CONFIG", "/oem/usr/share/vqefiles/config_aivqe.json");
    if (!g.opening_unprocessed && access(vqe_file, R_OK)) { fprintf(stderr, "media: VQE config unavailable: %s\n", vqe_file); return -ENOENT; }
    AIO_ATTR_S attr = {0};
    snprintf((char *)attr.u8CardName, sizeof(attr.u8CardName), "%s", "hw:0,0");
    attr.soundCard.channels = 2;
    attr.soundCard.sampleRate = RATE;
    attr.soundCard.bitWidth = AUDIO_BIT_WIDTH_16;
    attr.enSamplerate = AUDIO_SAMPLE_RATE_16000;
    attr.enBitwidth = AUDIO_BIT_WIDTH_16;
    attr.enSoundmode = AUDIO_SOUND_MODE_STEREO;
    attr.u32FrmNum = 4;
    attr.u32PtNumPerFrm = SAMPLES;
    attr.u32ChnCnt = 2;
    int output_rc = start_output(&attr, route_mode);
    if (output_rc) return output_rc;
    attr.enSoundmode = AUDIO_SOUND_MODE_MONO;
    attr.u32PtNumPerFrm = 160; /* VQE supports 10/16 ms, not 20 ms. */
    CHECK_RK(RK_MPI_AI_SetPubAttr(0, &attr));
    CHECK_RK(RK_MPI_AI_Enable(0)); g.ai_dev = 1;
    AI_CHN_PARAM_S ai_channel = {.s32UsrFrmDepth = 4};
    CHECK_RK(RK_MPI_AI_SetChnParam(0, 0, &ai_channel));
    /* Configure before enabling AI. Keep the microphone and event detector
     * live for input-only streams, and always restore VQE for duplex I/O. */
    if (!g.opening_unprocessed) {
        AI_VQE_CONFIG_S vqe = {0};
        vqe.enCfgMode = AIO_VQE_CONFIG_LOAD_FILE;
        vqe.s32WorkSampleRate = RATE;
        vqe.s32FrameSample = 160;
        vqe.s64RefChannelType = 2;
        vqe.s64RecChannelType = 1;
        vqe.s64ChannelLayoutType = 3;
        if (strlen(vqe_file) >= sizeof(vqe.aCfgFile)) return -ENAMETOOLONG;
        strcpy(vqe.aCfgFile, vqe_file);
        CHECK_RK(RK_MPI_AI_SetVqeAttr(0, 0, 0, 0, &vqe));
        CHECK_RK(RK_MPI_AI_EnableVqe(0, 0)); g.vqe = 1;
    }
    {
        /* P0 on this board: the vendor -35 dB example reports loud in silence.
         * -10 dB with the 10 dB adaptive event path was checked against speech
         * and quiet; it is a commissioning baseline, not a classification SLA.
         * Configure before EnableChn even if listening is currently off: a
         * later audio listener must never hot-reconfigure the live DSP graph. */
        int ae=enable_aed();
        if(ae)fprintf(stderr,"media: AED unavailable (%d); continuing VQE/PCM, automatic detection disabled\n",ae);
    }
    CHECK_RK(RK_MPI_AI_EnableChn(0, 0)); g.ai_chn = 1;
    CHECK_RK(RK_MPI_AI_SetVolume(0, 50));
    CHECK_RK(RK_MPI_AI_SetTrackMode(0, AUDIO_TRACK_FRONT_LEFT));

    /* open_device already owns the exclusive PCM lock. The public write
     * path would try to take a read lock and reject this first sample. */
    const int16_t silence[SAMPLES] = {0};
    return write_pcm_locked(silence, SAMPLES, 0, 100);
}

static int start_isp(void) {
    if (g.isp_started) return 0;
    rk_aiq_static_info_t info = {0};
    if (rk_aiq_uapi2_sysctl_enumStaticMetasByPhyId(0, &info) != XCAM_RETURN_NO_ERROR) return -ENODEV;
    const char *iq = setting("LUCKFOX_IQ_DIR", "/oem/usr/share/iqfiles");
    g.isp = rk_aiq_uapi2_sysctl_init(info.sensor_info.sensor_name, iq, NULL, NULL);
    if (!g.isp) return -ENODEV;
    if (rk_aiq_uapi2_sysctl_prepare(g.isp, 0, 0, RK_AIQ_WORKING_MODE_NORMAL) != XCAM_RETURN_NO_ERROR) return -EIO;
    if (rk_aiq_uapi2_sysctl_start(g.isp) != XCAM_RETURN_NO_ERROR) return -EIO;
    g.isp_started = 1;
    /* VI rate control alone is not honored by this MIS5001 pipeline. Set the
     * actual sensor AE frame rate, as the vendor RV1106 ISP implementation does. */
    Uapi_ExpSwAttrV2_t exposure = {0};
    if (rk_aiq_user_api2_ae_getExpSwAttr(g.isp, &exposure) != XCAM_RETURN_NO_ERROR) return -EIO;
    exposure.stAuto.stFrmRate.isFpsFix = true;
    exposure.stAuto.stFrmRate.FpsValue = 15;
    if (rk_aiq_user_api2_ae_setExpSwAttr(g.isp, exposure) != XCAM_RETURN_NO_ERROR) return -EIO;
    return 0;
}


static int configure_video_rotation(int four_three)
{
    int configured = four_three ? encoder_rotation() : ROTATION_0;
    if (configured < 0) return configured;
    ROTATION_E rotation = (ROTATION_E)configured;
    ROTATION_E actual = ROTATION_BUTT;
    CHECK_RK(RK_MPI_VENC_SetChnRotation(0, rotation));
    CHECK_RK(RK_MPI_VENC_GetChnRotation(0, &actual));
    if (actual != rotation) {
        fprintf(stderr, "media: VENC rotation readback mismatch requested=%u actual=%u\n",
                (unsigned)rotation, (unsigned)actual);
        return -EIO;
    }
    return 0;
}


static int start_input(unsigned width, unsigned height, int raw)
{
    VI_DEV_ATTR_S dev = {0};
    int ret = RK_MPI_VI_GetDevAttr(0, &dev);
    if (ret == RK_ERR_VI_NOT_CONFIG) { CHECK_RK(RK_MPI_VI_SetDevAttr(0, &dev)); }
    else if (ret) return -EIO;
    CHECK_RK(RK_MPI_VI_EnableDev(0)); g.vi_dev = 1;
    /* Keep ownership until StopPipe. With automatic pipe management, a
     * second stream on the same SYS/audio lease can start but produce no
     * frames, then time out when VI is disabled. */
    VI_DEV_BIND_PIPE_S pipes = {.u32Num = 1, .PipeId = {0}, .bUserStartPipe = {RK_TRUE}};
    CHECK_RK(RK_MPI_VI_SetDevBindPipe(0, &pipes));
    VI_CHN_ATTR_S channel = {0};
    channel.stSize.u32Width = width; channel.stSize.u32Height = height;
    channel.stIspOpt.u32BufCount = 3;
    channel.stIspOpt.enMemoryType = VI_V4L2_MEMORY_TYPE_DMABUF;
    channel.enPixelFormat = RK_FMT_YUV420SP;
    channel.enCompressMode = COMPRESS_MODE_NONE;
    channel.u32Depth = raw ? 1 : 0;
    /* AE owns the 15 fps rate. A mixed (-1, 15) tuple is invalid in VI. */
    channel.stFrameRate.s32SrcFrameRate = -1;
    channel.stFrameRate.s32DstFrameRate = -1;
    CHECK_RK(RK_MPI_VI_SetChnAttr(0, 0, &channel));
    CHECK_RK(RK_MPI_VI_EnableChn(0, 0));
    if (raw) g.vision_chn = 1;
    else g.vi_chn = 1;
    CHECK_RK(RK_MPI_VI_StartPipe(0));
    g.vi_pipe = 1;
    return 0;
}

static int start_video(int four_three)
{
    if (g.bound) return 0;
    /* Preserve the sensor aspect ratio for a rotated 4:3 encoder profile. */
    const unsigned width = four_three ? 960u : 1280u;
    const unsigned height = 720u;
    int rc = start_input(width, height, 0);
    if (rc) return rc;
    VENC_CHN_ATTR_S encoder = {0};
    encoder.stVencAttr.enType = RK_VIDEO_ID_AVC;
    encoder.stVencAttr.enPixelFormat = RK_FMT_YUV420SP;
    encoder.stVencAttr.u32MaxPicWidth = encoder.stVencAttr.u32PicWidth = encoder.stVencAttr.u32VirWidth = width;
    encoder.stVencAttr.u32MaxPicHeight = encoder.stVencAttr.u32PicHeight = encoder.stVencAttr.u32VirHeight = height;
    encoder.stVencAttr.u32StreamBufCnt = 3;
    encoder.stVencAttr.u32BufSize = width * height * 3 / 2;
    encoder.stVencAttr.u32Profile = 66;
    encoder.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
    encoder.stRcAttr.stH264Cbr.u32Gop = 30;
    encoder.stRcAttr.stH264Cbr.u32BitRate = 1500;
    encoder.stRcAttr.stH264Cbr.fr32DstFrameRateNum = 15;
    encoder.stRcAttr.stH264Cbr.fr32DstFrameRateDen = 1;
    encoder.stRcAttr.stH264Cbr.u32SrcFrameRateNum = 15;
    encoder.stRcAttr.stH264Cbr.u32SrcFrameRateDen = 1;
    encoder.stGopAttr.enGopMode = VENC_GOPMODE_NORMALP;
    CHECK_RK(RK_MPI_VENC_CreateChn(0, &encoder)); g.venc = 1;
    /* The encoder swaps the output SPS dimensions for 90/270. A new
     * channel explicitly resets the previous orientation. */
    int rotation_result = configure_video_rotation(four_three);
    if (rotation_result) return rotation_result;
    VENC_H264_VUI_S vui = {0};
    CHECK_RK(RK_MPI_VENC_GetH264Vui(0, &vui));
    vui.stVuiTimeInfo.timing_info_present_flag = 1;
    vui.stVuiTimeInfo.fixed_frame_rate_flag = 1;
    vui.stVuiTimeInfo.num_units_in_tick = 1;
    vui.stVuiTimeInfo.time_scale = 30; /* H.264 progressive timing: 2 ticks/frame. */
    CHECK_RK(RK_MPI_VENC_SetH264Vui(0, &vui));
    VENC_RECV_PIC_PARAM_S receive = {.s32RecvPicNum = -1};
    CHECK_RK(RK_MPI_VENC_StartRecvFrame(0, &receive)); g.receiving = 1;
    MPP_CHN_S source = {RK_ID_VI, 0, 0}, dest = {RK_ID_VENC, 0, 0};
    CHECK_RK(RK_MPI_SYS_Bind(&source, &dest)); g.bound = 1;
    return 0;
}

/* Caller holds lock; media workers must have returned before release. */
static void stop_video_hardware(void) {
    MPP_CHN_S source = {RK_ID_VI, 0, 0}, dest = {RK_ID_VENC, 0, 0};
    if (g.bound) { RK_MPI_SYS_UnBind(&source, &dest); g.bound = 0; }
    if (g.receiving) { RK_MPI_VENC_StopRecvFrame(0); g.receiving = 0; }
    if (g.venc) { RK_MPI_VENC_DestroyChn(0); g.venc = 0; }
    if (g.vi_pipe) {
        int rc = RK_MPI_VI_StopPipe(0);
        if (rc) fprintf(stderr, "media: VI stop failed 0x%x\n", rc);
        g.vi_pipe = 0;
    }
    if (g.vi_chn || g.vision_chn) {
        RK_MPI_VI_DisableChn(0, 0);
        g.vi_chn = g.vision_chn = 0;
    }
    if (g.vi_dev) { RK_MPI_VI_DisableDev(0); g.vi_dev = 0; }
    if (g.isp) {
        if (g.isp_started) rk_aiq_uapi2_sysctl_stop(g.isp, false);
        rk_aiq_uapi2_sysctl_deinit(g.isp); g.isp = NULL; g.isp_started = 0;
    }
}
static int start_vision_camera(void) {
    if (g.vision_chn) return 0;
    int rc = start_isp();
    if (rc) return rc;
    if (!g.sys) {
        CHECK_RK(RK_MPI_SYS_Init());
        g.sys = 1;
    }
    return start_input(XT_NV12_WIDTH, XT_NV12_HEIGHT, 1);
}

static xt_media_lease_t lease;

static int camera_frame(uint8_t buffer[XT_NV12_BYTES]) {
    if (!buffer) return -EINVAL;
    if (pthread_mutex_trylock(&g.lock)) return -EAGAIN;
    int rc = -EBUSY;
    if (g.vi_chn) goto done;
    rc = xt_media_enter(&lease, XT_NV12);
    if (rc) goto done;
    VIDEO_FRAME_INFO_S info = {0};
    /* Keep the lease lock across acquire/copy/release. A call never sees a
     * borrowed VI buffer. Poll rather than delaying a high-priority lease. */
    RK_S32 status = RK_MPI_VI_GetChnFrame(0, 0, &info, 0);
    if (status) {
        rc = capture_error(status, RK_ERR_VI_BUF_EMPTY, RK_ERR_VI_BUSY);
        goto done;
    }
    VIDEO_FRAME_S *frame = &info.stVFrame;
    size_t stride = frame->u32VirWidth;
    size_t rows = frame->u32VirHeight;
    const uint8_t *src = frame->pMbBlk ? RK_MPI_MB_Handle2VirAddr(frame->pMbBlk) : NULL;
    if (!src || frame->u32Width != XT_NV12_WIDTH || frame->u32Height != XT_NV12_HEIGHT ||
        frame->enPixelFormat != RK_FMT_YUV420SP || stride < XT_NV12_WIDTH ||
        stride > 4096 || rows < XT_NV12_HEIGHT || rows > 4096 ||
        RK_MPI_MB_GetSize(frame->pMbBlk) <
            (rows + XT_NV12_HEIGHT / 2u - 1u) * stride + XT_NV12_WIDTH) {
        rc = -EIO;
    } else {
        for (size_t y = 0; y < XT_NV12_HEIGHT; y++)
            memcpy(buffer + y * XT_NV12_WIDTH, src + y * stride, XT_NV12_WIDTH);
        buffer += XT_NV12_WIDTH * XT_NV12_HEIGHT;
        src += rows * stride;
        for (size_t y = 0; y < XT_NV12_HEIGHT / 2; y++)
            memcpy(buffer + y * XT_NV12_WIDTH, src + y * stride, XT_NV12_WIDTH);
        rc = 0;
    }
    if (RK_MPI_VI_ReleaseChnFrame(0, 0, &info) && !rc) rc = -EIO;
done:
    pthread_mutex_unlock(&g.lock);
    return rc;
}

static void camera_close(void)
{
    pthread_mutex_lock(&g.lock);
    /* A cancelled first borrow can still own the interprocess lock.
     * Do not announce an idle camera with a terminating OEM instance.
     * Yield the device mutex between polls so PCM can adopt this handoff.
     * On abnormal timeout the recovery marker must survive for --recover-media. */
    int64_t until = now_ms() + 10000;
    while (lease.pending && now_ms() < until && process_is_live(g.rkipc_pid) > 0) {
        pthread_mutex_unlock(&g.lock);
        usleep(50000);
        pthread_mutex_lock(&g.lock);
    }
    int rc = xt_media_leave(&lease, XT_NV12);
    if (rc) fprintf(stderr, "media: rkipc restore after video monitoring incomplete (%d)\n", rc);
    pthread_mutex_unlock(&g.lock);
}

static void stop_output_locked(void)
{
    if (g.ao_chn) { RK_MPI_AO_DisableChn(0, 0); g.ao_chn = 0; }
    if (g.ao_dev) { RK_MPI_AO_Disable(0); g.ao_dev = 0; }
    if (g.sys) (void)output_route_restore();
    if (g.loopback_saved) { RK_MPI_AMIX_SetControl(0, "I2STDM Digital Loopback Mode", g.old_loopback); g.loopback_saved = 0; }
}

static void release_output(void)
{
    pthread_rwlock_wrlock(&g.pcm);
    if (g.ao_dev || g.ao_chn) stop_output_locked();
    pthread_rwlock_unlock(&g.pcm);
}

static void stop_pipeline(enum xt_media_user user)
{
    if (user == XT_NV12) {
        stop_video_hardware();
        return;
    }
    /* H.264 extends duplex audio. Independent raw capture keeps ISP and VI. */
    if (!g.vision_chn) stop_video_hardware();
    /* g.lock serializes the OEM handoff. Only the channel state and PCM
     * operations share this lock with the real-time readers. */
    pthread_rwlock_wrlock(&g.pcm);
    bool reserve = g.pcm_ready && g.rkipc_stopped && lease.users == (1u << XT_PCM);
    g.pcm_ready = 0;
    if (atomic_exchange(&g.aed_enabled, 0) && RK_MPI_AI_DisableAed(0, 0)) reserve = false;
    if (g.vqe) {
        if (RK_MPI_AI_DisableVqe(0, 0)) reserve = false;
        g.vqe = 0;
    }
    if (g.ai_chn) {
        if (RK_MPI_AI_DisableChn(0, 0)) reserve = false;
        g.ai_chn = 0;
    }
    if (g.ai_dev) {
        if (RK_MPI_AI_Disable(0)) reserve = false;
        g.ai_dev = 0;
    }
    /* Stop input now. Leave only an empty output channel for the next
     * owner. Any teardown error requires a full hardware reset. */
    int cleared = g.ao_chn ? RK_MPI_AO_ClearChnBuf(0, 0) : -EIO;
    if (!reserve || cleared) stop_output_locked();
    pthread_rwlock_unlock(&g.pcm);
}

static int return_to_oem(void)
{
    release_output();
    if (g.sys) {
        RK_MPI_SYS_Exit();
        g.sys = 0;
    }
    int rc = restore_rkipc();
    if (g.lock_fd >= 0) close(g.lock_fd);
    g.lock_fd = -1;
    return rc;
}

static void restore_idle_hardware(void)
{
    /* Microphone and video were stopped synchronously at the last close. */
    int rc = return_to_oem();
    if (rc) fprintf(stderr, "media: delayed OEM restore failed (%d), recovery marker retained\n", rc);
}

static void finish_handoff(void)
{
    xt_oem_timer_finish(&handoff);
}

static int handoff_pcm(void)
{
    /* A wake listener yields PCM before duplex opens, and the reverse
     * happens at hangup. Restarting the OEM in that gap can cost seconds. */
    static bool registered;
    if (!g.ao_chn) return return_to_oem();
    if (!registered) {
        if (atexit(finish_handoff)) return return_to_oem();
        registered = true;
    }
    if (!handoff.lock && xt_oem_timer_start(&handoff, &g.lock, restore_idle_hardware))
        return return_to_oem();
    return xt_oem_idle_arm(&handoff, OUTPUT_HANDOFF_MS) ? 0 : return_to_oem();
}

static int take_from_oem(enum xt_media_user first)
{
    if (xt_oem_idle_cancel(&handoff)) {
        /* Our lock is still held. Do not claim hardware if an external
         * supervisor restarted the OEM outside the normal handoff. */
        int other = find_rkipc();
        if (!other) {
            if (first != XT_PCM) release_output();
            return 0;
        }
        (void)return_to_oem();
        return other < 0 ? other : -EBUSY;
    }
    /* Raw monitoring is polled. Keep the lock and original PID between
     * borrows rather than issuing TERM and rewriting the marker on every
     * frame. A synchronous PCM open can finish the same handoff. */
    const unsigned attempts = first == XT_NV12 ? 1 : 200;
    int rc;
    if (lease.pending) {
        rc = wait_for_stop(attempts);
        if (!rc) {
            int other = find_rkipc();
            if (other) rc = other < 0 ? other : -EBUSY;
        }
    } else {
        int fd = open_media_lock();
        if (fd < 0) return fd;
        g.lock_fd = fd;
        rc = stop_rkipc_with_wait(attempts);
    }
    if (rc == -EINPROGRESS && first == XT_NV12) return rc;
    if (rc) {
        (void)return_to_oem();
        if (rc == -EINPROGRESS) rc = -ETIMEDOUT;
    }
    return rc;
}

static int start_pipeline(enum xt_media_user user)
{
    if (user == XT_NV12) return start_vision_camera();
    if (!g.sys) {
        if (RK_MPI_SYS_Init()) return -EIO;
        g.sys = 1;
    }
    pthread_rwlock_wrlock(&g.pcm);
    int rc = start_audio();
    /* A partial open is cleaned by stop_pipeline; never publish it. */
    g.pcm_ready = !rc;
    pthread_rwlock_unlock(&g.pcm);
    return rc;
}

static xt_media_lease_t lease = {
    .acquire = take_from_oem, .start = start_pipeline,
    .stop = stop_pipeline, .restore = return_to_oem, .handoff_pcm = handoff_pcm
};

static int close_device(void)
{
    pthread_mutex_lock(&g.lock);
    int rc = xt_media_leave(&lease, XT_PCM);
    pthread_mutex_unlock(&g.lock);
    return rc;
}

static int open_audio(bool unprocessed)
{
    pthread_mutex_lock(&g.lock);
    g.opening_unprocessed = unprocessed;
    int rc = xt_media_enter(&lease, XT_PCM);
    g.opening_unprocessed = false;
    pthread_mutex_unlock(&g.lock);
    return rc;
}

static int open_device(void) { return open_audio(false); }
static int open_unprocessed(void) { return open_audio(true); }

static int open_video(int four_three)
{
    pthread_mutex_lock(&g.lock);
    int rc = -EBUSY;
    if (g.lock_fd >= 0 && g.sys && !g.vision_chn && g.ai_chn) {
        rc = start_isp();
        if (!rc) rc = start_video(four_three);
        if (rc) stop_video_hardware();
    }
    pthread_mutex_unlock(&g.lock);
    return rc;
}

static void close_video(void)
{
    pthread_mutex_lock(&g.lock);
    if (!g.vision_chn) stop_video_hardware();
    pthread_mutex_unlock(&g.lock);
}

static int read_video_locked(uint8_t *dst, size_t cap, xt_video_meta_t *out, int key, int timeout_ms)
{
    if (!dst || !out || !g.bound) return -EINVAL;
    if (key && RK_MPI_VENC_RequestIDR(0, RK_FALSE)) return -EIO;
    VENC_PACK_S packs[16] = {0};
    VENC_STREAM_S stream = {.pstPack = packs, .u32PackCount = 16};
    RK_S32 status = RK_MPI_VENC_GetStream(0, &stream, timeout_ms);
    if (status) return capture_error(status, RK_ERR_VENC_BUF_EMPTY, RK_ERR_VENC_BUSY);
    int rc = -EOVERFLOW;
    size_t n = 0;
    if (stream.pstPack != packs || !stream.u32PackCount || stream.u32PackCount > 16) goto done;
    for (unsigned i = 0; i < stream.u32PackCount; i++) {
        VENC_PACK_S *p = &packs[i];
        if (p->u32Len > cap - n) goto done;
        /* This SDK maps the payload at byte zero. u32Offset is ring metadata. */
        const void *data = map_payload(p->pMbBlk, p->u32Len);
        if (!data) { rc = -EIO; goto done; }
        memcpy(dst + n, data, p->u32Len);
        n += p->u32Len;
    }
    rc = xt_avc_picture(dst, n);
    if (rc < 0) goto done;
    *out = (xt_video_meta_t){.size = n, .pts_us = packs[0].u64PTS, .key = rc};
    rc = 0;
done:
    if (RK_MPI_VENC_ReleaseStream(0, &stream)) return -EIO;
    return rc;
}

static int read_video(uint8_t *dst, size_t cap, xt_video_meta_t *out, int key, int timeout_ms)
{
    /* Hold the channel through ReleaseStream. Never queue a reader behind
     * the potentially slow ISP start or shutdown. */
    if (pthread_mutex_trylock(&g.lock)) return -EAGAIN;
    int rc = read_video_locked(dst, cap, out, key, timeout_ms);
    pthread_mutex_unlock(&g.lock);
    return rc;
}

const xt_av_ops_t *xt_port_av(void)
{
    static const xt_av_ops_t driver = {
        .recover = recover, .open = open_device, .open_unprocessed = open_unprocessed, .close = close_device,
        .read = read_pcm, .write = write_pcm, .flush = flush_pcm,
        .get_volume = get_volume, .volume = set_volume,
        .video_portrait = video_portrait, .video_open = open_video, .video = read_video, .video_close = close_video,
        .nv12 = camera_frame, .nv12_close = camera_close
    };
    return &driver;
}
