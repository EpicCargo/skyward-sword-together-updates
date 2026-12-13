// Unit tests for the overlay's world-to-screen projection and drawing logic.
// Stubs ImGui drawing calls to capture what would be drawn.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <assert.h>

#define SST_OVERLAY_TEST
#include "../src/sst_overlay.h"
#define sst_game_local overlay_local
#define sst_remote_network_sample overlay_sample
#define sst_remote_body_shown overlay_body_shown
#include "../src/sst_overlay.c"
#undef sst_game_local
#undef sst_remote_network_sample
#undef sst_remote_body_shown
#include "../src/sst_avatar.h"
#include "../src/sst_world.h"
#ifdef SST_OVERLAY_STANDALONE
SstSettings g_sst;
// CI's standalone build links no client library: minimal pose-flag state with the same
// contract as sst_world.c (the Makefile build exercises the real one).
static bool standalone_event, standalone_boss;
void sst_world_set_event(bool active) { standalone_event = active; }
void sst_world_status_set(bool boss, unsigned applied, unsigned enemies, const char *message) {
    (void)applied; (void)enemies; (void)message; standalone_boss = boss;
}
void sst_world_reset(void) { standalone_event = standalone_boss = false; }
uint8_t sst_world_pose_flags(void) { return (standalone_boss ? 0x80 : 0) | (standalone_event ? 0x40 : 0); }
bool sst_world_trial_stage(const char *s) {
    return !strcmp(s, "S000") || !strcmp(s, "S100") || !strcmp(s, "S200") || !strcmp(s, "S300");
}
#endif

static SstLocal test_local;
static SstRemote test_peer;
static int test_peers;
static bool test_body = true;
static uint32_t test_body_presence;
SstLocal overlay_local(void) { return test_local; }
bool overlay_body_shown(const SstScene *scene, uint16_t id, uint32_t presence) {
    assert(!strcmp(scene->stage, test_local.scene.stage) && id == test_peer.id);
    return test_body && presence == test_body_presence;
}
int overlay_sample(const SstScene *scene, SstRemote *out, int capacity) {
    assert(!strcmp(scene->stage, test_local.scene.stage) && scene->room == test_local.scene.room && capacity >= test_peers);
    if (test_peers) out[0] = test_peer;
    return test_peers;
}

// --- drawing stubs ---

#define MAX_DRAWS 64

typedef struct {
    enum { DRAW_TEXT, DRAW_RECT } type;
    float x, y, w, h;
    unsigned col;
    char text[3 * SST_STR + 8];
} DrawCall;

static DrawCall s_draws[MAX_DRAWS];
static int s_draw_count;

void sst_draw_text(float x, float y, unsigned col, const char *text) {
    if (s_draw_count >= MAX_DRAWS) return;
    DrawCall *d = &s_draws[s_draw_count++];
    d->type = DRAW_TEXT;
    d->x = x; d->y = y; d->col = col;
    snprintf(d->text, sizeof d->text, "%s", text);
}

void sst_draw_rect_filled(float x, float y, float w, float h, unsigned col) {
    if (s_draw_count >= MAX_DRAWS) return;
    DrawCall *d = &s_draws[s_draw_count++];
    d->type = DRAW_RECT;
    d->x = x; d->y = y; d->w = w; d->h = h; d->col = col;
}

static void reset_draws(void) { s_draw_count = 0; }

// --- projection tests ---

static void identity_vp(float vp[16]) {
    memset(vp, 0, 16 * sizeof(float));
    vp[0] = 1; vp[5] = 1; vp[10] = 1; vp[15] = 1;
}

static void test_projection_center(void) {
    float vp[16]; identity_vp(vp);
    float sx, sy;
    int vis = world_to_screen(vp, 1280, 720, (float[]){0, 0, 0}, &sx, &sy);
    assert(vis);
    assert(fabsf(sx - 640.0f) < 1.0f);
    assert(fabsf(sy - 360.0f) < 1.0f);
    printf("  projection_center: ok\n");
}

