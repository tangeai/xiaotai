/* SPDX-License-Identifier: MIT
 * Local recorder. Capture never waits on LittleFS or the recognition service.
 * Uploads require an explicit long press or a tap on the upload button. */
#include "internal.h"
#include "transport.h"
#include "audio_device.h"
#include "tirtc_runtime.h"
#include "tirtc_ai.h"
#include "tirtc_calls.h"
#include "remote/tirtc_remote.h"
#include "tirtc_ui.h"
#include "tirtc_preferences.h"
#include "liot_os.h"
#include "liot_fs_api.h"
#include "liot_log.h"
#include "opus.h"
#include <string.h>

/* Only the writer owns Flash. The producer reserves one slot before
 * collecting a batch. Nothing can overwrite an uncommitted packet. */
#define RAM_HEADROOM (1792U * 1024U)
/* Reserve enough batches for the frozen PCM ring, including a short
 * batch at a clip boundary. The normal writer backlog limit is unchanged. */
#define REC_QUEUE_SLOTS (REC_QUEUE_DEPTH + 1U + \
    (DEMO_AI_AUDIO_RECORDER_FRAMES+REC_COMMIT_FRAMES-1U)/REC_COMMIT_FRAMES)
typedef struct {
    rec_batch_t queue[REC_QUEUE_SLOTS];
    uint32_t produced, evicted;
    unsigned read, count;
    const char *error;
    bool done;
} capture_t;

static bool worker_live, admitted;
static rec_view_t view;
static volatile bool stop, leave, retry, discard, cancelled, pause_requested, upload_requested;

/* Wall time and Opus duration may diverge if the modem stalls capture.
 * Freeze on the key or touch, before draining the sealed PCM tail. */
static uint32_t capture_since;
static uint32_t elapsed_locked(void)
{
    if (view.state!=REC_CAPTURING || stop || pause_requested) return view.elapsed_ms;
    return view.elapsed_ms + (liot_rtos_get_running_time()-capture_since);
}

void rec_view(rec_view_t *out)
{
    liot_rtos_enter_critical();
    *out = view;
    out->elapsed_ms = elapsed_locked();
    liot_rtos_exit_critical();
}

static void show(rec_state_t state, const char *detail, bool can_retry)
{
    liot_rtos_enter_critical();
    view.elapsed_ms = elapsed_locked();
    if (state == REC_CAPTURING) capture_since = liot_rtos_get_running_time();
    view.state = state;
    view.detail = detail;
    view.retry = can_retry;
    view.confirm = false;
    if (state == REC_CONNECT || state == REC_SAVING) view.percent = 0;
    if (state == REC_ACCEPTED) view.percent = 100;
    liot_rtos_exit_critical();
}

/* Seal at the UI event, not after the encoder next gets scheduled. */
static void end_input_locked(bool upload)
{
    view.elapsed_ms = elapsed_locked();
    (void)demo_ai_audio_recorder_seal_locked();
    stop=true;
    upload_requested=upload;
}

/* Accept the first choice only. The key never confirms a deletion. */
static void choose_locked(rec_action_t action)
{
    if (view.state == REC_CAPTURING || view.state == REC_PAUSED) {
        if (stop) return;
        if (action == REC_FINISH) end_input_locked(true);
        else if (action == REC_PAUSE && view.state==REC_CAPTURING) {
            view.elapsed_ms = elapsed_locked();
            (void)demo_ai_audio_recorder_seal_locked();
            pause_requested=true;
        } else if (action == REC_RESUME && view.state==REC_PAUSED) pause_requested=false;
        return;
    }
    if ((view.state != REC_FAILED && view.state != REC_PENDING &&
         view.state != REC_SAVE_FAILED && view.state != REC_DAMAGED) ||
        leave || retry || discard || cancelled) return;
    if (view.confirm) {
        if (action == REC_DISCARD_YES) discard = true;
        if (action == REC_DISCARD_NO) view.confirm = false;
    } else if (action == REC_BACK) leave = true;
    else if (view.retry && action == REC_SEND) retry = true;
    else if ((view.retry || view.state == REC_DAMAGED) && action == REC_DISCARD) view.confirm = true;
}

void rec_choose(rec_action_t action)
{
    liot_rtos_enter_critical();
    choose_locked(action);
    liot_rtos_exit_critical();
}

