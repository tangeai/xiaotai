#include "xiaotai_log.h"
// The SDL camera supplies RGB frames, OpenH264 serves WeChat and H5, and
// TurboJPEG serves native device calls. Each call owns its codec state.
#include "desktop_video.h"
#include <turbojpeg.h>
#include <wels/codec_api.h>

#include <fcntl.h>
#include <io.h>
#include <cstdio>
#include <new>
#include <mutex>
#include <vector>

namespace {
constexpr int width = 640;
constexpr int height = 480;
constexpr int fps = 15;
constexpr Uint64 stale_ms = 1500;

std::mutex video_lock;
struct VideoSession {
    uint32_t generation = 0;
    uint64_t epoch = 0;
    bool mjpeg = false;
    bool wants_camera = false;
    bool changing_camera = false;
#ifdef XIAOTAI_VIDEO_REPLAY
    bool synthetic_camera = false;
#endif
    bool force_key = true;
    bool waiting_for_key = true;
    unsigned sends = 0;
    SDL_Camera *camera = nullptr;
    ISVCEncoder *encoder = nullptr;
    ISVCDecoder *decoder = nullptr;
    tjhandle jpeg_encoder = nullptr;
    tjhandle jpeg_decoder = nullptr;
    Uint64 last_capture = 0;
    Uint64 last_remote = 0;
    SDL_Surface *remote = nullptr;
    SDL_Surface *preview = nullptr;
};
VideoSession session;
uint64_t next_epoch;
SDL_Texture *remote_texture, *preview_texture;
uint32_t displayed_generation;
Uint64 displayed_remote, displayed_preview;

void drop_surface(SDL_Surface *&surface)
{
    if (surface) SDL_DestroySurface(surface);
    surface = nullptr;
}

void close_camera()
{
    if (session.camera) SDL_CloseCamera(session.camera);
    session.camera = nullptr;
    drop_surface(session.preview);
    if (session.encoder) WelsDestroySVCEncoder(session.encoder);
    session.encoder = nullptr;
    if (session.jpeg_encoder) tjDestroy(session.jpeg_encoder);
    session.jpeg_encoder = nullptr;
    session.force_key = true;
#ifdef XIAOTAI_VIDEO_REPLAY
    session.synthetic_camera = false;
#endif
}

void sync_camera()
{
    if (!session.changing_camera || session.sends) return;
    session.changing_camera = false;
    if (!session.wants_camera) {
        close_camera();
        return;
    }
    close_camera();
    int count = 0;
    SDL_CameraID *cameras = SDL_GetCameras(&count);
    if (cameras && count > 0) {
        const SDL_CameraSpec desired{ SDL_PIXELFORMAT_RGB24, SDL_COLORSPACE_SRGB, width, height, fps, 1 };
        session.camera = SDL_OpenCamera(cameras[0], &desired);
    }
    SDL_free(cameras);
    if (!session.camera) xiaotai_log(LOG_FAILURE, XT_MEDIA, "camera open failed");
}

desktop_camera_state_t camera_state()
{
    if (session.changing_camera) return DESKTOP_CAMERA_PENDING;
#ifdef XIAOTAI_VIDEO_REPLAY
    if (session.synthetic_camera) return DESKTOP_CAMERA_ON;
#endif
    if (!session.camera) return DESKTOP_CAMERA_OFF;
    switch (SDL_GetCameraPermissionState(session.camera)) {
    case SDL_CAMERA_PERMISSION_STATE_APPROVED: return DESKTOP_CAMERA_ON;
    case SDL_CAMERA_PERMISSION_STATE_PENDING: return DESKTOP_CAMERA_PENDING;
    default: return DESKTOP_CAMERA_OFF;
    }
}

bool init_encoder()
{
    if (session.encoder) return true;
    if (WelsCreateSVCEncoder(&session.encoder) != 0) return false;
    SEncParamBase config{};
    config.iUsageType = CAMERA_VIDEO_REAL_TIME;
    config.iPicWidth = width;
    config.iPicHeight = height;
    config.iTargetBitrate = 500000;
    config.iRCMode = RC_BITRATE_MODE;
    config.fMaxFrameRate = fps;
    if (session.encoder->Initialize(&config) == 0) return true;
    WelsDestroySVCEncoder(session.encoder);
    session.encoder = nullptr;
    return false;
}

size_t encode_h264(SDL_Surface *rgb, void *dest, bool *key)
{
    if (!init_encoder()) return 0;
    std::vector<uint8_t> yuv(width * height * 3 / 2);
    if (!SDL_ConvertPixels(width, height, SDL_PIXELFORMAT_RGB24, rgb->pixels, rgb->pitch,
                           SDL_PIXELFORMAT_IYUV, yuv.data(), width))
        return 0;
    SSourcePicture picture{};
    picture.iColorFormat = videoFormatI420;
    picture.iPicWidth = width;
    picture.iPicHeight = height;
    picture.iStride[0] = width;
    picture.iStride[1] = picture.iStride[2] = width / 2;
    picture.pData[0] = yuv.data();
    picture.pData[1] = picture.pData[0] + width * height;
    picture.pData[2] = picture.pData[1] + width * height / 4;
    picture.uiTimeStamp = session.last_capture;
    if (session.force_key) session.encoder->ForceIntraFrame(true);
    SFrameBSInfo frame{};
    if (session.encoder->EncodeFrame(&picture, &frame) != 0) return 0;
    const bool idr = frame.eFrameType == videoFrameTypeIDR;
    if (session.force_key && !idr) return 0;
    size_t used = 0;
    auto *out = static_cast<uint8_t *>(dest);
    for (int i = 0; i < frame.iLayerNum; ++i) {
        const SLayerBSInfo &layer = frame.sLayerInfo[i];
        size_t length = 0;
        for (int n = 0; n < layer.iNalCount; ++n)
            length += static_cast<size_t>(layer.pNalLengthInByte[n]);
        if (length > DESKTOP_VIDEO_MAX - used) {
            session.force_key = true;
            return 0;
        }
        SDL_memcpy(out + used, layer.pBsBuf, length);
        used += length;
    }
    if (used) {
        session.force_key = false;
        *key = idr;
    }
    return used;
}

size_t encode_jpeg(SDL_Surface *rgb, void *out, bool *key)
{
    if (!session.jpeg_encoder) session.jpeg_encoder = tjInitCompress();
    if (!session.jpeg_encoder) return 0;
    auto *data = static_cast<unsigned char *>(out);
    unsigned long length = DESKTOP_VIDEO_MAX;
    const int result = tjCompress2(session.jpeg_encoder, static_cast<uint8_t *>(rgb->pixels),
        width, rgb->pitch, height, TJPF_RGB, &data, &length, TJSAMP_420, 65, TJFLAG_NOREALLOC);
    *key = result == 0;
    return result == 0 ? length : 0;
}

bool valid_dimensions(int w, int h)
{
    return w > 0 && h > 0 && w <= 1920 && h <= 1920;
}

SDL_Surface *decode_jpeg(const void *data, size_t length)
{
    if (!session.jpeg_decoder) session.jpeg_decoder = tjInitDecompress();
    if (!session.jpeg_decoder) return nullptr;
    int w, h, sampling, color;
    auto *bytes = static_cast<const uint8_t *>(data);
    if (tjDecompressHeader3(session.jpeg_decoder, bytes, length, &w, &h, &sampling, &color) != 0 ||
        !valid_dimensions(w, h)) return nullptr;
    SDL_Surface *rgb = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGB24);
    if (rgb && tjDecompress2(session.jpeg_decoder, bytes, length, static_cast<uint8_t *>(rgb->pixels),
                            w, rgb->pitch, h, TJPF_RGB, 0) != 0) drop_surface(rgb);
    return rgb;
}

