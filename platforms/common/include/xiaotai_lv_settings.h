#ifndef XIAOTAI_LV_SETTINGS_H
#define XIAOTAI_LV_SETTINGS_H
/* Both targets supply the same LVGL button and stepper constructors.
 * Board-specific actions stay behind the product_action_t mapping. */
typedef struct {
    lv_obj_t *volume, *sensitivity, *speaker, *microphone, *sleep, *ack;
} xt_settings_t;

static inline xt_settings_t xt_settings_create(lv_obj_t *screen)
{
    xt_settings_t controls = {0};
    controls.volume = make_settings_stepper(screen,"",40,ACTION_VOLUME_DOWN,ACTION_VOLUME_UP);
    controls.sensitivity = make_settings_stepper(screen,"",82,ACTION_MIC_SENSITIVITY_DOWN,ACTION_MIC_SENSITIVITY_UP);
    controls.speaker = make_button(screen,"",8,124,148,30,ACTION_SPEAKER_MUTE);
    controls.microphone = make_button(screen,"",164,124,148,30,ACTION_MIC_MUTE);
    controls.sleep = make_button(screen,"",8,160,148,30,ACTION_SLEEP);
    controls.ack = make_button(screen,"",164,160,148,30,ACTION_ACK_VOICE);
    return controls;
}

static inline void xt_settings_update(xt_settings_t controls, unsigned volume, unsigned sensitivity,
                                      bool speaker_muted, bool mic_muted, const char *sleep, bool male)
{
    char text[48];
    snprintf(text,sizeof(text),XIAOTAI_UI_VOLUME "  %u / 10",volume);
    lv_label_set_text(controls.volume,text);
    snprintf(text,sizeof(text),XIAOTAI_UI_SENSITIVITY "  %u / 5",sensitivity);
    lv_label_set_text(controls.sensitivity,text);
    snprintf(text,sizeof(text),"扬声器：%s",speaker_muted ? "已关闭" : "已开启");
    set_button_text(controls.speaker,text);
    snprintf(text,sizeof(text),"麦克风：%s",mic_muted ? "已关闭" : "已开启");
    set_button_text(controls.microphone,text);
    snprintf(text,sizeof(text),"自动息屏  %s",sleep);
    set_button_text(controls.sleep,text);
    snprintf(text,sizeof(text),"回应声：%s",male ? "男声" : "女声");
    set_button_text(controls.ack,text);
}
#endif
