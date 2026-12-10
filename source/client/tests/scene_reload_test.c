// SCENE must be re-announced on a same-area reload (death/continue, recovery reload):
// the host releases held props and peers reset the avatar only on SCENE.
#include "../src/sst_game.h"
#include <stdio.h>
#include <string.h>

static unsigned checks, failures;
#define CHECK(label, condition) do { checks++; if (!(condition)) { failures++; fprintf(stderr, "FAIL %s\n", label); } } while (0)

static SstLocal local(const char *stage, uint8_t room, uint8_t entrance, uint32_t instance, bool valid) {
    SstLocal l = {.valid = valid, .player_instance = valid ? instance : 0};
    if (valid) { snprintf(l.scene.stage, sizeof l.scene.stage, "%s", stage); l.scene.room = room; l.scene.layer = 1; l.scene.entrance = entrance; }
    return l;
}

int main(void) {
    SstSceneAnnounce last = {0};
    SstLocal a = local("F001r", 1, 5, 17, true);
    CHECK("first valid area announces", sst_game_scene_announce(&last, &a));
    CHECK("steady frame is quiet", !sst_game_scene_announce(&last, &a));
    SstLocal respawn = local("F001r", 1, 5, 18, true);
    CHECK("same-area respawn with a new instance announces", sst_game_scene_announce(&last, &respawn));
    CHECK("respawned steady frame is quiet", !sst_game_scene_announce(&last, &respawn));
    SstLocal gap = local("", 0, 0, 0, false);
    CHECK("unreadable load gap announces once", sst_game_scene_announce(&last, &gap));
    CHECK("gap stays quiet", !sst_game_scene_announce(&last, &gap));
    SstLocal back = local("F001r", 1, 5, 19, true);
    CHECK("return after gap announces once", sst_game_scene_announce(&last, &back));
    CHECK("no duplicate after gap", !sst_game_scene_announce(&last, &back));
    SstLocal moved = local("F002", 4, 1, 19, true);
    CHECK("area change announces", sst_game_scene_announce(&last, &moved));
    SstLocal both = local("F001r", 1, 5, 20, true);
    CHECK("area and instance change announce once", sst_game_scene_announce(&last, &both) &&
          !sst_game_scene_announce(&last, &both));
    printf("scene_reload_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
