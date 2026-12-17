// SPDX-License-Identifier: MIT
#pragma once
/* Streaming classifier of a signaling envelope (L3). Decides whether a message
 * is one top-level JSON object whose first "type" member is a string, and
 * whether that string is "unbind", without storing the payload or decoding
 * nested values. Built for messages that arrive in fragments and are too large
 * to keep: feed each fragment in order, then ask.
 *
 * Grammar: strict JSON (RFC 8259) with an optional UTF-8 byte order mark as
 * the very first bytes and any byte up to 0x20 (other than NUL) before or
 * after the object. Nesting deeper than XIAOTAI_JSON_DEPTH_MAX, a NUL byte,
 * and, inside the selected "type" and "channel" strings, an escaped NUL or an
 * unpaired surrogate make the message invalid. Only the first "type" and the
 * first "channel" member at the top level are selected. Plain C11; no
 * allocation; nothing differs between platforms. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Zero-initialise before the first fragment of every message. */
typedef struct {
    uint32_t objects;
    uint16_t code_unit;
    uint8_t grammar, lex, depth;
    uint8_t key_candidates, key_length, field, seen, hex_left, literal_at;
    bool top_key, selected_string, high_surrogate, pair_required, type_ok;
    bool first_byte;
} xiaotai_signal_scan_t;

/* [any, one caller per scan] Feeds the next size bytes of the message. A
 * fragment may end anywhere, including inside an escape. */
void xiaotai_signal_scan_feed(xiaotai_signal_scan_t *scan, const void *data, size_t size);
/* [any] The whole message was fed and is a valid envelope. */
bool xiaotai_signal_scan_valid(const xiaotai_signal_scan_t *scan);
/* [any] Valid, and the selected "type" is "unbind". */
bool xiaotai_signal_scan_unbind(const xiaotai_signal_scan_t *scan);

#ifdef __cplusplus
}
#endif
