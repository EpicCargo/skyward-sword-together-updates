# Default to clang. `CC ?= clang` never applied because make predefines CC=cc,
# so replace CC only while it still has make's built-in value. CC given on the
# command line or in the environment (CI passes CC=clang) is used as is.
ifeq ($(origin CC),default)
CC := $(if $(shell command -v clang 2>/dev/null),clang,cc)
endif
CFLAGS ?= -O2 -g -Wall -Wextra -std=c11 -D_GNU_SOURCE
# Keep the builder's home folder out of binaries (debug info, __FILE__).
override CFLAGS += $(if $(HOME),-ffile-prefix-map=$(HOME)=~)
B := build
LIB := src/sst_origin.c src/sst_net.c src/sst_host.c src/sst_pose_buffer.c src/sst_remote.c src/sst_avatar.c src/sst_hand.c src/sst_animation.c src/sst_pose_probe.c src/sst_resource_pose.c src/sst_resource_model.c src/sst_resource_world.c src/sst_skeleton.c src/sst_rig.c src/sst_flags.c src/sst_backup.c src/sst_world.c src/sst_enemy_motion.c src/sst_enemy_anim.c src/sst_chest.c src/sst_game.c src/sst_scene_history.c src/sst_props.c src/sst_pickup.c src/sst_census.c src/sst_debug.c src/sst_dev_tools.c src/sst_destinations.c src/sst_teleport.c src/sst_teammate.c src/sst_netdiag.c src/sst_path.c
HDR := $(wildcard src/*.h) $(wildcard src/*.inc)
LDLIBS ?= -lpthread -lm
# Test clients must not drop sst-netdiag.log into the working folder; netdiag_test sets its own path.
export SST_NETDIAG_LOG := off

$(B)/net_e2e: tests/net_e2e.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tests/net_e2e.c $(LIB) $(LDLIBS)

$(B)/two_player_sim: tests/two_player_sim.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tests/two_player_sim.c $(LIB) $(LDLIBS)

$(B)/overlay_test: $(B)/net_queue_alloc_test $(B)/enemy_motion_merge_test $(B)/protocol_compat_test $(B)/net_regress_test $(B)/debug_test tests/overlay_test.c src/sst_overlay.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/overlay_test.c $(LIB) $(LDLIBS)

$(B)/unit: tests/unit.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/unit.c $(LIB) $(LDLIBS)

$(B)/host_fixture: tests/host_fixture.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/host_fixture.c $(LIB) $(LDLIBS)

$(B)/origin_test: tests/origin_test.c src/sst_origin.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/origin_test.c src/sst_origin.c -lpthread

$(B)/geometry_only_test: tests/geometry_only_test.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/geometry_only_test.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c -lm

$(B)/phase_admission_test: tests/phase_admission_test.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/phase_admission_test.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c -lm

$(B)/remote_frame_test: tests/remote_frame_test.c src/sst_remote.c src/sst_pose_buffer.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/remote_frame_test.c src/sst_remote.c src/sst_pose_buffer.c -lpthread -lm

$(B)/avatar_events_test: tests/avatar_events_test.c src/sst_remote.c src/sst_pose_buffer.c src/sst_rig.c src/sst_skeleton.c src/sst_resource_model.c src/sst_resource_pose.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/avatar_events_test.c src/sst_remote.c src/sst_pose_buffer.c src/sst_rig.c src/sst_skeleton.c src/sst_resource_model.c src/sst_resource_pose.c -lpthread -lm

$(B)/remote_test: tests/remote_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/remote_test.c $(LIB) $(LDLIBS)

$(B)/four_player: tests/four_player.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/four_player.c $(LIB) $(LDLIBS)

$(B)/avatar_test: tests/avatar_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/avatar_test.c $(LIB) $(LDLIBS)

$(B)/animation_test: tests/animation_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/animation_test.c $(LIB) $(LDLIBS)

$(B)/probe_tracks_test: tests/probe_tracks_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/probe_tracks_test.c $(LIB) $(LDLIBS)

$(B)/pose_probe_test: tests/pose_probe_test.c src/sst_pose_probe.c src/sst_path.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/pose_probe_test.c src/sst_pose_probe.c src/sst_path.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c -lm

test: $(B)/probe_tracks_test $(B)/pose_probe_test

$(B)/carry_reader_test: tests/carry_reader_test.c tests/render_local_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/carry_reader_test.c $(LIB) $(LDLIBS)

$(B)/carry_context_test: tests/carry_context_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/carry_context_test.c $(LIB) $(LDLIBS)

$(B)/carry_cohort_test: tests/carry_cohort_test.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/carry_cohort_test.c src/sst_animation.c src/sst_avatar.c src/sst_hand.c -lm

$(B)/resource_pose_test: tests/resource_pose_test.c src/sst_resource_pose.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/resource_pose_test.c src/sst_resource_pose.c -lm

$(B)/resource_model_test: tests/resource_model_test.c src/sst_resource_model.c src/sst_resource_pose.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/resource_model_test.c src/sst_resource_model.c src/sst_resource_pose.c -lm

$(B)/resource_world_test: tests/resource_world_test.c src/sst_resource_world.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/resource_world_test.c src/sst_resource_world.c -lm

$(B)/motion_reconcile_test: tests/motion_reconcile_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/motion_reconcile_test.c $(LIB) $(LDLIBS)

$(B)/rig_test: tests/rig_test.c src/sst_rig.c src/sst_skeleton.c src/sst_resource_model.c src/sst_resource_pose.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/rig_test.c src/sst_rig.c src/sst_skeleton.c src/sst_resource_model.c src/sst_resource_pose.c -lpthread -lm

RIG_SRC := src/sst_rig.c src/sst_skeleton.c src/sst_resource_model.c src/sst_resource_pose.c
$(B)/rig_bench_test: tests/rig_bench_test.c $(RIG_SRC) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/rig_bench_test.c $(RIG_SRC) -lpthread -lm
# Unsanitized build of the same test for meaningful per-call costs: ./build/rig_bench [rounds]
$(B)/rig_bench: tests/rig_bench_test.c $(RIG_SRC) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tests/rig_bench_test.c $(RIG_SRC) -lpthread -lm

# The same equivalence with the skinning palette forced onto the libm fmaf path (no FMA dispatch).
$(B)/rig_bench_libm_test: tests/rig_bench_test.c $(RIG_SRC) $(HDR) | $(B)
	$(CC) $(CFLAGS) -DSST_SKEL_NO_FMA_DISPATCH -fsanitize=address,undefined -o $@ tests/rig_bench_test.c $(RIG_SRC) -lpthread -lm
# Per-game-frame co-op costs outside the rig (motion, enemy health, remote, props, notices, network lock).
# The test build also proves the lookup hints change no result; ./build/frame_bench [repeats] for timings.
FRAME_BENCH_SRC := $(filter-out src/sst_net.c,$(LIB)) src/sst_notice.c
$(B)/frame_bench_test: tests/frame_bench_test.c $(LIB) src/sst_notice.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -DSST_FRAME_BENCH_EQUIVALENCE -fsanitize=address,undefined -o $@ tests/frame_bench_test.c $(FRAME_BENCH_SRC) $(LDLIBS)
$(B)/frame_bench: tests/frame_bench_test.c $(LIB) src/sst_notice.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -DSST_FRAME_BENCH_EQUIVALENCE -o $@ tests/frame_bench_test.c $(FRAME_BENCH_SRC) $(LDLIBS)

# Engine follower loop replica (runtime/hle/sst_world.c): old vs current selection give identical writes.
# ./build/follow_lookup_bench [repeats] for timings.
$(B)/follow_lookup_test: tests/follow_lookup_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/follow_lookup_test.c $(LIB) $(LDLIBS)
$(B)/follow_lookup_bench: tests/follow_lookup_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tests/follow_lookup_test.c $(LIB) $(LDLIBS)

# Engine enemy animation selection replica (runtime/hle/sst_world.c enemy_anim): old pairwise vs O(n) pass.
# ./build/anim_lookup_bench [repeats] for timings.
$(B)/anim_lookup_test: tests/anim_lookup_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/anim_lookup_test.c $(LIB) $(LDLIBS)
$(B)/anim_lookup_bench: tests/anim_lookup_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tests/anim_lookup_test.c $(LIB) $(LDLIBS)

test: $(B)/resource_pose_test $(B)/resource_model_test $(B)/resource_world_test $(B)/rig_test $(B)/rig_bench_test $(B)/rig_bench_libm_test $(B)/frame_bench_test $(B)/motion_reconcile_test $(B)/follow_lookup_test $(B)/anim_lookup_test

# Optional ENEMY_ANIM 0x35 (docs/enemy-animation-sync.md): policy/codec, client queue, embedded host, Node relay.
$(B)/enemy_anim_test: tests/enemy_anim_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/enemy_anim_test.c $(LIB) $(LDLIBS)

$(B)/anim_net_test: tests/anim_net_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/anim_net_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/anim_host_test: tests/anim_host_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/anim_host_test.c $(filter-out src/sst_host.c,$(LIB)) $(LDLIBS)

enemy-anim-test: $(B)/enemy_anim_test $(B)/anim_net_test $(B)/anim_host_test
	./$(B)/enemy_anim_test
	./$(B)/anim_net_test
	./$(B)/anim_host_test
	node tests/relay_anim_test.js
	node tests/relay_id_wrap_test.js

test: $(B)/enemy_anim_test $(B)/anim_net_test $(B)/anim_host_test

$(B)/carry_transport_test: tests/carry_transport_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/carry_transport_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/carry_playout_test: tests/carry_playout_test.c src/sst_pose_buffer.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/carry_playout_test.c src/sst_pose_buffer.c -lm

$(B)/render_local_test: tests/render_local_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/render_local_test.c $(LIB) $(LDLIBS)

$(B)/drawn_context_test: tests/drawn_context_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/drawn_context_test.c $(LIB) $(LDLIBS)

$(B)/dev_tools_test: tests/dev_tools_test.c src/sst_dev_tools.c src/sst_destinations.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/dev_tools_test.c src/sst_dev_tools.c src/sst_destinations.c $(LDLIBS)

$(B)/teleport_test: tests/teleport_test.c src/sst_teleport.c src/sst_destinations.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/teleport_test.c src/sst_teleport.c src/sst_destinations.c $(LDLIBS)

$(B)/teammate_test: tests/teammate_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/teammate_test.c $(LIB) $(LDLIBS)

$(B)/destinations_test: tests/destinations_test.c src/sst_destinations.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/destinations_test.c src/sst_destinations.c $(LDLIBS)

$(B)/sword_state_test: tests/sword_state_test.c tests/render_local_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/sword_state_test.c $(LIB) $(LDLIBS)

$(B)/hand_offset_test: tests/hand_offset_test.c src/sst_hand.c src/sst_avatar.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/hand_offset_test.c src/sst_hand.c src/sst_avatar.c $(LDLIBS)

$(B)/pose_cadence_test: tests/pose_cadence_test.c src/sst_pose_buffer.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/pose_cadence_test.c -lm

$(B)/world_test: tests/world_test.c $(LIB) $(HDR) src/sst_story_policy.inc | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/world_test.c $(LIB) $(LDLIBS)

$(B)/joiner_deadlock_test: tests/joiner_deadlock_test.c $(LIB) $(HDR) src/sst_story_policy.inc | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/joiner_deadlock_test.c $(LIB) $(LDLIBS)

$(B)/save_bind_test: tests/save_bind_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/save_bind_test.c $(LIB) $(LDLIBS)
# Unsanitized twin for timings (./build/save_bind_bench [repeats]): the save_identify file-read replay.
$(B)/save_bind_bench: tests/save_bind_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tests/save_bind_test.c $(LIB) $(LDLIBS)

$(B)/motion_test: tests/motion_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/motion_test.c $(LIB) $(LDLIBS)

$(B)/stream_test: tests/stream_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/stream_test.c $(LIB) $(LDLIBS)

$(B)/defeat_test: tests/defeat_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/defeat_test.c $(LIB) $(LDLIBS)

$(B)/spawn_test: tests/spawn_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/spawn_test.c $(LIB) $(LDLIBS)

$(B)/chest_test: tests/chest_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/chest_test.c $(LIB) $(LDLIBS)
# Engine chest_rewards replica (runtime/hle/sst_world.c): freestanding 0x281 claims confirm from own metadata.
$(B)/chest_rewards_test: tests/chest_rewards_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/chest_rewards_test.c $(LIB) $(LDLIBS)
test: $(B)/chest_rewards_test
# Engine world-bridge audit replicas (runtime/hle/sst_world.c): session-switch cache reset and
# stale enemy actor / defeat FlagSpace writes, old and proposed logic side by side.
$(B)/bridge_audit_test: tests/bridge_audit_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/bridge_audit_test.c $(LIB) $(LDLIBS)
test: $(B)/bridge_audit_test

$(B)/diagnostics_test: tests/diagnostics_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/diagnostics_test.c $(LIB) $(LDLIBS)

$(B)/queue_fixture: tests/queue_fixture.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/queue_fixture.c $(LIB) $(LDLIBS)

$(B)/udp_fixture: tests/udp_fixture.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/udp_fixture.c $(LIB) $(LDLIBS)

$(B)/udp_queue_test: tests/udp_queue_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/udp_queue_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

# sst-netdiag.log: transitions once, RTT summary, rotation, write failure, no names/addresses.
$(B)/netdiag_test: tests/netdiag_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/netdiag_test.c $(LIB) $(LDLIBS)
test: $(B)/netdiag_test

# This PC's LAN addresses for the Multiplayer tab: filtering, format, 10 s cache (not in LIB: the engine links iphlpapi).
$(B)/netaddr_test: tests/netaddr_test.c src/sst_netaddr.c src/sst_netaddr.h | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/netaddr_test.c src/sst_netaddr.c

$(B)/rejoin_test: tests/rejoin_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/rejoin_test.c $(LIB) $(LDLIBS)

$(B):
	mkdir -p $@

$(B)/scene_history_test: tests/scene_history_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/scene_history_test.c $(LIB) $(LDLIBS)

$(B)/backup_safety_test: tests/backup_safety_test.c src/sst_backup.c src/sst_backup.h src/sst_path.c src/sst_path.h | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/backup_safety_test.c src/sst_backup.c src/sst_path.c

test: $(B)/backup_safety_test

# Unicode-safe file access (Windows wide calls behind UTF-8 paths) and SST's files in non-ASCII folders.
$(B)/path_test: tests/path_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/path_test.c $(LIB) $(LDLIBS)

# ---- Tests ---------------------------------------------------------------
# `make test` runs every check below; without -j they run one by one in this
# order, with -jN in parallel. Each check is its own target (run/<name>), so a
# failing check fails `make test` (and names itself), and output is synchronized
# per target so each check's output stays in one block under -j.
# No check needs serializing: sockets bind port 0 (or retry on EADDRINUSE),
# scratch files come from mkstemp/mkdtemp/tempfile, relay logs and UDP result
# directories have distinct names, and run_e2e.sh/run_sim.sh draw their relay
# port from disjoint ranges below the kernel's ephemeral range.
# Add a check with ONE line, which keeps concurrent edits easy to merge:
#   test: run/<binary>                                        plain native binary
#   $(eval $(call check,<name>,<command>[,<prerequisites>]))  anything else
# In a check command write $(comma) for a comma and $$$$ for a shell $.
MAKEFLAGS += --output-sync=target
comma := ,
.PHONY: test FORCE
FORCE:

# Binaries the script checks launch.
FIXTURES := $(B)/net_e2e $(B)/two_player_sim $(B)/rejoin_test $(B)/host_fixture $(B)/four_player $(B)/queue_fixture $(B)/udp_fixture $(B)/network_check $(B)/soak4_agent

run/%: $(B)/% FORCE
	./$(B)/$*

define check
test: run/$(1)
run/$(1): $(3) FORCE
	$(2)
endef

test: run/path_test
run/path_test: $(B)/path_test FORCE
	python3 -c 'import subprocess,tempfile; d=tempfile.TemporaryDirectory(prefix="sst-path-"); subprocess.run(["./$(B)/path_test",d.name],check=True); d.cleanup()'

run/pose_probe_test: $(B)/pose_probe_test FORCE
	python3 -c 'import subprocess,tempfile; d=tempfile.TemporaryDirectory(prefix="sst-probe-"); subprocess.run(["./$(B)/pose_probe_test",d.name],check=True); d.cleanup()'

run/prop_capacity_test: $(B)/prop_capacity_test FORCE
	for m in 1 2 3; do ./$(B)/prop_capacity_test $$m || exit 1; done

# Origin state is latched per process: one process per scenario.
ORIGIN_REASONS := arm_overlap source_overlap known hard known_hard hard_known race poison
GPU_RETIRE_PASS := normal hard_wait closed_submit
# A failed or short GPU acknowledgement must abort (fail closed), not trip an assert.
GPU_RETIRE_ABORT := failure short
run/origin_reason_test: $(B)/origin_reason_test FORCE
	for m in $(ORIGIN_REASONS); do ./$(B)/origin_reason_test $$m || exit 1; done

run/gpu_retirement_test: $(B)/gpu_retirement_test FORCE
	for m in $(GPU_RETIRE_PASS); do ./$(B)/gpu_retirement_test $$m || exit 1; done
	@for m in $(GPU_RETIRE_ABORT); do \
	  log=$$(ulimit -c 0; ./$(B)/gpu_retirement_test $$m 2>&1); rc=$$?; \
	  if [ $$rc -ne 134 ] || printf '%s' "$$log" | grep -q 'Assertion'; then \
	    echo "gpu_retirement_test $$m: expected abort, got rc=$$rc"; printf '%s\n' "$$log" | tail -n 5; exit 1; fi; \
	  echo "gpu_retirement_test $$m: aborted as required"; done

run/udp_e2e_relay: $(FIXTURES) FORCE
	SST_UDP_RESULTS=$(B)/udp-network-relay SST_TEST_HOST_COMMAND='["node","tests/relay_fixture.js"]' python3 tests/udp_e2e.py

test: run/presence_frame_test
test: run/notice_test
test: run/notice_net_test
test: run/catchup_net_test
test: run/scene_incarnation_test
test: run/scene_reload_test
test: run/prop_defeat_test
test: run/scene_transport_test
test: run/drawn_context_test
test: run/dev_tools_test
test: run/teleport_test
test: run/destinations_test
test: run/teammate_test
test: run/sword_state_test
test: run/carry_reader_test
test: run/carry_context_test
test: run/carry_cohort_test
test: run/resource_pose_test
test: run/resource_model_test
test: run/resource_world_test
test: run/rig_test
test: run/avatar_events_test
$(eval $(call check,rig_bench_test,./$(B)/rig_bench_test 50,$(B)/rig_bench_test))
$(eval $(call check,rig_bench_libm_test,./$(B)/rig_bench_libm_test 20,$(B)/rig_bench_libm_test))
$(eval $(call check,frame_bench_test,./$(B)/frame_bench_test 1,$(B)/frame_bench_test))
$(eval $(call check,follow_lookup_test,./$(B)/follow_lookup_test 20,$(B)/follow_lookup_test))
$(eval $(call check,anim_lookup_test,./$(B)/anim_lookup_test 20,$(B)/anim_lookup_test))
test: run/motion_reconcile_test
test: run/enemy_anim_test
test: run/anim_net_test
test: run/anim_host_test
$(eval $(call check,relay_anim_test,node tests/relay_anim_test.js))
$(eval $(call check,relay_id_wrap_test,node tests/relay_id_wrap_test.js))
$(eval $(call check,relay_selftest_test,node tests/relay_selftest_test.js))
$(eval $(call check,relay_udp_port0_test,node tests/relay_udp_port0_test.js))
$(eval $(call check,relay_idle_test,node tests/relay_idle_test.js))
# Internet-facing limits: total and per-address connection caps, pre-HELLO deadline, stats.
$(eval $(call check,relay_limits_test,node tests/relay_limits_test.js))
# Optional --state-dir persistence: restart/crash replay parity, corrupt files, hostile names, debounce, caps.
$(eval $(call check,relay_state_test,node tests/relay_state_test.js))
# Relay restart mid-session (SIGKILL, with and without --state-dir): flags converge, policy and rewards hold.
$(eval $(call check,relay_restart_resync_test,node tests/relay_restart_resync_test.js))
$(eval $(call check,relay_parity_test,node tests/relay_parity_test.js $(B)/host_fixture,$(B)/host_fixture))
# Seeded wire fuzz of server/relay.js and the room worker (a few seconds each, fixed seed);
# `node tests/relay_fuzz_test.js --long` (and worker_fuzz_test.mjs --long) explore for 10 minutes.
$(eval $(call check,relay_fuzz_test,node tests/relay_fuzz_test.js))
$(eval $(call check,worker_test,node --no-warnings --experimental-loader ../server/rooms/test/cloudflare-loader.mjs --test ../server/rooms/test/worker.test.mjs))
$(eval $(call check,worker_fuzz_test,node --no-warnings --experimental-loader ../server/rooms/test/cloudflare-loader.mjs ../server/rooms/test/worker_fuzz_test.mjs))
$(eval $(call check,online_room_codes,SST_TEST_SESSION_HOST=$(abspath $(B)/sst-session-host$(EXEEXT)) python3 ../launcher/tests/test_online_room_codes.py,$(B)/sst-session-host$(EXEEXT)))
test: run/probe_tracks_test
test: run/pose_probe_test
test: run/carry_transport_test
test: run/carry_playout_test
test: run/render_local_test
test: run/pose_cadence_test
test: run/hand_offset_test
test: run/motion_queue_test
test: run/session_lifecycle_test
test: run/debug_test
test: run/net_regress_test
test: run/protocol_compat_test
test: run/enemy_motion_merge_test
test: run/net_queue_alloc_test
test: run/census_test
test: run/pickup_state_test
test: run/pickup_net_test
test: run/pickup_host_test
test: run/prop_state_test
test: run/prop_roster_test
test: run/prop_net_test
test: run/prop_host_test
test: run/prop_capacity_test
test: run/prop_lifecycle_test
test: run/prop_contention_test
test: run/carry_events_test
test: run/prop_event_net_test
test: run/prop_event_host_test
test: run/scene_history_test
test: run/backup_safety_test
test: run/unit
test: run/overlay_test
test: run/origin_test
test: run/origin_lifetime_test
test: run/origin_reason_test
test: run/gpu_retirement_test
test: run/origin_authority_test
test: run/geometry_only_test
test: run/phase_admission_test
test: run/remote_frame_test
test: run/remote_test
test: run/avatar_test
test: run/animation_test
test: run/world_test
test: run/joiner_deadlock_test
test: run/save_bind_test
test: run/spawn_test
test: run/stream_test
test: run/defeat_test
test: run/motion_test
test: run/chest_test
test: run/chest_rewards_test
test: run/bridge_audit_test
test: run/diagnostics_test
test: run/netdiag_test
test: run/netaddr_test
test: run/rejoin_test
test: run/host_id_wrap_test
test: run/host_controls_test
test: run/host_slow_reader_test
test: run/skel_host_test
test: run/fuzz_net_test
test: run/fuzz_host_test
test: run/fuzz_state_test
test: run/fuzz_file_test
$(eval $(call check,lifecycle_soak_test,./$(B)/lifecycle_soak_test --quiet --seconds 30,$(B)/lifecycle_soak_test))
$(eval $(call check,soak4_test,python3 tests/soak4_test.py --quiet --seconds 30,$(FIXTURES)))
# Client->relay blackout (3/10/40 s, TCP stall without FIN + UDP drop) and half-open TCP against
# server/relay.js with real clients; scenarios run in parallel, about 45 s (mostly waiting).
$(eval $(call check,blackout_test,python3 tests/blackout_test.py,$(B)/soak4_agent))
test: run/udp_queue_test
test: run/host_catchup_test
test: run/restart_resync_test
test: run/flag_spill_test
$(eval $(call check,queue_e2e,python3 tests/queue_e2e.py,$(FIXTURES)))
$(eval $(call check,queue_e2e_backlog,python3 tests/queue_e2e.py tests/fixtures/queue-backlog.json,$(FIXTURES)))
$(eval $(call check,refresh_e2e,python3 tests/refresh_e2e.py,$(FIXTURES)))
$(eval $(call check,refresh_host_test,python3 tests/refresh_host_test.py,$(FIXTURES)))
$(eval $(call check,run_e2e,bash tests/run_e2e.sh,$(FIXTURES)))
$(eval $(call check,run_sim,bash tests/run_sim.sh,$(FIXTURES)))
$(eval $(call check,host_e2e,python3 tests/host_e2e.py,$(FIXTURES)))
$(eval $(call check,room_alias_test,python3 tests/room_alias_test.py,$(FIXTURES)))
$(eval $(call check,udp_wire_test,python3 tests/udp_wire_test.py,$(FIXTURES)))
$(eval $(call check,udp_client_test,python3 tests/udp_client_test.py,$(FIXTURES)))
$(eval $(call check,motion_starve_test,python3 tests/motion_starve_test.py,$(FIXTURES)))
$(eval $(call check,udp_fallback_test,python3 tests/udp_fallback_test.py,$(FIXTURES)))
$(eval $(call check,udp_checker_test,python3 tests/udp_checker_test.py,$(FIXTURES)))
$(eval $(call check,udp_e2e,python3 tests/udp_e2e.py,$(FIXTURES)))
test: run/udp_e2e_relay

.PHONY: enemy-anim-test test

$(B)/sst-network-check$(EXEEXT): tools/network_check.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tools/network_check.c $(LIB) $(LDLIBS)

$(B)/network_check: tools/network_check.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tools/network_check.c $(LIB) $(LDLIBS)

$(B)/prop_state_test: tests/prop_state_test.c src/sst_props.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_state_test.c src/sst_props.c -lm

$(B)/prop_net_test: tests/prop_net_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_net_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/prop_host_test: tests/prop_host_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_host_test.c $(filter-out src/sst_host.c,$(LIB)) $(LDLIBS)

$(B)/prop_capacity_test: tests/prop_capacity_test.c src/sst_props.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -Isrc -fsanitize=address,undefined -o $@ tests/prop_capacity_test.c src/sst_props.c -lm

$(B)/prop_lifecycle_test: tests/prop_lifecycle_test.c src/sst_props.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_lifecycle_test.c src/sst_props.c -lm

$(B)/prop_contention_test: tests/prop_contention_test.c src/sst_props.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_contention_test.c src/sst_props.c -lm

$(B)/carry_events_test: tests/carry_events_test.c src/sst_props.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/carry_events_test.c src/sst_props.c -lm

$(B)/prop_event_net_test: tests/prop_event_net_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_event_net_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/prop_event_host_test: tests/prop_event_host_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_event_host_test.c $(filter-out src/sst_host.c,$(LIB)) $(LDLIBS)

$(B)/pickup_state_test: tests/pickup_state_test.c src/sst_pickup.c src/sst_chest.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/pickup_state_test.c src/sst_pickup.c src/sst_chest.c -lm

$(B)/pickup_net_test: tests/pickup_net_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/pickup_net_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/pickup_host_test: tests/pickup_host_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/pickup_host_test.c $(filter-out src/sst_host.c,$(LIB)) $(LDLIBS)

$(B)/census_test: tests/census_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/census_test.c $(LIB) $(LDLIBS)

$(B)/session_lifecycle_test: tests/session_lifecycle_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/session_lifecycle_test.c $(LIB) $(LDLIBS)

$(B)/debug_test: tests/debug_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/debug_test.c $(LIB) $(LDLIBS)

$(B)/net_regress_test: tests/net_regress_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/net_regress_test.c $(LIB) $(LDLIBS)

$(B)/protocol_compat_test: tests/protocol_compat_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/protocol_compat_test.c $(LIB) $(LDLIBS)

$(B)/enemy_motion_merge_test: tests/enemy_motion_merge_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/enemy_motion_merge_test.c $(LIB) $(LDLIBS)

$(B)/net_queue_alloc_test: tests/net_queue_alloc_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/net_queue_alloc_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

# Launcher-owned, asset-free session helper. Reuses every current native-host extension.
$(B)/sst-session-host$(EXEEXT): tools/session_host.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tools/session_host.c $(LIB) $(LDLIBS)

# Online room codes (recipe in the main test list): the Worker's mock suite plus
# launcher refusals for wrong/expired/full codes against the actual Worker fixture.
test: $(B)/sst-session-host$(EXEEXT)

.PHONY: session-host-test
session-host-test: $(B)/sst-session-host$(EXEEXT)
	python3 tests/session_host_test.py $(B)/sst-session-host$(EXEEXT)

$(B)/motion_queue_test: tests/motion_queue_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/motion_queue_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/origin_lifetime_test: tests/origin_lifetime_test.c src/sst_origin.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/origin_lifetime_test.c src/sst_origin.c -lpthread

$(B)/origin_reason_test: tests/origin_reason_test.c src/sst_origin.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/origin_reason_test.c src/sst_origin.c -lpthread

$(B)/model_bindings_test: tests/model_bindings_test.c src/sst_model_bindings.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/model_bindings_test.c src/sst_model_bindings.c

$(B)/origin_recovery_test: tests/origin_recovery_test.c src/sst_origin.c $(HDR) ../engine/runtime/nvn/source_policy.h | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/origin_recovery_test.c src/sst_origin.c -lpthread

$(B)/gpu_retirement_test: tests/gpu_retirement_test.c src/sst_origin.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/gpu_retirement_test.c src/sst_origin.c -lpthread

$(B)/origin_authority_test: tests/origin_authority_test.c src/sst_origin.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/origin_authority_test.c src/sst_origin.c -lpthread

$(B)/prop_roster_test: tests/prop_roster_test.c src/sst_props.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_roster_test.c src/sst_props.c -lm

test: $(B)/presence_frame_test

$(B)/presence_frame_test: tests/presence_frame_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/presence_frame_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/roster_probe: tools/roster_probe.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -o $@ tools/roster_probe.c $(LIB) $(LDLIBS)

# Same-area reload and unobserved scene departures must retire accepted state.
test: $(B)/scene_incarnation_test $(B)/scene_transport_test

# Same-area respawn/reload with a readable player must still re-announce SCENE.
test: $(B)/scene_reload_test

$(B)/scene_reload_test: tests/scene_reload_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/scene_reload_test.c $(LIB) $(LDLIBS)

# Local defeat while carrying: one DROP at health 0, no re-acquire, no second DROP on Continue.
test: $(B)/prop_defeat_test

$(B)/prop_defeat_test: tests/prop_defeat_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/prop_defeat_test.c $(LIB) $(LDLIBS)

$(B)/scene_incarnation_test: tests/scene_incarnation_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -o $@ tests/scene_incarnation_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/scene_transport_test: tests/scene_transport_test.c tests/rejoin_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -Wno-unused-function -fsanitize=address,undefined -o $@ tests/scene_transport_test.c $(LIB) $(LDLIBS)

# Seeded lifecycle soak: real host + real client through a fault proxy + raw peers.
test: $(B)/lifecycle_soak_test

$(B)/lifecycle_soak_test: tests/lifecycle_soak_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/lifecycle_soak_test.c $(LIB) $(LDLIBS)

# Host player-ID wraparound; the test seam exists only in this build.
test: $(B)/host_id_wrap_test

$(B)/host_id_wrap_test: tests/host_id_wrap_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -DSST_HOST_TEST_HOOKS -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/host_id_wrap_test.c $(LIB) $(LDLIBS)

# Host controls: list, remove (final for the client) and lock new joins.
test: $(B)/host_controls_test

$(B)/host_controls_test: tests/host_controls_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/host_controls_test.c $(LIB) $(LDLIBS)

# A maximal WORLD_REQUEST replay is paced by the host send queue; starved POSE spills are rate limited.
test: $(B)/host_catchup_test

$(B)/host_catchup_test: tests/host_catchup_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/host_catchup_test.c $(filter-out src/sst_host.c,$(LIB)) $(LDLIBS)

# Host restart mid-session: offline guest/host progress and diverging guests converge; 'local' and
# 'reserved-reward' story IDs never travel; rewards are granted once (docs/world-sync.md).
test: $(B)/restart_resync_test

$(B)/restart_resync_test: tests/restart_resync_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/restart_resync_test.c $(filter-out src/sst_host.c,$(LIB)) $(LDLIBS)

# Outage carry keeper: expiry, read retries that never touch an unread file, removal backoff.
test: run/outage_keeper_test

$(B)/outage_keeper_test: tests/outage_keeper_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/outage_keeper_test.c $(LIB) $(LDLIBS)

# A maximal flag replay is kept while the game does not drain; player strings cut on code points.
test: $(B)/flag_spill_test

$(B)/flag_spill_test: tests/flag_spill_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/flag_spill_test.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

# A peer that stops reading is released at its send-queue limit, not after 30 s.
test: $(B)/host_slow_reader_test

$(B)/host_slow_reader_test: tests/host_slow_reader_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/host_slow_reader_test.c $(LIB) $(LDLIBS)

# Streamed skeletons (SKEL 0x12): host scoping, size limits and backpressure.
test: $(B)/skel_host_test

$(B)/skel_host_test: tests/skel_host_test.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/skel_host_test.c $(LIB) $(LDLIBS)

# Relay parity: the same scripted frames against the built-in host (host_fixture) and server/relay.js;
# receivers must get identical optional 0x12/0x32/0x34/0x35/0x36 frames.
relay-parity-test: $(B)/host_fixture
	node tests/relay_parity_test.js $(B)/host_fixture

# On-screen co-op notices (link lost/reconnecting/restored, teammate joined/left): pure state machine.
test: $(B)/notice_test

$(B)/notice_test: tests/notice_test.c src/sst_notice.c $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/notice_test.c src/sst_notice.c

# Notices end to end: real host + real auto-reconnecting client + scripted fake relay (POSIX only).
test: $(B)/notice_net_test

$(B)/notice_net_test: tests/notice_net_test.c src/sst_notice.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/notice_net_test.c src/sst_notice.c $(LIB) $(LDLIBS)

# Late-joiner catch-up progress: real host with a maximal world, real client, 30 Hz game drain,
# catch-up diagnostics and notices, a link lost mid catch-up and a quick reconnect (POSIX only).
test: $(B)/catchup_net_test

$(B)/catchup_net_test: tests/catchup_net_test.c src/sst_notice.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/catchup_net_test.c src/sst_notice.c $(LIB) $(LDLIBS)

# Seeded wire fuzz (internet play: hostile peers/relays). Every inbound parser on the client
# (TCP frames, UDP movement, stream framing, notices) and the embedded host, under ASan/UBSan.
# Fixed seed and a few seconds each; pass `./build/fuzz_net_test <seed> <cases>` to explore.
FUZZ_FLAGS := -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all
test: $(B)/fuzz_net_test $(B)/fuzz_host_test $(B)/fuzz_state_test $(B)/fuzz_file_test

$(B)/fuzz_net_test: tests/fuzz_net_test.c tests/fuzz_util.h src/sst_notice.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(FUZZ_FLAGS) -o $@ tests/fuzz_net_test.c src/sst_notice.c $(filter-out src/sst_net.c,$(LIB)) $(LDLIBS)

$(B)/fuzz_host_test: tests/fuzz_host_test.c tests/fuzz_util.h $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(FUZZ_FLAGS) -o $@ tests/fuzz_host_test.c $(filter-out src/sst_host.c,$(LIB)) $(LDLIBS)

# Seeded fuzz of the game-side state machines fed by those parsers (flags, world, chests, enemies,
# enemy animation, prop ledger, pose playout, teleport) with hostile values on a synthetic clock.
$(B)/fuzz_state_test: tests/fuzz_state_test.c tests/fuzz_util.h $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(FUZZ_FLAGS) -o $@ tests/fuzz_state_test.c $(LIB) $(LDLIBS)

# Seeded fuzz of the file/text parsers: scene-history file, backup folder scan, netdiag log,
# server address, settings keys, animation policy/state names, UTF-8 cuts (mkdtemp folder only).
$(B)/fuzz_file_test: tests/fuzz_file_test.c tests/fuzz_util.h $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) $(FUZZ_FLAGS) -o $@ tests/fuzz_file_test.c $(LIB) $(LDLIBS)

# Four-player chaos soak: four real clients (+ a fifth contending for a slot) as separate
# processes (sst_net is a process singleton) through a TCP/UDP fault proxy, against the built-in
# host and server/relay.js. Every process runs under ASan/UBSan; `--seconds 30` per backend in CI,
# `python3 tests/soak4_test.py --backend both --seconds 600 --seed N` to explore.
# Add `--backend relay --relay-restart state` (or `memory`) to SIGKILL and restart the relay mid-chaos.
test: $(B)/soak4_agent

$(B)/soak4_agent: tests/soak4_agent.c src/sst_notice.c $(LIB) $(HDR) | $(B)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ tests/soak4_agent.c src/sst_notice.c $(LIB) $(LDLIBS)

# ThreadSanitizer run of the remote-avatar path on the engine's threads (render, guest actor, net,
# rig loader; teardown reset on main). Separate from `test`: it needs clang/gcc TSan (not MinGW),
# cannot share the ASan flags, and some kernels need ASLR off, hence `setarch -R` when present.
# The --canary run adds an off-thread sst_remote_network_sample and must be reported by TSan.
TSAN_SRC := src/sst_remote.c src/sst_pose_buffer.c src/sst_avatar.c src/sst_overlay.c $(RIG_SRC)
TSAN_RUN := $(shell command -v setarch >/dev/null 2>&1 && echo setarch $$(uname -m) -R)
$(B)/remote_thread_test: tests/remote_thread_test.c tests/rig_bench_test.c $(TSAN_SRC) $(HDR) | $(B)
	$(CC) $(CFLAGS) -DSST_OVERLAY_TEST -fsanitize=thread -o $@ tests/remote_thread_test.c $(TSAN_SRC) -lpthread -lm
tsan-test: $(B)/remote_thread_test
	TSAN_OPTIONS="halt_on_error=1 exitcode=66" $(TSAN_RUN) $(B)/remote_thread_test
	@TSAN_OPTIONS="exitcode=66" $(TSAN_RUN) $(B)/remote_thread_test --canary >$(B)/remote_thread_canary.log 2>&1; \
	  rc=$$?; if [ $$rc -eq 66 ] && grep -qE "Location is global '(frame_|slots|last_local)" $(B)/remote_thread_canary.log; then \
	    echo "tsan canary: off-thread network_sample reported as expected"; \
	  else echo "tsan canary NOT reported (rc=$$rc): TSan is not observing sst_remote"; cat $(B)/remote_thread_canary.log; exit 1; fi
.PHONY: tsan-test

# Line/function coverage (not part of `test`): clang source-based coverage in build-coverage/,
# never build/. Builds the C tests below with their normal recipes (B=build-coverage), runs them
# with one .profraw per process, merges, and writes build-coverage/report.txt (per file),
# build-coverage/functions.txt (per function) and build-coverage/html/index.html.
# Run it niced on shared machines: nice -n 19 make -j2 coverage
COV := build-coverage
COV_CC ?= clang
COV_LLVM_MAJOR := $(shell $(COV_CC) -dumpversion 2>/dev/null | cut -d. -f1)
COV_PROFDATA ?= $(firstword $(shell command -v llvm-profdata-$(COV_LLVM_MAJOR) llvm-profdata 2>/dev/null))
COV_LLVM_COV ?= $(firstword $(shell command -v llvm-cov-$(COV_LLVM_MAJOR) llvm-cov 2>/dev/null))
COV_CFLAGS := -O0 -g -Wall -Wextra -std=c11 -D_GNU_SOURCE -fprofile-instr-generate -fcoverage-mapping
COV_TESTS := backup_safety_test chest_test chest_rewards_test pickup_state_test pickup_net_test pickup_host_test \
	prop_state_test prop_roster_test prop_net_test prop_host_test prop_lifecycle_test prop_contention_test carry_events_test \
	prop_event_net_test prop_event_host_test prop_defeat_test world_test joiner_deadlock_test spawn_test stream_test defeat_test \
	motion_test animation_test avatar_test geometry_only_test phase_admission_test unit census_test \
	scene_history_test outage_keeper_test scene_incarnation_test scene_reload_test flag_spill_test enemy_anim_test \
	anim_net_test anim_host_test resource_pose_test resource_model_test resource_world_test rig_test \
	avatar_events_test remote_test remote_frame_test diagnostics_test session_lifecycle_test carry_context_test \
	carry_cohort_test carry_transport_test carry_playout_test render_local_test sword_state_test \
	drawn_context_test hand_offset_test pose_cadence_test motion_queue_test motion_reconcile_test \
	protocol_compat_test net_regress_test enemy_motion_merge_test net_queue_alloc_test presence_frame_test \
	debug_test teleport_test destinations_test teammate_test dev_tools_test fuzz_net_test fuzz_host_test fuzz_state_test fuzz_file_test \
	origin_test origin_lifetime_test origin_authority_test
COV_BINS := $(addprefix $(COV)/,$(COV_TESTS) prop_capacity_test origin_reason_test gpu_retirement_test)
# The build maps $(HOME) to ~ in recorded paths; map it back so sources match and open.
COV_COMMA := ,
COV_ARGS = -instr-profile=$(COV)/merged.profdata $(if $(HOME),-path-equivalence=~$(COV_COMMA)$(HOME)) $(firstword $(COV_BINS)) $(addprefix -object=,$(wordlist 2,999,$(COV_BINS))) src/*.c
.PHONY: coverage
coverage:
	@test -n "$(COV_PROFDATA)" -a -n "$(COV_LLVM_COV)" || { echo "coverage: no llvm-profdata/llvm-cov matching $(COV_CC) $(COV_LLVM_MAJOR)"; exit 1; }
	rm -rf $(COV)/prof $(COV)/html
	$(MAKE) B=$(COV) CC=$(COV_CC) CFLAGS='$(COV_CFLAGS)' $(COV_BINS)
	mkdir -p $(COV)/prof
	@set -e; P='$(abspath $(COV))/prof/%m-%p.profraw'; \
	for t in $(COV_TESTS); do echo "coverage run: $$t"; \
	  LLVM_PROFILE_FILE=$$P ./$(COV)/$$t >$(COV)/prof/$$t.log 2>&1 || { tail -n 20 $(COV)/prof/$$t.log; exit 1; }; done; \
	for m in 1 2 3; do LLVM_PROFILE_FILE=$$P ./$(COV)/prop_capacity_test $$m >$(COV)/prof/prop_capacity_test.log 2>&1; done
	for m in $(ORIGIN_REASONS); do LLVM_PROFILE_FILE=$$P ./$(COV)/origin_reason_test $$m >$(COV)/prof/origin_reason_test.log 2>&1; done
	for m in $(GPU_RETIRE_PASS); do LLVM_PROFILE_FILE=$$P ./$(COV)/gpu_retirement_test $$m >$(COV)/prof/gpu_retirement_test.log 2>&1; done
	$(COV_PROFDATA) merge -sparse -o $(COV)/merged.profdata $(COV)/prof/*.profraw
	$(COV_LLVM_COV) report $(COV_ARGS) >$(COV)/report.txt
	$(COV_LLVM_COV) report -show-functions $(COV_ARGS) >$(COV)/functions.txt
	$(COV_LLVM_COV) show -format=html -show-line-counts-or-regions -show-branches=count -output-dir=$(COV)/html $(COV_ARGS)
	@tail -n 1 $(COV)/report.txt; echo "coverage: $(COV)/report.txt $(COV)/functions.txt $(COV)/html/index.html"
