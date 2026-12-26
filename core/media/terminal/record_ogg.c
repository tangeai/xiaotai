/* SPDX-License-Identifier: MIT
 * RFC 7845. One Opus packet per 20 ms, one second per audio page.
 * No device, binding or filesystem metadata is included in an .opus file. */
#include "record_ogg.h"
#include <string.h>

#define HEAD_BYTES 47U
#define TAG_BYTES 46U
#define OGG_PAGE 27U
_Static_assert(HEAD_BYTES + TAG_BYTES == REC_OGG_HEADERS, "unexpected Ogg prefix");
#define GRANULE 960U
#define PRESKIP (REC_DRAIN_SAMPLES * 3U)
#define PACKED_BYTES (REC_BYTES + 1U)
_Static_assert(REC_RATE * 3U == 48000U && REC_FRAME * 3U == GRANULE &&
               REC_BYTES < 255U && REC_FPS < 255U, "unsupported recorder format");
_Static_assert(HEAD_BYTES + TAG_BYTES + OGG_PAGE * 15U +
               (REC_CLIP + 1U) * PACKED_BYTES <= REC_OGG_MAX, "Ogg output too small");

static void le32(uint8_t *p, uint32_t n)
{
    for (unsigned i=0; i<4; ++i) { p[i]=(uint8_t)n; n>>=8; }
}

static uint32_t read32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

/* Ogg uses the non-reflected CRC-32 with an all-zero initial value. */
static uint32_t checksum(const uint8_t *p, size_t n)
{
    uint32_t v=0;
    for (size_t i=0; i<n; ++i) {
        if (i<22U || i>=26U) v^=(uint32_t)p[i]<<24;
        for (unsigned bit=0; bit<8; ++bit)
            v=(v<<1) ^ (0x04c11db7U & (0U-(v>>31)));
    }
    return v;
}

static void page(uint8_t *p, uint32_t serial, unsigned index, uint8_t flags,
                 unsigned granule, unsigned segments)
{
    memset(p,0,OGG_PAGE);
    memcpy(p,"OggS",4);
    p[5]=flags;
    le32(p+6,granule);
    le32(p+14,serial);
    le32(p+18,index);
    p[26]=(uint8_t)segments;
}

size_t rec_ogg_size(unsigned frames, bool drain)
{
    if (!frames || frames>REC_MAX_FRAMES) return 0;
    return HEAD_BYTES + TAG_BYTES + (frames+(unsigned)drain)*PACKED_BYTES +
           ((frames+REC_FPS-1U)/REC_FPS)*OGG_PAGE;
}

unsigned rec_ogg_frames(size_t size)
{
    unsigned lo=1,hi=REC_MAX_FRAMES;
    while (lo<=hi) {
        unsigned mid=lo+(hi-lo)/2U;
        size_t bytes=rec_ogg_size(mid,true);
        if (bytes==size) return mid;
        if (bytes<size) lo=mid+1U;
        else hi=mid-1U;
    }
    return 0;
}

static size_t pack(uint8_t *dst, size_t capacity, const uint8_t *packets,
                    uint32_t offset, unsigned frames, uint32_t serial, bool last, bool delay)
{
    const bool drain=delay && last;
    size_t size=rec_piece_size(frames,offset,last);
    if (size && last && !delay) size-=PACKED_BYTES;
    if (!size || !packets || !dst || size>capacity) return 0;
    uint8_t *p=dst;
    const unsigned skip=delay ? PRESKIP : 0U;
    if (!offset) {
        page(p,serial,0,2,0,1);
        p[27]=19;
        memcpy(p+28,"OpusHead",8);
        p[36]=p[37]=1; /* version, channels */
        p[38]=(uint8_t)skip;
        p[39]=(uint8_t)(skip>>8);
        le32(p+40,REC_RATE);
        p[44]=p[45]=p[46]=0;
        le32(p+22,checksum(p,HEAD_BYTES));
        p+=HEAD_BYTES;
        page(p,serial,1,0,0,1);
        p[27]=18;
        memcpy(p+28,"OpusTags",8);
        le32(p+36,2);
        memcpy(p+40,"HM",2);
        le32(p+42,0);
        le32(p+22,checksum(p,TAG_BYTES));
        p+=TAG_BYTES;
    }
    unsigned seq=2U+offset/REC_FPS;
    for (unsigned i=0; i<frames; i+=REC_FPS) {
        const bool end=last && frames-i<=REC_FPS;
        const unsigned n=end ? frames-i+(unsigned)drain : REC_FPS;
        const unsigned granule=end ? (offset+frames)*GRANULE+skip : (offset+i+REC_FPS)*GRANULE;
        page(p,serial,seq++,end ? 4U : 0U,granule,n);
        memset(p+OGG_PAGE,REC_BYTES,n);
        memcpy(p+OGG_PAGE+n,packets+i*REC_BYTES,n*REC_BYTES);
        size_t len=OGG_PAGE+n*PACKED_BYTES;
        le32(p+22,checksum(p,len));
        p+=len;
    }
    return (size_t)(p-dst)==size ? size : 0;
}

