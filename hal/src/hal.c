// SPDX-License-Identifier: MIT
/* C view of the selected board's parts, the needs they satisfy, the one-time
 * board bring-up and the board's diagnostics (xiaotai/hal.h), over the board's
 * table of functions (xiaotai/board_ops.h). Plain C11. */
#include <stdint.h>
#include <string.h>

#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"

/* Bring-up state. xiaotai_hal_init() runs on the [glue] task, but other tasks
 * may already ask: the console the glue opens before the board serves
 * diagnostics (xiaotai_hal_report) from its own task. So the state is an
 * atomic published with release after the result is stored, and every reader
 * takes it with acquire: a reader that sees READY sees the board's part
 * objects complete. Only loads and stores, no read-modify-write, so CPUs
 * without atomic instructions need no library support. */
enum {
    STATE_NOT_RUN = 0,
    STATE_RUNNING, /* the board's init() is executing */
    STATE_FAILED,  /* the board's init() failed: final for this boot */
    STATE_READY,
};

static atomic_uchar s_state = STATE_NOT_RUN;
/* Written once before s_state leaves RUNNING; read only after an acquire load
 * that saw FAILED or READY. */
static xiaotai_err_t s_result = XIAOTAI_OK;

/* The board once its init() succeeded, otherwise NULL: before that no getter
 * of the board is called at all. */
static const xiaotai_board_ops_t *ready_board(void)
{
    return atomic_load_explicit(&s_state, memory_order_acquire) == STATE_READY ? xiaotai_board_selected() : NULL;
}

bool xiaotai_hal_board_ready(void) { return ready_board() != NULL; }

xiaotai_err_t xiaotai_hal_init(void)
{
    switch (atomic_load_explicit(&s_state, memory_order_acquire)) {
    case STATE_READY:
    case STATE_FAILED:
        /* Remembered: the board's work is never repeated, a failure stays the
         * result of this boot. */
        return s_result;
    case STATE_RUNNING:
        /* Called again from inside the board's init(): the bring-up is not
         * finished, so there is no result to give and recursing would start it
         * twice. */
        return XIAOTAI_ERR_INVALID_STATE;
    default:
        break;
    }
    atomic_store_explicit(&s_state, STATE_RUNNING, memory_order_relaxed);
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    s_result = !board ? XIAOTAI_ERR_NOT_FOUND : board->init ? board->init(board->ctx) : XIAOTAI_OK;
    atomic_store_explicit(&s_state, s_result == XIAOTAI_OK ? STATE_READY : STATE_FAILED, memory_order_release);
    return s_result;
}

void xiaotai_hal_identity(xiaotai_board_identity_t *identity)
{
    /* Static facts of the board class, not parts: available before and
     * regardless of the bring-up, so a failed start can still name its board. */
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    if (!identity) return;
    if (board) {
        *identity = board->identity;
    } else {
        memset(identity, 0, sizeof(*identity));
    }
}

/* One query per part kind: the board's getter once the bring-up succeeded. */
#define HAL_QUERY(type, name)                                                  \
    const type *xiaotai_hal_##name(size_t index)                               \
    {                                                                          \
        const xiaotai_board_ops_t *board = ready_board();                      \
        return board && board->name ? board->name(board->ctx, index) : NULL;   \
    }

HAL_QUERY(xiaotai_audio_input_t, audio_input)
HAL_QUERY(xiaotai_audio_output_t, audio_output)
HAL_QUERY(xiaotai_display_t, display)
HAL_QUERY(xiaotai_touch_t, touch)
HAL_QUERY(xiaotai_input_t, input)
HAL_QUERY(xiaotai_output_t, output)
HAL_QUERY(xiaotai_camera_t, camera)
HAL_QUERY(xiaotai_network_t, network)
HAL_QUERY(xiaotai_measurement_t, measurement)

static bool same_role(const char *part_role, const char *role)
{
    return part_role && strcmp(part_role, role) == 0;
}

const xiaotai_input_t *xiaotai_hal_input_by_role(const char *role)
{
    for (size_t i = 0; role; ++i) {
        const xiaotai_input_t *part = xiaotai_hal_input(i);
        if (!part) break;
        if (same_role(part->desc.role, role)) return part;
    }
    return NULL;
}

const xiaotai_output_t *xiaotai_hal_output_by_role(const char *role)
{
    for (size_t i = 0; role; ++i) {
        const xiaotai_output_t *part = xiaotai_hal_output(i);
        if (!part) break;
        if (same_role(part->desc.role, role)) return part;
    }
    return NULL;
}

const xiaotai_measurement_t *xiaotai_hal_measurement_by_role(const char *role)
{
    for (size_t i = 0; role; ++i) {
        const xiaotai_measurement_t *part = xiaotai_hal_measurement(i);
        if (!part) break;
        if (same_role(part->desc.role, role)) return part;
    }
    return NULL;
}

void xiaotai_hal_report(xiaotai_hal_write_fn_t write, void *ctx)
{
    /* The board's report reads chips it brought up in init(): never before
     * that succeeded (a failed board writes no line), and never without a sink. */
    const xiaotai_board_ops_t *board = ready_board();
    if (board && board->report && write) board->report(board->ctx, write, ctx);
}

/* Claims form a list in the callers' static storage: no capacity and no
 * allocation. It is written only during the framework's init phase on the
 * owner task and read afterwards (see hal.h), so it needs no lock. */
static xiaotai_output_claim_t *s_claims;

static bool valid_family(const char *family)
{
    if (!family || !*family) return false;
    for (const char *c = family; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_')) return false;
    }
    return true;
}

/* True when role is in family: equal to it, or it followed by ".". */
static bool in_family(const char *role, const char *family)
{
    const size_t length = strlen(family);
    return strncmp(role, family, length) == 0 && (role[length] == '\0' || role[length] == '.');
}

