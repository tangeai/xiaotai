#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include "desktop_video.h"
#import <ImageIO/ImageIO.h>

// One exclusive RTC owner. A serial camera queue owns capture and compression.
// The network and renderer consume only the newest frame; no waiting on codecs.
@interface XTVideo : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@property AVCaptureSession *camera;
@property desktop_camera_state_t cameraState;
@property dispatch_group_t sending;
@property uint64_t epoch;
@property NSData *pixels, *sps, *pps, *preview, *packet;
@property VTDecompressionSessionRef decoder;
@property CMVideoFormatDescriptionRef format;
@property BOOL waitIDR, gap, mjpeg;
@property unsigned queued;
@property int rw, rh, rpitch;
@property BOOL key, needIDR;
@property uint32_t generation;
@property uint64_t lastCapture, encodedAt, receivedAt;
@property unsigned encoded, rendered;
@property int pitch, width, height;
@property VTCompressionSessionRef encoder;
@property VTPixelTransferSessionRef transfer;
@end
static XTVideo *active;
static dispatch_queue_t videoQueue(void)
{
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q = dispatch_queue_create("xiaotai.video", DISPATCH_QUEUE_SERIAL); });
    return q;
}

bool desktop_video_permission(bool request)
{
    AVAuthorizationStatus s = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    if (request && s == AVAuthorizationStatusNotDetermined)
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL ok){
            SDL_LogMessage(SDL_LOG_CATEGORY_CUSTOM, ok ? SDL_LOG_PRIORITY_INFO : SDL_LOG_PRIORITY_WARN, "Camera permission granted=%d", ok);
        }];
    return s == AVAuthorizationStatusAuthorized && [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo] != nil;
}

static void appendNAL(NSMutableData *out, const void *data, size_t size)
{
    const uint8_t start[] = {0,0,0,1};
    [out appendBytes:start length:4];
    [out appendBytes:data length:size];
}

// VideoToolbox returns length-prefixed AVCC. TiRTC accepts Annex B with
// the parameter sets in front of each random access point.
static void encodedFrame(void *ctx, void *source, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample)
{
    @autoreleasepool {
        XTVideo *v = (__bridge XTVideo *)ctx;
        if (status || !sample || !CMSampleBufferDataIsReady(sample)) {
            @synchronized(v) { v.needIDR = YES; }
            return;
        }
        NSArray *attrs = (__bridge NSArray *)CMSampleBufferGetSampleAttachmentsArray(sample, true);
        BOOL key = ![attrs.firstObject[(__bridge NSString *)kCMSampleAttachmentKey_NotSync] boolValue];
        NSMutableData *out = [NSMutableData data];
        if (key) {
            CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sample);
            for (int i=0; i<2; ++i) {
                const uint8_t *bytes; size_t len; int prefix;
                if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt,i,&bytes,&len,NULL,&prefix) || prefix!=4) return;
                appendNAL(out,bytes,len);
            }
        }
        CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
        size_t n = block ? CMBlockBufferGetDataLength(block) : 0;
        if (!n || n > DESKTOP_VIDEO_MAX) return;
        NSMutableData *raw = [NSMutableData dataWithLength:n];
        if (CMBlockBufferCopyDataBytes(block,0,n,raw.mutableBytes)) return;
        const uint8_t *p = raw.bytes;
        while (n) {
            if (n<4) return;
            uint32_t len; memcpy(&len,p,4); len = CFSwapInt32BigToHost(len);
            if (!len || len>n-4) return;
            appendNAL(out,p+4,len);
            p+=4+len; n-=4+len;
        }
        @synchronized(v) {
            if (out.length > DESKTOP_VIDEO_MAX || (!key && (v.packet || v.needIDR))) {
                v.packet = nil; v.needIDR = YES; return;
            }
            v.packet = out; v.key = key; v.needIDR = NO;
            v.encodedAt = SDL_GetTicks();
            if (++v.encoded == 1) SDL_LogDebug(SDL_LOG_CATEGORY_CUSTOM, "Video H264 first IDR bytes=%zu", (size_t)out.length);
        }
    }
}