static void test_projection_behind(void) {
    float vp[16]; identity_vp(vp);
    // point behind camera: w <= 0 after transform (set w-row to make w negative)
    vp[12] = 0; vp[13] = 0; vp[14] = -1; vp[15] = 0;
    float sx, sy;
    int vis = world_to_screen(vp, 1280, 720, (float[]){0, 0, 1}, &sx, &sy);
    assert(!vis); // behind camera
    printf("  projection_behind: ok\n");
}

static void test_projection_offscreen(void) {
    float vp[16]; identity_vp(vp);
    float sx, sy;
    int vis = world_to_screen(vp, 1280, 720, (float[]){2.0f, 0, 0}, &sx, &sy);
    assert(!vis); // x/w = 2.0, outside [-1.2, 1.2]
    printf("  projection_offscreen: ok\n");
}

// --- overlay draw tests (mocked network) ---

// Supply the render snapshot directly; exercise the actual overlay drawing path.

static void test_draw_stubs(void) {
    reset_draws();
    sst_draw_text(100, 200, 0xFFFFFFFF, "Hello");
    sst_draw_rect_filled(10, 20, 50, 8, 0xFF00CC44);
    assert(s_draw_count == 2);
    assert(s_draws[0].type == DRAW_TEXT);
    assert(s_draws[0].x == 100.0f);
    assert(strcmp(s_draws[0].text, "Hello") == 0);
    assert(s_draws[1].type == DRAW_RECT);
    assert(s_draws[1].w == 50.0f);
    printf("  draw_stubs: ok\n");
}

static void test_no_draw_when_hidden(void) {
    reset_draws();
    g_sst.show_names = false;
    SstCamera cam = {.screen_w = 1280, .screen_h = 720};
    identity_vp(cam.view_proj);
    sst_overlay_draw(&cam);
    assert(s_draw_count == 0);
    g_sst.show_names = true;
    printf("  no_draw_when_hidden: ok\n");
}

static void test_no_draw_null_camera(void) {
    reset_draws();
    sst_overlay_draw(NULL);
    assert(s_draw_count == 0);
    printf("  no_draw_null_camera: ok\n");
}

static void test_carry_clearance(void) {
    test_local = (SstLocal){.valid=true, .pose={.health=24, .max_health=24}};
    test_peer = (SstRemote){.id=2, .name="Carrier", .pose={.health=24, .max_health=24}};
    test_peers = 1;
    const unsigned flags[] = {0, SST_EQUIP_SWORD_DRAWN, SST_POSE_CONTEXT_SMALL_CARRY,
        SST_POSE_CONTEXT_SMALL_CARRY|SST_EQUIP_SWORD_DRAWN, SST_POSE_CONTEXT_SMALL_CARRY|0xe1,
        SST_POSE_CONTEXT_UNSUPPORTED};
    for (unsigned screen=0; screen<3; screen++) for (unsigned i=0; i<sizeof flags/sizeof *flags; i++) {
        SstCamera camera={.screen_w=640.f*(screen+1), .screen_h=360.f*(screen+1)};
        identity_vp(camera.view_proj); camera.view_proj[5]=1.f/400;
        test_peer.pose.equip_flags=(uint8_t)flags[i]; reset_draws(); sst_overlay_draw(&camera);
        assert(s_draw_count==3 && s_draws[0].type==DRAW_TEXT && s_draws[1].type==DRAW_RECT);
        float x, rim;
        assert(world_to_screen(camera.view_proj,camera.screen_w,camera.screen_h,(float[]){0,185.5f,0},&x,&rim));
        if ((flags[i]&SST_POSE_CONTEXT_MASK)==SST_POSE_CONTEXT_SMALL_CARRY) {
            // Native small-pot rim around185 game units: even the bar's bottom
            // must sit above that projected volume, with visible pixel clearance.
            assert(s_draws[1].y+s_draws[1].h < rim-8.f);
        } else {
            float ordinary;
            assert(world_to_screen(camera.view_proj,camera.screen_w,camera.screen_h,(float[]){0,180,0},&x,&ordinary));
            assert(fabsf(s_draws[1].y-(ordinary-1))<.001f);
        }
    }
    test_peer.pose.pos[0]=10; reset_draws();
    SstCamera camera={.screen_w=640,.screen_h=360};identity_vp(camera.view_proj);camera.view_proj[5]=1.f/400;
    sst_overlay_draw(&camera);assert(!s_draw_count);
    test_local.valid=false;test_peer.pose.pos[0]=0;reset_draws();sst_overlay_draw(&camera);assert(!s_draw_count);
    test_peers=0;
    puts("  carry clearance:18 flag/resolution cases, offscreen and invalid-local controls passed");
}

