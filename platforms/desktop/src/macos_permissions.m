#import <AVFoundation/AVFoundation.h>

#include "desktop_devices.h"

static desktop_device_status_t capture_permission(AVMediaType media, bool request)
{
    switch ([AVCaptureDevice authorizationStatusForMediaType:media]) {
    case AVAuthorizationStatusAuthorized:
        return DESKTOP_DEVICE_DETECTED;
    case AVAuthorizationStatusNotDetermined:
        if (request) {
            [AVCaptureDevice requestAccessForMediaType:media completionHandler:^(BOOL granted) {
                SDL_Event event = {.type = SDL_EVENT_USER};
                SDL_PushEvent(&event);
                (void)granted;
            }];
        }
        return DESKTOP_DEVICE_PENDING;
    case AVAuthorizationStatusDenied:
    case AVAuthorizationStatusRestricted:
        return DESKTOP_DEVICE_DENIED;
    }
    return DESKTOP_DEVICE_FAILED;
}

desktop_device_status_t desktop_microphone_permission(bool request)
{
    return capture_permission(AVMediaTypeAudio, request);
}

desktop_device_status_t desktop_camera_permission(bool request)
{
    return capture_permission(AVMediaTypeVideo, request);
}