static void encodeJPEG(XTVideo *v, CVPixelBufferRef pixel)
{
    CGImageRef image=NULL;
    if (VTCreateCGImageFromCVPixelBuffer(pixel,NULL,&image) || !image) return;
    NSMutableData *data=[NSMutableData data];
    CGImageDestinationRef dest=CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data,
        CFSTR("public.jpeg"),1,NULL);
    if (dest) {
        NSDictionary *props=@{(__bridge NSString *)kCGImageDestinationLossyCompressionQuality:@0.75};
        CGImageDestinationAddImage(dest,image,(__bridge CFDictionaryRef)props);
        if (CGImageDestinationFinalize(dest) && data.length && data.length<=DESKTOP_VIDEO_MAX) {
            @synchronized(v) {
                v.packet=data; v.key=YES; v.encodedAt=SDL_GetTicks(); ++v.encoded;
            }
        }
        CFRelease(dest);
    }
    CGImageRelease(image);
}

static void decodeJPEG(XTVideo *v, NSData *data)
{
    CGImageSourceRef src=CGImageSourceCreateWithData((__bridge CFDataRef)data,NULL);
    if (!src) return;
    CFStringRef type=CGImageSourceGetType(src);
    NSDictionary *props=CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src,0,NULL));
    int w=[props[(__bridge NSString *)kCGImagePropertyPixelWidth] intValue];
    int h=[props[(__bridge NSString *)kCGImagePropertyPixelHeight] intValue];
    if (type && CFEqual(type,CFSTR("public.jpeg")) && w>0 && h>0 && w<=1920 && h<=1920) {
        CGImageRef image=CGImageSourceCreateImageAtIndex(src,0,NULL);
        if (image) {
            NSMutableData *out=[NSMutableData dataWithLength:w*h*4];
            CGColorSpaceRef space=CGColorSpaceCreateDeviceRGB();
            CGContextRef ctx=CGBitmapContextCreate(out.mutableBytes,w,h,8,w*4,space,
                kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
            if (ctx) {
                CGContextDrawImage(ctx,CGRectMake(0,0,w,h),image);
                CGContextRelease(ctx);
                @synchronized(v) {
                    v.pixels=out; v.rw=w; v.rh=h; v.rpitch=w*4; v.receivedAt=SDL_GetTicks();
                }
            }
            CGColorSpaceRelease(space);
            CGImageRelease(image);
        }
    }
    CFRelease(src);
}