size_t rec_stream_size(uint32_t frames)
{
    return rec_ogg_size(frames,true);
}

size_t rec_stream_piece(uint8_t *dst, size_t capacity, const uint8_t *packets,
                        uint32_t offset, unsigned frames, uint32_t serial, bool last)
{
    return pack(dst,capacity,packets,offset,frames,serial,last,true);
}

size_t rec_packet_piece(uint8_t *dst, size_t cap, const uint8_t *packets, uint32_t offset,
                        unsigned frames, uint32_t serial, bool last)
{
    return pack(dst,cap,packets,offset,frames,serial,last,false);
}

size_t rec_piece_size(unsigned frames, uint32_t offset, bool last)
{
    if (!frames || frames>REC_CLIP || offset%REC_FPS || (!last && frames%REC_FPS) ||
        offset>REC_MAX_FRAMES-frames) return 0;
    return rec_ogg_size(frames,last)-(offset ? HEAD_BYTES+TAG_BYTES : 0U);
}

bool rec_piece_valid(const uint8_t *data, size_t size, unsigned frames, uint32_t serial,
                     uint32_t first, bool last)
{
    if (!data || !size || size!=rec_piece_size(frames,first,last)) return false;
    size_t offset=0;
    unsigned count=0, seq=first ? 2U+first/REC_FPS : 0U;
    while (offset<size) {
        const uint8_t *p=data+offset;
        if (size-offset<OGG_PAGE || memcmp(p,"OggS",4) || p[4]!=0 ||
            read32(p+14)!=serial || read32(p+18)!=seq) return false;
        unsigned n=p[26];
        if (!n || n>REC_FPS+1U || size-offset<OGG_PAGE+n) return false;
        size_t length=OGG_PAGE+n;
        for (unsigned i=0; i<n; ++i) length+=p[OGG_PAGE+i];
        if (length>size-offset || checksum(p,length)!=read32(p+22)) return false;
        if (seq==0) {
            if (length!=HEAD_BYTES || p[5]!=2 || n!=1 || memcmp(p+28,"OpusHead",8) ||
                p[36]!=1 || p[37]!=1 || read32(p+40)!=REC_RATE ||
                (p[38]+256U*p[39])!=PRESKIP || p[46]!=0) return false;
        } else if (seq==1) {
            if (length!=TAG_BYTES || p[5] || n!=1 || memcmp(p+28,"OpusTags",8)) return false;
        } else {
            bool end=last && offset+length==size;
            if (p[5]!=(end ? 4U : 0U) || (!end && n!=REC_FPS)) return false;
            for (unsigned i=0;i<n;i++) if (p[OGG_PAGE+i]!=REC_BYTES) return false;
            count+=n;
            if (read32(p+6)!=(end ? (first+frames)*GRANULE+PRESKIP : (first+count)*GRANULE) ||
                read32(p+10)!=0) return false;
        }
        ++seq;
        offset+=length;
    }
    return count==frames+(unsigned)last;
}

/* Only for previously verified, independently encoded clips. The server
 * rejects a second OpusHead. Repage the in-memory copy without dropping a
 * single packet, including the 20 ms drain at each old clip boundary. */
bool rec_ogg_join(uint8_t *data, size_t length, uint32_t serial, bool last, bool drain,
                  bool has_prefix, uint32_t offset, unsigned slot, uint32_t *next_page)
{
    if (!data || !next_page) return false;
    size_t pos = has_prefix ? REC_OGG_HEADERS : 0U;
    uint32_t packets = offset + (drain ? slot : 0U);
    if (!offset) *next_page = 2U;
    if (pos>=length) return false;
    while (pos<length) {
        uint8_t *p=data+pos;
        if (length-pos<OGG_PAGE || !p[26]) return false;
        size_t size=OGG_PAGE+p[26]*PACKED_BYTES;
        if (size>length-pos) return false;
        pos+=size;
        packets+=p[26];
        const bool end=last && pos==length;
        p[5]=end ? 4U : 0U;
        le32(p+6,end && drain ? (packets-1U)*GRANULE+PRESKIP : packets*GRANULE);
        le32(p+14,serial);
        le32(p+18,(*next_page)++);
        le32(p+22,checksum(p,size));
    }
    return true;
}

bool rec_ogg_valid(const uint8_t *data, size_t size, unsigned frames, uint32_t serial)
{
    return rec_piece_valid(data,size,frames,serial,0,true);
}
