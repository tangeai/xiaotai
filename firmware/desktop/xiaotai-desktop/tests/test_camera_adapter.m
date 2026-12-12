// Only the RTC replay executable uses synthetic capture. Exercise the real
// queue, admission and shutdown paths without opening a physical camera.
#include "../../../../platforms/desktop/src/desktop_video.m"

void test_camera_live(uint32_t generation)
{
    XTVideo *v = current(generation);
    v.cameraState = DESKTOP_CAMERA_ON;
}
