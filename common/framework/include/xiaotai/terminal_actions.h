// SPDX-License-Identifier: MIT
#pragma once
/* Public action catalog. Both the typed view API and the framework
 * registrations consume this list, in the same order. Last field reserves
 * admission for time-sensitive transitions when ordinary slots are full. */
#define XT_FOR_EACH_ACTION(XT_ACTION) \
    XT_ACTION(AI_START, "terminal.ai.start", 0) \
    XT_ACTION(AI_INTERRUPT, "terminal.ai.interrupt", 0) \
    XT_ACTION(ACCEPT, "terminal.accept", 1) \
    XT_ACTION(REJECT, "terminal.reject", 1) \
    XT_ACTION(HANGUP, "terminal.hangup", 1) \
    XT_ACTION(CONTACTS_REFRESH, "terminal.contacts.refresh", 0) \
    XT_ACTION(CALL, "terminal.call", 0) \
    XT_ACTION(WXCALL, "terminal.wxcall", 0) \
    XT_ACTION(ROOM_CREATE, "terminal.room.create", 0) \
    XT_ACTION(ROOM_JOIN, "terminal.room.join", 0) \
    XT_ACTION(ROOM_LEAVE, "terminal.room.leave", 0) \
    XT_ACTION(PTT_START, "terminal.ptt.start", 0) \
    XT_ACTION(PTT_STOP, "terminal.ptt.stop", 1) \
    XT_ACTION(VOLUME, "terminal.volume", 0) \
    XT_ACTION(BRIGHTNESS, "terminal.brightness", 0) \
    XT_ACTION(RECONNECT, "terminal.reconnect", 0) \
    XT_ACTION(EXPRESSION_SELECT, "terminal.expression.select", 0) \
    XT_ACTION(MICROPHONE_MUTE, "terminal.microphone.mute", 0) \
    XT_ACTION(CAMERA_MUTE, "terminal.camera.mute", 0) \
    XT_ACTION(AI_VISION, "terminal.ai.vision", 0) \
    XT_ACTION(ROOM_SWITCH, "terminal.room.switch", 0) \
    XT_ACTION(ROOM_REFRESH, "terminal.room.refresh", 0) \
    XT_ACTION(VISION, "terminal.vision", 0) \
    XT_ACTION(VISION_LEAVE, "terminal.vision.leave", 1) \
    XT_ACTION(ALARM_ARM, "terminal.alarm.arm", 0) \
    XT_ACTION(ALARM_DISARM, "terminal.alarm.disarm", 1) \
    XT_ACTION(SOUND, "terminal.sound", 0) \
    XT_ACTION(COOLDOWN, "terminal.cooldown", 0) \
    XT_ACTION(SPEECH, "terminal.speech", 0) \
    XT_ACTION(REPLAY, "terminal.replay", 0) \
    XT_ACTION(STOP_SPEECH, "terminal.stop.speech", 1) \
    XT_ACTION(RECOGNITION_PAGE, "terminal.recognition.page", 0) \
    XT_ACTION(RECOGNITION_REFRESH, "terminal.recognition.refresh", 0) \
    XT_ACTION(WAKEWORD, "terminal.wakeword", 0) \
    XT_ACTION(ROOM_PAGE, "terminal.room.page", 1) \
    XT_ACTION(WIFI_SCAN, "terminal.wifi.scan", 0) \
    XT_ACTION(WIFI_CONNECT, "terminal.wifi.connect", 0) \
    XT_ACTION(WIFI_SAVED, "terminal.wifi.saved", 0) \
    XT_ACTION(WIFI_FORGET, "terminal.wifi.forget", 0) \
    XT_ACTION(BIND_CONFIRM, "terminal.bind.confirm", 1) \
    XT_ACTION(BIND_DECLINE, "terminal.bind.decline", 1)
