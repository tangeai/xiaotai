/* SPDX-License-Identifier: MIT
 * One logical Ogg file, with a private write-through packet journal. */
#include "internal.h"
#include "liot_fs_api.h"
#include "liot_os.h"
#include <stdio.h>
#include <string.h>

/* Same ABI as preferences: only LittleFS -2 means positively absent. */
extern int LFS_stat(const char *path, liot_stat_s *info);
#define REC_LOG_MAGIC  0x054d5248U
#define REC_FILE_MAGIC 0x014d5248U
#define REC_ACK_V1     0x014b5248U
#define REC_ACK_MAGIC  0x024b5248U
#define REC_GROUP (REC_BATCH * REC_BYTES + 4U)
#define REC_OGG_MAGIC 0x024d5248U
#define REC_CACHE_MAGIC 0x034d5248U
#define REC_TAKE_MAGIC  0x044d5248U
#define REC_STAGE "hmr_clip.tmp"
#define REC_TAKE "hmr.opus"
#define REC_INFO "hmr_take.dat"
#define REC_INFO_TMP "hmr_take.tmp"
#define REC_ACK "hmr_send.dat"
#define REC_TEMP "hmr_send.tmp"
typedef struct {
    uint32_t magic, id[2], seq;
    uint8_t owner[REC_OWNER];
    uint32_t crc;
} rec_header_t;
typedef struct {
    uint32_t magic;
    rec_cursor_t value;
    uint32_t crc;
} rec_mark_t;

static uint32_t checksum(const void *buffer, size_t size)
{
    const uint8_t *p = buffer;
    uint32_t v = ~0U;
    while (size--) {
        v ^= *p++;
        for (unsigned bit=0; bit<8; ++bit)
            v = (v >> 1) ^ (0xedb88320U & (0U - (v & 1U)));
    }
    return ~v;
}

static void filename(char path[16], unsigned slot)
{
    if (slot==REC_SLOTS) strcpy(path,REC_INFO);
    else snprintf(path,16,"hmr%02u.dat",slot);
}

static bool read_exact(LFILE fd, void *p, size_t size)
{
    /* F9D_D returns bytes and makes one LittleFS read per element. */
    return liot_fread(p, size, 1, fd) == (int)size;
}

static bool write_exact(LFILE fd, const void *p, size_t size)
{
    return liot_fwrite((void *)p, size, 1, fd) == (int)size;
}

static bool header_ok(const rec_header_t *h)
{
    return (h->magic==REC_FILE_MAGIC || h->magic==REC_OGG_MAGIC ||
            h->magic==REC_CACHE_MAGIC || h->magic==REC_LOG_MAGIC || h->magic==REC_TAKE_MAGIC) && h->seq && (h->id[0] || h->id[1]) &&
           h->crc == checksum(h, offsetof(rec_header_t, crc));
}

static bool same(const rec_file_t *file, const rec_header_t *h)
{
    uint32_t kind=file->slot==REC_SLOTS ? REC_TAKE_MAGIC :
        file->journal ? REC_LOG_MAGIC : file->cache ? REC_CACHE_MAGIC : file->legacy ? REC_FILE_MAGIC : REC_OGG_MAGIC;
    return header_ok(h) && h->magic==kind && file->seq==h->seq &&
           !memcmp(h->id,file->id,sizeof(h->id));
}

static void audio_path(char *path, unsigned slot)
{
    if (slot==REC_SLOTS) strcpy(path,REC_TAKE);
    else snprintf(path,16,"hmr%02u.opus",slot);
}

static uint32_t serial(const rec_file_t *f)
{
    return f->id[1] + f->seq;
}

static bool read_index(const char *path, rec_header_t *h)
{
    LFILE fd = liot_fopen(path, "rb");
    if (fd < 0) return false;
    bool ok=read_exact(fd,h,sizeof(*h));
    if (ok && !header_ok(h)) {
        /* Legacy take indices have a single header. New ones retain the
         * upload identity even if one copy and the receipt are damaged. */
        bool take=!strcmp(path,REC_INFO) || !strcmp(path,REC_INFO_TMP);
        ok=read_exact(fd,h,sizeof(*h)) && header_ok(h) &&
           h->magic==(take ? REC_TAKE_MAGIC : REC_LOG_MAGIC);
    }
    return !liot_fclose(fd) && ok;
}

/* A journal record contains a bounded set of encoded packets followed by
 * an Opus drain packet and a CRC. The drain is used only for the last record
 * of the take. All other drains are replaced by the next real packet. */
#define LOG_META 4U
#define LOG_CRC  4U
#define LOG_PARTS ((REC_FLUSH_FRAMES+REC_COMMIT_FRAMES-1U)/REC_COMMIT_FRAMES)
#define LOG_APPEND_MAX (2U*sizeof(rec_header_t)+REC_FLUSH_FRAMES*REC_BYTES+ \
                        LOG_PARTS*(LOG_META+REC_BYTES+LOG_CRC))
_Static_assert(REC_FLUSH_FRAMES>=REC_COMMIT_FRAMES && REC_FLUSH_FRAMES<REC_FPS,
               "invalid capture batch interval");
_Static_assert(sizeof(rec_header_t)==36U, "unexpected recorder ABI");

