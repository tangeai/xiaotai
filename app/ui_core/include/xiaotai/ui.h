// SPDX-License-Identifier: MIT
#pragma once
/* UI system: takes the views applications show (xiaotai/view.h), keeps a copy
 * per display and layer, and has the theme that best matches the display draw
 * them. It also turns pointer and navigation-key input on the view into the
 * intents the view names, owns the screen's sleep timeout, and offers the
 * diagnostics the test bench drives (inspect, capture, injected pointer).
 *
 * This header is what applications, the product glue and other engines use.
 * Themes and custom templates implement xiaotai/ui_theme.h.
 *
 * Threading: one UI task per display drives drawing, pointer input and theme
 * callbacks, except for the owner-only report(). In external mode the caller
 * supplies that UI task (a non-owner task with the selected theme's stack
 * budget). See xiaotai_ui_external_register(). In automatic mode, when
 * XIAOTAI_UI_TASK is 0 (the default without external RAM), eligible FRAME
 * displays have no dedicated task. Owner-task timers (xiaotai_timer_start)
 * do that work, one bounded step per timer, and "the UI task" of that display
 * is the owner task (xiaotai/ui_config.h has the rule and its cost). A
 * function tagged [any, not the UI task] waits for the UI task, so it is not
 * called on the owner task for such a display and returns
 * XIAOTAI_ERR_INVALID_STATE there instead of waiting for itself.
 * Functions here are safe from the tasks stated; none of them blocks on
 * drawing unless it says so.
 * Tags: [glue], [init], [owner], [any] as in xiaotai/framework.h; [ui] the
 * display's UI task (the owner task where the display has none). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/codec.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_types.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/port/err.h"
#include "xiaotai/ui_config.h"
#include "xiaotai/view.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------- lifecycle */

/* Engine "ui" (engine.json; the video engine is an optional dependency, see
 * xiaotai_ui_video_show). init installs the view sink and registers the
 * navigation intents, the commands AT+UI (state, visible actions, timing,
 * injected tap, swipe and pointer, sleep, redraw) and AT+SCREEN (capture), and
 * the diagnostics providers "ui" and "display"; it follows
 * XIAOTAI_EVENT_ACTIVITY for the capture admission below. The owner task
 * never waits for a UI task: AT+UI ACTIONS and AT+SCREEN hand over a stream
 * (xiaotai/at_command.h) whose next() runs on the console task, calls
 * xiaotai_ui_controls() or xiaotai_ui_capture() there and writes the picture
 * with xiaotai_at_blob_write(). In automatic mode AT+UI SLEEP is
 * admitted under the conditions of the automatic sleep (the page carries
 * XIAOTAI_VIEW_MAY_SLEEP, no overlay shows, no pointer is down; a sleeping
 * screen answers OK), otherwise ERROR: INVALID_STATE: which pages may go dark
 * is the application's decision, also for the test bench. In external mode
 * the owner cannot put the display to sleep (see xiaotai_ui_sleep()).
 * After every engine, module and application has initialized and registered
 * its themes, templates and images, start opens each display and picks its
 * theme. Automatic displays get a UI task or an owner-task timer (see
 * XIAOTAI_UI_TASK). External start runs on the bound task. A display no theme
 * matches is left closed and counted; views for it are dropped. Views shown
 * between init and start are kept and drawn at start. */
typedef struct {
    uint16_t x;
    uint16_t y;
} xiaotai_ui_touch_point_t;

typedef struct {
    bool pressed;
    uint16_t x;
    uint16_t y;
} xiaotai_ui_pointer_sample_t;

typedef struct {
    xiaotai_err_t (*read)(void *ctx, xiaotai_ui_pointer_sample_t *out);
    void *ctx;
    xiaotai_ops_version_t ops_version;
} xiaotai_ui_pointer_ops_t;

/* [glue, init] Automatic mode. Pure-value surface and optional pointer callbacks
 * injected by lower assembly layers or host test harnesses before
 * xiaotai_engine_ui_init(). Surfaces are copied by value and cleared on
 * xiaotai_ui_reset(). Zero HAL or vendor SDK handles cross this boundary.
 * XIAOTAI_ERR_INVALID_ARG: NULL surface, wrong version/size, zero logical
 * dimension, unknown format/mode, rotation > 3 or missing present.
 * XIAOTAI_ERR_INVALID_STATE after init or with an external registration.
 * XIAOTAI_ERR_NO_MEM if full.
 * Only success writes the optional index. Registration does not imply a
 * matching theme or validate any later strip.
 *
 * Synchronous live PARTIAL strips: src covers exactly rect, within the
 * panel and strip_rows, and is borrowed until present returns. RGB565
 * is little-endian (SWAP_BYTES sends the high byte first), 2-byte aligned
 * and packed. XRGB8888 is B,G,R,X in memory, X ignored, no swap. Its base
 * and row step are 4-byte aligned. stride_bytes zero means packed, otherwise
 * exactly 2*width for the RGB565 strip adapter or at least 4*width for
 * XRGB8888. Require nonzero extents and size_bytes >= effective stride
 * times height in wide arithmetic. Skip padding. NULL rect/src/pixels,
 * format mismatch, malformed geometry, alignment, stride or capacity:
 * XIAOTAI_UI_SURFACE_ERR_INVALID_ARG before presenting any row. */
