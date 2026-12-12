// Optional, replaceable movement channel. TCP owns identity, scenes and durable events.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

enum { SST_UDP_OFFER = 8, SST_UDP_READY = 9, SST_UDP_SCENE = 10 };
#define SST_UDP_HEADER 29
#define SST_UDP_MAX 192
#define SST_UDP_TIMEOUT 1500
#define SST_UDP_PROBE_MS 500
// Probes unanswered before the guest calls UDP blocked (3 s at SST_UDP_PROBE_MS).
#define SST_UDP_BLOCKED_PROBES 6
// How long after the co-op welcome a missing UDP offer still counts as "waiting".
#define SST_UDP_OFFER_GRACE_MS 3000

// Plain-language movement-transport verdict for diagnostics, notices and the network checker.
typedef enum {
    SST_UDP_STATE_OFF,         // UDP option off, or not online
    SST_UDP_STATE_WAITING,     // online, the host's UDP offer has not arrived yet
    SST_UDP_STATE_NOT_OFFERED, // the host/relay offers no UDP (its UDP port busy, or an older TCP-only relay)
    SST_UDP_STATE_PROBING,     // probes sent, none answered yet
    SST_UDP_STATE_ACTIVE,      // movement travels over UDP
    SST_UDP_STATE_BLOCKED,     // SST_UDP_BLOCKED_PROBES probes, no answer: NAT/firewall drops UDP
    SST_UDP_STATE_LOST,        // UDP worked earlier, now silent: TCP fallback, retrying
} SstUdpState;
static inline SstUdpState sst_udp_state(bool use_udp, bool online, uint64_t since_welcome_ms, bool offered,
                                        bool active, unsigned probes_sent, unsigned probes_acked) {
    if (!use_udp || !online) return SST_UDP_STATE_OFF;
    if (active) return SST_UDP_STATE_ACTIVE;
    if (!offered) return since_welcome_ms < SST_UDP_OFFER_GRACE_MS ? SST_UDP_STATE_WAITING : SST_UDP_STATE_NOT_OFFERED;
    if (probes_acked) return SST_UDP_STATE_LOST;
    return probes_sent >= SST_UDP_BLOCKED_PROBES ? SST_UDP_STATE_BLOCKED : SST_UDP_STATE_PROBING;
}
static inline const char *sst_udp_state_text(SstUdpState s) {
    switch (s) {
    case SST_UDP_STATE_OFF: return "UDP movement is off; movement uses TCP.";
    case SST_UDP_STATE_WAITING: return "Waiting for the host's UDP offer.";
    case SST_UDP_STATE_NOT_OFFERED: return "The host or relay offered no UDP (its UDP port is in use, or an older TCP-only relay). Movement uses TCP.";
    case SST_UDP_STATE_PROBING: return "Testing UDP to the host...";
    case SST_UDP_STATE_ACTIVE: return "UDP works both ways; movement uses UDP.";
    case SST_UDP_STATE_BLOCKED: return "UDP is blocked: the host never answered. Movement uses TCP. Host: allow and forward UDP on the same port as TCP.";
    case SST_UDP_STATE_LOST: return "UDP stopped answering. Movement uses TCP and UDP is retried automatically.";
    }
    return "";
}

static inline bool sst_udp_pose_valid(const uint8_t *p, size_t n) {
    if (n!=36) return false;
    const unsigned offsets[]={4,8,12,24};
    for (unsigned i=0;i<4;i++) {
        float value; memcpy(&value,p+offsets[i],4);
        if (!isfinite(value) || fabsf(value)>1000000) return false;
    }
    return true;
}

