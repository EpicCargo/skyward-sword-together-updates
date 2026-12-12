// Pure consumed-pickup codecs, bounded receipts and inventory-neutral consumption decisions.
// Link src/sst_pickup.c + src/sst_chest.c; no game, sockets, addresses or actor instances.
#include "../src/sst_pickup.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SstScene scene(unsigned room) {
    return (SstScene){.stage="F001r",.room=(uint8_t)room,.layer=1,.entrance=5};
}
static SstPickup pickup(unsigned room,unsigned placed,unsigned seq,uint16_t item) {
    return (SstPickup){.scene=scene(room),.placed_id=(uint16_t)placed,
        .params=item|(255u<<10),.item=item,.sequence=seq};
}
static SstPickupCommit commit(unsigned room,unsigned placed,unsigned epoch,unsigned seq) {
    return (SstPickupCommit){.pickup=pickup(room,placed,seq,4),.epoch=epoch,.from=2};
}
static uint64_t hash(const void *data,size_t n) {
    const unsigned char *p=data;uint64_t h=UINT64_C(14695981039346656037);
    for(size_t i=0;i<n;i++)h=(h^p[i])*UINT64_C(1099511628211);return h;
}
static unsigned callbacks;
static bool expect_snapshot;
static uint32_t expect_epoch;
static void record(const SstPickupCommit *c,void *user) {
    (void)user;callbacks++;assert(c->snapshot==expect_snapshot);
    if(expect_epoch)assert(c->epoch==expect_epoch);
}
static unsigned pending(const SstPickupState *s) {
    callbacks=0;expect_snapshot=false;expect_epoch=0;sst_pickup_pending(s,record,NULL);return callbacks;
}

