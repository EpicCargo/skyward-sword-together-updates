#include "sst_scene_history.h"
#include "sst_path.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#define history_fdopen _fdopen
#define history_close _close
#define history_sync _commit
#define history_pid _getpid
#else
#include <unistd.h>
#define history_fdopen fdopen
#define history_close close
#define history_sync fsync
#define history_pid getpid
#endif

#define HEADER 20u
#define FILE_BYTES (HEADER + SST_WORLD_BYTES)
#define GAME_TAG 0x53530100u // SSHD 1.0.0; wire protocol is deliberately independent.
static const uint8_t magic[8] = {'S','S','T','S','C','N','1',0};
static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(8*i));
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static uint32_t checksum(const uint8_t *data) {
    uint32_t h=2166136261u;
    for (unsigned i=0;i<FILE_BYTES;i++) if (i<16 || i>=HEADER) h=(h^data[i])*16777619u;
    return h;
}
bool sst_scene_history_record(SstSceneHistory *h, const SstWorld *w, unsigned bit) {
    if (!sst_world_flag_allowed(SST_WORLD_SCENE,bit)) return false;
    unsigned byte=bit/8;uint8_t mask=1u<<(bit%8);
    if (!(w->known[SST_WORLD_SCENE][byte]&mask) || (w->pending[SST_WORLD_SCENE][byte]&mask) ||
        (w->scene_receipts[byte]&mask) || (h->bits[byte]&mask)) return false;
    h->bits[byte]|=mask;h->dirty=true;return true;
}
unsigned sst_scene_history_recover(const SstSceneHistory *h,const uint8_t owned[SST_WORLD_BYTES],SstWorld *w) {
    unsigned count=0;
    for (unsigned bit=0;bit<SST_WORLD_BITS;bit++) {
        unsigned byte=bit/8;uint8_t mask=1u<<(bit%8);
        if ((h->bits[byte]&owned[byte]&mask) && sst_world_learn(w,SST_WORLD_SCENE,bit)) count++;
    }
    return count;
}
unsigned sst_scene_history_prune(SstSceneHistory *h,const SstWorld *w) {
    unsigned count=0;
    for(unsigned bit=0;bit<SST_WORLD_BITS;bit++) {
        unsigned byte=bit/8;uint8_t mask=1u<<(bit%8);
        if((h->bits[byte]&mask) && (!sst_world_flag_allowed(SST_WORLD_SCENE,bit) || (w->scene_receipts[byte]&mask))) {
            h->bits[byte]&=(uint8_t)~mask;h->dirty=true;count++;
        }
    }
    return count;
}
SstHistoryResult sst_scene_history_load(SstSceneHistory *h,const char *path) {
    FILE *f=sst_path_fopen(path,"rb");
    if (!f) return errno==ENOENT?SST_HISTORY_MISSING:SST_HISTORY_IO;
    uint8_t data[FILE_BYTES+1];size_t n=fread(data,1,sizeof data,f);
    bool error=ferror(f);if (fclose(f)) error=true;
    if (error) return SST_HISTORY_IO;
    if (n!=FILE_BYTES || memcmp(data,magic,sizeof magic) || get32(data+8)!=SST_WORLD_BITS ||
        get32(data+12)!=GAME_TAG || get32(data+16)!=checksum(data)) return SST_HISTORY_INVALID;
    memcpy(h->bits,data+HEADER,SST_WORLD_BYTES);h->dirty=false;return SST_HISTORY_OK;
}
static bool write_atomic(const char *path,const uint8_t *data,size_t size) {
    char temporary[1200];
    int flags=O_WRONLY|O_CREAT|O_EXCL;
#ifdef _WIN32
    flags|=O_BINARY;
#endif
    // An existing temporary is never clobbered. One left by a crashed process that had the same
    // pid would otherwise fail every later save, so fall back to a few alternative names.
    int fd=-1;
    for (unsigned attempt=0;attempt<8 && fd<0;attempt++) {
        int n=attempt?snprintf(temporary,sizeof temporary,"%s.tmp.%lu.%u",path,(unsigned long)history_pid(),attempt):
            snprintf(temporary,sizeof temporary,"%s.tmp.%lu",path,(unsigned long)history_pid());
        if (n<0 || (size_t)n>=sizeof temporary) return false;
        fd=sst_path_open(temporary,flags,0600); // sst_path.h: Unicode folder names on Windows
        if (fd<0 && errno!=EEXIST) return false;
    }
    if (fd<0) return false;
    FILE *f=history_fdopen(fd,"wb");
    if (!f) {history_close(fd);sst_path_remove(temporary);return false;}
    bool ok=fwrite(data,1,size,f)==size && !fflush(f) && !history_sync(fileno(f));
    if (fclose(f)) ok=false;
    if (ok) {
        ok=sst_path_replace(temporary,path);
#ifndef _WIN32
        if (ok) { // make the rename itself durable
            char dir[1200];snprintf(dir,sizeof dir,"%s",path);
            char *slash=strrchr(dir,'/');
            if (slash) { *slash=0; sst_path_sync_dir(*dir?dir:"/"); }
        }
#endif
    }
    if (!ok) sst_path_remove(temporary);
    return ok;
}
bool sst_scene_history_save(SstSceneHistory *h,const char *path) {
    uint8_t data[FILE_BYTES]={0};memcpy(data,magic,sizeof magic);
    put32(data+8,SST_WORLD_BITS);put32(data+12,GAME_TAG);memcpy(data+HEADER,h->bits,SST_WORLD_BYTES);
    put32(data+16,checksum(data));
    if (!write_atomic(path,data,sizeof data)) return false;
    h->dirty=false;return true;
}