static bool read_log(const char *path, rec_file_t *file, uint32_t size, uint8_t *packets)
{
    LFILE fd=liot_fopen(path,"rb");
    if (fd<0) return false;
    rec_header_t h;
    uint8_t buf[LOG_META+(REC_COMMIT_FRAMES+1U)*REC_BYTES+LOG_CRC];
    rec_header_t backup;
    bool ok=read_exact(fd,&h,sizeof(h)) && read_exact(fd,&backup,sizeof(backup)) &&
            (same(file,&h) || same(file,&backup));
    unsigned count=0, offset=2U*sizeof(h);
    file->damaged_crc=false;
    while (ok && offset<size && count<REC_CLIP) {
        if (size-offset<LOG_META) break;
        if (!read_exact(fd,buf,LOG_META)) { ok=false; break; }
        uint16_t info[2];
        memcpy(info,buf,sizeof(info));
        unsigned n=info[1];
        if (info[0]!=count || !n || n>REC_COMMIT_FRAMES || n>REC_CLIP-count) {
            /* Only a torn last record can be ignored. Do not silently
             * erase undecoded audio following a damaged length field. */
            if (size-offset>=LOG_META+2U*REC_BYTES+LOG_CRC) ok=false;
            break;
        }
        size_t bytes=(n+1U)*REC_BYTES, len=bytes+LOG_META+LOG_CRC;
        if (len>size-offset) break;
        if (!read_exact(fd,buf+LOG_META,bytes+LOG_CRC)) { ok=false; break; }
        uint32_t crc;
        memcpy(&crc,buf+LOG_META+bytes,LOG_CRC);
        if (crc!=checksum(buf,len-LOG_CRC)) file->damaged_crc=true;
        if (packets) memcpy(packets+count*REC_BYTES,buf+LOG_META,bytes);
        count+=n;
        offset+=len;
    }
    if (liot_fclose(fd) || !ok) return false;
    file->frames=count;
    file->bytes=offset;
    return true;
}

static bool remove_if_present(const char *path)
{
    liot_stat_s st={0};
    int rc=LFS_stat(path,&st);
    return rc==-2 || (!rc && st.type==LIOT_FS_TYPE_FILE &&
                      !liot_remove(path) && LFS_stat(path,&st)==-2);
}

/* Never enumerate unrelated files. Only explicit, confirmed discard may
 * clean an unreadable index for which no trustworthy take can be built. */
static bool storage_paths(bool erase)
{
    const char *fixed[]={REC_STAGE,REC_INFO_TMP,REC_TAKE,REC_INFO,REC_TEMP,REC_ACK};
    liot_stat_s st={0};
    for (unsigned i=0;i<sizeof(fixed)/sizeof(fixed[0]);++i) {
        if (erase) { if (!remove_if_present(fixed[i])) return false; }
        else if (!LFS_stat(fixed[i],&st)) return true;
    }
    for (unsigned i=0;i<REC_SLOTS;++i) {
        char path[16],audio[16];
        filename(path,i);
        audio_path(audio,i);
        if (erase) {
            if (!remove_if_present(audio) || !remove_if_present(path)) return false;
        } else if (!LFS_stat(path,&st) || !LFS_stat(audio,&st)) return true;
    }
    return erase;
}

bool rec_files_exist(void) { return storage_paths(false); }
bool rec_purge_files(void) { return storage_paths(true); }

/* Earlier versions used either CRC packet groups or independent Ogg files.
 * New pause snapshots contain only private, CRC-protected encoder packets. */
