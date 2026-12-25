// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "local.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/port/os.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static struct {
    int lock,fd;
    struct sockaddr_un addr;
    bool running;
    atomic_bool done;
    xt_local_handler_t handle;
    char *response;
    atomic_bool quit;
    bool bound;
} ipc={.lock=-1,.fd=-1};

static void wipe(void *data,size_t n)
{
    volatile unsigned char *p=data;
    while (n--) *p++=0;
}
static bool same_owner(int fd)
{
    struct ucred peer;
    socklen_t n=sizeof(peer);
    return !getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&n) && n==sizeof(peer) &&
        peer.uid==geteuid();
}
static void timeouts(int fd)
{
    struct timeval timeout={.tv_sec=2};
    (void)setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
    (void)setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
}
static int transmit(int fd,const char *data,size_t n)
{
    const int64_t start = xiaotai_time_us();
    while (n) {
        if (xiaotai_time_us() - start >= 3000000) return -ETIMEDOUT;
        ssize_t sent=send(fd,data,n,MSG_NOSIGNAL);
        if (sent<0 && errno==EINTR) continue;
        if (sent<=0) return -EIO;
        data+=sent;
        n-=(size_t)sent;
    }
    return 0;
}
static int receive(int fd,char *line,size_t size)
{
    size_t used=0;
    int64_t until=xiaotai_time_us()+3000000;
    while (used<size && xiaotai_time_us()<until) {
        ssize_t got=recv(fd,line+used,size-used,0);
        if (got<0 && errno==EINTR) continue;
        if (got<=0) return -EIO;
        char *part=line+used;
        if (memchr(part,0,(size_t)got) || memchr(part,'\r',(size_t)got)) return -EPROTO;
        char *end=memchr(part,'\n',(size_t)got);
        if (end) {
            if (end!=part+got-1 || end==line) return -EINVAL;
            *end=0;
            return 0;
        }
        used+=(size_t)got;
    }
    return -EMSGSIZE;
}
static void run(void *arg)
{
    (void)arg;
    struct pollfd pfd={.fd=ipc.fd,.events=POLLIN};
    while (!atomic_load(&ipc.quit)) {
        if (poll(&pfd,1,100)<1) continue;
        int fd=accept4(ipc.fd,NULL,NULL,SOCK_CLOEXEC);
        if (fd<0) continue;
        char line[XT_LOCAL_LINE];
        timeouts(fd);
        if (same_owner(fd) && !receive(fd,line,sizeof(line)) && !atomic_load(&ipc.quit)) {
            int n=ipc.handle(line,(int32_t)getpid(),ipc.response,XT_LOCAL_LIMIT);
            if (n>0 && n<(int)XT_LOCAL_LIMIT) {
                ipc.response[n++]='\n';
                (void)transmit(fd,ipc.response,(size_t)n);
                wipe(ipc.response,(size_t)n);
            } else wipe(ipc.response,XT_LOCAL_LIMIT);
        }
        wipe(line,sizeof(line));
        close(fd);
    }
    atomic_store(&ipc.done, true);
    xiaotai_task_exit();
}
void xt_local_stop(void)
{
    atomic_store(&ipc.quit,true);
    if (ipc.running) {
        const int64_t start = xiaotai_time_us();
        while (!atomic_load(&ipc.done)) {
            if (xiaotai_time_us() - start > 60000000) xiaotai_restart();
            xiaotai_delay_ms(2);
        }
        ipc.running = false;
    }
    if (ipc.fd>=0) close(ipc.fd);
    if (ipc.bound) {
        struct stat st;
        if (!lstat(ipc.addr.sun_path,&st) && S_ISSOCK(st.st_mode) && st.st_uid==geteuid())
            (void)unlink(ipc.addr.sun_path);
    }
    if (ipc.response) wipe(ipc.response, XT_LOCAL_LIMIT);
    free(ipc.response);
    ipc.response=NULL;
    ipc.bound=false;
    ipc.fd=-1;
    ipc.handle=NULL;
}
void xt_local_close(void)
{
    xt_local_stop();
    if (ipc.lock>=0) close(ipc.lock);
    ipc.lock=ipc.fd=-1;
}
int xt_local_reserve(const char *directory)
{
    if (!directory || *directory!='/' || !directory[1]) return -EINVAL;
    if (ipc.lock>=0 || ipc.running) return -EBUSY;
    struct stat st;
    if ((mkdir(directory,0700) && errno!=EEXIST) || lstat(directory,&st) ||
        !S_ISDIR(st.st_mode) || st.st_uid!=geteuid() || (st.st_mode&077)) return -EACCES;
    ipc.addr=(struct sockaddr_un){.sun_family=AF_UNIX};
    char path[sizeof(ipc.addr.sun_path)];
    if (snprintf(path,sizeof(path),"%s/daemon.lock",directory)>=(int)sizeof(path) ||
        snprintf(ipc.addr.sun_path,sizeof(ipc.addr.sun_path),"%s/control.sock",directory)>=(int)sizeof(ipc.addr.sun_path))
        return -ENAMETOOLONG;
    ipc.lock=open(path,O_CREAT|O_RDWR|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW,0600);
    if (ipc.lock<0 || fstat(ipc.lock,&st) || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() ||
        (st.st_mode&077) || st.st_nlink!=1 || flock(ipc.lock,LOCK_EX|LOCK_NB)) goto fail;
    return 0;
fail:
    xt_local_close();
    return -EIO;
}
int xt_local_listen(xt_local_handler_t handler)
{
    if (!handler || ipc.lock<0) return -EINVAL;
    if (ipc.fd>=0 || ipc.running) return -EBUSY;
    struct stat st;
    const char *socket_path=ipc.addr.sun_path;
    if (!lstat(socket_path,&st)) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid!=geteuid() || unlink(socket_path)) goto fail;
    } else if (errno!=ENOENT) goto fail;
    ipc.fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if (ipc.fd<0 || bind(ipc.fd,(struct sockaddr *)&ipc.addr,sizeof(ipc.addr))) goto fail;
    ipc.bound=true;
    if (chmod(socket_path,0600) || listen(ipc.fd,8)) goto fail;
    atomic_store(&ipc.quit,false);
    ipc.handle=handler;
    ipc.response=malloc(XT_LOCAL_LIMIT);
    atomic_store(&ipc.done, false);
    const xiaotai_task_config_t config = {
        .name = "local_ipc", .entry = run, .stack_bytes = 1024u * 1024u,
        .stack = XIAOTAI_MEM_INTERNAL, .priority = 1, .core = XIAOTAI_CORE_ANY,
    };
    xiaotai_task_t task;
    if (!ipc.response || xiaotai_task_create(&config, &task)) goto fail;
    ipc.running = true;
    return 0;
fail:
    xt_local_stop();
    return -EIO;
}
int xt_local_open(const char *directory,xt_local_handler_t handler)
{
    if (!handler) return -EINVAL;
    int rc=xt_local_reserve(directory);
    if (rc) return rc;
    rc=xt_local_listen(handler);
    if (rc) xt_local_close();
    return rc;
}
int xt_local_send(const char *path,const char *line,char *reply,size_t size)
{
    struct sockaddr_un addr={.sun_family=AF_UNIX};
    if (!line || !*line || strpbrk(line,"\r\n") || strlen(line)>=XT_LOCAL_LINE || !path || *path!='/' ||
        strlen(path)>=sizeof(addr.sun_path) || !reply || size<2) return -EINVAL;
    memcpy(addr.sun_path,path,strlen(path)+1);
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
    if (fd<0) return -errno;
    int rc=-ECONNREFUSED;
    timeouts(fd);
    if (!connect(fd,(struct sockaddr *)&addr,sizeof(addr)) && same_owner(fd) &&
        !transmit(fd,line,strlen(line)) && !transmit(fd,"\n",1)) rc=receive(fd,reply,size);
    close(fd);
    if (rc) wipe(reply,size);
    return rc;
}