void rec_hold(void)
{
    liot_rtos_enter_critical();
    if (view.state == REC_CAPTURING || view.state == REC_PAUSED || view.state == REC_PREPARE) {
        if (!stop) end_input_locked(true);
    }
    else choose_locked(view.retry ? REC_SEND : REC_BACK);
    liot_rtos_exit_critical();
}

void rec_leave(void)
{
    rec_choose(REC_BACK);
}

/* A forced page change must not publish HOME with a live microphone.
 * Let the worker drain and release before navigating. An HTTP request
 * owns no audio and may finish cancelling after the page disappears. */
bool rec_page_lost(void)
{
    liot_rtos_enter_critical();
    bool idle=view.state==REC_IDLE;
    bool release=admitted && (view.state==REC_CONNECT || view.state==REC_SENDING ||
                             view.state==REC_ACCEPTED);
    if (!idle) {
        cancelled=true;
        end_input_locked(false);
    }
    if (release) admitted=false;
    liot_rtos_exit_critical();
    if (release) demo_tirtc_recorder_release();
    return idle || release;
}

bool rec_cancelled(void)
{
    return cancelled;
}

void rec_progress(unsigned percent)
{
    liot_rtos_enter_critical();
    if (view.state == REC_CONNECT || view.state == REC_SENDING) {
        view.state = REC_SENDING;
        if (percent > view.percent) view.percent = percent < 100U ? percent : 99U;
    }
    liot_rtos_exit_critical();
}

/* Meter only. Subtract the ADC offset and use mean absolute deviation
 * so a single spike cannot light up an entire column. Never alter PCM. */
static unsigned wave_energy(const int16_t *pcm)
{
    int sum=0;
    for (unsigned i=0; i<REC_FRAME; ++i) sum+=pcm[i];
    int center=sum/(int)REC_FRAME;
    unsigned total=0;
    for (unsigned i=0; i<REC_FRAME; ++i) {
        int d=pcm[i]-center;
        total+=(unsigned)(d<0 ? -d : d);
    }
    return total/REC_FRAME;
}

static uint8_t level(unsigned energy)
{
    /* Leave low-level room noise on the baseline. Keep headroom for
     * louder syllables without applying a gate to the recording. */
    if (energy<=160U) return 0;
    energy-=160U;
    return (uint8_t)(100U*energy/(energy+1150U));
}

/* Only the final drain is muxed. A shallow Opus encoder copy makes
 * every checkpoint playable without advancing the live stream. */
static bool publish(capture_t *q, rec_batch_t *b, const OpusEncoder *encoder,
                    OpusEncoder *copy, size_t size)
{
    static const int16_t silence[REC_FRAME]={0};
    if (!b->frames) return true;
    memcpy(copy,encoder,size);
    if (opus_encode(copy,silence,REC_FRAME,b->data+b->frames*REC_BYTES,REC_BYTES)!=REC_BYTES)
        return false;
    liot_rtos_enter_critical();
    ++q->count;
    view.lagging=q->count>1U;
    liot_rtos_exit_critical();
    return true;
}

static const char *close_input(demo_ai_audio_lease_t *lease)
{
    bool stopped=false;
    uint32_t lost=demo_ai_audio_recorder_lost(lease);
    if (lost) liot_trace("[REC] input overrun frames=%lu\r\n",(unsigned long)lost);
    for (unsigned i=0; i<12U; ++i) {
        int rc=stopped ? 0 : demo_ai_audio_stop(lease);
        if (!rc) {
            stopped=true;
            rc=demo_ai_audio_release(lease);
            if (!rc) return lost ? "采集有中断，请核对录音" : NULL;
        }
        if (rc!=DEMO_AI_AUDIO_ERR_BUSY) break;
        liot_rtos_task_sleep_ms(20);
    }
    demo_ai_audio_defer_recorder(lease);
    return "音频正在恢复，请稍后重试";
}