static void registry_and_codecs(void) {
    for(unsigned id=0;id<512;id++) {
        bool counted=id==2 || id==3 || id==4 || id==32 || id==33 || (id>=161 && id<=176);
        bool expected=counted || id==34 || id==6 || id==7 || id==8 || id==40 || id==41 ||
            id==42 || id==57 || id==60 || (id>=141 && id<=152);
        unsigned counter=999;int amount=999;assert(sst_pickup_item(id,&counter,&amount)==expected);
        if(!expected){assert(counter==999 && amount==999);continue;}
        if(!counted){assert(counter==UINT_MAX && amount==0);}
        else if(id>=161){assert(counter==22+id-161 && amount==1);}
        else assert(counter==0 && amount==(id==2?1:id==3?5:id==4?20:id==32?100:300));
        SstPickup selected=pickup(1,12,id,(uint16_t)id),roundtrip={0};
        uint8_t wire[SST_PICKUP_WIRE_MAX];size_t count=sst_pickup_encode(&selected,wire,sizeof wire);
        assert(sst_pickup_valid(&selected) && count && sst_pickup_decode(wire,count,&roundtrip));
        assert(roundtrip.item==id && roundtrip.params==selected.params);
    }
    SstPickup p=pickup(1,12,0x12345678,176),decoded={0};
    uint8_t bytes[SST_PICKUP_WIRE_MAX+1];memset(bytes,0xa5,sizeof bytes);
    size_t n=sst_pickup_encode(&p,bytes,sizeof bytes);assert(n && n<=SST_PICKUP_WIRE_MAX && bytes[0]==0);
    assert(sst_pickup_decode(bytes,n,&decoded) && decoded.sequence==p.sequence && decoded.params==p.params);
    assert(sst_pickup_key_equal(&p,2,&decoded,3)); // placed identity is sender-independent
    SstPickup before;memset(&before,0x5a,sizeof before);
    for(size_t i=0;i<n;i++){decoded=before;assert(!sst_pickup_decode(bytes,i,&decoded));assert(!memcmp(&decoded,&before,sizeof before));}
    decoded=before;assert(!sst_pickup_decode(bytes,n+1,&decoded));assert(!memcmp(&decoded,&before,sizeof before));
    uint8_t untouched[SST_PICKUP_WIRE_MAX];memset(untouched,0xa5,sizeof untouched);
    assert(!sst_pickup_encode(&p,untouched,n-1));for(unsigned i=0;i<sizeof untouched;i++)assert(untouched[i]==0xa5);

    SstPickupCommit c={.pickup=p,.epoch=0x01020304,.from=0x1234,.presence_generation=77,.received_ms=9999},out;
    n=sst_pickup_commit_encode(&c,bytes,sizeof bytes);assert(n && bytes[0]==1);
    assert(sst_pickup_commit_decode(bytes,n,&out) && out.epoch==c.epoch && out.from==c.from && !out.snapshot);
    assert(!out.presence_generation && !out.received_ms);
    assert(bytes[n-6]==4 && bytes[n-5]==3 && bytes[n-4]==2 && bytes[n-3]==1 && bytes[n-2]==0x34 && bytes[n-1]==0x12);
    assert(!sst_pickup_decode(bytes,n,&decoded));
    c.snapshot=true;n=sst_pickup_commit_encode(&c,bytes,sizeof bytes);assert(bytes[0]==2);
    assert(sst_pickup_commit_decode(bytes,n,&out) && out.snapshot);
    SstPickupCommit old;memset(&old,0x5a,sizeof old);
    for(size_t i=0;i<n;i++){out=old;assert(!sst_pickup_commit_decode(bytes,i,&out));assert(!memcmp(&out,&old,sizeof old));}
    out=old;assert(!sst_pickup_commit_decode(bytes,n+1,&out));assert(!memcmp(&out,&old,sizeof old));
    bytes[0]=3;assert(!sst_pickup_commit_decode(bytes,n,&out));
    n=sst_pickup_encode(&p,bytes,sizeof bytes);assert(!sst_pickup_commit_decode(bytes,n,&out));
    bytes[1]=8;assert(!sst_pickup_decode(bytes,n,&decoded));

    p=pickup(1,12,1,4);assert(sst_pickup_valid(&p));
    p.params|=1u<<20;assert(!sst_pickup_valid(&p));p=pickup(1,12,1,4);
    p.params=(p.params&~(255u<<10))|(128u<<10);assert(!sst_pickup_valid(&p));p=pickup(1,12,1,4);
    p.params^=1;assert(!sst_pickup_valid(&p));p=pickup(1,12,1,4);
    p.token=1;assert(!sst_pickup_valid(&p));p.placed_id=0xffff;assert(sst_pickup_valid(&p));
    SstPickup other=p;assert(!sst_pickup_key_equal(&p,2,&other,3));assert(sst_pickup_key_equal(&p,2,&other,2));
    other.token++;assert(!sst_pickup_key_equal(&p,2,&other,2));p.token=0;assert(!sst_pickup_valid(&p));
    p=pickup(1,12,1,4);p.scene.stage[0]='!';assert(!sst_pickup_valid(&p));
    memset(p.scene.stage,'A',sizeof p.scene.stage);assert(!sst_pickup_valid(&p));

    // Class1 is ONLY the native spawnDrop mask, only dynamic source tokens, and exact raw item.
    for(unsigned id=0;id<512;id++) {
        if(!sst_pickup_item((uint16_t)id,NULL,NULL))continue;
        p=pickup(1,0xffff,1,(uint16_t)id);p.token=UINT64_C(0xfedcba9876543210);
        p.params=SST_PICKUP_DROP_PARAMS|id;assert(sst_pickup_valid(&p));
        n=sst_pickup_encode(&p,bytes,sizeof bytes);assert(n && sst_pickup_decode(bytes,n,&decoded));
        assert(decoded.placed_id==0xffff && decoded.token==p.token && decoded.item==id);
        for(unsigned bit=9;bit<32;bit++)if(bit!=20) {
            SstPickup bad=p;bad.params^=1u<<bit;assert(!sst_pickup_valid(&bad));
        }
        SstPickup bad=p;bad.placed_id=12;bad.token=0;assert(!sst_pickup_valid(&bad));
        bad=p;bad.token=0;assert(!sst_pickup_valid(&bad));
    }
    // Every permitted rarity result is explicit; all other raw/final pairs fail closed.
    for(unsigned raw=61;raw<=64;raw++)for(unsigned item=0;item<512;item++) {
        bool allowed=raw<=62?(item==165 || item==166 || item==168):
            raw==63?(item==171 || item==173):(item==174 || item==175 || item==176);
        p=pickup(1,12,1,(uint16_t)item);p.params=raw|(255u<<10);
        assert(sst_pickup_valid(&p)==allowed);
        if(allowed){n=sst_pickup_encode(&p,bytes,sizeof bytes);assert(n && sst_pickup_decode(bytes,n,&decoded));}
        p.placed_id=0xffff;p.token=1;p.params=SST_PICKUP_DROP_PARAMS|raw;
        assert(!sst_pickup_valid(&p)); // no generic mismatch in dynamic class1 drops
    }
    for(unsigned flag=0;flag<128;flag++) {
        p=pickup(1,12,1,4);p.params=4|(flag<<10);assert(sst_pickup_valid(&p));
        n=sst_pickup_encode(&p,bytes,sizeof bytes);assert(n && sst_pickup_decode(bytes,n,&decoded));
        assert(decoded.placed_id==12 && ((decoded.params>>10)&255)==flag);
        p.placed_id=0xffff;p.token=1;assert(!sst_pickup_valid(&p));
        p=pickup(1,12,1,165);p.params=61|(flag<<10);assert(sst_pickup_valid(&p));
        p.item=164;assert(!sst_pickup_valid(&p)); // permanence cannot broaden rarity resolution
    }
    for(unsigned flag=128;flag<255;flag++) {
        p=pickup(1,12,1,4);p.params=4|(flag<<10);assert(!sst_pickup_valid(&p));
        p.placed_id=0xffff;p.token=1;assert(!sst_pickup_valid(&p));
        p=pickup(1,12,1,165);p.params=61|(flag<<10);assert(!sst_pickup_valid(&p));
    }
    for(unsigned kind=2;kind<16;kind++) {
        p=pickup(1,0xffff,1,4);p.token=1;p.params=4|(255u<<10)|(kind<<20);assert(!sst_pickup_valid(&p));
    }
}

