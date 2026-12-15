#ifndef APP_WAKEWORD_STORE_H
#define APP_WAKEWORD_STORE_H
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#define PREF_FILE "wakeword-settings"
#define CHOICE_MARKER "wakeword-initialized"

/* Once a choice/default is attempted, absence of the main preference must no
 * longer mean first use. Keep this private empty marker even on a failed save.
 * Initial creation is fsynced before any settings write can remove old state. */
static inline int ensure_choice_marker(int dirfd,int *durable)
{
    int fd=openat(dirfd,CHOICE_MARKER,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if(fd>=0) {
        struct stat st;
        int valid=!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() &&
                  !(st.st_mode&077) && st.st_nlink==1 && st.st_size==0;
        int err=valid?0:-EACCES;
        /* A previous creation may have failed its fsync. Durability must be
         * established before any retry can delete the old preference. */
        if(!err&&!(*durable)&&fsync(fd))err=-errno;
        if(close(fd)&&!err)err=-errno;
        if(!err&&!(*durable)&&fsync(dirfd))err=-errno;
        if(!err)(*durable)=1;
        return err;
    }
    if(errno!=ENOENT)return -errno;
    fd=openat(dirfd,CHOICE_MARKER,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0)return -errno;
    int err=fsync(fd)?-errno:0;
    if(close(fd)&&!err)err=-errno;
    if(!err&&fsync(dirfd))err=-errno;
    if(!err)(*durable)=1;
    return err; /* Do not unlink an incomplete marker: its presence is fail-closed. */
}

/* Missing settings plus an initialized marker is the existing durable OFF
 * representation. No marker or preference means genuine first use. */
static inline int revoke_wake_choice(int dirfd,int *durable,int *has_choice)
{
    struct stat st;
    *has_choice=1;
    if(fstatat(dirfd,PREF_FILE,&st,AT_SYMLINK_NOFOLLOW)) {
        if(errno!=ENOENT)return -errno;
        if(fstatat(dirfd,CHOICE_MARKER,&st,AT_SYMLINK_NOFOLLOW)) {
            if(errno!=ENOENT)return -errno;
            *has_choice=0;
            return 0;
        }
    }
    int rc=ensure_choice_marker(dirfd,durable);
    if(rc)return rc;
    if(unlinkat(dirfd,PREF_FILE,0) && errno!=ENOENT)return -errno;
    return fsync(dirfd)?-errno:0;
}
#endif