static void capture(void *arg)
{
    capture_t *q=arg;
    demo_ai_audio_lease_t lease=DEMO_AI_AUDIO_LEASE_INIT;
    tirtc_preferences_t p;
    int16_t pcm[REC_FRAME];
    unsigned peak=0, last_energy=0, misses=0;
    rec_batch_t *batch=NULL;
    int size=opus_encoder_get_size(1);
    OpusEncoder *copy=NULL;
    bool active=false;
    int error=0;
    opus_int32 delay=0;
    const char *failure=NULL;
    OpusEncoder *encoder=NULL;
    tirtc_preferences_snapshot_t settings;
    tirtc_preferences_get_snapshot(&settings);
    if (!settings.initialized || settings.load_pending || settings.load_error) {
        failure="请先检查麦克风设置";
        goto done;
    }
    if (stop) goto done;
    encoder=opus_encoder_create(REC_RATE,1,OPUS_APPLICATION_VOIP,&error);
    if (!encoder || error!=OPUS_OK || size<=0 || !(copy=liot_rtos_malloc((size_t)size)) ||
        opus_encoder_ctl(encoder,OPUS_SET_BITRATE(16000))!=OPUS_OK ||
        opus_encoder_ctl(encoder,OPUS_SET_VBR(0))!=OPUS_OK ||
        opus_encoder_ctl(encoder,OPUS_SET_DTX(0))!=OPUS_OK ||
        opus_encoder_ctl(encoder,OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE))!=OPUS_OK ||
        opus_encoder_ctl(encoder,OPUS_SET_COMPLEXITY(0))!=OPUS_OK ||
        opus_encoder_ctl(encoder,OPUS_GET_LOOKAHEAD(&delay))!=OPUS_OK ||
        delay!=(int)REC_DRAIN_SAMPLES) {
        failure="录音编码不可用";
        goto done;
    }
    for (;;) {
        liot_rtos_enter_critical();
        bool ending=stop || pause_requested;
        bool drain=ending && active && demo_ai_audio_recorder_seal_locked();
        liot_rtos_exit_critical();
        if (ending && !drain) {
            if (stop) break;
            if (active) {
                failure=close_input(&lease);
                active=false;
            }
            if (batch && !publish(q,batch,encoder,copy,(size_t)size)) failure="音频编码失败";
            batch=NULL;
            if (failure) break;
            peak=last_energy=misses=0;
            show(REC_PAUSED,"保存中",false);
            while (pause_requested && !stop) liot_rtos_task_sleep_ms(15);
            if (!stop) show(REC_PREPARE,NULL,false);
            continue;
        }
        if (!batch) {
            liot_rtos_enter_critical();
            if (q->count<(drain ? REC_QUEUE_SLOTS : REC_QUEUE_DEPTH))
                batch=&q->queue[(q->read+q->count)%REC_QUEUE_SLOTS];
            else if (active) {
                end_input_locked(false);
                failure="本地写入过慢，已停止录音";
            }
            liot_rtos_exit_critical();
            if (!batch) {
                if (drain) break;
                /* A rapid resume may overtake the previous save. Wait
                 * before opening the microphone, never during capture. */
                if (!active) liot_rtos_task_sleep_ms(10);
                continue;
            }
            batch->start=q->produced%REC_CLIP;
            batch->frames=0;
        }
        if (!active || (!drain && !(q->produced%REC_FPS))) {
            tirtc_preferences_get(&p);
            if (!p.mic_enabled || !p.mic_gain) { failure="麦克风已关闭"; break; }
        }
        if (!active) {
            if (demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_RECORDER,&lease)) {
                failure="音频正在使用";
                break;
            }
            active=true;
            error=demo_ai_audio_prepare_session(&lease,0,p.mic_gain);
            if (error) { failure="麦克风启动失败"; break; }
            if (stop || pause_requested) continue;
            show(REC_CAPTURING,NULL,false);
        }
        error=demo_ai_audio_record_20ms(&lease,pcm);
        /* A successful read belongs to this take even if Pause or Finish
         * arrived while the frame was in flight. */
        if (error) {
            if (!drain && (stop || pause_requested) && error==DEMO_AI_AUDIO_ERR_CAPTURE_TIMEOUT) {
                error=0;
                continue;
            }
            if ((error==DEMO_AI_AUDIO_ERR_CAPTURE_TIMEOUT || error==DEMO_AI_AUDIO_ERR_BUSY) &&
                ++misses<DEMO_AI_AUDIO_RECORDER_MISS_LIMIT) {
                liot_rtos_task_sleep_ms(5);
                continue;
            }
            failure="麦克风采集停止";
            break;
        }
        misses=0;
        if (opus_encode(encoder,pcm,REC_FRAME,batch->data+batch->frames*REC_BYTES,
                        REC_BYTES)!=REC_BYTES) {
            failure="音频编码失败";
            break;
        }
        ++batch->frames;
        /* Two neighbouring 20 ms frames must support a peak. Reject
         * isolated ADC startup clicks without filtering the recording. */
        unsigned energy=wave_energy(pcm);
        unsigned sustained=energy<last_energy ? energy : last_energy;
        last_energy=energy;
        if (sustained>peak) peak=sustained;
        liot_rtos_enter_critical();
        ++q->produced;
        view.seconds=q->produced/REC_FPS;
        view.kept_seconds=(q->produced-q->evicted)/REC_FPS;
        view.rolled=q->evicted>0;
        if (!(q->produced%5U)) {
            memmove(view.wave,view.wave+1,REC_BARS-1U);
            view.wave[REC_BARS-1U]=level(peak);
            ++view.wave_tick;
            peak=0;
        }
        liot_rtos_exit_critical();
        /* Keep at most half a second per journal batch. The writer
         * synchronizes with a newly armed receive descriptor. */
        unsigned limit=REC_COMMIT_FRAMES;
        if (batch->frames==limit || batch->start+batch->frames==REC_CLIP) {
            bool ok=publish(q,batch,encoder,copy,(size_t)size);
            batch=NULL;
            if (!ok) { failure="音频编码失败"; break; }
        }
        /* Bound the time a backlog of ready PCM can starve UI and keys. */
        if (!drain && !(q->produced%4U)) liot_rtos_task_sleep_ms(1U);
    }
    show(REC_SAVING,NULL,false);
    if (active) {
        const char *reason=close_input(&lease);
        if (reason) failure=reason;
    }
    if (batch && !publish(q,batch,encoder,copy,(size_t)size)) failure="音频编码失败";
