// Link the ordinary client LIB except sst_net.c, which is included here.
#include "../src/sst_net.c"
#include <assert.h>

static const SstScene area={.stage="F001r",.room=0,.layer=1};
static SstPickup sample(unsigned id,unsigned sequence) {
    return (SstPickup){.scene=area,.placed_id=id,.params=4|(255u<<10),.item=4,.sequence=sequence};
}
static void setup(void) {
    memset(players,0,sizeof players);pickup_n=prop_n=0;status=SST_ONLINE;my_id=1;
    atomic_store(&generation,42);have_scene=true;my_scene=area;my_scene.room=9;
    snprintf(cfg.team,sizeof cfg.team,"team");
    players[0]=(SstPlayer){.id=2,.active=true,.presence_generation=7,.scene=area};
    snprintf(players[0].team,sizeof players[0].team,"team");
}
static void incoming(SstPickupCommit c) {
    uint8_t bytes[SST_PICKUP_WIRE_MAX];size_t n=sst_pickup_commit_encode(&c,bytes,sizeof bytes);
    assert(n);on_frame(T_PICKUP,bytes,n);
}
static unsigned count;static SstPickupCommit delivered;
static void consume(const SstPickupCommit *c,void *user){(void)user;count++;delivered=*c;}
static void drain(unsigned expected){count=0;sst_net_poll_pickups(consume,NULL);assert(count==expected && !pickup_n);}
static unsigned refused_count;static SstPickup refused_last;
static void refused_seen(const SstPickup *p,void *user){(void)user;refused_count++;refused_last=*p;}
int main(void) {
    setup();SstPickupCommit c={.pickup=sample(1,1),.from=2,.epoch=3};
    incoming(c);assert(pickup_n==1);drain(1);
    assert(delivered.presence_generation==7 && delivered.received_ms && !delivered.snapshot);
    // Other-area gains need no local pose. Later source lifecycle cannot revoke a commit.
    incoming(c);players[0].active=false;drain(1);
    setup();incoming(c);Buf b={0};put16(&b,2);on_frame(T_PLAYER_LEAVE,b.b,b.n);drain(1);
    setup();incoming(c);b.n=0;put16(&b,2);putstr(&b,"Returned");putstr(&b,"team");
    on_frame(T_PLAYER_JOIN,b.b,b.n);drain(1);assert(delivered.presence_generation==7);
    setup();incoming(c);b.n=0;put16(&b,2);put_scene(&b,&area);on_frame(T_SCENE,b.b,b.n);
    assert(players[0].presence_generation!=7);drain(1);assert(delivered.presence_generation==7);
    setup();incoming(c);SstScene other=area;other.room=8;sst_net_send_scene(&other);drain(1);
    setup();incoming(c);in_pickups[0].received_ms=1;drain(1); // delay inventory grant safely
    setup();c.from=1;incoming(c);drain(1);assert(delivered.presence_generation==42);
    setup();c.from=99;incoming(c);drain(0);
    setup();c.from=2;snprintf(players[0].team,sizeof players[0].team,"other");incoming(c);drain(0);
    // Host-scoped snapshots/direct ACKs can name departed sources and old areas.
    setup();my_scene=area;c.from=99;c.snapshot=true;incoming(c);drain(1);assert(delivered.snapshot);
    setup();incoming(c);drain(1);assert(delivered.snapshot); // directed old-area ACK
    setup();my_scene=area;incoming(c);other=area;other.room=8;sst_net_send_scene(&other);drain(1);
    // Wrong direction cannot masquerade as a commit, nor replace an undelivered award.
    setup();SstPickup p=sample(8,9);uint8_t bytes[SST_PICKUP_WIRE_MAX];
    size_t n=sst_pickup_encode(&p,bytes,sizeof bytes);assert(n);on_frame(T_PICKUP,bytes,n);drain(0);
    c=(SstPickupCommit){.pickup=sample(1,1),.from=2,.epoch=3};incoming(c);
    c.snapshot=true;incoming(c);assert(pickup_n==1 && !in_pickups[0].snapshot);drain(1);
    setup();for(unsigned i=0;i<PICKUP_QUEUE;i++){c.pickup=sample(i,i+1);c.snapshot=false;incoming(c);}
    assert(pickup_n==PICKUP_QUEUE);drain(PICKUP_QUEUE);
    setup();incoming(c);b.n=0;put16(&b,1);put8(&b,0);on_frame(T_WELCOME,b.b,b.n);drain(0);
    // Reliable request queue reports success to the source FIFO and never queues offline.
    setup();my_scene=area;sock=1;send_len=0;p=sample(8,9);
    assert(sst_net_send_pickup(&p) && sendbuf[4]==T_PICKUP);
    SstPickup decoded;assert(sst_pickup_decode(sendbuf+5,send_len-5,&decoded));
    status=SST_OFFLINE;size_t before=send_len;assert(!sst_net_send_pickup(&p) && send_len==before);
    // A host refusal of our own claim reaches the bridge once (duplicates coalesce), never as a commit.
    setup();p=sample(300,257);n=sst_pickup_refusal_encode(&p,bytes,sizeof bytes);assert(n);
    on_frame(T_PICKUP,bytes,n);on_frame(T_PICKUP,bytes,n);drain(0);assert(refusal_n==1);
    refused_count=0;sst_net_poll_pickup_refusals(refused_seen,NULL);
    assert(refused_count==1 && refused_last.placed_id==300 && refused_last.sequence==257 && !refusal_n);
    on_frame(T_PICKUP,bytes,n);forget_pickups(0);assert(!refusal_n); // a reconnect forgets them
    // soak4 host seed 11 (and tests/soak4 probe): a receipt the host sent before it processed our
    // latest SCENE into this area (withheld by a stalled link while we left and came back) named
    // a dead area incarnation; the bridge adopted its epoch and would delete the respawned pickup
    // while teammates in the live incarnation keep it. The SCENE is preceded by a barrier PING:
    // until its PONG, receipts for the area we entered are stale (the host re-sends the current
    // incarnation's receipts as snapshots after the SCENE); other areas are unaffected.
    setup();my_scene=area;sock=1;send_len=0;
    SstScene away=area;away.room=8;sst_net_send_scene(&away);sst_net_send_scene(&area);
    assert(sendbuf[4]==T_PING && sendbuf[9+4]==T_SCENE); // [PING, SCENE] per entry, PING first
    uint32_t barrier=0;size_t at=0,last_ping=0;
    while(at+5<=send_len){uint32_t len;memcpy(&len,sendbuf+at,4);if(sendbuf[at+4]==T_PING)last_ping=at;at+=4+len;}
    memcpy(&barrier,sendbuf+last_ping+5,4);
    c=(SstPickupCommit){.pickup=sample(40,1),.from=1,.epoch=1};incoming(c);           // own ACK, dead incarnation
    c.from=2;c.pickup=sample(41,1);incoming(c);c.snapshot=true;incoming(c);           // teammate's live/snapshot
    drain(0);
    c=(SstPickupCommit){.pickup=sample(42,1),.from=2,.epoch=1};c.pickup.scene.room=8;incoming(c);drain(1); // other area
    b.n=0;put32(&b,barrier^1);on_frame(T_PONG,b.b,b.n);                                 // an unrelated PONG
    c=(SstPickupCommit){.pickup=sample(43,1),.from=2,.epoch=1,.snapshot=true};incoming(c);drain(0);
    b.n=0;put32(&b,barrier);on_frame(T_PONG,b.b,b.n);                                   // the host saw our SCENE
    c=(SstPickupCommit){.pickup=sample(44,1),.from=2,.epoch=5,.snapshot=true};incoming(c);drain(1);
    assert(delivered.epoch==5 && delivered.pickup.placed_id==44);
    // soak4 host seed 43: the same after a reconnect. The SCENE re-sent with the handshake gets its
    // own barrier (receipts broadcast before the host saw it named an incarnation pruned next),
    // and a PONG of the previous connection's barrier cannot release it.
    send_len=0;on_frame(T_WELCOME,(uint8_t[]){1,0,0},3);status=SST_ONLINE;
    assert(sendbuf[4]==T_PING && sendbuf[9+4]==T_SCENE);
    uint32_t again;memcpy(&again,sendbuf+5,4);assert(again!=barrier);
    c=(SstPickupCommit){.pickup=sample(45,1),.from=2,.epoch=24};incoming(c);drain(0);
    b.n=0;put32(&b,barrier);on_frame(T_PONG,b.b,b.n);incoming(c);drain(0);
    b.n=0;put32(&b,again);on_frame(T_PONG,b.b,b.n);c.epoch=28;c.snapshot=true;incoming(c);drain(1);
    assert(delivered.epoch==28);
    // Review 2026-12-12: a LIVE team commit for the area we enter that the host queued before it
    // processed our barrier PING is dropped too. That loses nothing: commits are inventory-neutral
    // for every receiver (collector-only: the gain is the collector's own native pickup), and the
    // host/relay handle PING then SCENE in stream order, so the same receipt (same epoch, key and
    // collector) follows the PONG as a snapshot (relay_parity_test "races a joiner's barrier").
    // Fed through the engine's receipt steps (pickup_incoming), the end state matches a joiner
    // that took the live commit, for a teammate's commit and for our own ACK, with no second
    // delivery. Only a receipt of an incarnation that ended before our SCENE is never replayed.
    for(unsigned own=0;own<2;own++) {
        static SstPickupState raced,direct;SstPickupOutgoing claims[2][1];
        for(unsigned k=0;k<2;k++) {
            SstPickupState *s=k?&direct:&raced;sst_pickup_reset(s);sst_pickup_begin(s,&area,0);
            claims[k][0]=(SstPickupOutgoing){.request=sample(50,3),.generation=42,.queued=true};
            SstPickup mine=sample(50,3);if(own)assert(sst_pickup_local(s,1,&mine,sst_now_ms()));
        }
        setup();my_scene=away;sock=1;send_len=0;sst_net_send_scene(&area);
        uint32_t token;memcpy(&token,sendbuf+5,4);assert(sendbuf[4]==T_PING && scene_barrier);
        SstPickupCommit live={.pickup=sample(50,3),.from=own?1:2,.epoch=7};
        SstPickupCommit got[2];unsigned n_got[2];
        for(unsigned k=0;k<2;k++) {
            if(k){setup();my_scene=area;scene_barrier=false;incoming(live);}  // the non-racing joiner
            else {
                incoming(live);drain(0);                                           // raced: dropped
                b.n=0;put32(&b,token);on_frame(T_PONG,b.b,b.n);
                SstPickupCommit snap=live;snap.snapshot=true;incoming(snap);        // the SCENE's replay
            }
            count=0;sst_net_poll_pickups(consume,NULL);n_got[k]=count;got[k]=delivered;
            SstPickupState *s=k?&direct:&raced;
            if(sst_world_same_area(&s->scene,&got[k].pickup.scene))sst_pickup_begin(s,&got[k].pickup.scene,got[k].epoch);
            SstPickupDecision d=sst_pickup_accept(s,&got[k],sst_now_ms());
            assert(d==(own?SST_PICKUP_LOCAL:k?SST_PICKUP_NEW:SST_PICKUP_SNAPSHOT));
            if(d==SST_PICKUP_NEW)assert(sst_pickup_applied(s,&got[k]));
            sst_pickup_outgoing_receipt(claims[k],1,1,42,&got[k]);
            assert(!claims[k][0].queued); // a receipt for the placed key retires our claim either way
        }
        assert(n_got[0]==1 && n_got[1]==1 && got[0].snapshot && !got[1].snapshot);
        assert(raced.epoch==7 && direct.epoch==7);
        unsigned pending=0;
        for(unsigned i=0;i<SST_PICKUP_RECORDS;i++) {
            const SstPickupClientRecord *x=&raced.records[i],*y=&direct.records[i];
            assert(x->used==y->used && x->has_commit==y->has_commit && x->applied==y->applied &&
                   x->local==y->local && x->source==y->source);
            if(x->used)assert(x->commit.epoch==y->commit.epoch && x->commit.from==y->commit.from &&
                sst_pickup_key_equal(&x->commit.pickup,x->source,&y->commit.pickup,y->source) &&
                x->applied && x->has_commit);
            pending+=x->used && x->has_commit && !x->applied;
        }
        assert(!pending);
        // A repeated delivery of either form is recognized as already processed: no second effect.
        SstPickupCommit again=live;
        assert(sst_pickup_accept(&raced,&again,sst_now_ms())==SST_PICKUP_SEEN);
        again.snapshot=true;assert(sst_pickup_accept(&direct,&again,sst_now_ms())==SST_PICKUP_SEEN);
    }
    sock=SST_INVALID_SOCKET;free(sendbuf);sendbuf=NULL;send_len=send_cap=0;
    puts("pickup transport PASS: refusals, direction, cross-area authority, collector ACK, retained commits, snapshot scope, bounded queue, reconnect reset");
    return 0;
}
