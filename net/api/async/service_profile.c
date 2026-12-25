// SPDX-License-Identifier: MIT
/* Device profiles are encoded here, beside the authenticated service.
 * The version rules match VERSION and the 3.0 protocol profile. */
#include "service_internal.h"
#include "xiaotai/json.h"
#include <stdio.h>
#include <string.h>

static bool utf8(const char *text)
{
    const unsigned char *p=(const unsigned char *)text;
    while (*p) {
        unsigned c=*p++;
        if (c<0x80) continue;
        if (c<0xc2 || c>0xf4) return false;
        if ((c==0xe0 && *p<0xa0) || (c==0xed && *p>=0xa0) ||
            (c==0xf0 && *p<0x90) || (c==0xf4 && *p>=0x90)) return false;
        unsigned more=c<0xe0?1:c<0xf0?2:3;
        while (more--) if ((*p++&0xc0)!=0x80) return false;
    }
    return true;
}
static int version_split(const char *v,char core[24],unsigned *build)
{
    const char *p=v;
    for (int i=0;i<3;++i) {
        if (i && *p++!='.') return XIAOTAI_ERR_INVALID_ARG;
        size_t n=strspn(p,"0123456789");
        if (!n || n>5 || (*p=='0' && n>1)) return XIAOTAI_ERR_INVALID_ARG;
        p+=n;
    }
    size_t n=(size_t)(p-v);
    memcpy(core,v,n);
    core[n]=0;
    if (!*p) *build=1000;
    else if (!strcmp(p,"-dev")) *build=0;
    else {
        if (strncmp(p,"-rc.",4)) return XIAOTAI_ERR_INVALID_ARG;
        p+=4;
        size_t digits=strspn(p,"0123456789");
        if (!digits || digits>3 || *p=='0' || p[digits]) return XIAOTAI_ERR_INVALID_ARG;
        *build=0;
        while (*p) *build=*build*10+(unsigned)(*p++-'0');
    }
    return XIAOTAI_OK;
}

static int encode_profile(const XtService *s,const xiaotai_cloud_service_profile_fields *f,
                          char *body,size_t capacity,size_t *length)
{
    if (!f) return XIAOTAI_ERR_INVALID_ARG;
#define CHECK(name) do { if (!memchr(f->name,0,sizeof(f->name))) return XIAOTAI_ERR_INVALID_SIZE; \
                         if (!utf8(f->name)) return XIAOTAI_ERR_INVALID_ARG; } while (0)
    CHECK(chip);
    CHECK(board);
    CHECK(hw_rev);
    CHECK(family);
    CHECK(version);
#undef CHECK
    if (!f->chip[0] || !f->board[0]) return XIAOTAI_ERR_INVALID_ARG;
    char version[24];
    unsigned build;
    int rc=version_split(f->version,version,&build);
    if (rc) return rc;
    char profiles[1536];
    int n=snprintf(profiles,sizeof(profiles),"{"
        "\"stream\":{\"up_audio_streamid\":10,\"up_video_streamid\":11,"
        "\"down_audio_streamid\":14,\"down_video_streamid\":15,\"up_audio_mt\":[\"alaw\"],"
        "\"up_video_mt\":[\"h264\"],\"down_audio_mt\":[\"opus\"],\"down_video_mt\":[],"
        "\"audio_rate\":16000,\"audio_channels\":1},"
        "\"call\":{\"up_audio_mt\":[\"alaw\"],\"up_video_mt\":[\"h264\"],"
        "\"down_audio_mt\":[\"opus\"],\"down_video_mt\":[\"mjpeg\"],"
        "\"audio_rate\":16000,\"audio_channels\":1,\"no_video\":false},"
        "\"voip\":{\"screen_width\":%d,\"screen_height\":%d,\"camera_rotation\":%d,"
        "\"aspect_ratio\":1.333333333,\"object_fit\":\"contain\",\"hor_mirror\":false,"
        "\"vert_mirror\":false,\"audio_rate\":8000,\"audio_channels\":1,\"up_video_mt\":\"h264\","
        "\"down_video_mt\":\"mjpeg\",\"down_audio_mt\":\"alaw\",\"video_res_mode\":\"auto\","
        "\"no_video\":false,\"calling_timeout_sec\":30}}",
        s->screen_width>0?s->screen_width:320,
        s->screen_height>0?s->screen_height:240,s->camera_rotation);
    if (n<0 || (size_t)n>=sizeof(profiles)) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w,body,capacity);
    xiaotai_json_object_begin(&w,NULL);
    xiaotai_json_object_begin(&w,"hardware");
    xiaotai_json_put_string(&w,"chip_model",f->chip);
    xiaotai_json_put_string(&w,"board_model",f->board);
    if (f->hw_rev[0]) xiaotai_json_put_string(&w,"hw_rev",f->hw_rev);
    xiaotai_json_object_end(&w);
    if (f->family[0]) xiaotai_json_put_string(&w,"firmware_family",f->family);
    xiaotai_json_put_string(&w,"firmware_version",version);
    xiaotai_json_put_int(&w,"build_number",build);
    xiaotai_json_put_raw(&w,"profiles",profiles,(size_t)n);
    xiaotai_json_object_end(&w);
    return xiaotai_json_writer_end(&w,length);
}

int xt_service_profile(XtService *s,const xiaotai_cloud_service_profile_fields *f,XtCloudEvent *out)
{
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    if (!s->logged_in) return xt_service_end(s,XIAOTAI_ERR_INVALID_STATE);
    size_t size=0;
    char body[3072];
    rc=encode_profile(s,f,body,sizeof(body),&size);
    if (!rc) {
        XtOrigin origin;
        xiaotai_api_t api=xt_http_api(s,&origin,s->endpoints.device);
        xiaotai_api_result_t result={0};
        rc=xiaotai_api_profile(&api,origin.canonical,s->token,body,size,&result);
        if (out) {
            out->status=result.status;
            if (result.has_code) out->code=(int)result.code;
        }
        xt_service_wipe(s->reply->bytes,sizeof(s->reply->bytes));
    }
    return xt_service_end(s,rc);
}