@implementation XTVideo
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample
       fromConnection:(AVCaptureConnection *)connection
{
    @autoreleasepool {
        if (self.cameraState != DESKTOP_CAMERA_ON || ![_camera.outputs containsObject:output]) return;
        uint64_t now = SDL_GetTicks();
        if (_lastCapture && now - _lastCapture < 120) return;
        _lastCapture = now;
        CVPixelBufferRef pixel = CMSampleBufferGetImageBuffer(sample);
        if (!pixel) return;
        const int w=640, h=480;
        // A USB driver may ignore AVCaptureSessionPreset640x480. Constrain
        // the actual encoder input and retain aspect ratio on widescreen sources.
        if (!_transfer) {
            if (VTPixelTransferSessionCreate(NULL,&_transfer)) return;
            VTSessionSetProperty(_transfer,kVTPixelTransferPropertyKey_ScalingMode,kVTScalingMode_Letterbox);
        }
        if (!_encoder && !_mjpeg) {
            if (VTCompressionSessionCreate(NULL,w,h,kCMVideoCodecType_H264,NULL,NULL,NULL,
                encodedFrame,(__bridge void *)self,&_encoder)) return;
            NSDictionary *options = @{
                (__bridge NSString *)kVTCompressionPropertyKey_RealTime:@YES,
                (__bridge NSString *)kVTCompressionPropertyKey_AllowFrameReordering:@NO,
                (__bridge NSString *)kVTCompressionPropertyKey_ProfileLevel:(__bridge NSString *)kVTProfileLevel_H264_Baseline_AutoLevel,
                (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval:@8,
                (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate:@8,
                (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate:@320000 };
            VTSessionSetProperties(_encoder,(__bridge CFDictionaryRef)options);
            VTCompressionSessionPrepareToEncodeFrames(_encoder);
        }
        CVPixelBufferRef scaled=NULL;
        NSDictionary *options=@{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey:@{}};
        if (CVPixelBufferCreate(NULL,w,h,kCVPixelFormatType_32BGRA,
            (__bridge CFDictionaryRef)options,&scaled)) return;
        if (VTPixelTransferSessionTransferImage(_transfer,pixel,scaled)) {
            CVPixelBufferRelease(scaled);
            return;
        }
        pixel=scaled;
        if (_mjpeg) {
            encodeJPEG(self,pixel);
            CVPixelBufferRelease(scaled);
            return;
        }
        BOOL key;
        @synchronized(self) { key = _needIDR; }
        NSDictionary *force = key ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame:@YES} : nil;
        if (VTCompressionSessionEncodeFrame(_encoder,pixel,CMSampleBufferGetPresentationTimeStamp(sample),
            kCMTimeInvalid,(__bridge CFDictionaryRef)force,NULL,NULL)) {
            @synchronized(self) { _needIDR = YES; }
        }
        if (!CVPixelBufferLockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly)) {
            int stride = (int)CVPixelBufferGetBytesPerRow(pixel);
            NSData *data = [NSData dataWithBytes:CVPixelBufferGetBaseAddress(pixel) length:(size_t)stride*h];
            CVPixelBufferUnlockBaseAddress(pixel,kCVPixelBufferLock_ReadOnly);
            @synchronized(self) { _width=w; _height=h; _pitch=stride; _preview=data; }
        }
        CVPixelBufferRelease(scaled);
    }
}
- (void)open
{
    if (!desktop_video_permission(false)) { SDL_LogWarn(SDL_LOG_CATEGORY_CUSTOM, "Video camera unavailable"); return; }
    AVCaptureDevice *device = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
    AVCaptureDeviceInput *in = [AVCaptureDeviceInput deviceInputWithDevice:device error:NULL];
    AVCaptureSession *session = [AVCaptureSession new];
    AVCaptureVideoDataOutput *out = [AVCaptureVideoDataOutput new];
    out.videoSettings = @{(NSString *)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA)};
    out.alwaysDiscardsLateVideoFrames = YES;
    if (!in || ![session canAddInput:in]) return;
    [session addInput:in];
    if (![session canSetSessionPreset:AVCaptureSessionPreset640x480] || ![session canAddOutput:out]) return;
    session.sessionPreset = AVCaptureSessionPreset640x480;
    [session addOutput:out];
    [out setSampleBufferDelegate:self queue:videoQueue()];
    @synchronized([XTVideo class]) { if (active != self) return; }
    _camera = session;
    [session startRunning];
}
- (void)close
{
    for (AVCaptureVideoDataOutput *out in _camera.outputs) [out setSampleBufferDelegate:nil queue:NULL];
    [_camera stopRunning];
    _camera = nil;
    if (_transfer) {
        VTPixelTransferSessionInvalidate(_transfer);
        CFRelease(_transfer);
        _transfer=NULL;
    }
    if (_encoder) {
        VTCompressionSessionInvalidate(_encoder);
        CFRelease(_encoder);
        _encoder = NULL;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM, "Video closed generation=%u encoded=%u rendered=%u",_generation,_encoded,_rendered);
}
@end

static XTVideo *current(uint32_t g)
{
    @synchronized([XTVideo class]) { return g && active.generation == g ? active : nil; }
}
static dispatch_queue_t decoderQueue(void);
static void releaseDecoder(XTVideo *v);
// Admission and camera transitions are serialized, never the SDK call itself.
static uint64_t nextEpoch;
uint64_t desktop_video_epoch(uint32_t g)
{
    @synchronized([XTVideo class]) {
        return active.generation == g ? active.epoch : 0;
    }
}

void *desktop_video_begin_send(uint32_t g, uint64_t epoch)
{
    @synchronized([XTVideo class]) {
        if (!epoch || active.generation != g || active.epoch != epoch ||
            active.cameraState != DESKTOP_CAMERA_ON) return NULL;
        dispatch_group_enter(active.sending);
        return (__bridge_retained void *)active;
    }
}

void desktop_video_end_send(void *lease)
{
    XTVideo *v = (__bridge_transfer XTVideo *)lease;
    dispatch_group_leave(v.sending);
}

void desktop_video_stop(void)
{
    @autoreleasepool {
        XTVideo *v;
        @synchronized([XTVideo class]) { v=active; active=nil; }
        if (v) dispatch_async(decoderQueue(), ^{ releaseDecoder(v); });
        if (v) dispatch_group_notify(v.sending, videoQueue(), ^{ [v close]; });
    }
}
// Keep the decoder and the network session alive while capture changes.
desktop_camera_state_t desktop_video_camera(uint32_t g)
{
    return current(g).cameraState;
}

