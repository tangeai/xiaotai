#import <AVFoundation/AVFoundation.h>

#include "desktop_devices.h"

desktop_device_status_t desktop_microphone_permission(bool request)
{
    switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
    case AVAuthorizationStatusAuthorized:
        return DESKTOP_DEVICE_DETECTED;
    case AVAuthorizationStatusNotDetermined:
        if (request) {
            [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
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