xiaotai_err_t xiaotai_ui_surface_register(const xiaotai_ui_surface_t *surface,
                                          const xiaotai_ui_pointer_ops_t *pointer,
                                          uint8_t *out_index);

#define XIAOTAI_UI_EXTERNAL_MAX_READS 8U

/* [glue, before engine init] Register a single externally driven display
 * at index 0 while the framework is inactive. Call on the non-owner task
 * that opened the surface. It must outlive xiaotai_ui_external_close() and
 * supply the selected theme's stack budget. Copy surface and optional
 * pointer (may be NULL) by value, borrowing their contexts through close.
 * Registration invokes no provider callbacks.
 *
 * Apply the xiaotai_ui_surface_register() descriptor checks first.
 * XIAOTAI_ERR_INVALID_ARG for malformed arguments (including missing
 * present) or XIAOTAI_UI_SURFACE_HAS_TOUCH without pointer->read.
 * XIAOTAI_ERR_NOT_SUPPORTED for an otherwise valid surface unless it is
 * synchronous XIAOTAI_UI_SURFACE_PARTIAL with present and no flush.
 * XIAOTAI_ERR_INVALID_STATE after engine init, while the framework is
 * active, on the owner or if any display is already registered (automatic
 * or external). XIAOTAI_ERR_NO_MEM on allocation failure. Propagate the
 * port error if binding the task identity fails. Roll back every failure,
 * leaving registrations and bindings unchanged. XIAOTAI_OK binds this task.
 *
 * Engine and theme init still run on the framework owner. After init and
 * before the first step, call xiaotai_engine_ui_start() once on the bound
 * task. It opens display 0 synchronously without a worker, pointer sampler,
 * asynchronous presenter or owner render timer. Wrong-task, recursive and
 * repeated starts have no effect. Check ready with xiaotai_ui_inspect().
 * Close is required even if init or start fails. Only the bound task may
 * poll, render, paint, present, set the backlight or destroy the theme.
 * The theme's report() remains owner-only. */
xiaotai_err_t xiaotai_ui_external_register(const xiaotai_ui_surface_t *surface,
                                           const xiaotai_ui_pointer_ops_t *pointer);

/* [bound UI task] Run one bounded synchronous iteration on the engine clock
 * for pending input, view updates, due timers, video and presentation.
 * Never wait for the owner or force a redraw. First take exactly
 * pointer_reads real samples in order via pointer.read, then process the
 * batch. No extra automatic reads. Zero reads still advances the display.
 * Use display pixels on unrotated displays. A read failure or an out-of-range
 * press cancels contact without synthesizing a release. A normal lift uses
 * the last valid point.
 *
 * XIAOTAI_ERR_INVALID_ARG above XIAOTAI_UI_EXTERNAL_MAX_READS or for nonzero
 * reads without an enabled pointer (HAS_TOUCH and pointer.read required).
 * XIAOTAI_ERR_INVALID_STATE if not ready, on another task, on callback
 * reentry or while closing. Reject before any callback.
 * XIAOTAI_OK means the iteration ran. Present errors follow normal display
 * fault reporting. Serialize lifecycle calls outside all UI callbacks.
 *
 * Only the bound task outside UI callbacks may sleep, wake or set brightness
 * (see screen power below). Controls and capture on other non-owner tasks
 * retain their timeout rules. Never write caller buffers after timeout.
 * Neither the owner nor the bound task may block waiting for a step. Reentry
 * from a UI callback must never wait on itself. AT+UI PERF may use only a
 * pinned live report or a copied snapshot. For AT+UI ACTIONS and AT+SCREEN
 * the owner only hands off streams for the console task to read. Never hold
 * a lock across an external callback. */
xiaotai_err_t xiaotai_ui_external_step(size_t pointer_reads);

