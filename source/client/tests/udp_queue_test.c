// Deterministic saturation check without a timing race against the network thread.
#include "../src/sst_net.c"
#include <assert.h>

static void paced_tick(uint64_t now) {
    udp_probe_at=udp_ack_at=now;
    udp_budget=(SstUdpBudget){.at=now,.credit=SST_UDP_HEADER+4+36+SST_UDP_POSE_RESERVE,.rate=6000};
    udp_tick(now);
}
// Guests read these messages. The Windows CRT strerror prints "Unknown error" for the socket
// errno range, so every common Winsock code must map to an errno with fixed (glibc) wording.
static void socket_error_text(void) {
    static const struct { int code; const char *text; } table[]={
        {ECONNREFUSED,"Connection refused"},{ETIMEDOUT,"Connection timed out"},
        {EHOSTUNREACH,"No route to host"},{ENETUNREACH,"Network is unreachable"},
        {EADDRINUSE,"Address already in use"},{EACCES,"Permission denied"},
        {ECONNRESET,"Connection reset by peer"},{ECONNABORTED,"Software caused connection abort"},
        {EADDRNOTAVAIL,"Cannot assign requested address"},{ENETDOWN,"Network is down"},
        {EMSGSIZE,"Message too long"},{ENETRESET,"Network dropped connection on reset"},
    };
    for (size_t i=0;i<sizeof table/sizeof *table;i++) {
        assert(!strcmp(sst_socket_strerror(table[i].code),table[i].text));
#ifndef _WIN32
        assert(!strcmp(sst_socket_strerror(table[i].code),strerror(table[i].code)));
#endif
    }
#ifdef _WIN32
    static const struct { int wsa, code; } wsa[]={
        {WSAECONNREFUSED,ECONNREFUSED},{WSAETIMEDOUT,ETIMEDOUT},{WSAEHOSTUNREACH,EHOSTUNREACH},
        {WSAENETUNREACH,ENETUNREACH},{WSAEADDRINUSE,EADDRINUSE},{WSAEACCES,EACCES},
        {WSAECONNRESET,ECONNRESET},{WSAEMSGSIZE,EMSGSIZE},{WSAENETRESET,ENETRESET},
        {WSAEWOULDBLOCK,EAGAIN},{WSAEINPROGRESS,EINPROGRESS},
    };
    for (size_t i=0;i<sizeof wsa/sizeof *wsa;i++) {
        assert(sst_socket_code(wsa[i].wsa)==wsa[i].code);
        assert(!strstr(sst_socket_strerror(sst_socket_code(wsa[i].wsa)),"Unknown"));
    }
#endif
    // One bad or bounced datagram must not end a UDP drain; a would-block must.
    assert(sst_socket_datagram_skippable(EMSGSIZE) && sst_socket_datagram_skippable(ECONNRESET));
    assert(!sst_socket_datagram_skippable(EAGAIN));
}
int main(void) {
    socket_error_text();
    {   // Enemy motion keeps a reserve for player poses; poses may use all of the credit.
        SstUdpBudget b={.at=1000,.credit=SST_UDP_HEADER+4+36,.rate=6000};
        assert(!sst_udp_spend_reserve(&b,1000,SST_UDP_HEADER+4+36,SST_UDP_POSE_RESERVE));
        assert(sst_udp_spend(&b,1000,SST_UDP_HEADER+4+36));
        SstUdpBudget c={.at=1000,.credit=SST_UDP_HEADER+4+36+SST_UDP_POSE_RESERVE,.rate=6000};
        assert(sst_udp_spend_reserve(&c,1000,SST_UDP_HEADER+4+36,SST_UDP_POSE_RESERVE) && c.credit==SST_UDP_POSE_RESERVE);
    }
    {   // Host fan-in: one receiver's bucket carries three senders' 60 Hz poses plus the owner's
        // MOTION bursts (16 actors at 10 Hz) from a fresh/just-halved 6000 B/s rate. Split three
        // ways (share 1) the poses alone overrun it and MOTION only spends the initial credit; with
        // share 3 every pose fits and MOTION gets through.
        const size_t pose=SST_UDP_HEADER+10+36, mot=SST_UDP_HEADER+10+80;
        for (unsigned share=1;share<=3;share+=2) {
            SstUdpBudget b={0};
            unsigned poses[3]={0},motions=0,offered=0;
            for (uint64_t t=1000;t<3000;t+=1) {
                if (t%17==0) for (unsigned s=0;s<3;s++) { offered++; poses[s]+=sst_udp_spend_share(&b,t,pose,0,share); }
                if (t%100==0) for (unsigned a=0;a<16;a++) motions+=sst_udp_spend_share(&b,t,mot,SST_UDP_POSE_RESERVE,share);
            }
            unsigned total=poses[0]+poses[1]+poses[2];
            fprintf(stderr,"fan-in share %u: poses %u/%u/%u of %u, motion %u\n",share,poses[0],poses[1],poses[2],offered,motions);
            if (share==1) assert(total<offered/2 && motions<=16); // only the initial credit
            else {
                assert(total==offered && motions>0);
                for (unsigned s=0;s<3;s++) assert(poses[s]*3==offered);
            }
        }
        // share 1 is the client bucket: identical to sst_udp_spend_reserve.
        SstUdpBudget x={0},y={0};
        for (uint64_t t=0;t<500;t+=7) assert(sst_udp_spend_share(&x,t,90,0,1)==sst_udp_spend(&y,t,90) && x.credit==y.credit);
        // ...and share-1 feedback is sst_udp_feedback, for every rate step and credit.
        for (unsigned r=0;r<=24000;r+=250) for (unsigned c=0;c<=7000;c+=125) for (int g=0;g<2;g++) {
            SstUdpBudget f={.credit=c,.rate=r},e=f;
            sst_udp_feedback_share(&f,g,1); sst_udp_feedback(&e,g);
            assert(f.credit==e.credit && f.rate==e.rate);
        }
    }
    {   // Fan-in READY: the host's share-3 bucket caps at rate*3/4. A good READY reply (every
        // ~500 ms) must not trim it to one sender's rate/4, or MOTION spills to TCP right after.
        const size_t pose=SST_UDP_HEADER+10+36, mot=SST_UDP_HEADER+10+80;
        const unsigned share=3;
        SstUdpBudget b={0};
        unsigned trims=0,motions_after=0,ready=0;
        for (uint64_t t=1000;t<6000;t+=1) {
            if (t%500==0) {
                unsigned before=b.credit; ready++;
                sst_udp_feedback_share(&b,true,share);
                if (b.credit<before) trims++;
                assert(b.credit<=(uint64_t)b.rate*share/4);
                // Right after the reply the owner's 16-actor MOTION burst still fits above the pose
                // reserve (the old rate/4 cap trimmed the credit and spilled part of the burst to TCP).
                for (unsigned a=0;a<16;a++) motions_after+=sst_udp_spend_share(&b,t,mot,SST_UDP_POSE_RESERVE,share);
            }
            if (t%17==0) for (unsigned s=0;s<3;s++) assert(sst_udp_spend_share(&b,t,pose,0,share));
        }
        fprintf(stderr,"fan-in READY share %u: %u replies, %u credit trims, motion %u of %u\n",share,ready,trims,motions_after,16*ready);
        assert(ready==10 && trims==0 && motions_after==16*ready);
        // The share-1 cap would have trimmed the same bucket at the first reply.
        SstUdpBudget full={.at=1000,.credit=6000*share/4,.rate=6000},old=full;
        sst_udp_feedback_share(&full,true,share); sst_udp_feedback(&old,true);
        assert(full.credit==6000*share/4 && old.credit==6500/4);
        // Lost probes still clamp the halved rate's shared cap.
        sst_udp_feedback_share(&full,false,share);
        assert(full.rate==3250 && full.credit==3250*share/4);
    }
    udp_active=true; udp_scene=1;
    Buf body={.n=36};
    for (unsigned i=0;i<SST_ENEMIES+100;i++) queue_live(T_MOTION,&body,i+1);
    queue_live(T_POSE,&body,0);
    unsigned poses=0, motions=0;
    for (unsigned i=0;i<udp_out_n;i++) { poses+=udp_out[i].type==T_POSE; motions+=udp_out[i].type==T_MOTION; }
    assert(poses==1 && motions==SST_ENEMIES && udp_out_n==SST_ENEMIES+1);
    for (unsigned i=0;i<SST_ENEMIES;i++) assert(udp_out[i].key==i+1);
    // Latest avatar and actor samples still replace existing entries in a saturated queue.
    body.b[0]=42; queue_live(T_POSE,&body,0); queue_live(T_MOTION,&body,1);
    queue_live(T_MOTION,&body,SST_ENEMIES);
    assert(udp_out_n==SST_ENEMIES+1 && udp_out[SST_ENEMIES].body[0]==42 && udp_out[0].body[0]==42);
    assert(udp_out[SST_ENEMIES-1].body[0]==42);
    udp_scene_request(); assert(!udp_out_n && !udp_scene);
    for (unsigned i=0;i<SST_ENEMIES+1;i++) assert(!udp_out[i].type);
    assert(sst_socket_init());
    SstSocket receiver=sst_socket_open(AF_INET,SOCK_DGRAM,0);
    assert(receiver!=SST_INVALID_SOCKET);
    struct sockaddr_in address={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    assert(!sst_socket_bind(receiver,(void *)&address,sizeof address));
    SstSocklen size=sizeof address;
    assert(!sst_socket_name(receiver,(void *)&address,&size));
    udp_sock=sst_socket_open(AF_INET,SOCK_DGRAM,0);
    assert(udp_sock!=SST_INVALID_SOCKET && !sst_socket_connect(udp_sock,(void *)&address,size));
    udp_offered=udp_active=true; udp_scene=1;
    // One datagram of budget per tick, with every actor refreshed in a fixed order.
    // Retention plus a cursor advanced by real sends must reach the last actor too.
    for (unsigned tick=0;tick<SST_ENEMIES;tick++) {
        for (unsigned i=0;i<SST_ENEMIES;i++) {
            body.b[0]=(uint8_t)(i+1); body.b[1]=(uint8_t)((i+1)>>8);
            queue_live(T_MOTION,&body,i+1);
        }
        paced_tick(sst_now_ms());
        assert(udp_out_n==SST_ENEMIES-1); // other fresh updates survive the budget shortage
        SstPoll poller={.fd=receiver,.events=POLLIN};
        assert(sst_socket_poll(&poller,1,100)>0);
        uint8_t packet[SST_UDP_MAX];
        assert(sst_socket_recv(receiver,packet,sizeof packet)==SST_UDP_HEADER+4+36);
        assert(packet[24]==T_MOTION && (unsigned)(packet[33]|packet[34]<<8)==tick+1);
    }
    // Disappeared actors must not leave obsolete samples waiting behind the budget.
    for (unsigned i=0;i<SST_ENEMIES+1;i++) if (udp_out[i].type)
        udp_out[i].updated=(uint32_t)sst_now_ms()-SST_MOTION_TIMEOUT_MS-1;
    paced_tick(sst_now_ms()); assert(!udp_out_n);
    unsigned cursor=udp_cursor; paced_tick(sst_now_ms()); assert(udp_cursor==cursor);
    // The producer can enqueue just after the network thread sampled its tick time.
    // A one-millisecond future timestamp is fresh, including across the 32-bit wrap.
    queue_live(T_MOTION,&body,1);
    for (unsigned i=0;i<SST_ENEMIES+1;i++) if (udp_out[i].type) udp_out[i].updated=0;
    uint64_t before_wrap=UINT32_MAX;
    udp_probe_at=udp_ack_at=before_wrap;
    udp_budget=(SstUdpBudget){.at=before_wrap,.rate=6000};
    udp_motion_spill_at=before_wrap; // a TCP spill this interval would also empty the slot
    udp_tick(before_wrap); assert(udp_out_n==1);
    // Starved for a whole spill interval: one MOTION leaves over TCP instead of waiting.
    size_t queued=send_len; udp_budget=(SstUdpBudget){.at=before_wrap+SST_UDP_MOTION_SPILL_MS,.rate=1500};
    udp_probe_at=udp_ack_at=before_wrap+SST_UDP_MOTION_SPILL_MS;
    udp_tick(before_wrap+SST_UDP_MOTION_SPILL_MS); assert(!udp_out_n && send_len>queued);
    queue_live(T_MOTION,&body,1);
    udp_scene_request(); assert(!udp_out_n);
    sst_socket_close(receiver); sst_socket_close(udp_sock); udp_sock=SST_INVALID_SOCKET;
    puts("UDP saturation PASS: reserved avatar, 256 actors, fresh unsent updates retained, paced round-robin fairness, stale expiry, scene reset");
    return 0;
}