static bool scan_blocks(rec_store_t *s, const uint8_t owner[REC_OWNER])
{
    memset(s,0,sizeof(*s));
    memcpy(s->owner,owner,REC_OWNER);
    for (unsigned i=0; i<REC_SLOTS; ++i) {
        char path[16];
        liot_stat_s st = {0};
        filename(path,i);
        int rc=LFS_stat(path,&st);
        if (rc == -2) {
            /* Old versions stored separate .opus clips. An orphan must
             * not be hidden by starting a new take over its old slot. */
            if (!s->count || (!s->file[0].cache && !s->file[0].legacy)) {
                char audio[16];
                audio_path(audio,i);
                if (LFS_stat(audio,&st)!=-2) return false;
            }
            continue;
        }
        if (rc || st.type!=LIOT_FS_TYPE_FILE) return false;
        rec_header_t h={0};
        if (st.size>=sizeof(h) && !read_index(path,&h)) return false;
        if (st.size<sizeof(h) || (h.magic==REC_LOG_MAGIC && st.size<2U*sizeof(h))) {
            /* A reset during creation of the next journal must not make
             * all preceding complete blocks disappear. Never mistake an
             * old clip's sidecar for a disposable partial record. */
            char audio[16];
            audio_path(audio,i);
            if (LFS_stat(audio,&st)!=-2) return false;
            s->fragments|=UINT64_C(1)<<i;
            s->damaged=true;
            continue;
        }
        const bool legacy=h.magic==REC_FILE_MAGIC, journal=h.magic==REC_LOG_MAGIC;
        const bool cache=h.magic==REC_CACHE_MAGIC || journal;
        rec_file_t entry={.id={h.id[0],h.id[1]},.seq=h.seq,.slot=i,
                          .legacy=legacy,.cache=cache,.journal=journal};
        unsigned frames;
        if (journal) {
            if (!read_log(path,&entry,st.size,NULL)) return false;
            if (entry.bytes!=st.size || entry.damaged_crc) s->damaged=true;
            s->recovered=true;
            if (!entry.frames) {
                if (st.size>=2U*sizeof(h)+LOG_META+(REC_COMMIT_FRAMES+1U)*REC_BYTES+LOG_CRC)
                    return false;
                s->fragments|=UINT64_C(1)<<i;
                s->damaged=true;
                continue;
            }
            frames=entry.frames;
        } else if (cache) {
            if (st.size<=sizeof(h)+4U+REC_BYTES) return false;
            unsigned bytes=st.size-sizeof(h)-4U;
            if (bytes%REC_BYTES || bytes>(REC_CLIP+1U)*REC_BYTES) return false;
            frames=bytes/REC_BYTES-1U;
        } else if (legacy) {
            size_t bytes=st.size-sizeof(h), tail=bytes%REC_GROUP;
            if (!bytes || bytes>REC_GROUP*(REC_MINUTE/REC_BATCH) ||
                (tail && (tail<REC_BYTES+4U || (tail-4U)%REC_BYTES))) return false;
            frames=bytes/REC_GROUP*REC_BATCH+(tail ? (tail-4U)/REC_BYTES : 0U);
        } else {
            if (h.magic!=REC_OGG_MAGIC || st.size!=sizeof(h)) return false;
            audio_path(path,i);
            rc=LFS_stat(path,&st);
            /* Interrupted before the atomic rename or after audio removal. */
            if (rc==-2) continue;
            if (rc || st.type!=LIOT_FS_TYPE_FILE) return false;
            frames=rec_ogg_frames(st.size);
            if (!frames || frames>REC_CLIP) return false;
        }
        if (memcmp(h.owner,owner,REC_OWNER)) s->rebound=true;
        if (s->count && (memcmp(h.id,s->file[0].id,sizeof(h.id)) ||
                         s->file[0].legacy!=legacy || s->file[0].cache!=cache ||
                         s->file[0].journal!=journal)) return false;
        unsigned j=s->count;
        while (j && s->file[j-1U].seq>h.seq) {
            s->file[j]=s->file[j-1U];
            --j;
        }
        if (j && s->file[j-1U].seq==h.seq) return false;
        entry.frames=frames;
        s->file[j]=entry;
        ++s->count;
        s->frames+=frames;
    }
    for (unsigned i=1; i<s->count; ++i) {
        const rec_file_t *prev=&s->file[i-1U];
        if (prev->seq+1U!=s->file[i].seq || (prev->cache && prev->frames!=REC_CLIP))
            return false;
    }
    s->rolled=s->count && s->file[0].seq>1U;
    if (s->count && s->file[0].cache) s->recovered=true;
    return s->count || !s->damaged;
}

static bool verify_take(const char *path, const rec_file_t *f, uint8_t *buf);
static bool save_index(const rec_file_t *f, const uint8_t owner[REC_OWNER]);

static bool ogg_identity(const char *path, uint32_t *out)
{
    uint8_t head[47];
    LFILE fd=liot_fopen(path,"rb");
    if (fd<0) return false;
    bool ok=read_exact(fd,head,sizeof(head)) && !memcmp(head,"OggS",4) &&
            head[4]==0 && head[5]==2 && head[26]==1 && head[27]==19 &&
            !memcmp(head+28,"OpusHead",8) && head[37]==1;
    if (liot_fclose(fd) || !ok) return false;
    memcpy(out,head+14,4);
    return true;
}

/* Staging can contain a fully flushed file when power went away just
 * before rename. A valid complete take wins over an older pause snapshot.
 * A damaged file is never submitted silently or passed off as complete. */
static bool recover_journal(rec_store_t *s, const uint8_t owner[REC_OWNER])
{
    if (!scan_blocks(s,owner) || !s->count) return false;
    s->staged_tail=true;
    s->recovered=true;
    return true;
}