/* [bound UI task] Stop new steps first. Serialize close with start and
 * framework reset. Close works before init, after partial failure, while
 * the framework runs and after it stops. XIAOTAI_ERR_INVALID_STATE on a
 * different task, on callback reentry or for an automatic display.
 * XIAOTAI_OK if already closed.
 *
 * First close admission and clear ready. Reject new access to live state.
 * Public operations that change state return XIAOTAI_ERR_INVALID_STATE or
 * do nothing where their contract so specifies. Detach the view sink and,
 * while the framework is active, cross an owner dispatch barrier. Cancel waiters
 * (queued diagnostic requests return XIAOTAI_ERR_INVALID_STATE, with no
 * writes to caller buffers after timeout). Drain all admitted view,
 * diagnostic (including PERF/report and console streams), video and provider
 * accesses without holding locks readers need. Only then destroy widgets
 * and theme state on the bound task and clear registration and task binding.
 *
 * Close requires no future step, free queue slot or surface, pointer or
 * video callback. Do not set the backlight, close the device or release
 * caller-owned storage. After XIAOTAI_OK no task may dereference retired
 * state or provider contexts. Register again only with an inactive framework. */
xiaotai_err_t xiaotai_ui_external_close(void);

/* [any] Set local timezone offset in minutes relative to UTC (default 0) used
 * when deriving wall-clock display fields from xiaotai_clock_unix_ms(). */
void xiaotai_ui_set_tz_offset_min(int16_t minutes);

/* [any] Host LVGL preview: thread-safe copy of the latest rendered frame as
 * packed RGB888 rows (width * height * 3 bytes) into caller-owned out_rgb888
 * (capacity bytes). Passing out_rgb888 == NULL queries dimensions only.
 * Returns false if unavailable, no frame yet, or capacity is too small. */
bool xiaotai_ui_host_preview(uint8_t display, uint16_t *width, uint16_t *height,
                             uint8_t *out_rgb888, size_t capacity);

xiaotai_err_t xiaotai_engine_ui_init(void);
/* [owner] Automatic start. With an external registration only the bound
 * UI task starts the display, as described in xiaotai_ui_external_register(). */
void xiaotai_engine_ui_start(void);

typedef struct {
    /* Theme to use for display 0 by name (a theme's name is its manifest
     * name without "theme_": "lcd320"), so the build can check a product's
     * value against the selected themes and the board's display. NULL: the
     * best match. A name that at start is not registered, or whose theme
     * scores 0 for display 0, is refused: display 0 gets the best match so it
     * does not stay dark, and the refusal is recorded in the event log and
     * reported (xiaotai_ui_info_t.theme_refused, AT+UI). Borrowed until start. */
    const char *theme;
    /* Screen idle timeout; 0: never sleeps on its own. Changed later with
     * xiaotai_ui_set_sleep_timeout(). */
    uint32_t sleep_timeout_ms;
    /* Bytes of copied strings and arrays kept for the PAGE and for the OVERLAY
     * of a display (XIAOTAI_MEM_BULK, taken when the layer is first used and
     * kept); 0: 8192 with external RAM, 1536 without. A view that does not fit
     * is truncated and counted. The TOAST keeps XIAOTAI_UI_TOAST_BYTES. */
    uint32_t layer_bytes;

    /* Members below default to the behaviour described when zeroed. */

    /* What a touch that begins while the screen sleeps does. false: it only
     * wakes the screen; until it is lifted no control receives anything
     * (press, tap, hold, swipe). true: it wakes the screen and is then
     * handled as any touch, so it may operate the control under it. A
     * navigation intent while asleep only wakes, either way. */
    bool dark_touch_operates;
    /* Milliseconds after a swipe was recognised on a layer during which a tap
     * on that layer's emotion (the PRIMARY action without label and icon that
     * pointer themes fire from the emotion on HOME and TALK) is ignored and
     * counted in ignored, so the finger that just swiped does not also start
     * the action on the next home page. The window belongs to the layer, so
     * it also covers the page the swipe's intent showed next. Other controls
     * are not affected. 0: no such window. This is the product's choice; the
     * core always keeps one swipe per touch and at least 350 ms between two
     * swipes. */
    uint32_t swipe_tap_guard_ms;
    /* Optional rejection text for touch actions marked TAP_LOCAL_REJECTION.
     * On a full owner queue the display shows this directly, instead of
     * enqueueing a rejection event. NULL uses the ordinary event for all
     * actions. Text is borrowed until reset. */
    const char *local_rejection_toast;
} xiaotai_ui_config_t;

#define XIAOTAI_UI_TOAST_BYTES 192U