done:
    if (copy) {
        memset(copy,0,(size_t)size);
        liot_rtos_free(copy);
    }
    if (encoder) opus_encoder_destroy(encoder);
    liot_rtos_enter_critical();
    q->error=failure;
    q->done=true;
    liot_rtos_exit_critical();
    liot_rtos_task_delete(NULL);
}


static void retained(const rec_store_t *s)
{
    liot_rtos_enter_critical();
    view.kept_seconds = s->frames / REC_FPS;
    view.rolled = s->rolled;
    liot_rtos_exit_critical();
}

static void saved_progress(unsigned saved, unsigned total)
{
    liot_rtos_enter_critical();
    if (view.state==REC_SAVING && total)
        view.percent=(uint8_t)(100U*saved/total);
    liot_rtos_exit_critical();
}

static bool await_action(rec_state_t state, const char *detail, const rec_store_t *recording);

static bool finish_take(rec_store_t *s)
{
    if (rec_finish_store(s,saved_progress)) return true;
    /* Compacting is optional. If a second copy would not fit, or its
     * rename failed, the entire journal can still stream as one Ogg. */
    rec_store_t saved;
    if (cancelled || !rec_scan(&saved,s->owner) || !saved.count ||
        saved.frames!=s->frames || saved.damaged || saved.original_bytes ||
        memcmp(saved.file[0].id,s->file[0].id,sizeof(saved.file[0].id))) return false;
    *s=saved;
    return true;
}