bool rec_scan(rec_store_t *s, const uint8_t owner[REC_OWNER])
{
    liot_stat_s st={0};
    int rc=LFS_stat(REC_TAKE,&st);
    if (rc && rc!=-2) return false;
    bool staged=rc==-2;
    if (staged) {
        rc=LFS_stat(REC_STAGE,&st);
        if (rc==-2) return scan_blocks(s,owner);
        if (rc) return false;
    }
    const char *path=staged ? REC_STAGE : REC_TAKE;
    if (st.type!=LIOT_FS_TYPE_FILE || !st.size || st.size>rec_stream_size(REC_MAX_FRAMES)) {
        return staged && recover_journal(s,owner);
    }
    rec_header_t h={0};
    bool metadata=read_index(REC_INFO,&h) && h.magic==REC_TAKE_MAGIC;
    bool tmp_index=!metadata && read_index(REC_INFO_TMP,&h) && h.magic==REC_TAKE_MAGIC;
    metadata=metadata || tmp_index;
    uint32_t number=0;
    bool header=ogg_identity(path,&number);
    if (staged && !header) return recover_journal(s,owner);
    unsigned frames=rec_ogg_frames(st.size);
    bool repair=!metadata || (header && h.id[1]+h.seq!=number);
    if (repair) {
        if (!header) return false;
        rec_cursor_t c={0};
        bool present=false;
        if (!rec_resume(&c,&present)) return false;
        rec_store_t prior;
        if (!scan_blocks(&prior,owner)) return false;
        if (prior.count && serial(prior.file)==number) {
            memcpy(h.id,prior.file->id,sizeof(h.id));
            h.seq=prior.file->seq;
        } else if (present && !c.seq && (c.id[0]||c.id[1]) && number!=c.id[1]) {
            memcpy(h.id,c.id,sizeof(h.id));
            h.seq=number-h.id[1];
        } else {
            if (present || prior.count) return false;
            h.seq=1;
            h.id[0]=liot_rtos_rand()|1U;
            h.id[1]=number-1U;
        }
        memcpy(h.owner,owner,sizeof(h.owner));
    }
    rec_file_t f={.id={h.id[0],h.id[1]},.seq=h.seq,.frames=frames,.slot=REC_SLOTS};
    uint8_t *buf=liot_rtos_malloc(REC_OGG_MAX);
    if (!buf) return false;
    bool valid=header && frames && verify_take(path,&f,buf);
    memset(buf,0,REC_OGG_MAX);
    liot_rtos_free(buf);
    if (!valid && !staged) {
        /* Reset after the final rename but before journal cleanup. Never
         * prefer a broken copy over the complete, matching packet stream.
         * A partially cleaned journal cannot replace the original file. */
        rec_store_t prior;
        if (scan_blocks(&prior,owner) && prior.count && prior.file[0].journal &&
            !prior.damaged && prior.file[0].seq==f.seq &&
            !memcmp(prior.file[0].id,f.id,sizeof(f.id)) &&
            rec_recording_bytes(&prior)>=st.size) {
            *s=prior;
            s->damaged_copy=s->recovered=true;
            return true;
        }
    }
    if (staged) {
        /* A temporary file can be just the beginning of a longer take.
         * Prefer the complete committed journal in that case. */
        rec_store_t prior;
        if (!scan_blocks(&prior,owner)) return false;
        if (prior.count && (serial(prior.file)!=number ||
                            memcmp(h.id,prior.file->id,sizeof(h.id)))) return false;
        if (prior.count && (!valid || prior.frames>frames)) {
            *s=prior;
            s->staged_tail=s->recovered=true;
            return true;
        }
    }
    if (tmp_index && !repair) {
        if (liot_rename(REC_INFO_TMP,REC_INFO)) return false;
    } else if (repair && !save_index(&f,owner)) return false;
    if (staged && liot_rename(REC_STAGE,REC_TAKE)) return false;
    memset(s,0,sizeof(*s));
    memcpy(s->owner,owner,REC_OWNER);
    s->rebound=memcmp(h.owner,owner,REC_OWNER)!=0;
    s->recovered=staged || repair || tmp_index;
    if (!valid) {
        s->damaged=true;
        s->original_bytes=st.size;
        /* A raw salvage file may have no trustworthy duration. Use a
         * non-zero transaction unit only for the upload checkpoint. */
        if (!f.frames) f.frames=1U;
    }
    s->file[0]=f;
    s->count=1;
    s->frames=f.frames;
    s->rolled=h.seq>1U;
    return true;
}

static bool clear_pause_blocks(const rec_file_t *take, const uint8_t owner[REC_OWNER])
{
    rec_store_t blocks;
    if (!scan_blocks(&blocks,owner)) return false;
    if (blocks.count && (!blocks.file[0].cache ||
        memcmp(take->id,blocks.file[0].id,sizeof(take->id)))) return false;
    while (blocks.count) if (!rec_drop_first(&blocks)) return false;
    return true;
}

bool rec_drop_first(rec_store_t *s)
{
    if (!s->count) return false;
    char path[16];
    const rec_file_t *f=s->file;
    rec_header_t h;
    liot_stat_s st={0};
    filename(path,f->slot);
    if (!read_index(path,&h) || !same(f,&h)) return false;
    if (f->slot==REC_SLOTS && !clear_pause_blocks(f,s->owner)) return false;
    /* The scan never erases anything. Clean abandoned fragments only
     * when the matching recording itself is authorised for removal. */
    if (s->fragments) {
        for (unsigned i=0; i<REC_SLOTS; ++i) {
            if (!(s->fragments & (UINT64_C(1)<<i))) continue;
            char fragment[16];
            filename(fragment,i);
            if (!remove_if_present(fragment)) return false;
        }
        s->fragments=0;
    }
    if (s->damaged_copy) {
        if (!remove_if_present(REC_TAKE)) return false;
        s->damaged_copy=false;
    }
    if (s->staged_tail) {
        if (!remove_if_present(REC_STAGE)) return false;
        s->staged_tail=false;
    }
    if (f->cache && s->count==1U && LFS_stat(REC_TAKE,&st)==-2) {
        if (!remove_if_present(REC_INFO_TMP) || !remove_if_present(REC_INFO)) return false;
    }
    if (!f->legacy && !f->cache) {
        char audio[16];
        audio_path(audio,f->slot);
        if (LFS_stat(audio,&st) || st.type!=LIOT_FS_TYPE_FILE ||
            st.size!=(s->original_bytes ? s->original_bytes : rec_ogg_size(f->frames,true)) ||
            liot_remove(audio) || LFS_stat(audio,&st)!=-2) return false;
    }
    if (f->slot==REC_SLOTS && !remove_if_present(REC_INFO_TMP)) return false;
    if (liot_remove(path) || LFS_stat(path,&st)!=-2) return false;
    s->frames-=f->frames;
    --s->count;
    memmove(s->file,s->file+1,s->count*sizeof(s->file[0]));
    return true;
}