/* [glue, init] Product configuration; without it the defaults above apply.
 * XIAOTAI_ERR_INVALID_ARG: a theme name longer than 15 characters (no theme
 * can carry it); XIAOTAI_ERR_INVALID_STATE once the UI started. Whether the
 * named theme exists is known only at start (themes register in their init). */
xiaotai_err_t xiaotai_ui_configure(const xiaotai_ui_config_t *config);

typedef enum {
    XIAOTAI_UI_HOLD_BEGIN = 0,
    XIAOTAI_UI_HOLD_END,
    XIAOTAI_UI_HOLD_REFRESH,
} xiaotai_ui_hold_phase_t;

typedef xiaotai_err_t (*xiaotai_ui_local_hold_fn_t)(void *ctx, uint32_t ticket,
                                                   int32_t value, xiaotai_ui_hold_phase_t phase);

/* [init] Optionally bind one display-0 HOLD intent after UI init, before start.
 * The intent name and ctx are borrowed through UI shutdown. The binding is
 * synchronous on the UI task, without the engine state mutex: the callback
 * must not reenter the renderer or wait for the owner. A successful BEGIN
 * gets one END with the same nonzero ticket and value on release, cancellation or
 * shutdown; a refused BEGIN gets no END. Neither edge enters the intent queue,
 * and the binding does not repeat. All other HOLD inputs post intents as usual.
 * A headless UI returns XIAOTAI_ERR_NOT_SUPPORTED. */
xiaotai_err_t xiaotai_ui_local_hold_register(const char *intent, xiaotai_ui_local_hold_fn_t fn, void *ctx);

/* Host tests: stop the UI tasks, close displays, forget every registration. */
void xiaotai_ui_reset(void);

/* --------------------------------------------------- intents and events */

/* Navigation intents the UI system handles, for displays operated by keys.
 * An application's interaction profile maps gestures to them
 * ("main" click -> ui.next, double click -> ui.confirm, long press -> ui.back).
 * They act on the top layer of the display given by args.value:
 *   next / previous  move the focus through items or fields (wrapping); on
 *                    DIGITS change the digit; with nothing to step through,
 *                    fire the AUX action
 *   confirm          choose the focused item, operate the focused field, or
 *                    fire the PRIMARY action when nothing has the focus
 *   back             fire the BACK action
 * A key press while the screen sleeps only wakes it. */
#define XIAOTAI_INTENT_UI_NEXT "ui.next"
#define XIAOTAI_INTENT_UI_PREVIOUS "ui.previous"
#define XIAOTAI_INTENT_UI_CONFIRM "ui.confirm"
#define XIAOTAI_INTENT_UI_BACK "ui.back"

/* A person touched the screen or used a navigation intent. args.value: the
 * display. Emitted at most once per 250 ms. Applications use it for their own
 * idle rules (idle expressions); the screen timeout is restarted internally. */
#define XIAOTAI_EVENT_UI_INTERACTION "ui.interaction"
/* The screen went to sleep (args.value 1) or woke (0); args.text: the display
 * index as decimal text. */
#define XIAOTAI_EVENT_UI_SLEEP "ui.sleep"
/* An element named an intent nothing handles, or the post was refused.
 * args.text: the intent name. args.value: 0 for immediate delivery, or an
 * opaque scope ticket for a deferred notice. Before showing a notice, consumers
 * should use xiaotai_ui_rejection_current() on the framework owner. */
#define XIAOTAI_EVENT_UI_REJECTED "ui.rejected"
bool xiaotai_ui_rejection_current(const xiaotai_args_t *args);

/* ------------------------------------------------------------ screen power */

/* The screen sleeps (backlight off, theme animation paused, views still
 * accepted) when: a timeout is set, the page carries XIAOTAI_VIEW_MAY_SLEEP,
 * no overlay shows, and no interaction happened for the timeout. It wakes on
 * xiaotai_ui_activity(), xiaotai_ui_wake(), and on a touch or navigation
 * intent; that first key only wakes and reaches no control, and so does that
 * first touch unless the product set xiaotai_ui_config_t.dark_touch_operates. */

xiaotai_err_t xiaotai_ui_set_sleep_timeout(uint32_t timeout_ms);   /* [any] 0: never */
/* [any] Something the user would call activity happened outside the UI (a
 * voice command, a call ended): restart the timeout and wake every display. */