static void host_ledger(void) {
    SstPickupHost *h=calloc(1,sizeof *h);assert(h);SstScene a=scene(1);
    uint32_t epoch=sst_pickup_host_begin(h,&a);assert(epoch && sst_pickup_host_begin(h,&a)==epoch);
    SstPickup p=pickup(1,9,1,4);SstPickupCommit c,dup;
    assert(sst_pickup_host_claim(h,2,&p,&c)==SST_PICKUP_CLAIM_NEW && !c.snapshot && c.epoch==epoch);
    p.sequence=99;assert(sst_pickup_host_claim(h,3,&p,&dup)==SST_PICKUP_CLAIM_DUPLICATE);
    assert(dup.snapshot && dup.from==2 && dup.pickup.sequence==1);
    callbacks=0;expect_snapshot=true;expect_epoch=epoch;sst_pickup_host_snapshots(h,&a,record,NULL);assert(callbacks==1);
    a.entrance++;assert(sst_pickup_host_begin(h,&a)==epoch);
    SstScene occupied[]={a,a};sst_pickup_host_prune(h,occupied,2);
    assert(sst_pickup_host_claim(h,2,&p,&dup)==SST_PICKUP_CLAIM_DUPLICATE);
    uint64_t old=hash(h,sizeof *h);SstScene invalid={0};sst_pickup_host_prune(h,&invalid,1);assert(hash(h,sizeof *h)==old);
    SstPickupCommit sentinel;memset(&sentinel,0x5a,sizeof sentinel);dup=sentinel;p.item=6;
    assert(sst_pickup_host_claim(h,2,&p,&dup)==SST_PICKUP_CLAIM_INVALID && hash(h,sizeof *h)==old);
    assert(!memcmp(&dup,&sentinel,sizeof dup));

    p=pickup(1,400,3,165);p.params=61|(255u<<10);
    assert(sst_pickup_host_claim(h,2,&p,&c)==SST_PICKUP_CLAIM_NEW);
    p.item=166;old=hash(h,sizeof *h);dup=sentinel;
    assert(sst_pickup_host_claim(h,3,&p,&dup)==SST_PICKUP_CLAIM_DUPLICATE && hash(h,sizeof *h)==old);
    assert(dup.snapshot && dup.from==2 && dup.pickup.item==165 && dup.pickup.sequence==3);
    p.item=164;dup=sentinel;
    assert(sst_pickup_host_claim(h,3,&p,&dup)==SST_PICKUP_CLAIM_INVALID && hash(h,sizeof *h)==old);
    assert(!memcmp(&dup,&sentinel,sizeof dup)); // unapproved generic outcome still fails closed
    sst_pickup_host_prune(h,NULL,0);a=scene(1);uint32_t next=sst_pickup_host_begin(h,&a);assert(next>epoch);
    p=pickup(1,9,1,4);assert(sst_pickup_host_claim(h,2,&p,&c)==SST_PICKUP_CLAIM_NEW && c.epoch==next);

    // Dynamic source tokens cannot collide across authenticated collector IDs.
    p=pickup(1,0xffff,2,161);p.token=UINT64_C(0x123456789abcdef0);
    assert(sst_pickup_host_claim(h,2,&p,&c)==SST_PICKUP_CLAIM_NEW);
    assert(sst_pickup_host_claim(h,3,&p,&c)==SST_PICKUP_CLAIM_NEW);
    old=hash(h,sizeof *h);p.item=162;p.params=162|(255u<<10);dup=sentinel;
    assert(sst_pickup_host_claim(h,2,&p,&dup)==SST_PICKUP_CLAIM_INVALID && hash(h,sizeof *h)==old);
    assert(!memcmp(&dup,&sentinel,sizeof dup));

    // Every active area keeps256 keys and the full4096 never evicts a receipt.
    sst_pickup_host_reset(h);SstScene all[SST_PICKUP_AREAS];
    for(unsigned i=0;i<SST_PICKUP_AREAS;i++) {
        all[i]=scene(i);assert(sst_pickup_host_begin(h,&all[i]));
        for(unsigned k=0;k<SST_PICKUPS_PER_AREA;k++) {
            p=pickup(i,k,k+1,2);assert(sst_pickup_host_claim(h,2,&p,&c)==SST_PICKUP_CLAIM_NEW);
        }
        p=pickup(i,300,301,2);old=hash(h,sizeof *h);dup=sentinel;
        assert(sst_pickup_host_claim(h,2,&p,&dup)==SST_PICKUP_CLAIM_FULL && hash(h,sizeof *h)==old);
        assert(!memcmp(&dup,&sentinel,sizeof dup));
    }
    a=scene(99);old=hash(h,sizeof *h);assert(!sst_pickup_host_begin(h,&a) && hash(h,sizeof *h)==old);
    sst_pickup_host_prune(h,all,SST_PICKUP_AREAS);assert(hash(h,sizeof *h)==old);
    sst_pickup_host_prune(h,all+1,SST_PICKUP_AREAS-1);assert(sst_pickup_host_begin(h,&a));
    p=pickup(1,0,1,2);assert(sst_pickup_host_claim(h,9,&p,&dup)==SST_PICKUP_CLAIM_DUPLICATE);
    a=scene(1);callbacks=0;expect_snapshot=true;expect_epoch=0;sst_pickup_host_snapshots(h,&a,record,NULL);assert(callbacks==256);
    sst_pickup_host_reset(h);h->serial=UINT32_MAX;assert(!sst_pickup_host_begin(h,&a));free(h);
}