_Static_assert(REC_SLOTS<=64U && REC_MINUTE%REC_CLIP==0U, "check storage groups");

/* Retain a whole minute less only when reserving the next block. Never
 * erase a partial minute or a previous take to make a write succeed. */
static bool next_log(rec_store_t *s, rec_file_t *f)
{
    memset(f,0,sizeof(*f));
    f->journal=f->cache=true;
    if (s->count) {
        const rec_file_t *last=&s->file[s->count-1U];
        if (!last->journal || last->frames!=REC_CLIP) return false;
        memcpy(f->id,last->id,sizeof(f->id));
        f->seq=last->seq+1U;
    } else {
        f->seq=1U;
        f->id[0]=liot_rtos_rand();
        f->id[1]=liot_rtos_rand()^liot_rtos_get_running_time();
    }
    if (!f->seq || !(f->id[0] || f->id[1])) return false;
    int avail=liot_internal_fs_free_size_get();
    if (avail<=0) return false;
    if ((unsigned)avail<REC_RESERVE+REC_SPACE || s->count==REC_SLOTS) {
        if (s->count<CLIPS_PER_MINUTE ||
            (unsigned)avail+REC_MINUTE*REC_BYTES<REC_RESERVE+REC_SPACE) return false;
        for (unsigned j=0;j<CLIPS_PER_MINUTE;++j)
            if (!s->file[j].journal || s->file[j].frames!=REC_CLIP) return false;
        for (unsigned j=0;j<CLIPS_PER_MINUTE;++j)
            if (!rec_drop_first(s)) return false;
        s->rolled=true;
        if (liot_internal_fs_free_size_get()<(int)(REC_RESERVE+REC_SPACE)) return false;
    }
    uint64_t used=0;
    for (unsigned j=0;j<s->count;++j) used|=UINT64_C(1)<<s->file[j].slot;
    while (f->slot<REC_SLOTS && (used & (UINT64_C(1)<<f->slot))) ++f->slot;
    return f->slot<REC_SLOTS;
}

/* Reserve the first slot before opening the microphone. Opening a
 * recorder must not repeat the full free-space scan on the first write. */
bool rec_begin_store(rec_store_t *s)
{
    if (s->count || s->adding || !next_log(s,&s->pending)) return false;
    s->adding=true;
    return true;
}

static bool equal_tail(const char *path, unsigned offset, const uint8_t *data, unsigned len)
{
    LFILE fd=liot_fopen(path,"rb");
    if (fd<0) return false;
    uint8_t buf[LOG_APPEND_MAX];
    bool ok=len<=sizeof(buf) && !liot_fseek(fd,(long)offset,LIOT_SEEK_SET) &&
            read_exact(fd,buf,len) && !memcmp(buf,data,len);
    return !liot_fclose(fd) && ok;
}

/* Reconcile an ambiguous write before retrying. Truncation is limited to
 * our own incomplete, byte-matching tail after the last confirmed offset. */
static bool append_record(const char *path, unsigned offset, const uint8_t *data,
                          unsigned len, bool retry)
{
    liot_stat_s st={0};
    int rc=LFS_stat(path,&st);
    if (rc!=-2 && (rc || st.type!=LIOT_FS_TYPE_FILE)) return false;
    unsigned got=rc==-2 ? 0U : st.size;
    if (got<offset || got>offset+len || (!offset && !rc && !retry)) return false;
    if (got>offset) {
        if (!retry || !equal_tail(path,offset,data,got-offset)) return false;
        if (got==offset+len) {
            LFILE fd=liot_fopen(path,"a");
            if (fd<0) return false;
            bool ok=!liot_fsync(fd);
            return !liot_fclose(fd) && ok;
        }
        LFILE fd=liot_fopen(path,"r+");
        if (fd<0) return false;
        bool trimmed=!liot_ftruncate(fd,offset) && !liot_fsync(fd);
        if (liot_fclose(fd) || !trimmed) return false;
    }
    LFILE fd=liot_fopen(path,offset ? "a" : "wb");
    if (fd<0) return false;
    bool ok=write_exact(fd,data,len) && !liot_fsync(fd);
    return !liot_fclose(fd) && ok;
}

