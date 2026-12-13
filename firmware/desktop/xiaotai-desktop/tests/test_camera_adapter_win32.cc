#undef NDEBUG
#define XIAOTAI_VIDEO_REPLAY
#include "../../../../platforms/desktop/src/desktop_video_win32.cc"

extern "C" void test_camera_live(uint32_t generation)
{
    std::lock_guard guard(video_lock);
    if (session.generation == generation) session.synthetic_camera = true;
}

#include <cassert>
extern "C" void test_video_codecs(void)
{
    SDL_Surface *source = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGB24);
    assert(source);
    assert(SDL_FillSurfaceRect(source, nullptr, SDL_MapSurfaceRGB(source, 225, 30, 15)));
    std::vector<uint8_t> packet(DESKTOP_VIDEO_MAX);
    for (bool jpeg : {false, true}) {
        start(1, false, jpeg);
        bool key = false;
        const size_t bytes = jpeg ? encode_jpeg(source, packet.data(), &key) :
            encode_h264(source, packet.data(), &key);
        assert(bytes > 4 && key && desktop_video_needs_key(1));
        desktop_video_receive(2, packet.data(), bytes);
        assert(!session.remote);
        desktop_video_receive(1, packet.data(), bytes);
        assert(session.remote && !desktop_video_needs_key(1));
        assert(session.remote->w == width && session.remote->h == height);
        Uint8 r, g, b, a;
        assert(SDL_ReadSurfacePixel(session.remote, width / 2, height / 2, &r, &g, &b, &a));
        assert(r > 190 && g < 65 && b < 55);
        desktop_video_stop();
        assert(!session.remote);
    }
    SDL_DestroySurface(source);
}