static void personal_decisions(void) {
    SstPickupState *s=calloc(1,sizeof *s);assert(s);SstScene local=scene(9);
    assert(sst_pickup_begin(s,&local,50));SstPickupCommit c=commit(1,9,77,1);
    assert(sst_pickup_accept(s,&c,1000)==SST_PICKUP_NEW && pending(s)==1);
    assert(sst_pickup_accept(s,&c,1001)==SST_PICKUP_NEW); // consumption processing not marked complete
    SstPickupCommit snapshot=c;snapshot.snapshot=true;
    assert(sst_pickup_accept(s,&snapshot,1002)==SST_PICKUP_NEW && pending(s)==1);
    SstScene elsewhere=scene(5);assert(sst_pickup_begin(s,&elsewhere,88) && pending(s)==1);
    SstPickupCommit second=commit(2,9,78,1);assert(sst_pickup_accept(s,&second,1003)==SST_PICKUP_NEW && pending(s)==2);
    assert(sst_pickup_applied(s,&c) && sst_pickup_applied(s,&c) && pending(s)==1);
    assert(sst_pickup_accept(s,&c,1004)==SST_PICKUP_SEEN);
    SstPickupCommit fresh_epoch=c;fresh_epoch.epoch=79;
    assert(sst_pickup_accept(s,&fresh_epoch,1005)==SST_PICKUP_NEW && pending(s)==2);
    snapshot=commit(3,10,80,2);snapshot.snapshot=true;
    assert(sst_pickup_accept(s,&snapshot,1006)==SST_PICKUP_SNAPSHOT && pending(s)==2);
    snapshot.snapshot=false;assert(sst_pickup_accept(s,&snapshot,1007)==SST_PICKUP_SEEN);
    uint64_t old=hash(s,sizeof *s);SstPickupCommit bad=c;bad.epoch=0;
    assert(sst_pickup_accept(s,&bad,1008)==SST_PICKUP_INVALID && hash(s,sizeof *s)==old);
    bad=c;bad.from=3;assert(sst_pickup_accept(s,&bad,1008)==SST_PICKUP_INVALID && hash(s,sizeof *s)==old);
    bad=c;bad.pickup.sequence++;assert(!sst_pickup_applied(s,&bad) && hash(s,sizeof *s)==old);

    // The collector records its own native award before even having a host epoch.
    sst_pickup_reset(s);local=scene(1);assert(sst_pickup_begin(s,&local,0));
    SstPickup p=pickup(1,9,11,4);assert(sst_pickup_local(s,7,&p,1000));
    assert(sst_pickup_begin(s,&elsewhere,88));c=commit(1,9,77,55); // another player won a simultaneous claim
    assert(sst_pickup_accept(s,&c,1100)==SST_PICKUP_LOCAL && !pending(s));
    assert(sst_pickup_accept(s,&c,1101)==SST_PICKUP_SEEN);
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,0));assert(sst_pickup_local(s,7,&p,1000));
    c=commit(1,9,77,55);c.received_ms=1100;
    assert(sst_pickup_accept(s,&c,100000)==SST_PICKUP_LOCAL); // recipient cutscene delayed the drain
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,0));assert(sst_pickup_local(s,7,&p,1000));
    c=commit(1,9,77,55);c.received_ms=900;
    assert(sst_pickup_accept(s,&c,1100)==SST_PICKUP_LOCAL); // wire arrival can precede native local proof
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,0));assert(sst_pickup_local(s,7,&p,1000));
    c=commit(1,9,77,11);c.from=7;
    assert(sst_pickup_accept(s,&c,1000+SST_PICKUP_LOCAL_FRESH_MS+1)==SST_PICKUP_LOCAL);
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,77));assert(sst_pickup_local(s,7,&p,1000));
    c=commit(1,9,77,55);assert(sst_pickup_accept(s,&c,100000)==SST_PICKUP_LOCAL); // known equal epoch
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,0));assert(sst_pickup_local(s,7,&p,1000));
    c=commit(1,9,78,55);assert(sst_pickup_accept(s,&c,1000+SST_PICKUP_LOCAL_FRESH_MS+1)==SST_PICKUP_NEW);
    assert(pending(s)==1); // expired proof cannot suppress processing a different new incarnation
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,77));c=commit(1,9,77,55);
    assert(sst_pickup_accept(s,&c,1000)==SST_PICKUP_NEW);assert(sst_pickup_local(s,7,&p,1100));
    assert(!pending(s) && sst_pickup_accept(s,&c,1101)==SST_PICKUP_SEEN);

    // Simultaneous collectors can roll different approved materials from one fixed generic source.
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,0));
    p=pickup(1,400,11,166);p.params=61|(255u<<10);assert(sst_pickup_local(s,7,&p,1000));
    c=(SstPickupCommit){.pickup=pickup(1,400,55,165),.epoch=77,.from=2};
    c.pickup.params=61|(255u<<10);
    assert(sst_pickup_accept(s,&c,1100)==SST_PICKUP_LOCAL && !pending(s));
    assert(sst_pickup_accept(s,&c,1101)==SST_PICKUP_SEEN);
    sst_pickup_reset(s);assert(sst_pickup_begin(s,&local,77));
    assert(sst_pickup_accept(s,&c,1000)==SST_PICKUP_NEW);
    assert(sst_pickup_local(s,7,&p,1100) && !pending(s));
    assert(sst_pickup_accept(s,&c,1101)==SST_PICKUP_SEEN);
    SstPickupCommit rejected=c;rejected.pickup.item=164;old=hash(s,sizeof *s);
    assert(sst_pickup_accept(s,&rejected,1102)==SST_PICKUP_INVALID && hash(s,sizeof *s)==old);

    // Global dedup evidence survives arbitrary local area changes and fails closed at capacity.
    sst_pickup_reset(s);
    for(unsigned i=0;i<SST_PICKUP_RECORDS;i++){c=commit(i%16,i,1+i%16,i);assert(sst_pickup_accept(s,&c,i)==SST_PICKUP_NEW);}
    assert(pending(s)==SST_PICKUP_RECORDS);old=hash(s,sizeof *s);c=commit(1,6000,99,5000);
    assert(sst_pickup_accept(s,&c,5000)==SST_PICKUP_FULL && hash(s,sizeof *s)==old);
    local=scene(15);assert(sst_pickup_begin(s,&local,999) && pending(s)==SST_PICKUP_RECORDS);

    // Long 4-player sessions: every teammate's processed receipts fill the table. Records of an
    // area incarnation the host has replaced (older epoch, same area) are reclaimed; live and
    // pending ones never are.
    sst_pickup_reset(s);
    for(unsigned i=0;i<SST_PICKUP_RECORDS;i++){
        c=commit(1+i%2,i,10+i%2,i);c.snapshot=true;assert(sst_pickup_accept(s,&c,i)==SST_PICKUP_SNAPSHOT);
    }
    assert(!pending(s));old=hash(s,sizeof *s);
    c=commit(3,7000,12,1);assert(sst_pickup_accept(s,&c,5000)==SST_PICKUP_FULL && hash(s,sizeof *s)==old); // nothing stale
    c=commit(1,7000,10,1);assert(sst_pickup_accept(s,&c,5000)==SST_PICKUP_FULL && hash(s,sizeof *s)==old); // live epoch
    c=commit(1,7000,13,1);assert(sst_pickup_accept(s,&c,5000)==SST_PICKUP_NEW && pending(s)==1); // room 1 re-incarnated
    SstPickupCommit kept=commit(2,1,11,1);kept.snapshot=true;
    assert(sst_pickup_accept(s,&kept,5001)==SST_PICKUP_SEEN);        // room 2's receipts survived
    SstPickupCommit gone=commit(1,0,10,0);gone.snapshot=true;
    assert(sst_pickup_accept(s,&gone,5002)==SST_PICKUP_SNAPSHOT);    // room 1's old receipts were freed
    // Local proof in the current area: the player's own area epoch reclaims as well.
    sst_pickup_reset(s);
    for(unsigned i=0;i<SST_PICKUP_RECORDS;i++){c=commit(2,i,20,i);c.snapshot=true;assert(sst_pickup_accept(s,&c,i)==SST_PICKUP_SNAPSHOT);}
    local=scene(2);assert(sst_pickup_begin(s,&local,21));
    p=pickup(2,9000,1,4);assert(sst_pickup_local(s,7,&p,6000));
    // Pending (unprocessed) older-epoch commits are never reclaimed.
    sst_pickup_reset(s);
    for(unsigned i=0;i<SST_PICKUP_RECORDS;i++){c=commit(2,i,20,i);assert(sst_pickup_accept(s,&c,i)==SST_PICKUP_NEW);}
    old=hash(s,sizeof *s);c=commit(2,9000,21,1);
    assert(sst_pickup_accept(s,&c,7000)==SST_PICKUP_FULL && hash(s,sizeof *s)==old);
    // A local proof in that full table has nothing to reclaim either: refused, nothing evicted.
    local=scene(2);assert(sst_pickup_begin(s,&local,21));old=hash(s,sizeof *s);
    p=pickup(2,9001,1,4);assert(!sst_pickup_local(s,7,&p,7001) && hash(s,sizeof *s)==old);
    free(s);
}

