// SPDX-License-Identifier: MIT
/* Vendor shared-library constructors read the SoC device tree before main().
 * Keep them off the CLI, offline and self-test paths. Bind exactly once before
 * creating any worker, and hold the module for the full process lifetime. */
#include "xt_linux.h"
#include "peripherals.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int absent(void) { return -ENODEV; }
static int no_volume(int percent) { (void)percent; return absent(); }
static int no_encoder(int mode) { (void)mode; return absent(); }
static int no_planes(uint8_t *data) { (void)data; return absent(); }
static int no_read(int16_t *pcm, size_t cap, xt_audio_meta_t *info, int detect, int ms)
{
    (void)pcm; (void)cap; (void)info; (void)detect; (void)ms; return absent();
}
static int no_write(const int16_t *pcm, unsigned count, int boost, int ms)
{
    (void)pcm; (void)count; (void)boost; (void)ms; return absent();
}
static int no_frame(uint8_t *data, size_t cap, xt_video_meta_t *info, int key, int ms)
{
    (void)data; (void)cap; (void)info; (void)key; (void)ms; return absent();
}
static void no_stop(void) { }
static xt_device_ops_t driver={.av={.recover=absent,.open=absent,.open_unprocessed=absent,.close=absent,
    .volume=no_volume,.get_volume=absent,.flush=absent,.read=no_read,.write=no_write,
    .video_portrait=absent,.video=no_frame,
    .video_open=no_encoder,.video_close=no_stop,.nv12=no_planes,.nv12_close=no_stop}};
static void *hardware;
bool xt_linux_compatible(const char *names,size_t bytes)
{
    /* OF compatible is a list of NUL-terminated strings. The SDK's normal
     * and fastboot device trees describe the same board differently. */
    bool match=false;
    if (!names || !bytes) return false;
    for (size_t off=0;off<bytes;) {
        const char *start=names+off,*end=memchr(start,0,bytes-off);
        if (!end || end==start) return false;
        if (!strcmp(start,"rockchip,rv1106g3") || !strcmp(start,"rockchip,rv1106")) match=true;
        off+=(size_t)(end-start)+1;
    }
    return match;
}
int xt_linux_attach(void)
{
    if (hardware) return 0;
    int fd=open("/proc/device-tree/compatible",O_RDONLY|O_CLOEXEC);
    if (fd<0) return -ENODEV;
    char names[1024];
    ssize_t n=read(fd,names,sizeof(names));
    close(fd);
    if (n<=0 || (size_t)n==sizeof(names) || !xt_linux_compatible(names,(size_t)n)) return -ENODEV;
    void *lib=dlopen("libxt-peripherals.so",RTLD_NOW|RTLD_LOCAL);
    if (!lib) {
        fputs("peripheral library or dependency unavailable\n",stderr);
        return -ENOENT;
    }
    xt_get_devices_t load=(xt_get_devices_t)dlsym(lib,"xt_board_peripherals_v3");
    xt_device_ops_t ops={0};
    if (!load || load(&ops,sizeof(ops)) || !xt_device_complete(&ops)) {
        dlclose(lib);
        return -EPROTO;
    }
    driver=ops;
    hardware=lib;
    return 0;
}
const xt_av_ops_t *xt_port_av(void) { return &driver.av; }
int xt_port_scaler_open(xt_scaler_t **out, unsigned width, unsigned height)
{
    if (!out) return -EINVAL;
    *out=NULL;
    return driver.begin?driver.begin(out, width, height):-ENOSYS;
}
int xt_port_scaler_fit(xt_scaler_t *ctx,const uint32_t *data,size_t bytes,
                       unsigned char *dst,size_t capacity)
{
    return driver.fit?driver.fit(ctx,data,bytes,dst,capacity):-ENOSYS;
}
void xt_port_scaler_close(xt_scaler_t *ctx)
{
    if (driver.end) driver.end(ctx);
}
