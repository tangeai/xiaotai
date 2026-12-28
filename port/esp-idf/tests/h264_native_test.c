// SPDX-License-Identifier: MIT
#include "esp_h264_enc_single_hw.h"
#include "codec_internal.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static struct test_encoder { bool live, running; } device;
static struct test_control params;
static unsigned fault_step, step, closes, deletes, forces;
static esp_h264_err_t fault, close_error, delete_error;
static const xiaotai_stream_config_t cfg = {sizeof(cfg), 0, XIAOTAI_CODEC_H264_ENCODE,
                                            XIAOTAI_FORMAT_YUV420_PAIRED, 320, 238, 0, 0};
static const xiaotai_codec_h264_config_t options = {sizeof(options), 240, 15, 30, 400000, 18, 40, 0};
static _Alignas(128) uint8_t raw[320 * 240 * 3 / 2], output[512];

bool native_external(void) { return true; }
bool native_address(const void *p) { return p != NULL; }

esp_h264_err_t esp_h264_enc_hw_new(const esp_h264_enc_cfg_hw_t *c, esp_h264_enc_handle_t *out)
{
    assert(!device.live && c->pic_type == ESP_H264_RAW_FMT_O_UYY_E_VYY);
    assert(c->res.width == 320 && c->res.height == 238 && c->gop == 30 && c->fps == 15);
    assert(c->rc.bitrate == 400000 && c->rc.qp_min == 18 && c->rc.qp_max == 40);
    step = 1;
    if (fault_step == step) {
        *out = NULL;
        return fault;
    }
    device.live = true;
    *out = &device;
    return ESP_H264_ERR_OK;
}
esp_h264_err_t esp_h264_enc_hw_get_param_hd(esp_h264_enc_handle_t e, esp_h264_enc_param_hw_handle_t *out)
{
    assert(e == &device && e->live && step == 1);
    step = 2;
    *out = fault_step == step ? NULL : &params;
    return fault_step == step ? fault : ESP_H264_ERR_OK;
}
esp_h264_err_t esp_h264_enc_open(esp_h264_enc_handle_t e)
{
    assert(e == &device && e->live && step == 2);
    step = 3;
    if (fault_step == step) return fault;
    e->running = true;
    return ESP_H264_ERR_OK;
}
esp_h264_err_t esp_h264_enc_force_idr(int *control)
{
    assert(device.running && control == &params.base);
    ++forces;
    return ESP_H264_ERR_OK;
}
esp_h264_err_t esp_h264_enc_process(esp_h264_enc_handle_t e, esp_h264_enc_in_frame_t *in,
                                     esp_h264_enc_out_frame_t *out)
{
    assert(e == &device && e->running && forces == 1);
    assert(in->raw_data.buffer == raw && in->raw_data.len == sizeof raw && in->pts == 3456);
    assert(out->raw_data.buffer == output && out->raw_data.len == sizeof output);
    static const uint8_t key[] = {0,0,1,0x67,1, 0,0,1,0x68,2, 0,0,1,0x65,3};
    memcpy(output, key, sizeof key);
    out->length = sizeof key;
    return ESP_H264_ERR_OK;
}
esp_h264_err_t esp_h264_enc_close(esp_h264_enc_handle_t e)
{
    assert(e == &device && e->running);
    ++closes;
    if (!close_error) e->running = false;
    return close_error;
}
esp_h264_err_t esp_h264_enc_del(esp_h264_enc_handle_t e)
{
    assert(e == &device && e->live && !e->running);
    ++deletes;
    if (!delete_error) e->live = false;
    return delete_error;
}

static void rejected(const xiaotai_codec_h264_ops_t *ops, unsigned where, esp_h264_err_t raw_error,
                     xiaotai_err_t expected)
{
    const char *steps[] = {NULL, "esp_h264_enc_hw_new", "esp_h264_enc_hw_get_param_hd", "esp_h264_enc_open"};
    unsigned before = deletes;
    fault_step = where;
    fault = raw_error;
    xiaotai_stream_t *s = NULL;
    uint32_t in = 11, out = 17;
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    xiaotai_err_t err = ops->open_h264(&cfg, &options, &s, &in, &out);
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    char line[256], diagnostic[192];
    assert(fgets(line, sizeof line, log));
    fclose(log);
    snprintf(diagnostic, sizeof diagnostic,
             "E (h264) %s failed: res=320x238 bitrate_bps=400000 fps=15 err=%d internal_largest_free=45056",
             steps[where], (int)raw_error);
    assert(strstr(line, diagnostic));
    assert(step == where && err == expected && !s && in == 11 && out == 17);
    assert(!device.live && !closes && deletes == before + (where > 1) && !xiaotai_mem_host_outstanding());
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = codec_query();
    assert(cap && cap->ops_size >= sizeof(xiaotai_codec_h264_ops_t));
    const xiaotai_codec_h264_ops_t *ops = cap->ops;
    const xiaotai_stream_ops_t *io = &ops->base.base.stream;
    xiaotai_mem_host_set_free(131072, 45056);
    rejected(ops, 1, ESP_H264_ERR_MEM, XIAOTAI_ERR_NO_MEM);
    rejected(ops, 1, ESP_H264_ERR_OK, XIAOTAI_FAIL);
    rejected(ops, 2, ESP_H264_ERR_ARG, XIAOTAI_ERR_INVALID_ARG);
    rejected(ops, 2, ESP_H264_ERR_OK, XIAOTAI_FAIL);
    rejected(ops, 3, ESP_H264_ERR_TIMEOUT, XIAOTAI_ERR_TIMEOUT);
    rejected(ops, 3, ESP_H264_ERR_OVERFLOW, XIAOTAI_ERR_INVALID_SIZE);
    rejected(ops, 3, ESP_H264_ERR_UNSUPPORTED, XIAOTAI_ERR_NOT_SUPPORTED);
    rejected(ops, 3, ESP_H264_ERR_FAIL, XIAOTAI_FAIL);
    rejected(ops, 3, (esp_h264_err_t)-99, XIAOTAI_FAIL);

    fault_step = 0;
    uint32_t in, out, n;
    xiaotai_stream_t *s;
    assert(!ops->open_h264(&cfg, &options, &s, &in, &out) && device.running);
    const xiaotai_buffer_t b = {sizeof(b), sizeof raw, 3456789, sizeof raw, 480, 0, 0, 320, 238};
    xiaotai_job_t *job;
    xiaotai_err_t status;
    assert(!ops->submit_h264(s, raw, &b, 1, output, sizeof output, &job));
    assert(!io->wait(job, 0, &status, &n) && !status && n == 15);
    unsigned before = deletes;
    close_error = ESP_H264_ERR_TIMEOUT;
    assert(io->close(s, 0) == XIAOTAI_ERR_TIMEOUT && closes == 1 && deletes == before && device.running);
    close_error = ESP_H264_ERR_OK;
    delete_error = ESP_H264_ERR_FAIL;
    assert(io->close(s, 0) == XIAOTAI_FAIL && closes == 2 && deletes == before + 1 && device.live);
    delete_error = ESP_H264_ERR_OK;
    assert(!io->close(s, 0) && closes == 2 && deletes == before + 2 && !device.live);
    assert(!xiaotai_mem_host_outstanding());
    return 0;
}