// Outage carry file: magic, bit count, game tag, checksum (same header as the history), then
// rose | pending[kinds] | session | armed | since (u64). Version 2 added since; a version 1 file
// reads as invalid and is replaced (it has no stamp, so it could never expire).
static const uint8_t outage_magic[8] = {'S','S','T','O','U','T','2',0};
#define OUTAGE_BODY (SST_WORLD_BYTES*(1+SST_WORLD_KINDS)+SST_OUTAGE_SESSION+1+8)
#define OUTAGE_BYTES (HEADER+OUTAGE_BODY)
static uint32_t outage_checksum(const uint8_t *data) {
    uint32_t h=2166136261u;
    for (unsigned i=0;i<OUTAGE_BYTES;i++) if (i<16 || i>=HEADER) h=(h^data[i])*16777619u;
    return h;
}
static bool bit_set(const uint8_t *m,unsigned b) { return m[b/8]&(1u<<(b%8)); }
void sst_outage_capture(SstOutageCarry *o,const SstSceneCatchup *c,const SstWorld *w,const char *session) {
    // Runs on offline bridge ticks: plain copies. Restore re-checks every bit (policy, receipts).
    memset(o,0,sizeof *o);
    memcpy(o->rose,c->rose,sizeof o->rose);
    memcpy(o->pending,w->pending,sizeof o->pending);
    snprintf(o->session,sizeof o->session,"%s",session?session:"");
    o->armed=c->armed;
}
void sst_outage_merge_pending(SstOutageCarry *dst,const SstOutageCarry *restored) {
    for (unsigned k=0;k<SST_WORLD_KINDS;k++)
        for (unsigned i=0;i<SST_WORLD_BYTES;i++) dst->pending[k][i]|=restored->pending[k][i];
}
bool sst_outage_empty(const SstOutageCarry *o) {
    if (o->armed) return false;
    for (unsigned i=0;i<SST_WORLD_BYTES;i++) {
        if (o->rose[i]) return false;
        for (unsigned k=0;k<SST_WORLD_KINDS;k++) if (o->pending[k][i]) return false;
    }
    return true;
}
unsigned sst_outage_restore_scenes(const SstOutageCarry *o,SstSceneCatchup *c) {
    unsigned n=0;
    for (unsigned b=0;b<SST_WORLD_BITS;b++) {
        uint8_t mask=(uint8_t)(1u<<(b%8));
        if (!bit_set(o->rose,b) || !sst_world_flag_allowed(SST_WORLD_SCENE,b) || (c->rose[b/8]&mask)) continue;
        c->rose[b/8]|=mask;n++;
    }
    if (o->armed) c->armed=true;
    return n;
}
unsigned sst_outage_restore_pending(const SstOutageCarry *o,const char *session,SstWorld *w) {
    if (!session || !o->session[0] || strcmp(session,o->session)) return 0;
    unsigned n=0;
    for (unsigned k=0;k<SST_WORLD_KINDS;k++)
        for (unsigned b=0;b<SST_WORLD_BITS;b++)
            if (bit_set(o->pending[k],b) && sst_world_receive(w,k,b,1)) n++;
    return n;
}
SstHistoryResult sst_outage_load(SstOutageCarry *o,const char *path) {
    FILE *f=sst_path_fopen(path,"rb");
    if (!f) return errno==ENOENT?SST_HISTORY_MISSING:SST_HISTORY_IO;
    uint8_t data[OUTAGE_BYTES+1];size_t n=fread(data,1,sizeof data,f);
    bool error=ferror(f);if (fclose(f)) error=true;
    if (error) return SST_HISTORY_IO;
    if (n!=OUTAGE_BYTES || memcmp(data,outage_magic,sizeof outage_magic) || get32(data+8)!=SST_WORLD_BITS ||
        get32(data+12)!=GAME_TAG || get32(data+16)!=outage_checksum(data)) return SST_HISTORY_INVALID;
    const uint8_t *p=data+HEADER;
    memset(o,0,sizeof *o);
    memcpy(o->rose,p,SST_WORLD_BYTES);p+=SST_WORLD_BYTES;
    for (unsigned k=0;k<SST_WORLD_KINDS;k++) {memcpy(o->pending[k],p,SST_WORLD_BYTES);p+=SST_WORLD_BYTES;}
    memcpy(o->session,p,SST_OUTAGE_SESSION);o->session[SST_OUTAGE_SESSION-1]=0;p+=SST_OUTAGE_SESSION;
    o->armed=*p?1:0;p++;
    o->since=(uint64_t)get32(p)|(uint64_t)get32(p+4)<<32;
    return SST_HISTORY_OK;
}
bool sst_outage_save(const SstOutageCarry *o,const char *path) {
    uint8_t data[OUTAGE_BYTES]={0};
    memcpy(data,outage_magic,sizeof outage_magic);put32(data+8,SST_WORLD_BITS);put32(data+12,GAME_TAG);
    uint8_t *p=data+HEADER;
    memcpy(p,o->rose,SST_WORLD_BYTES);p+=SST_WORLD_BYTES;
    for (unsigned k=0;k<SST_WORLD_KINDS;k++) {memcpy(p,o->pending[k],SST_WORLD_BYTES);p+=SST_WORLD_BYTES;}
    memcpy(p,o->session,SST_OUTAGE_SESSION);p[SST_OUTAGE_SESSION-1]=0;p+=SST_OUTAGE_SESSION;
    *p++=o->armed?1:0;
    put32(p,(uint32_t)o->since);put32(p+4,(uint32_t)(o->since>>32));
    put32(data+16,outage_checksum(data));
    return write_atomic(path,data,sizeof data);
}
bool sst_outage_remove(const char *path) { return sst_path_remove(path)==0 || errno==ENOENT; }


