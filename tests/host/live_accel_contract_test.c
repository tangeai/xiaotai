// SPDX-License-Identifier: MIT
/* Compile and runtime assembly contract. Exercise both public headers without
 * pulling in a companion implementation or the compatibility registry. */
#include "xiaotai/hal_live.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/ui_live.h"
#undef NDEBUG
#include <assert.h>

enum { xiaotai_live_accel_register, xiaotai_live_accel_get };

#ifdef __cplusplus
#include <type_traits>
#define TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#else
#define TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

typedef xiaotai_hal_live_accel_t loan_t;
typedef xiaotai_err_t (*bind_fn)(const xiaotai_ui_surface_accel_t *, void *, xiaotai_live_ui_provider_t *);
TYPE(&((loan_t *)0)->ops, xiaotai_ui_surface_accel_t *);
TYPE(&((loan_t *)0)->ctx, void **);
TYPE(&xiaotai_hal_live_accel_borrow, xiaotai_err_t (*)(loan_t *));
TYPE(&xiaotai_hal_live_accel_release, xiaotai_err_t (*)(loan_t *));
TYPE(&xiaotai_live_ui_installed, bool (*)(xiaotai_live_display_t *));
TYPE(&xiaotai_live_video_ui_installed, bool (*)(xiaotai_live_video_source_t *));
TYPE(&xiaotai_live_ui_companion_bind, bind_fn);
TYPE(&xiaotai_live_ui_reset, void (*)(void));
TYPE(&((xiaotai_live_ui_provider_t *)0)->cleanup, void (**)(void));

#ifdef __cplusplus
/* Function pointer types alone do not check language linkage. */
extern "C" {
xiaotai_err_t xiaotai_hal_live_accel_borrow(loan_t *);
xiaotai_err_t xiaotai_hal_live_accel_release(loan_t *);
bool xiaotai_live_ui_installed(xiaotai_live_display_t *);
bool xiaotai_live_video_ui_installed(xiaotai_live_video_source_t *);
xiaotai_err_t xiaotai_live_ui_companion_bind(const xiaotai_ui_surface_accel_t *, void *,
                                             xiaotai_live_ui_provider_t *);
void xiaotai_live_ui_reset(void);
}
constexpr loan_t empty_loan{};
static_assert(!empty_loan.ops.fill && !empty_loan.ops.blit && !empty_loan.ctx, "empty loan");
#endif

/* Fixture for a fresh RGB565 target with a paired video source and
 * optional acceleration. The host replay links the real providers. */
void check_live_accel_contract(const xiaotai_live_video_source_t *video)
{
    loan_t loan = {{NULL, NULL}, NULL};
    uint32_t needs;
    xiaotai_live_display_t display;
    xiaotai_live_ui_provider_t ui = {{0, 0, NULL, NULL, 0}, NULL};
    assert(xiaotai_hal_live_accel_borrow(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_live_accel_release(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_live_accel_borrow(&loan) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_live_prepare(&needs, &display) == XIAOTAI_OK);
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    assert(xiaotai_live_video_ui_install(video) == XIAOTAI_OK);
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_ui_companion_bind(NULL, &needs, &ui) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_ui_companion_bind(&loan.ops, &needs, &ui) == XIAOTAI_ERR_INVALID_ARG);
    assert(!ui.cleanup && !ui.options.ui_app);

    loan_t invalid = {{NULL, NULL}, &needs};
    assert(xiaotai_hal_live_accel_borrow(&invalid) == XIAOTAI_ERR_INVALID_ARG);
    assert(invalid.ctx == &needs);
    const xiaotai_err_t result = xiaotai_hal_live_accel_borrow(&loan);
    if (result == XIAOTAI_OK) {
        loan_t copy = loan;
        assert(loan.ops.fill || loan.ops.blit);
        assert(xiaotai_hal_live_accel_borrow(&loan) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_hal_live_accel_release(&copy) == XIAOTAI_ERR_INVALID_STATE);
        assert(loan.ops.fill == copy.ops.fill && loan.ops.blit == copy.ops.blit && loan.ctx == copy.ctx);
    } else {
        assert(result == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(!loan.ops.fill && !loan.ops.blit && !loan.ctx);
    }
    assert(xiaotai_live_ui_companion_bind(&loan.ops, loan.ctx, &ui) == XIAOTAI_OK);
    assert(ui.options.version == XIAOTAI_LIVE_OPTIONS_VERSION && ui.options.size == sizeof(ui.options));
    assert(ui.options.ui_app && ui.cleanup);
    void (*cleanup)(void) = ui.cleanup;
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_ERR_INVALID_STATE);
    assert(ui.cleanup == cleanup);
    assert(ui.options.ui_app(NULL) == XIAOTAI_ERR_INVALID_ARG);
    /* Roll back before framework start, then replay teardown and rebind in software. */
    cleanup();
    cleanup();
    assert(xiaotai_live_ui_installed(NULL));
    assert(xiaotai_hal_live_accel_release(&loan) == XIAOTAI_OK);
    assert(!loan.ops.fill && !loan.ops.blit && !loan.ctx);
    assert(xiaotai_hal_live_accel_release(&loan) == XIAOTAI_OK);
    xiaotai_live_ui_reset();
    xiaotai_live_ui_reset();
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    assert(xiaotai_live_ui_companion_bind(NULL, NULL, &ui) == XIAOTAI_OK);
    xiaotai_application_t app;
    assert(ui.options.ui_app(&app) == XIAOTAI_OK);
    assert(ui.options.ui_app(&app) == XIAOTAI_ERR_INVALID_STATE);
    ui.cleanup();
    xiaotai_live_ui_reset();
}
