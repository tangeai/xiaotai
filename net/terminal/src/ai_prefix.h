// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/media_frame.h"
#include <errno.h>
#include <string.h>

/* Transport owner only. A service may send its greeting before start_session
 * is acknowledged. Own the borrowed bytes until negotiation and admission,
 * never decode, time playout or wait in a transport callback. */
enum { PREFIX_PACKETS=256, PREFIX_BYTES=128*1024, PREFIX_FRAME=1500,
       PREFIX_AGE_MS=1000, PREFIX_BATCH=8 };

typedef struct {
    int64_t arrival;
    uint32_t timestamp;
    unsigned size;
} PrefixPacket;

typedef struct {
    uint32_t generation,ticket;
    unsigned head,count,offset,used;
    bool admitted; /* The current turn has reached the media sink. */
    unsigned rejected;
    PrefixPacket packets[PREFIX_PACKETS];
    uint8_t bytes[PREFIX_BYTES];
} AiPrefix;

static inline void prefix_clear(AiPrefix *q)
{
    if (q->count) memset(q->bytes,0,sizeof(q->bytes));
    q->head=q->count=q->offset=q->used=0;
    q->generation=q->ticket=0;
    q->admitted=false;
    q->rejected=0;
}

static inline int prefix_hold(AiPrefix *q,uint32_t generation,uint32_t ticket,
                              const xiaotai_media_frame_t *f,int64_t now)
{
    if (q->count && (generation!=q->generation || ticket!=q->ticket)) return -ESTALE;
    if (!f->size || f->size>PREFIX_FRAME) return -EMSGSIZE;
    if (q->count==PREFIX_PACKETS || f->size>PREFIX_BYTES-q->used) {
        ++q->rejected;
        return -ENOBUFS;
    }
    q->generation=generation;
    q->ticket=ticket;
    unsigned pos=(q->offset+q->used)%PREFIX_BYTES;
    unsigned n=(unsigned)f->size,first=n<PREFIX_BYTES-pos?n:PREFIX_BYTES-pos;
    memcpy(q->bytes+pos,f->data,first);
    if (first<n) memcpy(q->bytes,f->data+first,n-first);
    q->packets[(q->head+q->count)%PREFIX_PACKETS]=(PrefixPacket){now,f->timestamp_ms,n};
    q->used+=n;
    ++q->count;
    return 0;
}

static inline int prefix_drain(AiPrefix *q,bool confirmed,int64_t now)
{
    uint8_t wrapped[PREFIX_FRAME];
    for (unsigned i=0;i<PREFIX_BATCH && q->count;++i) {
        const PrefixPacket *item=&q->packets[q->head];
        bool expired=now<item->arrival || now-item->arrival>PREFIX_AGE_MS;
        if (!confirmed) return expired?-ETIMEDOUT:0;
        unsigned n=item->size,first=PREFIX_BYTES-q->offset;
        const uint8_t *data=q->bytes+q->offset;
        if (first<n) {
            memcpy(wrapped,data,first);
            memcpy(wrapped+first,q->bytes,n-first);
            data=wrapped;
        }
        const xiaotai_media_frame_t frame={.format=XIAOTAI_FRAME_OPUS_16K,
            .data=data,.size=n,.timestamp_ms=item->timestamp};
        xiaotai_frame_result_t rc=xiaotai_media_submit(q->generation,&frame);
        if (rc==XIAOTAI_FRAME_AGAIN) {
            /* Before the first admission, BEGIN or device startup may
             * still be pending. Never turn a full sink into a link error. */
            if (!q->admitted && !expired) break;
            ++q->rejected;
        } else if (rc==XIAOTAI_FRAME_OK) q->admitted=true;
        else return rc==XIAOTAI_FRAME_INACTIVE?-ESTALE:-EIO;
        memset(q->bytes+q->offset,0,n<first?n:first);
        if (first<n) memset(q->bytes,0,n-first);
        q->offset=(q->offset+n)%PREFIX_BYTES;
        q->used-=n;
        q->head=(q->head+1)%PREFIX_PACKETS;
        --q->count;
    }
    return 0;
}