bool rec_write_batch(rec_store_t *s, const rec_batch_t *b)
{
    if (!b->frames || b->frames>REC_FLUSH_FRAMES || b->start+b->frames>REC_CLIP)
        return false;
    rec_file_t *f;
    if (!b->start) {
        if (!s->adding) {
            if (!next_log(s,&s->pending)) return false;
            s->adding=true;
        }
        f=&s->pending;
    } else {
        if (s->adding || !s->count) return false;
        f=&s->file[s->count-1U];
        if (!f->journal || f->frames!=b->start) return false;
    }
    uint8_t buf[LOG_APPEND_MAX];
    unsigned off=0;
    if (!b->start) {
        rec_header_t h={REC_LOG_MAGIC,{f->id[0],f->id[1]},f->seq,{0},0};
        memcpy(h.owner,s->owner,REC_OWNER);
        h.crc=checksum(&h,offsetof(rec_header_t,crc));
        memcpy(buf,&h,sizeof(h));
        memcpy(buf+sizeof(h),&h,sizeof(h));
        off=2U*sizeof(h);
    }
    /* Preserve independently recoverable records and their CRCs. At an
     * interior boundary the first packet of the next record drains the
     * previous packet's lookahead. read_log overlaps that packet, and
     * only the final record uses the encoder's synthetic drain. */
    unsigned len=off;
    for (unsigned i=0;i<b->frames;i+=REC_COMMIT_FRAMES) {
        unsigned n=b->frames-i;
        if (n>REC_COMMIT_FRAMES) n=REC_COMMIT_FRAMES;
        uint16_t info[2]={(uint16_t)(b->start+i),(uint16_t)n};
        size_t bytes=(n+1U)*REC_BYTES;
        memcpy(buf+len,info,sizeof(info));
        memcpy(buf+len+LOG_META,b->data+i*REC_BYTES,bytes);
        uint32_t crc=checksum(buf+len,LOG_META+bytes);
        memcpy(buf+len+LOG_META+bytes,&crc,sizeof(crc));
        len+=LOG_META+bytes+LOG_CRC;
    }
    char path[16];
    filename(path,f->slot);
    if (!append_record(path,f->bytes,buf,len,s->retrying)) {
        s->retrying=true;
        return false;
    }
    s->retrying=false;
    f->bytes+=len;
    f->frames+=b->frames;
    if (s->adding) {
        s->file[s->count++]=*f;
        s->adding=false;
    }
    s->frames+=b->frames;
    return true;
}

bool rec_load(const rec_file_t *file, uint8_t *packets)
{
    char path[16];
    rec_header_t h;
    filename(path,file->slot);
    if (!read_index(path,&h) || !same(file,&h)) return false;
    if (file->slot==REC_SLOTS) return false; /* only via the bounded reader */
    if (file->journal) {
        rec_file_t copy=*file;
        return read_log(path,&copy,file->bytes,packets) &&
               copy.frames==file->frames && copy.bytes==file->bytes &&
               copy.damaged_crc==file->damaged_crc;
    }
    if (file->cache) {
        LFILE fd=liot_fopen(path,"rb");
        if (fd<0) return false;
        uint32_t crc=0;
        size_t len=(file->frames+1U)*REC_BYTES;
        bool ok=file->frames<=REC_CLIP && read_exact(fd,&h,sizeof(h)) && same(file,&h) &&
            read_exact(fd,packets,len) && read_exact(fd,&crc,sizeof(crc)) &&
            crc==checksum(packets,len);
        return !liot_fclose(fd) && ok;
    }
    if (!file->legacy) {
        audio_path(path,file->slot);
        const size_t n=rec_ogg_size(file->frames,true);
        liot_stat_s st={0};
        if (!n || LFS_stat(path,&st) || st.size!=n) return false;
        LFILE fd=liot_fopen(path,"rb");
        if (fd<0) return false;
        bool read=read_exact(fd,packets,n);
        return !liot_fclose(fd) && read && rec_ogg_valid(packets,n,file->frames,serial(file));
    }
    LFILE fd=liot_fopen(path,"rb");
    if (fd<0) return false;
    bool ok=read_exact(fd,&h,sizeof(h)) && same(file,&h);
    for (unsigned i=0; ok && i<file->frames; i+=REC_BATCH) {
        unsigned n=file->frames-i;
        uint32_t crc;
        if (n>REC_BATCH) n=REC_BATCH;
        ok=read_exact(fd,packets,n*REC_BYTES) && read_exact(fd,&crc,sizeof(crc)) &&
           crc==checksum(packets,n*REC_BYTES);
        packets+=n*REC_BYTES;
    }
    return liot_fclose(fd)==0 && ok;
}


/* Validate the entire committed byte stream, not just the file length. */
static bool verify_take(const char *path, const rec_file_t *f, uint8_t *buf)
{
    liot_stat_s st={0};
    if (LFS_stat(path,&st) || st.type!=LIOT_FS_TYPE_FILE ||
        st.size!=rec_stream_size(f->frames)) return false;
    LFILE fd=liot_fopen(path,"rb");
    if (fd<0) return false;
    bool ok=true;
    for (uint32_t off=0; ok && off<f->frames; off+=REC_CLIP) {
        unsigned n=f->frames-off;
        if (n>REC_CLIP) n=REC_CLIP;
        bool last=off+n==f->frames;
        size_t len=rec_piece_size(n,off,last);
        ok=len && len<=REC_OGG_MAX && read_exact(fd,buf,len) &&
           rec_piece_valid(buf,len,n,serial(f),off,last);
    }
    return !liot_fclose(fd) && ok;
}

