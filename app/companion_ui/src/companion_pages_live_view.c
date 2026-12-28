// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"

#include <stdio.h>
#include <string.h>

#if XIAOTAI_FEATURE_LIVE_VIEW

void companion_project_live_view(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *snap = &st->snap;
    static xiaotai_view_action_t actions[2];
    memset(actions, 0, sizeof actions);

    size_t n_act = 0U;
    if (snap->view_talkback != 0U) {
        actions[n_act++] = (xiaotai_view_action_t){
            .label = "结束对讲",
            .icon = XIAOTAI_ICON_STOP,
            .intent = COMP_INTENT_VIEW_TB_STOP,
            .role = (uint8_t)XIAOTAI_ROLE_PRIMARY,
            .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
        };
    }
    actions[n_act++] = (xiaotai_view_action_t){
        .label = "关闭查看",
        .icon = XIAOTAI_ICON_HANGUP,
        .intent = COMP_INTENT_VIEW_CLOSE,
        .role = (uint8_t)XIAOTAI_ROLE_BACK,
        .style = (uint8_t)XIAOTAI_STYLE_DESTRUCTIVE,
    };

    const char *sub = (snap->view.state == XIAOTAI_UI_SESSION_CONNECTING)
                          ? "正在建立实时画面…"
                          : (snap->view_talkback ? "远端双向对讲中" : "远端正在查看实时画面");

    xiaotai_view_t view = {
        .kind = XIAOTAI_VIEW_CALL,
        .id = "live.view",
        .title = "实时查看",
        .subtitle = sub,
        .text = snap->view_talkback ? "点击可主动结束对讲" : "实时监控中",
        .status = snap->view_talkback ? "对讲中" : "查看中",
        .actions = actions,
        .action_count = n_act,
        .timer_mode = (snap->view.state == XIAOTAI_UI_SESSION_ACTIVE)
                          ? (uint8_t)XIAOTAI_TIMER_ELAPSED
                          : (uint8_t)XIAOTAI_TIMER_NONE,
        .timer_s = (int32_t)snap->view.elapsed_s,
        .flags = snap->view_video && companion_video_available() ? XIAOTAI_VIEW_VIDEO : 0U,
        .layer = (uint8_t)XIAOTAI_LAYER_PAGE,
        .display = st->cfg.display,
    };
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_LIVE_VIEW);
}
#endif
