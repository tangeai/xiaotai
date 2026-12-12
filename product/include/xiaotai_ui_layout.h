#pragma once

/* Shared logical geometry. XYW supplies a label origin and width, XYWH
 * supplies both the LVGL rectangle and the corresponding touch target.
 * ESP display scaling happens after expansion, exactly once. */

#define XT_HOME_STATE_XYW 45, 150, 230
#define XT_CONTACT_PREVIOUS_XYWH 34, 180, 82, 36
#define XT_CONTACT_NEXT_XYWH 204, 180, 82, 36
#define XT_CONTACT_NAME_XYW 35, 55, 250
#define XT_CONTACT_SOURCE_XYW 55, 88, 210
#define XT_QR_CONTACTS_XYWH 90, 205, 140, 28
#define XT_CALL_ACCEPT_XYWH 35, 164, 110, 50
#define XT_CALL_REJECT_XYWH 175, 164, 110, 50
#define XT_CALL_RESULT_XYW 40, 88, 240
#define XT_CALL_RETURN_XYW 95, 132, 130
#define XT_RESET_CANCEL_XYWH 38, 174, 108, 42
#define XT_RESET_CONFIRM_XYWH 174, 174, 108, 42
#define XT_ROOM_OPEN_XYWH 8, 132, 148, 40
#define XT_ROOM_PRIVATE_XYWH 164, 132, 148, 40
#define XT_ROOM_JOIN_XYWH 8, 184, 304, 48
#define XT_ROOM_EXIT_XYWH 8, 194, 148, 44
#define XT_ROOM_PTT_XYWH 164, 194, 148, 44
#define XT_ROOM_CANCEL_XYWH 8, 184, 148, 48
#define XT_ROOM_CONFIRM_XYWH 164, 184, 148, 48
#define XT_NET_INFO_XYW 18, 42, 284
#define XT_EMOJI_APPLY_XYWH 89, 174, 142, 44
#define XT_BIND_STEP_XYW(i) 8, 44 + (i) * 24, 304
#define XT_DIAG_TAB_XYWH(col,y) 14 + 101 * (col), (y), 90, 32
#define XT_VOICE_ONLY_XYWH 50, 125, 220, 48
#define XT_VOICE_XYWH 18, 125, 132, 48
#define XT_VIDEO_XYWH 170, 125, 132, 48
#define XT_NETWORK_DETAILS "设备ID  %s\nSSID  %s\nMAC   %s\nIP    %s\n信号  %s\n服务  %s / MQTT %s"