SDL_Surface *decode_h264(const void *data, size_t length)
{
    if (!session.decoder) {
        if (WelsCreateDecoder(&session.decoder) != 0) return nullptr;
        SDecodingParam params{};
        params.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
        params.eEcActiveIdc = ERROR_CON_DISABLE;
        if (session.decoder->Initialize(&params) != 0) {
            WelsDestroyDecoder(session.decoder);
            session.decoder = nullptr;
            return nullptr;
        }
    }
    uint8_t *planes[3]{};
    SBufferInfo info{};
    if (session.decoder->DecodeFrameNoDelay(static_cast<const uint8_t *>(data),
        static_cast<int>(length), planes, &info) != dsErrorFree || info.iBufferStatus != 1)
        return nullptr;
    const auto &layout = info.UsrData.sSystemBuffer;
    int w = layout.iWidth, h = layout.iHeight;
    if (!valid_dimensions(w, h) || !planes[0] || !planes[1] || !planes[2] || (w % 2) || (h % 2))
        return nullptr;
    std::vector<uint8_t> packed(static_cast<size_t>(w) * h * 3 / 2);
    size_t offset = 0;
    for (int plane = 0; plane < 3; ++plane) {
        int stride = layout.iStride[plane ? 1 : 0];
        int row_size = plane ? w / 2 : w;
        if (stride < row_size) return nullptr;
        for (int row = 0; row < (plane ? h / 2 : h); ++row) {
            SDL_memcpy(packed.data() + offset, planes[plane] + row * stride, row_size);
            offset += row_size;
        }
    }
    SDL_Surface *rgb = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGB24);
    if (rgb && !SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_IYUV, packed.data(), w,
        SDL_PIXELFORMAT_RGB24, rgb->pixels, rgb->pitch)) drop_surface(rgb);
    return rgb;
}