void xiaotai_ui_activity(void);
/* [any] Sleep now / wake now. The display owner performs the operation.
 * In external mode, calls outside the bound UI task (including AT+UI SLEEP
 * on the framework owner) or from any UI callback return
 * XIAOTAI_ERR_INVALID_STATE without invoking any provider or theme callback.
 * In automatic mode a caller on another task waits and may have a frame
 * in flight. A request not picked up in time returns XIAOTAI_ERR_TIMEOUT;
 * a second pending request returns XIAOTAI_ERR_BUSY. XIAOTAI_ERR_NOT_FOUND:
 * no such display;
 * the part's error when the backlight refused, in which case the state is
 * unchanged and the next request tries again. Sleeping is refused with
 * XIAOTAI_ERR_INVALID_STATE while a pointer is down. */
xiaotai_err_t xiaotai_ui_sleep(uint8_t display);
xiaotai_err_t xiaotai_ui_wake(uint8_t display);
bool xiaotai_ui_awake(uint8_t display);                            /* [any] */
/* [any] Backlight level while awake, 1..100; kept across sleep. Same
 * completion and external-mode rejection rules as xiaotai_ui_sleep() and
 * xiaotai_ui_wake(), including rejection without callbacks. */
xiaotai_err_t xiaotai_ui_set_brightness(uint8_t display, uint8_t percent);

/* ------------------------------------------------------------------ images */

typedef enum {
    XIAOTAI_IMAGE_MONO1 = 0,   /* 1 bit per pixel, rows top to bottom, most significant bit left,
                                  each row padded to a byte; 1 is ink (whatever the layout of the
                                  display's own frames) */
    XIAOTAI_IMAGE_RGB565,      /* little-endian, rows top to bottom */
    XIAOTAI_IMAGE_RGB565A8,    /* RGB565 plane followed by an 8-bit alpha plane */
} xiaotai_image_format_t;

typedef struct {
    const char *name;          /* what xiaotai_view_t.image and icons refer to */
    uint16_t width, height;
    xiaotai_image_format_t format;
    const uint8_t *data;       /* borrowed for the life of the program (read-only data) */
    size_t size;
} xiaotai_ui_image_t;

/* [init] Pictures an application brings (a mini-program code, a shortcut
 * icon). The structure and its data are kept by pointer. A theme draws an
 * image when its format suits the display and skips it otherwise.
 * XIAOTAI_ERR_INVALID_STATE: the name is taken; XIAOTAI_ERR_NO_MEM: more than
 * XIAOTAI_UI_IMAGES_MAX (xiaotai/ui_config.h). */
xiaotai_err_t xiaotai_ui_image_register(const xiaotai_ui_image_t *image);
const xiaotai_ui_image_t *xiaotai_ui_image_find(const char *name);   /* [any] NULL when absent */

/* ------------------------------------------------------------------- video */

/* Clipped video destination in logical display pixels. pixels points
 * to (x,y), not the frame origin. Borrow both target and pixels only
 * during paint. Write only the intersection with the video area. stride
 * is an explicit byte step (never zero), possibly larger than a clipped
 * row. For RGB565 use 2 bytes per pixel and honour swap_bytes. For the
 * square XRGB8888 extension use 4 bytes (B,G,R,X), swap_bytes false.
 * Base and stride must be pixel aligned, stride >= width * bytes per
 * pixel. The backend checks backing capacity through the last visible
 * byte before lending a clip. Never access padding. Return false without
 * writing on NULL, empty or malformed targets or unsupported format.
 * Ordinary widget painters retain their RGB565-only contract. */
typedef struct {
    uint8_t *pixels;
    uint16_t x, y, width, height;   /* the part of the display this call may write */
    uint32_t stride;
    xiaotai_ui_surface_pixel_format_t pixel;
    bool swap_bytes;                /* RGB565 words are stored byte-swapped */
} xiaotai_ui_draw_target_t;