// Labels are ImGui, drawn over the finished frame: they must not float over native menus,
// dialogue, cutscenes, fades or the Game Over screen. Avatar geometry is not gated here.
static void test_native_event_hides_labels(void) {
    SstCamera camera={.screen_w=1280,.screen_h=720};identity_vp(camera.view_proj);camera.view_proj[5]=1.f/400;
    test_local=(SstLocal){.valid=true,.scene={.stage="F000",.room=1},.pose={.health=24,.max_health=24}};
    test_peer=(SstRemote){.id=2,.name="Mate",.pose={.health=24,.max_health=24}};
    test_peers=1;
    sst_world_reset();
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==3);
    // Event/cutscene/dialogue or native map/inventory (bit 6): hidden.
    sst_world_set_event(true);assert(sst_world_pose_flags()&0x40);
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==0);
    // Trial stages set bit 6 for the whole stage: labels stay.
    snprintf(test_local.scene.stage,sizeof test_local.scene.stage,"S000");
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==3);
    snprintf(test_local.scene.stage,sizeof test_local.scene.stage,"F000");
    // Event ends: labels return at once (no latch in the overlay).
    sst_world_set_event(false);
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==3);
    // A boss encounter alone (bit 7) is ordinary gameplay with a teammate nearby.
    sst_world_status_set(true,0,0,NULL);assert((sst_world_pose_flags()&0xc0)==0x80);
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==3);
    sst_world_status_set(false,0,0,NULL);
    // Local death (health 0, collapse and Game Over screen) hides labels even if the
    // event flag has not been sampled yet; a dead teammate keeps its label and empty bar.
    test_local.pose.health=0;
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==0);
    test_local.pose.health=24;test_peer.pose.health=0;
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==3 && s_draws[2].w==0);
    sst_world_reset();test_peers=0;
    puts("  native event/death label gate: 8 cases passed");
}

// The tag follows the drawn body: with avatars on, a peer the renderer did not draw (no receipt within
// the grace, or a receipt for another presence) gets no tag; with avatars off, tags stay as markers.
static void test_tag_follows_body(void) {
    SstCamera camera={.screen_w=1280,.screen_h=720};identity_vp(camera.view_proj);camera.view_proj[5]=1.f/400;
    test_local=(SstLocal){.valid=true,.scene={.stage="F000",.room=1},.pose={.health=24,.max_health=24}};
    test_peer=(SstRemote){.id=2,.name="Mate",.presence_generation=5,.pose={.health=24,.max_health=24}};
    test_peers=1;sst_world_reset();test_body_presence=5;
    bool avatars=g_sst.show_avatars;
    g_sst.show_avatars=true;
    test_body=false;reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==0);
    test_body=true;reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==3);
    test_body_presence=4;reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==0);
    test_body_presence=5;
    g_sst.show_avatars=false;test_body=false;
    reset_draws();sst_overlay_draw(&camera);assert(s_draw_count==3);
    g_sst.show_avatars=avatars;test_body=true;test_body_presence=0;test_peers=0;
    puts("  tag follows drawn body: 4 cases passed");
}

// Strict validity check, independent of the overlay's decoder.
static bool test_utf8_ok(const char *s) {
    const unsigned char *u = (const unsigned char *)s;
    while (*u) {
        unsigned cp; int len;
        if (*u < 0x80) { u++; continue; }
        if ((*u & 0xe0) == 0xc0) { cp = *u & 0x1f; len = 2; }
        else if ((*u & 0xf0) == 0xe0) { cp = *u & 0x0f; len = 3; }
        else if ((*u & 0xf8) == 0xf0) { cp = *u & 0x07; len = 4; }
        else return false;
        for (int i = 1; i < len; i++) { if ((u[i] & 0xc0) != 0x80) return false; cp = cp << 6 | (u[i] & 0x3f); }
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
            cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
        u += len;
    }
    return true;
}