// A full area (or any never-recorded claim) must not block later claims forever. The host answers
// with a refusal naming the exact request; a claim that gets nothing retires after bounded sends.
static void outgoing_claims(void) {
    SstScene here=scene(1);
    // Refusal codec: direction 3 carries the exact request; commits and requests do not decode as one.
    SstPickup refused=pickup(1,300,257,4),decoded;uint8_t bytes[SST_PICKUP_WIRE_MAX];
    size_t n=sst_pickup_refusal_encode(&refused,bytes,sizeof bytes);
    assert(n==25+5 && bytes[0]==3 && sst_pickup_refusal_decode(bytes,n,&decoded) && !memcmp(&decoded,&refused,sizeof decoded));
    SstPickupCommit c;assert(!sst_pickup_commit_decode(bytes,n,&c) && !sst_pickup_decode(bytes,n,&decoded));
    n=sst_pickup_encode(&refused,bytes,sizeof bytes);assert(n && !sst_pickup_refusal_decode(bytes,n,&decoded));
    // Host: the 257th distinct claim in one area is FULL; the 256 receipts stay.
    SstPickupHost *h=calloc(1,sizeof *h);assert(h && sst_pickup_host_begin(h,&here));
    for(unsigned i=0;i<SST_PICKUPS_PER_AREA;i++){SstPickup p=pickup(1,i,i+1,4);assert(sst_pickup_host_claim(h,1,&p,&c)==SST_PICKUP_CLAIM_NEW);}
    SstPickup over=pickup(1,300,257,4);assert(sst_pickup_host_claim(h,1,&over,&c)==SST_PICKUP_CLAIM_FULL);
    free(h);
    // Client queue: the oldest claim is in flight; later claims wait behind it.
    SstPickupOutgoing q[4]={{.request=pickup(1,300,257,4),.generation=9,.queued=true},
        {.request=pickup(1,301,258,4),.generation=9,.queued=true},{.request=pickup(2,302,259,4),.generation=9,.queued=true},
        {.request=pickup(1,303,260,4),.generation=8,.queued=true}};
    unsigned abandoned=0;uint64_t now=1000;
    int first=sst_pickup_outgoing_next(q,4,&here,9,now,&abandoned);assert(first==0 && !abandoned);
    sst_pickup_outgoing_sent(&q[0],now);
    assert(sst_pickup_outgoing_next(q,4,&here,9,now+SST_PICKUP_RETRY_MS-1,NULL)==-1); // in flight
    assert(sst_pickup_outgoing_next(q,4,&here,9,now+SST_PICKUP_RETRY_MS,NULL)==0);    // resend the same one
    // An explicit refusal retires exactly that request (key + sequence), and the next claim goes out.
    SstPickup other_seq=q[0].request;other_seq.sequence=999;
    assert(!sst_pickup_outgoing_refused(q,4,7,9,&other_seq) && q[0].queued);
    assert(!sst_pickup_outgoing_refused(q,4,7,8,&q[0].request) && q[0].queued); // old generation
    assert(sst_pickup_outgoing_refused(q,4,7,9,&q[0].request)==&q[0] && !q[0].queued);
    assert(sst_pickup_outgoing_next(q,4,&here,9,now+1,NULL)==1);
    // No answer at all: after SST_PICKUP_CLAIM_ATTEMPTS sends the claim retires instead of blocking.
    unsigned sends=0;now=5000;
    for(;;) {
        first=sst_pickup_outgoing_next(q,4,&here,9,now,&abandoned);
        if(first!=1)break;
        sst_pickup_outgoing_sent(&q[1],now);sends++;now+=SST_PICKUP_RETRY_MS;
    }
    assert(sends==SST_PICKUP_CLAIM_ATTEMPTS && !q[1].queued && first==-1); // nothing else here
    // Meanwhile the area-2 claim waited away from its area for more than a retry window: retired
    // too (see below); a fresh one for area 2 is sent when the player is there.
    assert(abandoned==2 && !q[2].queued && q[2].attempts==SST_PICKUP_CLAIM_ATTEMPTS);
    q[2].queued=true;q[2].attempts=0;q[2].away_ms=0;
    assert(sst_pickup_outgoing_next(q,4,&q[2].request.scene,9,now,NULL)==2);           // other area unaffected
    // A receipt retires the key it names.
    SstPickupCommit receipt={.pickup=q[2].request,.epoch=4,.from=7,.snapshot=true};
    sst_pickup_outgoing_receipt(q,4,7,9,&receipt);assert(!q[2].queued && q[3].queued);
    // soak4 host seed 5: a claim whose area the player left before its receipt (unsent behind an
    // in-flight claim, or in flight) could never be admitted (the host takes same-area claims only)
    // yet stayed queued until reconnect: it pinned a bridge slot and was sent on a later return,
    // into what may be a new area incarnation. A quick return still sends it; after a full
    // retry window away it retires like an unanswered claim (attempts = limit, abandoned).
    {
        SstScene away=pickup(2,0,1,4).scene;
        SstPickupOutgoing r[2]={{.request=pickup(1,400,500,4),.generation=9,.queued=true},
            {.request=pickup(1,401,501,4),.generation=9,.queued=true}};
        unsigned gone=0;uint64_t t=20000;
        assert(sst_pickup_outgoing_next(r,2,&here,9,t,&gone)==0);sst_pickup_outgoing_sent(&r[0],t); // in flight, then leave
        assert(sst_pickup_outgoing_next(r,2,&away,9,t+10,&gone)==-1 && r[0].queued && r[1].queued && !gone);
        assert(sst_pickup_outgoing_next(r,2,&here,9,t+SST_PICKUP_RETRY_MS+10,&gone)==0);          // quick return
        uint64_t left=t+SST_PICKUP_RETRY_MS+20,window=(uint64_t)SST_PICKUP_CLAIM_ATTEMPTS*SST_PICKUP_RETRY_MS;
        assert(sst_pickup_outgoing_next(r,2,&away,9,left,&gone)==-1);
        assert(sst_pickup_outgoing_next(r,2,&away,9,left+window-1,&gone)==-1 && r[0].queued && r[1].queued && !gone);
        assert(sst_pickup_outgoing_next(r,2,&away,9,left+window,&gone)==-1 && gone==2 && !r[0].queued && !r[1].queued);
        assert(r[0].attempts>=SST_PICKUP_CLAIM_ATTEMPTS && r[1].attempts>=SST_PICKUP_CLAIM_ATTEMPTS); // bridge forgets local proof
        assert(sst_pickup_outgoing_next(r,2,&here,9,left+window+1,NULL)==-1);                      // never sent on return
    }
    // Forgetting the uncommitted local proof of a refused claim frees its record; a committed one stays.
    SstPickupState *s=calloc(1,sizeof *s);assert(s && sst_pickup_begin(s,&here,0));
    SstPickup mine=pickup(1,300,257,4);assert(sst_pickup_local(s,7,&mine,100));
    SstPickup wrong=mine;wrong.sequence=1;assert(!sst_pickup_forget_local(s,7,&wrong));
    assert(sst_pickup_forget_local(s,7,&mine));
    for(unsigned i=0;i<SST_PICKUP_RECORDS;i++)assert(!s->records[i].used);
    free(s);
}

