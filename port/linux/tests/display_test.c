// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "panel_driver.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* Only the kernel mode query is simulated. Open/mmap/write/close use a
 * private file. The main task never touches the stream during handoff. */
static int device_fd = -1;
int __wrap_ioctl(int fd, unsigned long request, ...)
{
    if (request == FBIOBLANK) return 0;
    va_list args;
    va_start(args, request);
    assert(fd >= 0);
    device_fd = fd;
    if (request == FBIOGET_FSCREENINFO) {
        struct fb_fix_screeninfo *fix = va_arg(args, struct fb_fix_screeninfo *);
        *fix = (struct fb_fix_screeninfo){.visual=FB_VISUAL_TRUECOLOR,
            .type=FB_TYPE_PACKED_PIXELS, .smem_len=32, .line_length=16};
    } else {
        assert(request == FBIOGET_VSCREENINFO);
        struct fb_var_screeninfo *var = va_arg(args, struct fb_var_screeninfo *);
        *var = (struct fb_var_screeninfo){.xres=3, .yres=2, .xres_virtual=4, .yres_virtual=2,
            .bits_per_pixel=32, .red={16,8,0}, .green={8,8,0}, .blue={0,8,0}};
    }
    va_end(args);
    return 0;
}

static void *render(void *unused)
{
    (void)unused;
    const uint32_t pixel=0x124578;
    assert(!xt_panel_present(2,1,1,1,&pixel));
    xt_panel_close();
    return NULL;
}

int main(void)
{
    char path[]="/tmp/xt-fb-XXXXXX";
    int file=mkstemp(path);
    assert(file>=0 && !ftruncate(file,32));
    assert(!setenv("LUCKFOX_UI_FBDEV",path,1));
    for (unsigned i=0; i<3; ++i) {
        pthread_t worker;
        assert(!xt_panel_open(3,2) && device_fd>=0);
        assert(!pthread_create(&worker,NULL,render,NULL));
        assert(!pthread_join(worker,NULL));
        errno=0;
        assert(fcntl(device_fd,F_GETFD)==-1 && errno==EBADF);
        uint32_t stored[8]={0};
        assert(pread(file,stored,sizeof stored,0)==(ssize_t)sizeof stored);
        assert(stored[6]==0x124578 && !stored[5] && !stored[7]);
        assert(xt_panel_present(0,0,1,1,stored)!=0);
    }
    assert(!close(file) && !unlink(path));
    puts("display: serialized task handoff, padded rows and repeated teardown passed");
    return 0;
}