/* What draws behind the controls of a view with XIAOTAI_VIEW_VIDEO (the far
 * end of a video call). Callbacks run on the UI task and must neither
 * allocate nor block. Only pending() may opt into the bounded synchronous
 * presentation call below.
 *
 * One refresh is one pending() followed, when it returned true, by every
 * paint() of that refresh, all before the next pending(). A source may
 * therefore pin one frame in pending() and paint the strips of a partial
 * refresh from it without tearing. After a matching xiaotai_ui_video_clear(),
 * neither function is called again, so the owner of the source may then
 * release the frame it pinned.
 *
 * Live adapters select one source path. For borrowed RGB565, pair every
 * successful acquire with exactly one release of the unchanged token,
 * including rejected frames. Keep only an owned copy after release.
 * For square XRGB8888 use the generation/copy pair from live_types.h,
 * never a borrowed RGB565 source. Revalidate media generation against
 * the displayed snapshot and copy at most once per refresh into an owned
 * canvas sized to the video area, never into a strip. The provider applies
 * rotation then centred cover. Paint clips from that canvas without
 * rescaling. Reset sequence on generation, rotation, fit or area change.
 * Only copy BUSY with unchanged generation and layout may reuse a picture.
 * Hide on clear, failed generation lookup or other errors. Drain callbacks
 * before freeing storage.
 *
 * Copy uses xiaotai_err_t, distinct from the negative present statuses.
 * XIAOTAI_ERR_INVALID_ARG: NULL required pointer, zero generation or
 * dimensions, rotation outside 0..3, nonzero reserved bytes, misaligned
 * base, short or misaligned effective stride, or insufficient capacity
 * (same XRGB8888 byte rules as above). XIAOTAI_ERR_NOT_SUPPORTED: other
 * format or unsupported geometry. XIAOTAI_ERR_INVALID_STATE: inactive or
 * stale generation. XIAOTAI_ERR_BUSY: contention, no change or pending
 * layout. XIAOTAI_FAIL: provider failure. Errors leave all outputs and
 * pixels unchanged. See xiaotai_live_video_copy_fn for sequence rules. */
typedef struct {
    /* True when a frame newer than the last painted one waits. Polled every
     * XIAOTAI_UI_VIDEO_POLL_MS while such a view shows (the pointer is read
     * first, so video never delays touch). */
    bool (*pending)(void *ctx);
    /* Write the pinned frame into `target`, placed in `area` (the video
     * region in display pixels, possibly inset). The source copies rows or repeats
     * pixels by a whole factor, centred in the area; it never resamples, and
     * what the frame does not cover keeps the theme's background. May be
     * called several times per refresh with different targets (partial
     * refresh). Returning false leaves the theme's placeholder. */
    bool (*paint)(void *ctx, const xiaotai_ui_draw_target_t *target,
                  uint16_t area_x, uint16_t area_y, uint16_t area_width, uint16_t area_height);
    void *ctx;

    /* Members below default to "absent" when the structure is zeroed. */

    /* Optional. Called after pending() returned true, before the paints of
     * that refresh: where paint() will place the pinned frame inside the
     * area, in display pixels. The backend then invalidates only the union of
     * this rectangle and the one of the previous refresh (a letterboxed
     * picture on a large panel), instead of the whole area. Returning false,
     * or no function, invalidates the whole area. */
    bool (*placement)(void *ctx, uint16_t area_x, uint16_t area_y, uint16_t area_width,
                      uint16_t area_height, xiaotai_ui_surface_rect_t *picture);
} xiaotai_ui_video_source_t;

#define XIAOTAI_UI_VIDEO_POLL_MS 10U

/* [glue] After surface registration, before engine init. Bind an optional
 * synchronous RGB565 presenter to this display. NULL disables it (default).
 * NOT_FOUND for an unknown display, INVALID_STATE after init. Reset/close
 * drains calls and forgets the borrowed callback and ctx before teardown.
 *
 * [ui] Rotate src clockwise by rotation_deg, fit and centre the entire
 * picture in logical dst without cropping or stretching, filling unused
 * space with numeric bg_rgb565.
 * Never touch pixels outside dst or modify src. No reentry. Return
 * xiaotai_err_t, not a surface status. Only XIAOTAI_OK confirms the full
 * rectangle. Retain no caller data on return, even on BUSY or TIMEOUT.
 * Allow immediate LVGL redraw without late writes. */
typedef xiaotai_err_t (*xiaotai_ui_video_present_fn_t)(void *ctx, const xiaotai_live_video_frame_t *src,
                                                      const xiaotai_ui_surface_rect_t *dst, uint16_t bg_rgb565);
xiaotai_err_t xiaotai_ui_video_presenter_register(uint8_t display, xiaotai_ui_video_present_fn_t present,
                                                  void *ctx);

/* [ui] Only from the current source's pending(), once per new RGB565 frame.
 * Borrow src for this call only. Pass a value copy with the desired rotation
 * and token cleared. The source still releases the original exactly once.
 * INVALID_ARG for NULL or malformed frame, INVALID_STATE outside this poll
 * or on reentry. XIAOTAI_ERR_NOT_SUPPORTED without a presenter, RGB565
 * LVGL strip display or positive theme query for the exact nonempty,
 * in-bounds video widget. Never bypass sleep or deferred refresh.
 *
 * The core serializes with source retirement and LVGL. Drain prior flushes
 * before presenting, without recursive drawing or holding the source lock.
 * If not safely idle within a bounded step return BUSY or TIMEOUT. Recheck
 * the source and exclusivity after draining. Propagate the presenter result.
 * On OK pending returns true and the core skips placement and invalidation
 * for this frame only. The source must still support paint for later redraws
 * of the current picture without retaining borrowed pixels. On error
 * prepare the same frame for normal pending/paint before release.
 *
 * Revoke direct presentation on toast, overlay (including touch feedback),
 * admitted capture, page, region or source change, or loss of exclusivity,
 * even without a new frame. On revocation or any drain or presenter error
 * (including XIAOTAI_ERR_NOT_SUPPORTED), force a full LVGL redraw before
 * resuming. Keep using normal LVGL while ineligible.
 * Never bypass capture admission or let a stale flush overwrite a direct
 * frame. Displays without opt-in keep the ordinary LVGL path unchanged. */