// Error and ordering paths the scenarios above do not reach.
static void edge_paths(void) {
    SstScene here=scene(1),away=scene(2);
    // Claims go out in sequence order, across the 32-bit wrap, whatever their queue slots.
    SstPickupOutgoing q[3]={{.request=pickup(1,500,3,4),.generation=1,.queued=true},
        {.request=pickup(1,501,UINT32_MAX-1,4),.generation=1,.queued=true},
        {.request=pickup(1,502,UINT32_MAX,4),.generation=1,.queued=true}};
    assert(sst_pickup_outgoing_next(q,3,&here,1,10,NULL)==1);
    q[1].queued=false;assert(sst_pickup_outgoing_next(q,3,&here,1,10,NULL)==2);
    q[2].queued=false;assert(sst_pickup_outgoing_next(q,3,&here,1,10,NULL)==0);
    assert(sst_pickup_outgoing_next(NULL,3,&here,1,10,NULL)==-1 && sst_pickup_outgoing_next(q,3,NULL,1,10,NULL)==-1);
    // An unreadable current area neither sends nor starts away clocks.
    SstScene none={0};
    assert(sst_pickup_outgoing_next(q,3,&none,1,10,NULL)==-1 && !q[0].away_ms && q[0].queued);
    // Away clock: time 0 still starts it; a clock that steps back restarts it instead of retiring.
    unsigned gone=0;uint64_t window=(uint64_t)SST_PICKUP_CLAIM_ATTEMPTS*SST_PICKUP_RETRY_MS;
    assert(sst_pickup_outgoing_next(q,3,&away,1,0,&gone)==-1 && q[0].away_ms==1);
    assert(sst_pickup_outgoing_next(q,3,&away,1,50000,&gone)==-1 && !q[0].queued && gone==1); // a full window away
    q[0].queued=true;q[0].attempts=0;q[0].away_ms=0;gone=0;
    assert(sst_pickup_outgoing_next(q,3,&away,1,50000,&gone)==-1 && q[0].away_ms==50000);
    assert(sst_pickup_outgoing_next(q,3,&away,1,40000,&gone)==-1 && q[0].away_ms==40000 && q[0].queued);
    assert(sst_pickup_outgoing_next(q,3,&away,1,40000+window-1,&gone)==-1 && q[0].queued && !gone);
    assert(sst_pickup_outgoing_next(q,3,&away,1,40000+window,&gone)==-1 && !q[0].queued && gone==1);
    sst_pickup_outgoing_sent(NULL,1);sst_pickup_outgoing_receipt(NULL,3,7,1,NULL);
    assert(!sst_pickup_outgoing_refused(q,3,0,1,&q[0].request) && !sst_pickup_outgoing_refused(NULL,3,7,1,&q[0].request));

    // Local collection: refused before a context, with no local ID, or in another area.
    SstPickupState *s=calloc(1,sizeof *s);assert(s);
    SstPickup mine=pickup(1,600,9,4),there=pickup(2,600,9,4);
    assert(!sst_pickup_local(s,7,&mine,100));
    assert(!sst_pickup_begin(s,&none,1) && !s->initialized);
    assert(sst_pickup_begin(s,&here,3));
    assert(!sst_pickup_local(s,0,&mine,100) && !sst_pickup_local(s,7,&there,100) && !sst_pickup_local(NULL,7,&mine,100));
    assert(sst_pickup_local(s,7,&mine,100));
    assert(!sst_pickup_local(s,7,&mine,200)); // already applied: one local proof per key
    // A rarity source rolls another approved material on this PC: still the same consumed key.
    SstPickup rare=pickup(1,601,10,165);rare.params=61|(255u<<10);
    SstPickup rolled=rare;rolled.item=166;
    assert(sst_pickup_local(s,7,&rare,100) && !sst_pickup_local(s,7,&rolled,200));
    SstPickupCommit c=(SstPickupCommit){.pickup=mine,.epoch=0,.from=7};assert(sst_pickup_accept(s,&c,150)==SST_PICKUP_INVALID);
    c.epoch=3;c.from=0;assert(sst_pickup_accept(s,&c,150)==SST_PICKUP_INVALID);
    assert(sst_pickup_accept(NULL,&c,150)==SST_PICKUP_INVALID);
    c.from=7;assert(sst_pickup_accept(s,&c,150)==SST_PICKUP_LOCAL);
    c.snapshot=true;assert(!sst_pickup_applied(s,&c));c.snapshot=false;
    assert(!sst_pickup_applied(NULL,&c) && !sst_pickup_forget_local(s,0,&mine) && !sst_pickup_forget_local(NULL,7,&mine));
    assert(!sst_pickup_forget_local(s,7,&mine)); // committed: no longer an uncommitted local proof
    free(s);

    // Host: no context, invalid claims and an exhausted epoch counter never admit anything.
    SstPickupHost *h=calloc(1,sizeof *h);assert(h);SstPickupCommit out;
    assert(!sst_pickup_host_begin(NULL,&here) && !sst_pickup_host_begin(h,&none));
    assert(sst_pickup_host_claim(h,7,&mine,&out)==SST_PICKUP_CLAIM_INVALID); // area not begun
    uint32_t epoch=sst_pickup_host_begin(h,&here);assert(epoch);
    assert(sst_pickup_host_claim(h,0,&mine,&out)==SST_PICKUP_CLAIM_INVALID);
    assert(sst_pickup_host_claim(h,7,&mine,NULL)==SST_PICKUP_CLAIM_INVALID);
    assert(sst_pickup_host_claim(NULL,7,&mine,&out)==SST_PICKUP_CLAIM_INVALID);
    h->serial=UINT32_MAX;assert(!sst_pickup_host_begin(h,&away));
    assert(sst_pickup_host_begin(h,&here)==epoch); // an existing area keeps its epoch
    sst_pickup_host_snapshots(h,&none,record,NULL);sst_pickup_host_snapshots(NULL,&here,record,NULL);
    sst_pickup_host_prune(h,NULL,1); // count without seats: ignored
    assert(sst_pickup_host_begin(h,&here)==epoch);
    free(h);

    // Wire: a stage holding a NUL byte inside its declared length is malformed.
    uint8_t bytes[SST_PICKUP_WIRE_MAX];SstPickup decoded;
    size_t n=sst_pickup_encode(&mine,bytes,sizeof bytes);assert(n);
    bytes[3]=0;assert(!sst_pickup_decode(bytes,n,&decoded));
    assert(!sst_pickup_encode(&mine,bytes,n-1) && !sst_pickup_encode(&mine,NULL,sizeof bytes));
    assert(!sst_pickup_refusal_encode(&mine,bytes,n-1) && !sst_pickup_decode(NULL,n,&decoded));
    SstPickupCommit cc={.pickup=mine,.epoch=3,.from=7};
    n=sst_pickup_commit_encode(&cc,bytes,sizeof bytes);assert(n && !sst_pickup_commit_encode(&cc,bytes,n-1));
}

int main(void) {
    registry_and_codecs();host_ledger();personal_decisions();outgoing_claims();edge_paths();
    puts("pickup state PASS: consumed-only registry, native drop/rarity/class guards, strict codecs, non-evicting claims, source-token identity, cross-area consumption records and local/snapshot dedup; refused or unanswered claims retire without blocking the area");
    return 0;
}
