#include "sst_scene_history.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#include <windows.h>
#define history_open _open
#define history_fdopen _fdopen
#define history_close _close
#define history_sync _commit
#define history_pid _getpid
#else
#define history_open open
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
    FILE *f=fopen(path,"rb");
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
        fd=history_open(temporary,flags,0600);
        if (fd<0 && errno!=EEXIST) return false;
    }
    if (fd<0) return false;
    FILE *f=history_fdopen(fd,"wb");
    if (!f) {history_close(fd);remove(temporary);return false;}
    bool ok=fwrite(data,1,size,f)==size && !fflush(f) && !history_sync(fileno(f));
    if (fclose(f)) ok=false;
    if (ok) {
#ifdef _WIN32
        ok=MoveFileExA(temporary,path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
#else
        ok=rename(temporary,path)==0;
        if (ok) { // make the rename itself durable
            char dir[1200];snprintf(dir,sizeof dir,"%s",path);
            char *slash=strrchr(dir,'/');
            if (slash) { *slash=0; int dfd=open(*dir?dir:"/",O_RDONLY); if (dfd>=0) { fsync(dfd); close(dfd); } }
        }
#endif
    }
    if (!ok) remove(temporary);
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
// rose | pending[kinds] | session | armed.
static const uint8_t outage_magic[8] = {'S','S','T','O','U','T','1',0};
#define OUTAGE_BODY (SST_WORLD_BYTES*(1+SST_WORLD_KINDS)+SST_OUTAGE_SESSION+1)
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
    FILE *f=fopen(path,"rb");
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
    o->armed=*p?1:0;
    return SST_HISTORY_OK;
}
bool sst_outage_save(const SstOutageCarry *o,const char *path) {
    uint8_t data[OUTAGE_BYTES]={0};
    memcpy(data,outage_magic,sizeof outage_magic);put32(data+8,SST_WORLD_BITS);put32(data+12,GAME_TAG);
    uint8_t *p=data+HEADER;
    memcpy(p,o->rose,SST_WORLD_BYTES);p+=SST_WORLD_BYTES;
    for (unsigned k=0;k<SST_WORLD_KINDS;k++) {memcpy(p,o->pending[k],SST_WORLD_BYTES);p+=SST_WORLD_BYTES;}
    memcpy(p,o->session,SST_OUTAGE_SESSION);p[SST_OUTAGE_SESSION-1]=0;p+=SST_OUTAGE_SESSION;
    *p=o->armed?1:0;
    put32(data+16,outage_checksum(data));
    return write_atomic(path,data,sizeof data);
}
bool sst_outage_remove(const char *path) { return remove(path)==0 || errno==ENOENT; }