// ---- Keeper (engine sst_world.c wiring) ----
#define OUTAGE_LOAD_ATTEMPTS 3u      // a read error is retried this many times in all
#define OUTAGE_LOAD_RETRY_MS 1000u
#define OUTAGE_BACKOFF_MIN_MS 1000u  // write/remove failures: doubled per failure up to the max
#define OUTAGE_BACKOFF_MAX_MS 60000u
#define OUTAGE_CLOCK_SLACK_S 3600u   // a stamp further in the future means the clock was set back
bool sst_outage_expired(const SstOutageCarry *o, uint64_t wall_s) {
    if (!o->since || o->since > wall_s + OUTAGE_CLOCK_SLACK_S) return true;
    return o->since < wall_s && wall_s - o->since > SST_OUTAGE_MAX_AGE_S; // (a stamp inside the slack is not old)
}
void sst_outage_keeper_init(SstOutageKeeper *k, const char *path) {
    memset(k,0,sizeof *k);
    if (path && strlen(path)<sizeof k->path) snprintf(k->path,sizeof k->path,"%s",path);
    if (!k->path[0]) k->file=SST_OUTAGE_HANDS_OFF;
}
static void keeper_failed(SstOutageKeeper *k, uint64_t now_ms) {
    k->backoff_ms=k->backoff_ms?k->backoff_ms*2:OUTAGE_BACKOFF_MIN_MS;
    if (k->backoff_ms>OUTAGE_BACKOFF_MAX_MS) k->backoff_ms=OUTAGE_BACKOFF_MAX_MS;
    k->retry_at=now_ms+k->backoff_ms;
}
static void keeper_done(SstOutageKeeper *k) { k->backoff_ms=0;k->retry_at=0; }
SstOutageEvent sst_outage_keeper_ready(SstOutageKeeper *k, SstSceneCatchup *c, char *session, size_t session_size,
                                       uint64_t now_ms, uint64_t wall_s, unsigned *queued) {
    if (queued) *queued=0;
    if (k->file!=SST_OUTAGE_UNREAD || now_ms<k->retry_at) return SST_OUTAGE_NONE;
    SstHistoryResult r=sst_outage_load(&k->restored,k->path);
    if (r==SST_HISTORY_IO) {
        // Another program may hold the file (Windows sharing violation). It was not read, so it
        // must not be replaced or removed: retry, then leave it alone for this run.
        memset(&k->restored,0,sizeof k->restored);
        if (++k->load_failures>=OUTAGE_LOAD_ATTEMPTS) { k->file=SST_OUTAGE_HANDS_OFF;k->retry_at=0;return SST_OUTAGE_GAVE_UP; }
        k->retry_at=now_ms+OUTAGE_LOAD_RETRY_MS;
        return SST_OUTAGE_RETRY;
    }
    k->file=SST_OUTAGE_READ;k->retry_at=0;
    if (r!=SST_HISTORY_OK) {
        memset(&k->restored,0,sizeof k->restored);
        k->clean=r==SST_HISTORY_MISSING; // an invalid file is replaced or removed
        return r==SST_HISTORY_MISSING?SST_OUTAGE_MISSING:SST_OUTAGE_INVALID;
    }
    SstOutageEvent e=SST_OUTAGE_RESTORED;
    if (sst_outage_expired(&k->restored,wall_s)) e=SST_OUTAGE_EXPIRED;
    // Read only after an online pass of another session (a retried read): that team's carry is
    // neither queued nor handed over. The online pass removes the file.
    else if (session[0] && strcmp(session,k->restored.session)) e=SST_OUTAGE_OTHER_SESSION;
    if (e!=SST_OUTAGE_RESTORED) {
        memset(&k->restored,0,sizeof k->restored);
        k->clean=false;
        if (e==SST_OUTAGE_EXPIRED && sst_outage_remove(k->path)) k->clean=true;
        return e;
    }
    unsigned n=sst_outage_restore_scenes(&k->restored,c);
    if (queued) *queued=n;
    if (!session[0]) snprintf(session,session_size,"%s",k->restored.session);
    k->restore=true;k->written=k->restored;k->clean=false;k->since=k->restored.since;
    return SST_OUTAGE_RESTORED;
}
void sst_outage_keeper_offline(SstOutageKeeper *k, const SstSceneCatchup *c, const SstWorld *w, const char *session,
                               uint64_t now_ms, uint64_t wall_s) {
    if (k->file!=SST_OUTAGE_READ || now_ms<k->retry_at) return; // never overwrite an unread file
    sst_outage_capture(&k->now,c,w,session);
    if (k->restore) sst_outage_merge_pending(&k->now,&k->restored);
    bool empty=sst_outage_empty(&k->now);
    // The stamp is when the link was last up (this run's last online pass, else the restored one);
    // rewrites during solo play never move it.
    if (!empty) { if (!k->since) k->since=wall_s; k->now.since=k->since; }
    if (empty ? k->clean : !k->clean && !memcmp(&k->now,&k->written,sizeof k->now)) return;
    if (empty ? sst_outage_remove(k->path) : sst_outage_save(&k->now,k->path)) {
        k->written=k->now;k->clean=empty;keeper_done(k);
    } else keeper_failed(k,now_ms);
}
unsigned sst_outage_keeper_online(SstOutageKeeper *k, const char *session, SstWorld *w,
                                  uint64_t now_ms, uint64_t wall_s, bool *dropped) {
    if (dropped) *dropped=false;
    k->since=wall_s;
    if (k->file!=SST_OUTAGE_READ) return 0;
    unsigned n=0;
    if (k->restore) {
        n=sst_outage_restore_pending(&k->restored,session,w);
        if (dropped) *dropped=strcmp(session,k->restored.session)!=0;
        k->restore=false;memset(&k->restored,0,sizeof k->restored);
    }
    if (k->clean || now_ms<k->retry_at) return n;
    if (sst_outage_remove(k->path)) { k->clean=true;memset(&k->written,0,sizeof k->written);keeper_done(k); }
    else keeper_failed(k,now_ms);
    return n;
}