void stop_locked()
{
    close_camera();
    if (session.decoder) WelsDestroyDecoder(session.decoder);
    if (session.jpeg_decoder) tjDestroy(session.jpeg_decoder);
    drop_surface(session.remote);
    session = VideoSession{};
}

void start(uint32_t generation, bool capture, bool mjpeg)
{
    std::lock_guard guard(video_lock);
    stop_locked();
    if (!generation) return;
    session.generation = generation;
    session.epoch = ++next_epoch;
    session.mjpeg = mjpeg;
    session.wants_camera = session.changing_camera = capture;
}

bool paint(SDL_Renderer *renderer, SDL_Texture *&texture, SDL_Surface *&surface,
           float scale, float x, float y, float w, float h, unsigned angle)
{
    if (surface) {
        if (texture && (texture->w != surface->w || texture->h != surface->h)) {
            SDL_DestroyTexture(texture);
            texture = nullptr;
        }
        if (!texture) texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24,
            SDL_TEXTUREACCESS_STREAMING, surface->w, surface->h);
        bool updated = texture && SDL_UpdateTexture(texture, nullptr, surface->pixels, surface->pitch);
        drop_surface(surface);
        if (!updated) return false;
    }
    if (!texture) return false;
    float sw = texture->w, sh = texture->h;
    float fit = angle % 180 ? SDL_min(w / sh, h / sw) : SDL_min(w / sw, h / sh);
    SDL_FRect bounds{(x+(w-sw*fit)/2)*scale, (y+(h-sh*fit)/2)*scale, sw*fit*scale, sh*fit*scale};
    return SDL_RenderTextureRotated(renderer, texture, nullptr, &bounds, angle, nullptr, SDL_FLIP_NONE);
}
} // namespace

bool desktop_video_permission(bool request)
{
    (void)request;
    int count = 0;
    SDL_free(SDL_GetCameras(&count));
    return count > 0;
}

void desktop_video_start(uint32_t generation, bool capture) { start(generation, capture, false); }
void desktop_video_start_mjpeg(uint32_t generation, bool capture) { start(generation, capture, true); }
void desktop_video_stop() { std::lock_guard guard(video_lock); stop_locked(); }

desktop_camera_state_t desktop_video_camera(uint32_t generation)
{
    std::lock_guard guard(video_lock);
    // The call page can appear before the media generation is created.
    if (!generation || session.generation != generation) return DESKTOP_CAMERA_PENDING;
    return camera_state();
}

bool desktop_video_set_camera(uint32_t generation, bool enabled)
{
    std::lock_guard guard(video_lock);
    if (!generation || session.generation != generation || session.changing_camera) return false;
    if (enabled && camera_state() == DESKTOP_CAMERA_ON) return true;
    if (!enabled && !session.camera && camera_state() == DESKTOP_CAMERA_OFF) return true;
    session.wants_camera = enabled;
    session.changing_camera = true;
    session.epoch = ++next_epoch;
    sync_camera();
    return true;
}

uint64_t desktop_video_epoch(uint32_t generation)
{
    std::lock_guard guard(video_lock);
    return generation && session.generation == generation ? session.epoch : 0;
}

void *desktop_video_begin_send(uint32_t generation, uint64_t epoch)
{
    std::lock_guard guard(video_lock);
    if (!epoch || session.generation != generation || session.epoch != epoch ||
        camera_state() != DESKTOP_CAMERA_ON) return nullptr;
    auto *lease = new (std::nothrow) uint32_t(generation);
    if (lease) ++session.sends;
    return lease;
}