static const char *record(rec_store_t *s)
{
    capture_t cache={0}, *q=&cache;
    if (!rec_begin_store(s) ||
        liot_xPortGetFreeHeapSize()<=RAM_HEADROOM ||
        liot_xPortGetMaximumFreeBlockSize()<96U*1024U) return "可用录音空间不足";
    liot_task_t task=NULL;
    liot_rtos_enter_critical();
    bool start=!cancelled && !stop;
    liot_rtos_exit_critical();
    if (!start) return NULL;
    if (liot_rtos_task_create(&task,96U*1024U,9,"hm_capture",capture,q) || !task) {
        return "录音启动失败";
    }
    uint32_t committed=0;
    bool failed=false;
    for (;;) {
        liot_rtos_enter_critical();
        bool finished=q->done;
        rec_batch_t *b=q->count ? &q->queue[q->read] : NULL;
        if (!b && view.state==REC_PAUSED && pause_requested && !stop)
            view.detail=committed ? "已保存" : "暂无录音";
        liot_rtos_exit_critical();
        if (failed) {
            /* Do not drop a failed batch, even after a short write. Stop
             * the producer first, then let the user retry that exact tail. */
            if (!finished) { liot_rtos_task_sleep_ms(10); continue; }
            if (cancelled || !await_action(REC_SAVE_FAILED,"未写完，请重试保存",s)) {
                cancelled=true;
                break;
            }
            failed=false;
        }
        if (b) {
            bool written=false;
            for (unsigned i=0;i<3U && !written;++i) {
                if (i) liot_rtos_task_sleep_ms(40U*i);
#if TIRTC_RECORDER_DMA
                demo_ai_audio_recorder_sync_window();
#endif
                written=rec_write_batch(s,b);
            }
            if (!written) {
                liot_rtos_enter_critical();
                end_input_locked(false);
                liot_rtos_exit_critical();
                failed=true;
                continue;
            }
            liot_rtos_enter_critical();
            /* Count actual encoded audio still at risk immediately
             * before the writer credits a synced batch. This differs
             * from latency when the SDK delivers PCM irregularly. */
            uint32_t pending=q->produced-committed;
            committed+=b->frames;
            q->evicted=committed-s->frames;
            view.kept_seconds=(q->produced-q->evicted)/REC_FPS;
            view.rolled=s->rolled;
            q->read=(q->read+1U)%REC_QUEUE_SLOTS;
            --q->count;
            view.lagging=q->count>1U || pending>=REC_FPS;
            liot_rtos_exit_critical();
            continue;
        }
        if (finished) break;
        liot_rtos_task_sleep_ms(10);
    }
    const char *failure=q->error;
    if (!demo_ai_audio_settle_recorder()) {
        liot_trace("[REC] audio release not confirmed\r\n");
        if (!failure) failure="音频正在恢复，请稍后重试";
    }
    if (!cancelled && s->count) {
        if (committed!=q->produced) failure="录音不完整，请核对";
        while (!cancelled && !finish_take(s)) {
            if (cancelled || !await_action(REC_SAVE_FAILED,"本地录音校验失败",s)) {
                cancelled=true;
                break;
            }
        }
    }
    retained(s);
    memset(q,0,sizeof(*q));
    return failure;
}

static const char *reason(rec_result_t result)
{
    switch (result) {
    case REC_FORMAT: return "会议纪要不支持此格式";
    case REC_CONFLICT: return "配置或任务有变化，请重试";
    case REC_DAMAGED_FILE: return "录音校验失败，已保留";
    case REC_UNAVAILABLE: return "会议纪要服务暂不可用";
    case REC_PARAMETER: return "平台拒收 (400)，录音已保留";
    case REC_LIMIT: return "整条录音超过大小限制";
    case REC_OLD_PARTIAL: return "旧版已上传部分，请核对";
    case REC_DISABLED: return "请在平台开启 AI 会议纪要";
    case REC_QUOTA: return "识别额度不足";
    case REC_OFFLINE: return "网络未连接";
    case REC_TRANSPORT: return "连接失败，录音已保留";
    case REC_NO_MEMORY: return "可用内存不足";
    case REC_CHANGED: return "设备绑定已变化";
    case REC_IO: return "本地文件读写失败";
    case REC_INVALID: return "请检查识别配置";
    default: return "服务器未确认上传";
    }
}

static bool discard_recording(const rec_store_t *recording)
{
    uint8_t owner[REC_OWNER];
    rec_store_t found;
    if (!recording->count || !rec_binding_hash(owner) ||
        memcmp(owner, recording->owner, sizeof(owner)) ||
        !rec_scan(&found, owner) || !found.count ||
        memcmp(found.file[0].id, recording->file[0].id, sizeof(found.file[0].id))) return false;
    while (found.count) {
        if (cancelled || !rec_drop_first(&found)) return false;
    }
    return rec_reset_checkpoint() && rec_scan(&found, owner) && !found.count;
}

static bool await_action(rec_state_t state, const char *detail, const rec_store_t *recording)
{
    bool can_retry = state==REC_SAVE_FAILED || (state!=REC_DAMAGED && recording && recording->count);
    if (state==REC_SAVE_FAILED) upload_requested=false;
    show(state, detail, can_retry);
    while (!leave && !cancelled && !retry && !discard) liot_rtos_task_sleep_ms(40);
    liot_rtos_enter_critical();
    bool again = retry && can_retry && !leave && !cancelled;
    bool erase = discard && (can_retry || state==REC_DAMAGED) && !leave && !cancelled;
    view.confirm = view.retry = false;
    if (again) view.state = state==REC_SAVE_FAILED ? REC_SAVING : REC_CONNECT;
    if (erase) view.state = REC_REMOVING;
    retry = discard = false;
    liot_rtos_exit_critical();
    if (erase && !cancelled) {
        if (state==REC_DAMAGED || state==REC_SAVE_FAILED) {
            if (rec_purge_files()) return false;
        } else if (recording && discard_recording(recording)) return false;
        show(REC_FAILED, "清理失败，请重新进入", false);
        while (!leave && !cancelled) liot_rtos_task_sleep_ms(40);
    }
    return again;
}