static bool save_index(const rec_file_t *f, const uint8_t owner[REC_OWNER])
{
    rec_header_t h={REC_TAKE_MAGIC,{f->id[0],f->id[1]},f->seq,{0},0}, back;
    memcpy(h.owner,owner,REC_OWNER);
    h.crc=checksum(&h,offsetof(rec_header_t,crc));
    LFILE fd=liot_fopen(REC_INFO_TMP,"wb");
    if (fd<0) return false;
    rec_header_t copies[2]={h,h};
    bool ok=write_exact(fd,copies,sizeof(copies)) && !liot_fsync(fd);
    return !liot_fclose(fd) && ok && read_index(REC_INFO_TMP,&back) &&
           !memcmp(&back,&h,sizeof(h)) && !liot_rename(REC_INFO_TMP,REC_INFO);
}

/* Consolidation is optional. The confirmed journal is already durable.
 * If Flash cannot hold two copies, its reader yields the exact same Ogg
 * stream to the uploader. Keep the journal until the rename succeeds. */
bool rec_finish_store(rec_store_t *s, void (*progress)(unsigned,unsigned))
{
    if (!s->count || !s->frames || !s->file[0].journal || s->adding || s->retrying)
        return false;
    size_t size=rec_recording_bytes(s);
    int avail=liot_internal_fs_free_size_get();
    liot_stat_s st={0};
    if (!size || avail<=0 || LFS_stat(REC_TAKE,&st)!=-2 || LFS_stat(REC_STAGE,&st)!=-2)
        return false;
    if ((size_t)avail < REC_RESERVE+REC_SPACE+size+size/128U) return true;
    rec_file_t f={.id={s->file[0].id[0],s->file[0].id[1]},.seq=s->file[0].seq,
                  .frames=s->frames,.slot=REC_SLOTS};
    if (!save_index(&f,s->owner)) return false;
    rec_reader_t r;
    if (!rec_reader_open(&r,s)) return false;
    LFILE fd=liot_fopen(REC_STAGE,"wb");
    bool ok=fd>=0;
    while (ok && r.offset<s->frames) {
        const uint8_t *part=NULL;
        size_t len=0;
        ok=rec_reader_next(&r,&part,&len) && len && write_exact(fd,part,len);
        if (ok && progress) progress(r.offset,s->frames);
        liot_rtos_task_sleep_ms(2);
    }
    if (fd>=0) {
        if (ok && liot_fsync(fd)) ok=false;
        if (liot_fclose(fd)) ok=false;
    }
    ok=ok && r.offset==s->frames && r.slot==s->count &&
       verify_take(REC_STAGE,&f,r.page);
    if (!rec_reader_close(&r)) ok=false;
    if (!ok) {
        /* This temp is our own duplicate. The full journal still exists. */
        (void)remove_if_present(REC_STAGE);
        return false;
    }
    if (liot_rename(REC_STAGE,REC_TAKE)) return false;
    (void)clear_pause_blocks(&f,s->owner);
    s->count=1;
    s->file[0]=f;
    return true;
}

size_t rec_recording_bytes(const rec_store_t *s)
{
    if (!s->count || !s->frames || s->count>REC_SLOTS) return 0;
    if (s->original_bytes) return s->original_bytes;
    if (s->file[0].slot==REC_SLOTS || s->file[0].cache) return rec_stream_size(s->frames);
    size_t size=0;
    for (unsigned i=0; i<s->count; ++i) {
        const rec_file_t *f=&s->file[i];
        if (!f->frames || f->frames>(f->legacy ? REC_MINUTE : REC_CLIP)) return 0;
        size+=rec_ogg_size(f->frames,!f->legacy)-(i ? REC_OGG_HEADERS : 0U);
    }
    return size;
}

bool rec_reader_close(rec_reader_t *r)
{
    bool ok=r->fd<0 || liot_fclose(r->fd)==0;
    if (r->page) {
        memset(r->page,0,REC_OGG_MAX);
        liot_rtos_free(r->page);
    }
    if (r->raw) {
        memset(r->raw,0,r->store->file[0].legacy ? REC_MINUTE*REC_BYTES : REC_OGG_MAX);
        liot_rtos_free(r->raw);
    }
    memset(r,0,sizeof(*r));
    r->fd=-1;
    return ok;
}

bool rec_reader_open(rec_reader_t *r, const rec_store_t *s)
{
    memset(r,0,sizeof(*r));
    r->fd=-1;
    r->store=s;
    if (!rec_recording_bytes(s)) return false;
    const rec_file_t *f=s->file;
    r->page=liot_rtos_malloc(REC_OGG_MAX);
    if (!r->page) return false;
    if (f->slot==REC_SLOTS) {
        rec_header_t h;
        liot_stat_s st={0};
        bool valid=s->original_bytes ?
            !LFS_stat(REC_TAKE,&st) && st.type==LIOT_FS_TYPE_FILE && st.size==s->original_bytes :
            verify_take(REC_TAKE,f,r->page);
        if (valid && read_index(REC_INFO,&h) && same(f,&h)) {
            r->fd=liot_fopen(REC_TAKE,"rb");
            if (r->fd>=0) return true;
        }
    } else if (!f->legacy && !f->cache) {
        return true;
    } else {
        r->raw=liot_rtos_malloc(f->legacy ? REC_MINUTE*REC_BYTES : REC_OGG_MAX);
        if (r->raw) return true;
    }
    rec_reader_close(r);
    return false;
}

