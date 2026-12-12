#undef NDEBUG
#include <assert.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>
#include "desktop_video.h"

// Locally encoded red with a blue stripe on the left, baseline H.264, 64x48. Both Annex B prefix sizes.
static NSData *keyframe(void)
{
    static const uint8_t frame[] = {
      0x0,0x0,0x0,0x1,0x67,0x42,0xc0,0xa,0xd9,0x4,0x7b,0x1,0x10,0x0,
      0x0,0x3,0x0,0x10,0x0,0x0,0x3,0x3,0x20,0xf1,0x22,0x64,0x80,0x0,
      0x0,0x0,0x1,0x68,0xcb,0x83,0xcb,0x20,0x0,0x0,0x1,0x65,0x88,0x84,
      0xa,0xf1,0x18,0xa0,0x0,0x27,0xa7,0x1c,0x0,0x4,0xbe,0x23,0x80,0x0,
      0x82,0xec,0x46,0x28,0x0,0x8,0xd8,0x47,0x0,0x1,0x40,0x78,0xe0,0x0,
      0x26,0xf1,0x27,0x27,0x5d,0x3d,0x75,0xd7,0x4f,0x5d,0x78};
    return [NSData dataWithBytes:frame length:sizeof(frame)];
}

static bool rendered(SDL_Renderer *r, SDL_Surface *s, uint32_t g)
{
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    desktop_video_draw(r, 1, g, 0);
    SDL_RenderPresent(r);
    Uint8 red, green, blue, alpha;
    assert(SDL_ReadSurfacePixel(s, 160, 90, &red, &green, &blue, &alpha));
    return red > 210 && green < 25 && blue < 25;
}

static bool wait_red(SDL_Renderer *r,SDL_Surface *s,uint32_t g)
{
    for (int i=0;i<200;++i) {
        if (rendered(r,s,g)) return true;
        SDL_Delay(5);
    }
    return false;
}

// A blue stripe at the left of a red JPEG must travel around the
// viewport without re-encoding, cropping or changing the camera state.
static void check_rotation(SDL_Renderer *r, SDL_Surface *s)
{
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(NULL, 64, 48, 8, 256, space,
                                             (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    assert(ctx);
    CGContextSetRGBFillColor(ctx, 1, 0, 0, 1);
    CGContextFillRect(ctx, CGRectMake(0, 0, 64, 48));
    CGContextSetRGBFillColor(ctx, 0, 0, 1, 1);
    CGContextFillRect(ctx, CGRectMake(0, 0, 16, 48));
    CGImageRef image = CGBitmapContextCreateImage(ctx);
    NSMutableData *data = [NSMutableData data];
    CGImageDestinationRef dest = CGImageDestinationCreateWithData(
        (__bridge CFMutableDataRef)data, CFSTR("public.jpeg"), 1, NULL);
    assert(image && dest);
    CGImageDestinationAddImage(dest, image, NULL);
    assert(CGImageDestinationFinalize(dest));
    CFRelease(dest);
    CGImageRelease(image);
    CGContextRelease(ctx);
    CGColorSpaceRelease(space);

    desktop_video_start_mjpeg(23, false);
    desktop_video_receive(23, data.bytes, data.length);
    assert(wait_red(r, s, 23));
    const int stripe[][2] = {{90, 94}, {160, 42}, {230, 94}, {160, 145}};
    for (unsigned i = 0; i < 4; ++i) {
        SDL_RenderClear(r);
        desktop_video_draw(r, 1, 23, i * 90);
        SDL_RenderPresent(r);
        Uint8 red, green, blue, alpha;
        assert(SDL_ReadSurfacePixel(s, stripe[i][0], stripe[i][1], &red, &green, &blue, &alpha));
        assert(blue > 210 && red < 25);
        assert(desktop_video_camera(23) == DESKTOP_CAMERA_OFF);
    }
    desktop_video_stop();
}

// Local camera replay only. Reuse both production queues without recording.
static int camera_loop(void)
{
    SDL_Surface *s=SDL_CreateSurface(320,240,SDL_PIXELFORMAT_BGRA32);
    SDL_Renderer *r=SDL_CreateSoftwareRenderer(s);
    assert(s && r);
    desktop_video_start_mjpeg(42,true);
    static unsigned char image[DESKTOP_VIDEO_MAX];
    unsigned frames=0;
    for (int i=0;i<500 && frames<16;i++) {
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
        bool key=false;
        size_t n=desktop_video_take(42,image,&key,false);
        if (!n) continue;
        assert(key && n>4 && image[0]==255 && image[1]==216);
        desktop_video_receive(42,image,n);
        SDL_Delay(50);
        SDL_SetRenderDrawColor(r,255,0,255,255);
        SDL_RenderClear(r);
        desktop_video_draw(r,1,42,0);
        SDL_RenderPresent(r);
        Uint8 red,green,blue,alpha;
        assert(SDL_ReadSurfacePixel(s,90,90,&red,&green,&blue,&alpha));
        assert(red!=255 || green!=0 || blue!=255);
        ++frames;
    }
    desktop_video_stop();
    desktop_video_clear();
    SDL_DestroyRenderer(r);
    SDL_DestroySurface(s);
    SDL_Delay(300);
    SDL_Log("Local MJPEG replay %u",frames);
    return frames==16?0:1;
}

int main(int argc,char **argv)
{
    @autoreleasepool {
        if (argc==2 && !strcmp(argv[1],"--camera-loop")) return camera_loop();
        SDL_Surface *s = SDL_CreateSurface(320, 240, SDL_PIXELFORMAT_BGRA32);
        SDL_Renderer *r = SDL_CreateSoftwareRenderer(s);
        assert(s && r);
        NSData *data = keyframe();
        desktop_video_start(21, false);
        assert(desktop_video_camera(21) == DESKTOP_CAMERA_OFF);
        assert(!desktop_video_set_camera(20, false));
        assert(desktop_video_set_camera(21, false));
        desktop_video_receive(20, data.bytes, data.length);
        desktop_video_receive(21, data.bytes, DESKTOP_VIDEO_MAX+1);
        desktop_video_receive(21, "junk", 4);
        assert(!rendered(r,s,21));
        desktop_video_receive(21,data.bytes,data.length);
        assert(wait_red(r,s,21));
        // Clockwise: left stripe becomes top. Portrait width fits inside 129 px height.
        Uint8 red,green,blue,alpha;
        assert(SDL_ReadSurfacePixel(s,160,42,&red,&green,&blue,&alpha));
        assert(blue>210 && red<25);
        assert(SDL_ReadSurfacePixel(s,160,145,&red,&green,&blue,&alpha));
        assert(red>210 && blue<25);
        assert(SDL_ReadSurfacePixel(s,100,90,&red,&green,&blue,&alpha));
        assert(red<25 && blue<25);
        desktop_video_stop();
        desktop_video_receive(21,data.bytes,data.length);
        assert(!rendered(r,s,21));
        desktop_video_start(22,false);
        desktop_video_receive(21,data.bytes,data.length);
        assert(!rendered(r,s,22));
        desktop_video_receive(22,data.bytes,data.length);
        assert(wait_red(r,s,22));
        desktop_video_stop();
        check_rotation(r, s);
        desktop_video_clear();
        SDL_DestroyRenderer(r);
        SDL_DestroySurface(s);
    }
    return 0;
}