xiaotai_err_t xiaotai_ui_video_try_present(uint8_t display, const xiaotai_live_video_frame_t *src,
                                           uint16_t bg_rgb565);

/* [owner] Install the video source of a display for one session generation
 * (0 is invalid): the generation of the session the picture belongs to (a
 * video call module passes its call's link generation). The structure is
 * copied. A source of an older generation than the installed one is refused
 * with XIAOTAI_ERR_INVALID_STATE and counted. Calling from the driven
 * display task also returns XIAOTAI_ERR_INVALID_STATE. XIAOTAI_ERR_INVALID_ARG:
 * zero generation, NULL source or missing pending/paint. With LVGL,
 * XIAOTAI_ERR_NOT_FOUND: unknown display. XIAOTAI_ERR_NOT_SUPPORTED:
 * no active LVGL backend or no video region. */
xiaotai_err_t xiaotai_ui_video_set(uint8_t display, const xiaotai_ui_video_source_t *source, uint32_t generation);
/* [owner] Remove the source if `generation` still owns it; stale calls are
 * dropped and counted. Returns after the UI task stopped calling it. */
void xiaotai_ui_video_clear(uint8_t display, uint32_t generation);

/* ------------------------------------------------------------- diagnostics */

typedef struct {
    bool ready;                 /* display open and a theme running */
    bool awake;
    bool present_fault;         /* the display refused a frame; cleared by xiaotai_ui_refresh() */
    uint16_t width, height;
    xiaotai_ui_surface_pixel_format_t pixel;
    char theme[16];
    char page[32];              /* id of the page, or its kind name */
    char overlay[32];           /* "" when none */
    uint8_t page_kind;          /* xiaotai_view_kind_t */
    uint16_t focus;             /* focused item or field + 1; 0: none */
    uint32_t shown;             /* views accepted (new identities) */
    uint32_t updated;           /* views accepted as updates */
    uint32_t dropped;           /* views for a display without a theme, or while not started */
    uint32_t truncated;         /* strings or arrays cut to the limits */
    uint32_t posted;            /* intents posted from input */
    uint32_t rejected;          /* intents nothing handled */
    uint32_t ignored;           /* input on disabled, busy or stale elements; wake-only touches */
    uint32_t frames;            /* frames drawn */
    uint32_t slow_frames;       /* frames over XIAOTAI_UI_SLOW_FRAME_MS */
    uint32_t max_frame_ms;
    uint32_t present_errors;
    uint32_t video_stale;       /* video calls dropped for a stale generation */
    uint32_t stack_free;        /* least free stack of the UI task, bytes; 0 when served by
                                   owner-task timers (the framework section reports that stack) */

    /* Members below were appended; older readers ignore them. */
    bool theme_refused;         /* display 0: the configured theme was unknown or scored 0 */
    bool owner_timer;           /* served by owner-task timers, without a UI task (XIAOTAI_UI_TASK) */
    uint32_t late_steps;        /* owner-timer form: periodic steps (the once-a-second timer or
                                   clock, the pointer read) that ran more than one period behind
                                   their due time and restarted their schedule from now, without
                                   catching up; 0 with a UI task */
} xiaotai_ui_info_t;

#define XIAOTAI_UI_SLOW_FRAME_MS 20U

/* [any] XIAOTAI_ERR_NOT_FOUND: no such display. Counters are read without
 * stopping the UI task and may be one frame old. */
xiaotai_err_t xiaotai_ui_inspect(uint8_t display, xiaotai_ui_info_t *out);

/* What of a view a control stands for. */
typedef enum {
    XIAOTAI_UI_ELEMENT_ITEM = 0,
    XIAOTAI_UI_ELEMENT_ACTION,
    XIAOTAI_UI_ELEMENT_FIELD,
    XIAOTAI_UI_ELEMENT_INDICATOR,
    XIAOTAI_UI_ELEMENT_OTHER,   /* no element of the view: a keypad key, a template's own widget */
} xiaotai_ui_element_t;

