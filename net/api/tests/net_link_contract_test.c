// SPDX-License-Identifier: MIT
#include "xiaotai/net_link.h"
#include "xiaotai/net_link.h"

typedef xiaotai_err_t (*query_fn)(xiaotai_net_link_info_t *);

#if !defined(XIAOTAI_OK) || !defined(XIAOTAI_ERR_BUSY) || !defined(XIAOTAI_ERR_INVALID_ARG)
#error "net_link.h must expose all snapshot result codes"
#endif

#ifdef __cplusplus
#define CHECK static_assert
constexpr xiaotai_net_link_info_t empty{};
static_assert(!empty.up && !empty.generation && !empty.has_ipv4 && !empty.mac_valid &&
              !empty.rssi_valid && empty.medium == XIAOTAI_NET_LINK_MEDIUM_UNKNOWN &&
              !empty.ssid[0] && !empty.ipv4[0] && !empty.mac[0], "disconnected default");
#include <type_traits>
// A declaration with C++ linkage would conflict with this redeclaration.
extern "C" xiaotai_err_t xiaotai_net_link_snapshot(xiaotai_net_link_info_t *);
#define CHECK_TYPE(expr, type) static_assert(std::is_same_v<decltype(expr), type>, #expr)
#else
#define CHECK _Static_assert
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

#define FIELD(name) ((xiaotai_net_link_info_t *)0)->name
CHECK_TYPE(&xiaotai_net_link_snapshot, query_fn);
CHECK_TYPE((struct xiaotai_net_link_info *)0, xiaotai_net_link_info_t *);
CHECK_TYPE(FIELD(medium), xiaotai_net_link_medium_t);
CHECK(XIAOTAI_NET_LINK_MEDIUM_UNKNOWN == 0, "zero initialization has no medium");
CHECK(sizeof(xiaotai_net_link_info_t) <= 64, "link snapshot must fit in 64 bytes");
CHECK(XIAOTAI_OK != XIAOTAI_ERR_BUSY && XIAOTAI_OK != XIAOTAI_ERR_INVALID_ARG &&
      XIAOTAI_ERR_BUSY != XIAOTAI_ERR_INVALID_ARG, "distinct query results");
CHECK_TYPE(FIELD(generation), uint32_t);
CHECK_TYPE(FIELD(up), bool);
CHECK_TYPE(FIELD(has_ipv4), bool);
CHECK_TYPE(&FIELD(ipv4), uint8_t (*)[4]);
CHECK_TYPE(&FIELD(ssid), char (*)[33]);
CHECK_TYPE(FIELD(rssi_valid), bool);
CHECK_TYPE(FIELD(rssi_dbm), int8_t);
CHECK_TYPE(FIELD(channel), uint8_t);
CHECK_TYPE(FIELD(mac_valid), bool);
CHECK_TYPE(&FIELD(mac), uint8_t (*)[6]);

int main(void) { return 0; }