static inline uint32_t sst_udp_u32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static inline void sst_udp_put32(uint8_t *p, uint32_t v) {
    for (int i=0;i<4;i++) p[i]=(uint8_t)(v>>(8*i));
}
// CRC catches accidental corruption (also injected by the chaos tool). Not encryption/MAC.
static inline uint32_t sst_udp_crc(const uint8_t *p, size_t n) {
    uint32_t crc=~0u;
    for (size_t i=0;i<n;i++) {
        if (i>=25 && i<29) continue;
        crc^=p[i];
        for (int b=0;b<8;b++) crc=(crc>>1)^(0xedb88320u & (0u-(crc&1)));
    }
    return ~crc;
}
static inline size_t sst_udp_pack(uint8_t out[SST_UDP_MAX], const uint8_t token[16],
                                 uint32_t seq, uint8_t type, const uint8_t *body, size_t n) {
    if (n>SST_UDP_MAX-SST_UDP_HEADER) return 0;
    memcpy(out,"SSU1",4); memcpy(out+4,token,16); sst_udp_put32(out+20,seq); out[24]=type;
    memcpy(out+29,body,n); sst_udp_put32(out+25,sst_udp_crc(out,n+29)); return n+29;
}
static inline bool sst_udp_valid(const uint8_t *p, size_t n, const uint8_t token[16], uint32_t last) {
    return n>=SST_UDP_HEADER && n<=SST_UDP_MAX && !memcmp(p,"SSU1",4) &&
        !memcmp(p+4,token,16) && (int32_t)(sst_udp_u32(p+20)-last)>0 &&
        sst_udp_u32(p+25)==sst_udp_crc(p,n);
}
// Small token bucket. Probe loss halves the budget; successful probes grow it slowly.
typedef struct { uint64_t at; unsigned credit, rate; } SstUdpBudget;
// `share` as in sst_udp_spend_share: feedback clamps credit to the same rate*share/4 cap that
// bucket refills to, so a READY reply does not trim a fan-in bucket to one sender's burst.
static inline void sst_udp_feedback_share(SstUdpBudget *b, bool good, unsigned share) {
    if (!share) share=1;
    if (!b->rate) b->rate=6000;
    b->rate=good ? (b->rate<23500 ? b->rate+500 : 24000) : (b->rate>3000 ? b->rate/2 : 1500);
    uint64_t cap=(uint64_t)b->rate*share/4;
    if (b->credit>cap) b->credit=(unsigned)cap;
}
static inline void sst_udp_feedback(SstUdpBudget *b, bool good) {
    sst_udp_feedback_share(b,good,1);
}
// Replaceable enemy motion must never starve player poses (they drive owner election and
// avatars): spend only if `reserve` bytes of credit remain afterwards.
// `share` is how many senders the bucket carries: the host's per-receiver bucket forwards every
// other player in the receiver's area, so with 4 players it refills (and caps) at 3x the learned
// per-sender rate instead of splitting one sender's allowance three ways. Clients use share 1.
static inline bool sst_udp_spend_share(SstUdpBudget *b, uint64_t now, size_t bytes, size_t reserve, unsigned share) {
    if (!share) share=1;
    if (!b->rate) { b->rate=6000; b->credit=1500*share; b->at=now; }
    uint64_t rate=(uint64_t)b->rate*share, cap=rate/4;
    uint64_t add=(now-b->at)*rate/1000;
    if (add) { b->credit=(unsigned)(add+b->credit>cap ? cap : add+b->credit); b->at=now; }
    if (bytes+reserve>b->credit) return false;
    b->credit-=(unsigned)bytes; return true;
}
static inline bool sst_udp_spend_reserve(SstUdpBudget *b, uint64_t now, size_t bytes, size_t reserve) {
    return sst_udp_spend_share(b,now,bytes,reserve,1);
}
static inline bool sst_udp_spend(SstUdpBudget *b, uint64_t now, size_t bytes) {
    return sst_udp_spend_share(b,now,bytes,0,1);
}
#define SST_UDP_POSE_RESERVE 400u
// The budget floor (1500 B/s, credit cap 375) is below the reserve plus one MOTION datagram, so a
// lossy path can starve MOTION while poses keep UDP active. Then at most one MOTION per interval
// (per sender, and per receiver on the host) spills to TCP, rotating through actors: owner
// election needs some MOTION within SST_MOTION_INCUMBENT_MS, and followers need corrections.
#define SST_UDP_MOTION_SPILL_MS 100u
// A budget-starved pose spills to TCP at most once per SST_UDP_POSE_SPILL_MS per sender (the client
// side caps its own spill at 10/s too), so a starved receiver keeps a fresh avatar and owner
// election without the host converting every 30-60 Hz UDP pose into a reliable TCP frame.
#define SST_UDP_POSE_SPILL_MS 100u
