// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../local.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int echo(const char *request,int32_t pid,char *out,size_t n)
{
    assert(pid==(int32_t)getpid());
    return snprintf(out,n,"(%s)",request);
}
int main(void)
{
    char directory[]="/tmp/terminal-socket-XXXXXX",socket[256],reply[256],lock[256];
    assert(mkdtemp(directory));
    snprintf(socket,sizeof(socket),"%s/control.sock",directory);
    snprintf(lock,sizeof(lock),"%s/daemon.lock",directory);
    assert(!chmod(directory,0755));
    assert(xt_local_open(directory,echo)<0);
    assert(!chmod(directory,0700));
    struct stat st;
    assert(!xt_local_reserve(directory));
    assert(lstat(socket,&st) && errno==ENOENT);
    assert(xt_local_reserve(directory)<0);
    assert(!xt_local_listen(echo));
    assert(!lstat(socket,&st) && S_ISSOCK(st.st_mode) && !(st.st_mode&077));
    assert(xt_local_open(directory,echo)<0);
    assert(xt_local_send(socket,"two\nlines",reply,sizeof(reply))<0);
    assert(xt_local_send("control.sock","hello",reply,sizeof(reply))==-EINVAL);
    assert(!xt_local_send(socket,"hello",reply,sizeof(reply)));
    assert(!strcmp(reply,"(hello)"));
    assert(xt_local_send(socket,"hello",reply,3)==-EMSGSIZE);
    assert(!reply[0] && !reply[1] && !reply[2]);
    xt_local_stop();
    assert(xt_local_reserve(directory)<0);
    assert(!xt_local_listen(echo));
    assert(!xt_local_send(socket,"again",reply,sizeof(reply)));
    assert(!strcmp(reply,"(again)"));
    xt_local_close();
    assert(lstat(socket,&st) && errno==ENOENT);
    assert(!symlink(lock,socket));
    assert(xt_local_open(directory,echo)<0);
    assert(!lstat(socket,&st) && S_ISLNK(st.st_mode));
    assert(!unlink(socket) && !unlink(lock) && !rmdir(directory));
    puts("local control: private directory, peer, exclusivity, framing and symlink rejection passed");
}