static void run(void)
{
    tirtc_ui_page_t page;
    uint8_t owner[REC_OWNER];
    rec_store_t store;
    for (unsigned i=0; ; ++i) {
        if (cancelled || stop || i == 150U) return;
        if (tirtc_ui_get_rendered_page(&page) && page == TIRTC_PAGE_RECORDER) break;
        liot_rtos_task_sleep_ms(20);
    }
    if (!rec_binding_hash(owner)) {
        await_action(REC_FAILED, "请先绑定设备", NULL);
        return;
    }
    if (!rec_scan(&store, owner) || (!store.count && !rec_reset_checkpoint())) {
        if (rec_files_exist()) await_action(REC_DAMAGED, "录音损坏或读取失败", NULL);
        else await_action(REC_FAILED, "本地存储读取失败", NULL);
        return;
    }
    if (store.count) {
        retained(&store);
        liot_rtos_enter_critical();
        view.seconds = view.kept_seconds;
        liot_rtos_exit_critical();
        const char *note=store.original_bytes ? "录音受损，可上传原文件" :
                         store.damaged ? "录音受损，已恢复可用部分" :
                         store.recovered ? "已恢复上次保存的录音" :
                         store.rebound ? "绑定已变更，请确认上传" : "上次录音尚未上传";
        if (!await_action(REC_PENDING,note,&store)) return;
    } else {
        const char *failure = record(&store);
        if (cancelled) return;
        if (failure || !store.count) {
            if (!await_action(REC_FAILED, failure ? failure : "未录到声音", &store)) return;
        } else if (!upload_requested && !await_action(REC_PENDING,"录音已保存，请确认上传",&store)) {
            return;
        }
    }
    while (!cancelled) {
        show(REC_CONNECT, NULL, false);
        rec_result_t result = rec_upload(&store);
        if (cancelled) return;
        if (result == REC_OK && rec_scan(&store, owner) && !store.count) {
            show(REC_ACCEPTED, NULL, false);
            liot_rtos_task_sleep_ms(1100);
            return;
        }
        if (!await_action(REC_FAILED, result == REC_OK ? "本地清理失败" : reason(result),
                          &store)) return;
        if (!rec_scan(&store, owner) || !store.count) {
            await_action(REC_FAILED, "请检查本地录音", NULL);
            return;
        }
    }
}

static void finish_worker(void)
{
    demo_ai_audio_retry_recorder();
    liot_rtos_enter_critical();
    bool release=admitted;
    admitted=false;
    liot_rtos_exit_critical();
    if (release) demo_tirtc_recorder_release();
    /* Publish idle and re-arm the next long press in one operation. */
    liot_rtos_enter_critical();
    memset(&view,0,sizeof(view));
    worker_live=false;
    liot_rtos_exit_critical();
}

static void worker(void *arg)
{
    (void)arg;
    run();
    finish_worker();
    liot_rtos_task_delete(NULL);
}

const char *rec_open(void)
{
    liot_rtos_enter_critical();
    bool busy=worker_live;
    if (!busy) worker_live=true;
    liot_rtos_exit_critical();
    if (busy) return "录音正在退出，请稍后重试";
    if (!demo_tirtc_recorder_reserve()) {
        liot_rtos_enter_critical();
        worker_live=false;
        liot_rtos_exit_critical();
        return "音频忙，请稍后重试";
    }
    if (tirtc_ai_has_session() || tirtc_calls_has_session() || tirtc_remote_has_session()) {
        demo_tirtc_recorder_release();
        liot_rtos_enter_critical();
        worker_live=false;
        liot_rtos_exit_critical();
        return "请先结束通话或对讲";
    }
    liot_rtos_enter_critical();
    admitted=true;
    stop = leave = retry = discard = cancelled = pause_requested = upload_requested = false;
    memset(&view, 0, sizeof(view));
    view.state = REC_PREPARE;
    liot_rtos_exit_critical();
    liot_task_t task = NULL;
    if (liot_rtos_task_create(&task, 96U*1024U, 10, "hm_rec", worker, NULL) || !task) {
        finish_worker();
        return "录音任务启动失败";
    }
    return NULL;
}