static void changeCamera(XTVideo *v, bool enabled)
{
    dispatch_group_notify(v.sending, videoQueue(), ^{
        if (current(v.generation) != v) return;
        if (enabled) [v open];
        if (!enabled || !v.camera.isRunning) [v close];
        @synchronized(v) {
            v.preview = nil;
            v.packet = nil;
            v.lastCapture = 0;
            v.needIDR = YES;
            v.cameraState = v.camera.isRunning ? DESKTOP_CAMERA_ON : DESKTOP_CAMERA_OFF;
        }
    });
}

bool desktop_video_set_camera(uint32_t g, bool enabled)
{
    XTVideo *v = current(g);
    if (!v || (enabled && !desktop_video_permission(true))) return false;
    @synchronized([XTVideo class]) {
        if (active != v || v.cameraState == DESKTOP_CAMERA_PENDING) return false;
        if ((v.cameraState == DESKTOP_CAMERA_ON) == enabled) return true;
        v.cameraState = DESKTOP_CAMERA_PENDING;
        v.epoch = ++nextEpoch;
    }
    @synchronized(v) {
        v.packet = nil;
        v.preview = nil;
    }
    changeCamera(v, enabled);
    return true;
}

static void startVideo(uint32_t g, bool capture, bool mjpeg)
{
    desktop_video_stop();
    if (!g) return;
    XTVideo *v = [XTVideo new]; v.generation=g; v.mjpeg=mjpeg; v.needIDR=YES; v.waitIDR=YES;
    v.sending = dispatch_group_create();
    @synchronized([XTVideo class]) {
        v.epoch = ++nextEpoch;
        active = v;
    }
    if (capture) changeCamera(v, true);
    else v.cameraState = DESKTOP_CAMERA_OFF;
}
void desktop_video_start(uint32_t g,bool capture) { startVideo(g,capture,false); }
void desktop_video_start_mjpeg(uint32_t g,bool capture) { startVideo(g,capture,true); }

static dispatch_queue_t decoderQueue(void)
{
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q=dispatch_queue_create("xiaotai.h264.decode",DISPATCH_QUEUE_SERIAL); });
    return q;
}

static void releaseDecoder(XTVideo *v)
{
    if (v.decoder) {
        VTDecompressionSessionInvalidate(v.decoder);
        CFRelease(v.decoder);
        v.decoder=NULL;
    }
    if (v.format) { CFRelease(v.format); v.format=NULL; }
    v.waitIDR=YES;
}

static void outputFrame(void *ctx,void *source,OSStatus status,VTDecodeInfoFlags flags,
                        CVImageBufferRef image,CMTime pts,CMTime duration)
{
    @autoreleasepool {
        XTVideo *v=(__bridge XTVideo *)ctx;
        if (status || !image) { v.waitIDR=YES; return; }
        if (CVPixelBufferLockBaseAddress(image,kCVPixelBufferLock_ReadOnly)) return;
        int pitch=(int)CVPixelBufferGetBytesPerRow(image);
        int h=(int)CVPixelBufferGetHeight(image), w=(int)CVPixelBufferGetWidth(image);
        NSData *copy=[NSData dataWithBytes:CVPixelBufferGetBaseAddress(image) length:(size_t)h*pitch];
        CVPixelBufferUnlockBaseAddress(image,kCVPixelBufferLock_ReadOnly);
        @synchronized(v) {
            v.pixels=copy; v.rw=w; v.rh=h; v.rpitch=pitch; v.receivedAt=SDL_GetTicks();
        }
    }
}

static bool openDecoder(XTVideo *v)
{
    if (!v.sps || !v.pps) return false;
    const uint8_t *sets[]={v.sps.bytes,v.pps.bytes};
    size_t sizes[]={v.sps.length,v.pps.length};
    CMVideoFormatDescriptionRef fmt=NULL;
    if (CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL,2,sets,sizes,4,&fmt)) return false;
    CMVideoDimensions d=CMVideoFormatDescriptionGetDimensions(fmt);
    if (d.width<=0 || d.height<=0 || d.width>1920 || d.height>1920) { CFRelease(fmt); return false; }
    VTDecompressionOutputCallbackRecord cb={outputFrame,(__bridge void *)v};
    NSDictionary *attrs=@{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA)};
    VTDecompressionSessionRef decoder=NULL;
    if (VTDecompressionSessionCreate(NULL,fmt,NULL,(__bridge CFDictionaryRef)attrs,&cb,&decoder)) {
        CFRelease(fmt);
        return false;
    }
    v.format=fmt; v.decoder=decoder;
    return true;
}