/* One operable or readable control as the theme laid it out. */
typedef struct {
    int16_t x, y;
    uint16_t width, height;
    uint8_t layer;              /* xiaotai_view_layer_t */
    uint8_t element;            /* xiaotai_ui_element_t */
    uint16_t index;             /* of the element in its array; 0 for OTHER */
    uint8_t state;              /* XIAOTAI_STATE_* */
    char text[48];              /* label, or the icon name */
    char intent[32];            /* what operating it posts, cut to fit; "" when nothing */
} xiaotai_ui_control_t;

/* [any, not the UI task] Visible controls, top layer first. Returns how many
 * exist; at most `capacity` are written. Waits for the UI task up to
 * timeout_ms; XIAOTAI_ERR_TIMEOUT leaves *count 0. XIAOTAI_ERR_NOT_SUPPORTED:
 * the theme has no control list. */
xiaotai_err_t xiaotai_ui_controls(uint8_t display, xiaotai_ui_control_t *out, size_t capacity,
                                  size_t *count, uint32_t timeout_ms);

/* [any] Injected pointer for test benches; it takes the same path as the real
 * pointer (sleep gate included) and wins over it while active.
 * tap: 120 ms press. swipe: duration 100..2000 ms. pointer: one raw sample; a
 * press without a following sample is released after 1000 ms.
 * XIAOTAI_ERR_NOT_SUPPORTED: the display has no pointer;
 * XIAOTAI_ERR_INVALID_ARG: outside the display; XIAOTAI_ERR_INVALID_STATE: a
 * real touch is down or an earlier injection still runs. */
xiaotai_err_t xiaotai_ui_tap(uint8_t display, int16_t x, int16_t y);
xiaotai_err_t xiaotai_ui_swipe(uint8_t display, int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                               uint32_t duration_ms);
xiaotai_err_t xiaotai_ui_pointer(uint8_t display, int16_t x, int16_t y, bool pressed);

typedef struct {
    uint16_t width, height;     /* logical, as the theme draws */
    /* RGB565: little-endian words, rows packed, whatever the panel's byte
     * order. One-bit displays: the display's own format (XIAOTAI_UI_SURFACE_PIXEL_MONO1
     * or XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB) and frame layout. */
    xiaotai_ui_surface_pixel_format_t pixel;
    uint8_t *pixels;            /* XIAOTAI_MEM_BULK; release with xiaotai_ui_capture_free() */
    size_t size;
} xiaotai_ui_capture_t;

/* [any, not the UI task] Render the current scene once more into memory (not
 * a read-back of the panel). Blocks up to timeout_ms; a capture that finishes
 * after the timeout is discarded by the UI task and never touches *out.
 * Admitted only while no foreground activity is current: a capture renders a
 * whole extra frame and takes a frame of XIAOTAI_MEM_BULK, which must not
 * compete with a session. The condition is checked when the request is
 * submitted and again on the UI task right before rendering (an activity may
 * begin in between), both times from the flag the UI system keeps from
 * XIAOTAI_EVENT_ACTIVITY (so the console task can submit); both refusals
 * return XIAOTAI_ERR_BUSY and leave *out empty. XIAOTAI_ERR_NOT_SUPPORTED: the backend cannot capture;
 * XIAOTAI_ERR_INVALID_STATE: another capture is in progress. */
xiaotai_err_t xiaotai_ui_capture(uint8_t display, xiaotai_ui_capture_t *out, uint32_t timeout_ms);
/* A part of an RGB565 display, or all of it at half size, for when a whole frame
 * would not fit in memory: the scene is drawn again through a strip of rows and
 * only what is kept is held. `step` 1 keeps every pixel of the rectangle; 2
 * keeps every other row, each pixel of it the mean of two neighbours (half the
 * width and height). The rectangle must lie on the display; its width and
 * height must be multiples of `step`. Otherwise as xiaotai_ui_capture(). */
typedef struct {
    uint16_t x, y, width, height;
    uint8_t step;
} xiaotai_ui_capture_area_t;
xiaotai_err_t xiaotai_ui_capture_area(uint8_t display, const xiaotai_ui_capture_area_t *area,
                                      xiaotai_ui_capture_t *out, uint32_t timeout_ms);
void xiaotai_ui_capture_free(xiaotai_ui_capture_t *capture);   /* [any] */

/* [any] Draw and send the whole frame again; clears present_fault. */
xiaotai_err_t xiaotai_ui_refresh(uint8_t display);

#ifdef __cplusplus
}
#endif