xiaotai_err_t xiaotai_hal_output_claim(xiaotai_output_claim_t *claim)
{
    if (!claim || !valid_family(claim->family) || !claim->owner || !*claim->owner) return XIAOTAI_ERR_INVALID_ARG;
    for (const xiaotai_output_claim_t *held = s_claims; held; held = held->next) {
        if (strcmp(held->family, claim->family) != 0) continue;
        return strcmp(held->owner, claim->owner) == 0 ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
    }
    claim->next = s_claims;
    s_claims = claim;
    return XIAOTAI_OK;
}

const char *xiaotai_hal_output_owner(const xiaotai_output_t *part)
{
    if (!part || !part->desc.role) return NULL;
    for (const xiaotai_output_claim_t *held = s_claims; held; held = held->next) {
        if (in_family(part->desc.role, held->family)) return held->owner;
    }
    return NULL;
}

/* The rules of hal/needs.json for the descriptor fields that are enumerations,
 * one row per kind. A kind without a need maps to 0; a new kind is one more
 * row here and one more entry there. */
typedef struct {
    uint32_t kind;
    uint32_t need;
} kind_need_t;

static const kind_need_t s_input_needs[] = {
    {XIAOTAI_INPUT_BUTTON, XIAOTAI_NEED_KEY},
    {XIAOTAI_INPUT_ENCODER, XIAOTAI_NEED_ENCODER},
    {XIAOTAI_INPUT_CARD, XIAOTAI_NEED_CARD},
    {XIAOTAI_INPUT_VOICE, XIAOTAI_NEED_VOICE_COMMAND},
    {XIAOTAI_INPUT_CONTACT, XIAOTAI_NEED_CONTACT},
    {XIAOTAI_INPUT_SLIDER, 0},
};

static const kind_need_t s_output_needs[] = {
    {XIAOTAI_OUTPUT_LIGHT, XIAOTAI_NEED_LIGHT},
    {XIAOTAI_OUTPUT_RGB_LIGHT, XIAOTAI_NEED_LIGHT},
    {XIAOTAI_OUTPUT_VIBRATOR, XIAOTAI_NEED_VIBRATOR},
    {XIAOTAI_OUTPUT_RELAY, XIAOTAI_NEED_RELAY},
};

/* The rules of needs.json whose 'where' also names a role family: the part
 * must be of the kind and its role in the family. Such a need comes in
 * addition to the kind's own row above. */
typedef struct {
    uint32_t kind;
    const char *family;
    uint32_t need;
} role_need_t;

static const role_need_t s_output_role_needs[] = {
    {XIAOTAI_OUTPUT_RELAY, "door", XIAOTAI_NEED_DOOR_LOCK},
};

#define COUNT(table) (sizeof(table) / sizeof((table)[0]))

static uint32_t need_of(const kind_need_t *table, size_t count, uint32_t kind)
{
    for (size_t i = 0; i < count; ++i) {
        if (table[i].kind == kind) return table[i].need;
    }
    return 0;
}

static uint32_t role_need_of(const role_need_t *table, size_t count, uint32_t kind, const char *role)
{
    uint32_t needs = 0;
    for (size_t i = 0; i < count; ++i) {
        if (table[i].kind == kind && role && in_family(role, table[i].family)) needs |= table[i].need;
    }
    return needs;
}

uint32_t xiaotai_hal_needs(void)
{
    /* Parts through the gated queries: before a successful bring-up the board
     * shows none, and only the memory port's answer remains. */
    uint32_t needs = 0;
    const xiaotai_audio_input_t *audio;
    for (size_t i = 0; (audio = xiaotai_hal_audio_input(i)) != NULL; ++i) {
        needs |= XIAOTAI_NEED_AUDIO_IN;
        /* Only a part that names PCM16 is PCM: NONE (a descriptor left zero)
         * and encoded capture never stand in for it. */
        if (audio->desc.encoding == XIAOTAI_CODEC_PCM16) needs |= XIAOTAI_NEED_PCM_IN;
    }
    if (xiaotai_hal_audio_output(0)) needs |= XIAOTAI_NEED_AUDIO_OUT;
    const xiaotai_display_t *display;
    for (size_t i = 0; (display = xiaotai_hal_display(i)) != NULL; ++i) {
        needs |= XIAOTAI_NEED_DISPLAY;
        if (display->desc.touch) needs |= XIAOTAI_NEED_TOUCH;
    }
    if (xiaotai_hal_touch(0)) needs |= XIAOTAI_NEED_TOUCH;
    const xiaotai_input_t *input;
    for (size_t i = 0; (input = xiaotai_hal_input(i)) != NULL; ++i) {
        needs |= need_of(s_input_needs, COUNT(s_input_needs), input->desc.kind);
    }
    const xiaotai_output_t *output;
    for (size_t i = 0; (output = xiaotai_hal_output(i)) != NULL; ++i) {
        needs |= need_of(s_output_needs, COUNT(s_output_needs), output->desc.kind);
        needs |= role_need_of(s_output_role_needs, COUNT(s_output_role_needs), output->desc.kind, output->desc.role);
    }
    if (xiaotai_hal_camera(0)) needs |= XIAOTAI_NEED_CAMERA;
    if (xiaotai_hal_network(0)) needs |= XIAOTAI_NEED_NETWORK;
    if (xiaotai_mem_has_external()) needs |= XIAOTAI_NEED_EXTERNAL_RAM;
    return needs;
}

xiaotai_err_t xiaotai_hal_require(uint32_t required, uint32_t *missing)
{
    const uint32_t lacking = required & ~xiaotai_hal_needs();
    if (missing) *missing = lacking;
    return lacking ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_OK;
}