bool rec_reader_next(void *arg, const uint8_t **bytes, size_t *size)
{
    rec_reader_t *r=arg;
    const rec_store_t *s=r->store;
    if (r->offset>=s->frames || r->slot>=s->count || rec_cancelled()) return false;
    if (s->original_bytes) {
        if (r->start>=s->original_bytes) return false;
        size_t n=s->original_bytes-r->start;
        if (n>REC_OGG_MAX) n=REC_OGG_MAX;
        if (!read_exact(r->fd,r->page,n)) return false;
        r->start+=n;
        if (r->start==s->original_bytes) {
            r->offset=s->frames;
            r->slot=s->count;
        }
        *bytes=r->page;
        *size=n;
        return true;
    }
    const rec_file_t *f=&s->file[r->slot];
    unsigned n=f->frames-r->start;
    if (n>REC_CLIP) n=REC_CLIP;
    bool last=r->offset+n==s->frames;
    if (!n || r->offset+n>s->frames) return false;
    size_t len=0;
    if (f->slot==REC_SLOTS) {
        len=rec_piece_size(n,r->offset,last);
        if (!len || len>REC_OGG_MAX || !read_exact(r->fd,r->page,len) ||
            !rec_piece_valid(r->page,len,n,serial(f),r->offset,last)) return false;
    } else if (f->cache || f->legacy) {
        if (!r->start && !rec_load(f,r->raw)) return false;
        if (f->cache) {
            len=rec_stream_piece(r->page,REC_OGG_MAX,r->raw,r->offset,n,serial(s->file),last);
        } else {
            /* Original packet journals contain no encoder drain packet. */
            len=rec_packet_piece(r->page,REC_OGG_MAX,r->raw+r->start*REC_BYTES,
                                 r->start,n,serial(f),r->start+n==f->frames);
        }
    } else {
        if (!rec_load(f,r->page)) return false;
        len=rec_ogg_size(n,true);
    }
    if (!len || len>REC_OGG_MAX) return false;
    size_t skip=0;
    if (s->count>1U && !f->cache) {
        if (!rec_join_legacy(r,len,serial(s->file),last)) return false;
        if (r->slot && !r->start) skip=REC_OGG_HEADERS;
    }
    r->offset+=n;
    r->start+=n;
    if (r->start==f->frames) { ++r->slot; r->start=0; }
    *bytes=r->page+skip;
    *size=len-skip;
    return true;
}

bool rec_read_cursor(rec_cursor_t *cursor, bool *exists, bool *corrupt)
{
    liot_stat_s info={0};
    int stat=LFS_stat(REC_ACK,&info);
    *exists=false;
    *corrupt=false;
    if (stat==-2) return true;
    if (stat || info.type!=LIOT_FS_TYPE_FILE) return false;
    /* V1 ended at ack. Zero-extend only after verifying its own CRC. */
    const size_t old_bytes=offsetof(rec_mark_t,value)+offsetof(rec_cursor_t,version_hi);
    bool legacy=info.size==old_bytes+sizeof(uint32_t);
    if (!legacy && info.size!=sizeof(rec_mark_t)) {
        *corrupt=true;
        return true;
    }
    rec_mark_t m={0};
    size_t bytes=legacy ? old_bytes : offsetof(rec_mark_t,crc);
    LFILE fd=liot_fopen(REC_ACK,"rb");
    if (fd<0) return false;
    bool ok=read_exact(fd,&m,bytes) && read_exact(fd,&m.crc,sizeof(m.crc));
    if (liot_fclose(fd) || !ok) return false;
    if (m.magic!=(legacy ? REC_ACK_V1 : REC_ACK_MAGIC) || checksum(&m,bytes)!=m.crc ||
        m.value.scheme[REC_SCHEME_BYTES-1U]) {
        *corrupt=true;
        return true;
    }
    *cursor=m.value;
    *exists=true;
    return true;
}

bool rec_resume(rec_cursor_t *cursor, bool *exists)
{
    bool corrupt;
    return rec_read_cursor(cursor,exists,&corrupt) && !corrupt;
}

bool rec_checkpoint(const rec_cursor_t *cursor)
{
    rec_mark_t m = {REC_ACK_MAGIC, *cursor, 0};
    m.crc = checksum(&m, offsetof(rec_mark_t, crc));
    /* Atomic LittleFS replacement keeps the preceding acknowledged offset
     * recoverable if power is lost while writing the next cursor. */
    LFILE fd = liot_fopen(REC_TEMP, "wb");
    if (fd < 0) return false;
    bool ok = write_exact(fd, &m, sizeof(m)), exists;
    rec_cursor_t readback;
    return !liot_fclose(fd) && ok && !liot_rename(REC_TEMP, REC_ACK) &&
           rec_resume(&readback, &exists) && exists &&
           !memcmp(cursor, &readback, sizeof(*cursor));
}

bool rec_reset_checkpoint(void)
{
    /* Only called after a scan found no audio, or every file was
     * removed after receipt/confirmed discard. A bad cursor must not
     * strand the user on the cleanup screen. */
    return remove_if_present(REC_ACK) && remove_if_present(REC_TEMP);
}
