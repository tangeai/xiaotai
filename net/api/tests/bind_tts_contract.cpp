// SPDX-License-Identifier: MIT
#include <type_traits>
#define CHECK static_assert
#define CHECK_TYPE(expr, type) static_assert(std::is_same_v<decltype(expr), type>, #expr)
#include "bind_tts_contract.h"

// A declaration with C++ linkage conflicts with this redeclaration.
extern "C" xiaotai_err_t xiaotai_cloud_service_bind_fetch_tts(
    xiaotai_cloud_service_session *, const char *, uint32_t, xiaotai_cloud_service_bind_pcm *);

int main() { return 0; }