// Name tags centre on code points, and a hostile/garbled name draws valid UTF-8 (U+FFFD per bad
// byte) without overflowing the label.
static void test_utf8_names(void) {
    SstCamera camera={.screen_w=1280,.screen_h=720};identity_vp(camera.view_proj);camera.view_proj[5]=1.f/400;
    test_local=(SstLocal){.valid=true,.scene={.stage="F000",.room=1},.pose={.health=24,.max_health=24}};
    test_peers=1;sst_world_reset();
    static const struct { const char *name, *drawn; unsigned glyphs; } cases[] = {
        {"Link", "Link", 4},
        {"Zo\xc3\xab", "Zo\xc3\xab", 3},                                 // 2-byte
        {"\xe3\x83\xaa\xe3\x83\xb3\xe3\x82\xaf", "\xe3\x83\xaa\xe3\x83\xb3\xe3\x82\xaf", 3}, // 3-byte
        {"a\xf0\x9f\x97\xa1", "a\xf0\x9f\x97\xa1", 2},                  // 4-byte
        {"a\xff" "b", "a\xef\xbf\xbd" "b", 3},                           // invalid byte
        {"ab\xe3\x83", "ab\xef\xbf\xbd\xef\xbf\xbd", 4},                 // truncated tail
        {"\xc0\xaf", "\xef\xbf\xbd\xef\xbf\xbd", 2},                     // overlong '/'
        {"\xe0\x80\xaf", "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd", 3},     // overlong 3-byte
        {"\xed\xa0\x80", "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd", 3},     // surrogate
        {"\xf4\x90\x80\x80", "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd", 4}, // > U+10FFFF
        {"\x80x", "\xef\xbf\xbdx", 2},                                    // stray continuation
        {"", "Player", 6},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        test_peer=(SstRemote){.id=2,.pose={.health=24,.max_health=24}};
        snprintf(test_peer.name, sizeof test_peer.name, "%s", cases[i].name);
        reset_draws();sst_overlay_draw(&camera);
        assert(s_draw_count==3 && s_draws[0].type==DRAW_TEXT);
        assert(!strcmp(s_draws[0].text, cases[i].drawn) && test_utf8_ok(s_draws[0].text));
        // The bar is centred on the anchor; the name's centre must coincide with it.
        float centre = s_draws[1].x + 1 + BAR_W * 0.5f;
        assert(fabsf(s_draws[0].x - (centre - cases[i].glyphs * 3.5f)) < .001f);
    }
    // Worst case: a full-length name of invalid bytes, with no NUL inside the field.
    test_peer=(SstRemote){.id=2,.pose={.health=24,.max_health=24}};
    memset(test_peer.name, 0xff, sizeof test_peer.name);
    reset_draws();sst_overlay_draw(&camera);
    assert(s_draw_count==3 && test_utf8_ok(s_draws[0].text));
    assert(strlen(s_draws[0].text) == 3 * sizeof test_peer.name);
    float centre = s_draws[1].x + 1 + BAR_W * 0.5f;
    assert(fabsf(s_draws[0].x - (centre - sizeof test_peer.name * 3.5f)) < .001f);
    test_peers=0;
    printf("  utf8 name tags: %u centring/sanitising cases plus an all-invalid full-length name passed\n",
           (unsigned)(sizeof cases / sizeof *cases));
}

int main(void) {
    g_sst.show_names = true;
    printf("overlay tests:\n");
    test_projection_center();
    test_projection_behind();
    test_projection_offscreen();
    test_draw_stubs();
    test_no_draw_when_hidden();
    test_no_draw_null_camera();
    test_carry_clearance();
    test_native_event_hides_labels();
    test_utf8_names();
    test_tag_follows_body();
    printf("overlay: 6 original checks plus20 carry/visibility contracts and UTF-8 name tags passed\n");
    return 0;
}