void desktop_video_end_send(void *lease)
{
    auto *generation = static_cast<uint32_t *>(lease);
    if (!generation) return;
    std::lock_guard guard(video_lock);
    if (session.generation == *generation && session.sends) {
        --session.sends;
        sync_camera();
    }
    delete generation;
}

size_t desktop_video_take(uint32_t generation, void *out, bool *key, bool lost)
{
    std::lock_guard guard(video_lock);
    if (!generation || session.generation != generation) return 0;
    if (lost) session.force_key = true;
    if (!out || !key) return 0;
    sync_camera();
    if (session.changing_camera || !session.camera) return 0;
    Uint64 now = SDL_GetTicks();
    if (now - session.last_capture < 1000 / fps) return 0;
    SDL_Surface *frame = SDL_AcquireCameraFrame(session.camera, nullptr);
    if (!frame) return 0;
    SDL_Surface *rgb = SDL_ConvertSurface(frame, SDL_PIXELFORMAT_RGB24);
    SDL_ReleaseCameraFrame(session.camera, frame);
    if (!rgb) return 0;
    if (rgb->w != width || rgb->h != height) {
        SDL_Surface *scaled = SDL_ScaleSurface(rgb, width, height, SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(rgb);
        rgb = scaled;
    }
    if (!rgb) return 0;
    session.last_capture = now;
    drop_surface(session.preview);
    session.preview = rgb;
    return session.mjpeg ? encode_jpeg(rgb, out, key) : encode_h264(rgb, out, key);
}

void desktop_video_receive(uint32_t generation, const void *data, size_t length)
{
    std::lock_guard guard(video_lock);
    if (!generation || session.generation != generation || !data || length < 4 || length > DESKTOP_VIDEO_MAX) return;
    SDL_Surface *frame = session.mjpeg ? decode_jpeg(data, length) : decode_h264(data, length);
    if (!frame) return;
    drop_surface(session.remote);
    session.remote = frame;
    session.last_remote = SDL_GetTicks();
    session.waiting_for_key = false;
}

bool desktop_video_needs_key(uint32_t generation)
{
    std::lock_guard guard(video_lock);
    return generation && session.generation == generation &&
        (session.waiting_for_key || SDL_GetTicks() - session.last_remote > stale_ms);
}

void desktop_video_clear()
{
    if (remote_texture) SDL_DestroyTexture(remote_texture);
    if (preview_texture) SDL_DestroyTexture(preview_texture);
    remote_texture = preview_texture = nullptr;
    displayed_generation = 0;
    displayed_remote = displayed_preview = 0;
}

void desktop_video_draw(SDL_Renderer *renderer, float scale, uint32_t generation, unsigned angle)
{
    std::lock_guard guard(video_lock);
    if (displayed_generation != generation || session.generation != generation)
        desktop_video_clear();
    if (!generation || session.generation != generation) return;
    displayed_generation = generation;
    Uint64 now = SDL_GetTicks();
    if (session.remote) displayed_remote = session.last_remote;
    if (session.preview) displayed_preview = session.last_capture;
    if (displayed_remote && now - displayed_remote < stale_ms)
        paint(renderer, remote_texture, session.remote, scale, 0, 30, 320, 129, session.mjpeg ? angle : 90);
    if (camera_state() == DESKTOP_CAMERA_ON && displayed_preview && now - displayed_preview < stale_ms) {
        paint(renderer, preview_texture, session.preview, scale, 250, session.mjpeg ? 96 : 32, 68, 51, 0);
    } else {
        if (preview_texture) SDL_DestroyTexture(preview_texture);
        preview_texture = nullptr;
        displayed_preview = 0;
    }
}

int desktop_video_probe()
{
    if (!SDL_Init(SDL_INIT_CAMERA)) return 2;
    _setmode(_fileno(stdout), _O_BINARY);
    desktop_video_start(1, true);
    std::vector<uint8_t> packet(DESKTOP_VIDEO_MAX);
    unsigned count = 0;
    const Uint64 stop = SDL_GetTicks() + 8000;
    while (count < 16 && SDL_GetTicks() < stop) {
        bool key = false;
        size_t bytes = desktop_video_take(1, packet.data(), &key, false);
        if (bytes && (count || key)) {
            if (std::fwrite(packet.data(), 1, bytes, stdout) != bytes) break;
            ++count;
        }
        SDL_Delay(10);
    }
    desktop_video_stop();
    SDL_Quit();
    return count == 16 ? 0 : 1;
}