static size_t prefix(const uint8_t *p,size_t n)
{
    if (n<3 || p[0] || p[1]) return 0;
    if (p[2]==1) return 3;
    return n>=4 && !p[2] && p[3]==1 ? 4 : 0;
}

// Each SDK video packet carries one access unit. Retain SPS/PPS across
// packets. Never skip a reference picture and then decode its dependents.
static void decodeAccessUnit(XTVideo *v,NSData *data)
{
    const uint8_t *p=data.bytes;
    size_t n=data.length;
    BOOL annex=prefix(p,n)!=0, idr=NO;
    NSMutableData *avcc=[NSMutableData data];
    while (n) {
        size_t skip=prefix(p,n), len=0;
        if (annex) {
            if (!skip) { v.waitIDR=YES; return; }
            p+=skip; n-=skip;
            while (len<n && !prefix(p+len,n-len)) ++len;
        } else {
            if (n<4) { v.waitIDR=YES; return; }
            uint32_t size; memcpy(&size,p,4);
            len=CFSwapInt32BigToHost(size);
            p+=4; n-=4;
        }
        if (!len || len>n) { v.waitIDR=YES; return; }
        int kind=p[0]&31;
        if (kind==7 || kind==8) {
            NSData *set=[NSData dataWithBytes:p length:len];
            if (![set isEqualToData:kind==7?v.sps:v.pps]) {
                releaseDecoder(v);
                if (kind==7) v.sps=set; else v.pps=set;
            }
        } else if (kind==1 || kind==5) {
            idr |= kind==5;
            uint32_t be=CFSwapInt32HostToBig((uint32_t)len);
            [avcc appendBytes:&be length:4];
            [avcc appendBytes:p length:len];
        }
        p+=len; n-=len;
    }
    if (!avcc.length || (!idr && (v.waitIDR || !v.decoder))) return;
    if (!v.decoder && !openDecoder(v)) return;
    CMBlockBufferRef block=NULL;
    CMSampleBufferRef sample=NULL;
    size_t size=avcc.length;
    OSStatus err=CMBlockBufferCreateWithMemoryBlock(NULL,NULL,size,NULL,NULL,0,size,0,&block);
    if (!err) err=CMBlockBufferReplaceDataBytes(avcc.bytes,block,0,size);
    if (!err) err=CMSampleBufferCreateReady(NULL,block,v.format,1,0,NULL,1,&size,&sample);
    if (!err) {
        if (idr) v.waitIDR=NO;
        err=VTDecompressionSessionDecodeFrame(v.decoder,sample,0,NULL,NULL);
    }
    if (err) { releaseDecoder(v); }
    if (sample) CFRelease(sample);
    if (block) CFRelease(block);
}

void desktop_video_receive(uint32_t g,const void *data,size_t length)
{
    @autoreleasepool {
        XTVideo *v=current(g);
        if (!v || !data || length<4 || length>DESKTOP_VIDEO_MAX) return;
        @synchronized(v) {
            if (v.queued>=6) { v.gap=YES; return; }
            BOOL gap=v.gap; v.gap=NO; ++v.queued;
            NSData *copy=[NSData dataWithBytes:data length:length];
            dispatch_async(decoderQueue(), ^{
                @autoreleasepool {
                    if (current(g)==v) {
                        if (gap) v.waitIDR=YES;
                        if (v.mjpeg) decodeJPEG(v,copy);
                        else decodeAccessUnit(v,copy);
                    }
                    @synchronized(v) { --v.queued; }
                }
            });
        }
    }
}

bool desktop_video_needs_key(uint32_t g)
{
    @autoreleasepool {
        XTVideo *v=current(g);
        return v && (v.waitIDR || SDL_GetTicks()-v.receivedAt>1500);
    }
}
size_t desktop_video_take(uint32_t g, void *out, bool *key, bool lost)
{
    @autoreleasepool {
        XTVideo *v=current(g);
        if (!v) return 0;
        @synchronized(v) {
            if (lost || (v.packet && SDL_GetTicks()-v.encodedAt>300)) { v.needIDR=YES; v.packet=nil; }
            if (v.cameraState != DESKTOP_CAMERA_ON || !v.packet) return 0;
            size_t n=v.packet.length;
            memcpy(out,v.packet.bytes,n); *key=v.key; v.packet=nil;
            return n;
        }
    }
}

