// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_ai_wire.h"

#ifdef __cplusplus
#include <type_traits>
#define CHECK static_assert
#define SIGNATURE(fn, type) static_assert(std::is_same<decltype(&fn), type>::value, #fn)
#else
#define CHECK _Static_assert
#define SIGNATURE(fn, type) _Static_assert(_Generic(&(fn), type: 1, default: 0), #fn)
#endif

typedef xiaotai_cloud_ai_sound Sound;
typedef xiaotai_cloud_ai_message Message;
typedef xiaotai_cloud_ai_packet Packet;
typedef xiaotai_cloud_ai_sound_status (*Args)(const Message *, Sound *);
typedef xiaotai_err_t (*Reply)(const Message *, int32_t, const char *, const char *, const Sound *, Packet *);
typedef xiaotai_err_t (*LegacyReply)(const Message *, bool, int32_t, const char *, const char *,
                                     xiaotai_cloud_ai_channel, const char *, const char *, Packet *);
SIGNATURE(xiaotai_cloud_ai_sound_args, Args);
SIGNATURE(xiaotai_cloud_ai_sound_reply, Reply);
SIGNATURE(xiaotai_cloud_ai_tool_reply, LegacyReply);

CHECK(XIAOTAI_CLOUD_AI_SOUND_NONE == 0 && XIAOTAI_CLOUD_AI_SOUND_VALID != 0, "zero is not a command");
CHECK(offsetof(Sound, has_volume) == 0 && offsetof(Sound, volume) == 1, "volume presence and value");
CHECK(offsetof(Sound, has_muted) == 2 && offsetof(Sound, muted) == 3 && sizeof(Sound) == 4, "mute layout");
CHECK(offsetof(xiaotai_cloud_ai_method, raw_params_size) + sizeof(size_t) == sizeof(xiaotai_cloud_ai_method),
      "sound arguments stay outside the existing method layout");

#ifdef __cplusplus
static_assert(!Sound{}.has_volume && !Sound{}.has_muted, "empty state");
constexpr Sound silent = {true, 0, true, false};
static_assert(silent.has_volume && !silent.volume && silent.has_muted && !silent.muted, "explicit zero and false");
#else
void check_sound_initializers(void)
{
    Sound absent = {0};
    Sound silent = {.has_volume = true, .volume = 0, .has_muted = true, .muted = false};
    (void)absent;
    (void)silent;
}
#endif