// Textures are owned by the SDL main thread, including teardown.
static SDL_Texture *remote, *local;
static uint32_t displayed;
static uint64_t remoteTime, localTime;
void desktop_video_clear(void)
{
    if (remote) SDL_DestroyTexture(remote);
    if (local) SDL_DestroyTexture(local);
    remote=local=NULL; displayed=0;
}
static bool paint(SDL_Renderer *r, SDL_Texture **tex, NSData *pixels, int w, int h, int pitch,
                  float scale,float x,float y,float width,float height,unsigned angle)
{
    if (pixels) {
        if (*tex && ((*tex)->w!=w || (*tex)->h!=h)) { SDL_DestroyTexture(*tex); *tex=NULL; }
        if (!*tex) *tex=SDL_CreateTexture(r,SDL_PIXELFORMAT_BGRA32,SDL_TEXTUREACCESS_STREAMING,w,h);
        if (!*tex || !SDL_UpdateTexture(*tex,NULL,pixels.bytes,pitch)) return false;
    }
    if (!*tex) return false;
    w=(*tex)->w; h=(*tex)->h;
    // Like P4, rotate the WeChat downlink clockwise locally. Keep the
    // camera preview native and center the rotated bounds without cropping.
    float fit=angle % 180 ? SDL_min(width/h,height/w) : SDL_min(width/w,height/h);
    SDL_FRect box={(x+(width-w*fit)/2)*scale,(y+(height-h*fit)/2)*scale,w*fit*scale,h*fit*scale};
    if (angle) return SDL_RenderTextureRotated(r,*tex,NULL,&box,angle,NULL,SDL_FLIP_NONE);
    return SDL_RenderTexture(r,*tex,NULL,&box);
}
void desktop_video_draw(SDL_Renderer *renderer,float scale,uint32_t g,unsigned angle)
{
    @autoreleasepool {
        XTVideo *v=current(g);
        if (!v || displayed!=g) desktop_video_clear();
        if (!v) return;
        displayed=g;
        NSData *pixels,*preview; int w,h,stride,rw,rh,rpitch;
        @synchronized(v) {
            pixels=v.pixels; v.pixels=nil; rw=v.rw; rh=v.rh; rpitch=v.rpitch; preview=v.preview; v.preview=nil;
            w=v.width; h=v.height; stride=v.pitch;
            if (pixels) remoteTime=v.receivedAt;
            if (preview) localTime=SDL_GetTicks();
        }
        if (SDL_GetTicks()-remoteTime<1500 && paint(renderer,&remote,pixels,rw,rh,rpitch,scale,0,30,320,129,v.mjpeg ? angle : 90)
            && pixels) {
            v.rendered += 1;
            if (v.rendered==1) SDL_LogInfo(SDL_LOG_CATEGORY_CUSTOM, "Video first remote %s rendered %dx%d",v.mjpeg?"MJPEG":"H264",rw,rh);
        }
        if (v.cameraState != DESKTOP_CAMERA_ON) {
            if (local) SDL_DestroyTexture(local);
            local = NULL;
        } else if (SDL_GetTicks()-localTime<1500) {
            paint(renderer,&local,preview,w,h,stride,scale,250,v.mjpeg ? 96 : 32,68,51,0);
        }
    }
}

// Explicit local probe only. Stream Annex B to a decoder, never to a contact.
int desktop_video_probe(void)
{
    @autoreleasepool {
        desktop_video_permission(true);
        for (int i=0; i<150 && !desktop_video_permission(false); ++i)
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
        if (!desktop_video_permission(false)) return 2;
        desktop_video_start(1,true);
        uint8_t data[DESKTOP_VIDEO_MAX]; bool key=false; int count=0;
        for (int i=0; i<400 && count<16; ++i) {
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
            size_t n=desktop_video_take(1,data,&key,false);
            if (n) { if (!count && !key) break; fwrite(data,1,n,stdout); ++count; }
        }
        desktop_video_stop();
        dispatch_sync(videoQueue(), ^{});
        return count==16 ? 0 : 1;
    }
}
