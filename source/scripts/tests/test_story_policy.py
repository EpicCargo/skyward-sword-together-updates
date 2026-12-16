"""docs/story-sync-policy.tsv: the compiled bitmap is fresh, and the campaign rules of the
2026-12-12 soft-lock audit (docs/world-sync.md) hold. Drifted copies of the tree must be refused."""
import csv
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
FILES = ('scripts/update-story-policy.py', 'docs/story-sync-policy.tsv',
         'client/src/sst_chest.c', 'client/src/sst_story_policy.inc')

# Main-quest gates every player needs. They must stay shared, or a teammate has to replay the step.
PATH_GATES = {
    3: 'Goddess Sword', 27: 'Loftwing', 30: 'Adventure Pouch', 58: 'B-wheel',
    46: 'Faron pillar', 47: 'Eldin pillar', 494: 'gate to Faron Woods', 120: 'Earth Temple key',
    8: 'Lanayru Mining Facility raised', 141: 'Ballad of the Goddess', 662: 'Light Tower',
    661: 'windmill repaired', 194: 'Thunderhead', 71: "Farore's Courage", 72: "Nayru's Wisdom",
    73: "Din's Power", 66: 'Lake Floria waterfall', 271: 'ship dowsing', 272: 'Sandship visible',
    677: 'water basin', 187: 'big frog watered', 583: 'Goddess White Sword', 350: 'True Master Sword',
    369: 'Song of the Hero', 16: 'Faron song part', 19: 'Eldin song part', 21: 'Lanayru song part',
    22: 'Sky Keep appears', 17: 'Triforce', 484: 'Goddess Statue falls',
}
# Boss completions and encounter triggers: each player finishes their own (client/tests/world_test.c).
ENCOUNTER = (5, 7, 11, 13, 15, 136, 288, 775)
# Boss-skip audit (docs/world-sync.md, 2026-12-16): flags that pick a boss-room or spring layer
# (B100 83/67, B101 648, B201 84, B300 812) or are set only by a boss's own intro, spring or flame
# event (466, 464, 686, 189, 582; 463 from the Earth Temple spring is shared, see the audit), and
# the Imprisoned/Horde defeats (131, 133, 134). Sharing one would skip that fight, its heart
# container or its cutscene for a receiver who never played it.
BOSS_PERSONAL = (67, 83, 84, 131, 133, 134, 189, 464, 466, 582, 648, 686, 812)
# Segment 10 (docs/co-op-playthrough.md): 345/342 are set by the scene after the statue falls
# (F407), reached only through the 484 chain that a receiver of 17 and 484 never plays. They travel
# with 17/484/798 so the receiver's Sealed Temple reaches layer 7; the receiver writes them only
# after its own gate is open (341, client/tests/world_test.c "Endgame temple pair").
ENDGAME_PAIR = (342, 345)
# Layer-selecting flags audit (docs/world-sync.md, 2026-12-16): a flag set only by an event that a
# shared flag closes for the receiver travels, and the receiver writes it only after its own step.
# 36 (Fi / Hero's Tunic; Skyloft layer 4, Sky layer 2, Knight Academy 3) is set by the statue scene
# after the sword pull (F008r room 0 EVNT 2), and the pedestal reads 3, so a receiver of 3 never
# plays it; it waits for the receiver's own Wing Ceremony (39, F000 room 0 EVNT 13), or for 17/22
# set in that save, which leave no ceremony layer (client/tests/joiner_deadlock_test.c).
LAYER_HOLDS = {36: 39}
# Event self-skip audit (docs/world-sync.md, 2026-12-16): B301's only loadzone to Nayru's flame is
# disabled by 583, and that scene alone sets 15 (Beat Sandship). 583 travels and waits for the
# receiver's own 15. The Flooded Great Tree's loadzones to the Water Dragon's tadtone scene are
# disabled by 80, and that scene alone sets 82 (tadtone music scroll, no TSV row). 80 waits for the
# receiver's own 82, or for 18 (all tadtones collected, shared) set in that save.
SCENE_HOLDS = {583: 15, 80: 82}
SCENE_RELEASES = {80: 18}
# A follow-up state must not travel while the completion it follows is held back.
FOLLOWS = {293: 292, 688: 296}
# Not shared without its partner. 368 (Levias' soup delivered) starts the Bilocyte fight and the
# island stays in its fight state while 368 is set and 200 clear (docs/world-sync.md "Quest flows
# read 2026-12-16"). Both travel; a teammate's 368 is written only after 200 in this save
# (client/tests/world_test.c "Levias pair").
PAIRS = {368: 200}
# Held until the live checks in docs/world-sync.md pass.
HELD = (292, 293, 294, 296, 399, 581)
# Opt-in SST_QUEST_HOLD (client/src/sst_world.c quest_holds): collected flag -> completion flags.
QUEST_HOLD = {324: (325, 661), 476: (477,), 677: (187,), 750: (21, 462), 794: (21, 462)}


def rows():
    with (ROOT / 'docs/story-sync-policy.tsv').open() as source:
        return list(csv.DictReader(source, delimiter='\t'))


def run(root, *args):
    return subprocess.run([sys.executable, str(Path(root) / 'scripts/update-story-policy.py'), *args],
                          capture_output=True, text=True)


class StoryPolicy(unittest.TestCase):
    def setUp(self):
        self.policy = {int(row['id']): row['policy'] for row in rows()}

    def test_bitmap_is_fresh(self):
        result = run(ROOT, '--check')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_rows_are_ordered_and_complete(self):
        ids = [int(row['id']) for row in rows()]
        self.assertEqual(ids, sorted(set(ids)))
        for row in rows():
            self.assertTrue(row['description'].strip(), row['id'])
            if row['policy'] != 'shared':
                self.assertTrue(row['reason'].strip(), row['id'])

    def test_main_quest_gates_stay_shared(self):
        for flag, name in PATH_GATES.items():
            self.assertEqual(self.policy.get(flag), 'shared', f'{flag} ({name})')

    def test_encounter_flags_are_never_shared(self):
        for flag in ENCOUNTER:
            self.assertNotEqual(self.policy.get(flag), 'shared', flag)

    def test_boss_layer_and_event_flags_are_never_shared(self):
        for flag in BOSS_PERSONAL:
            self.assertNotEqual(self.policy.get(flag), 'shared', flag)

    def test_endgame_temple_pair_travels_with_the_triforce(self):
        for flag in ENDGAME_PAIR:
            self.assertEqual(self.policy.get(flag), 'shared', flag)
        for flag in (17, 484, 798):
            self.assertEqual(self.policy.get(flag), 'shared', flag)

    def test_layer_holds_travel_and_wait_for_the_receivers_own_step(self):
        source = (ROOT / 'client/src/sst_world.c').read_text()
        for flag, need in LAYER_HOLDS.items():
            self.assertEqual(self.policy.get(flag), 'shared', flag)
            # The release must be the receiver's own step, never a received copy (the extra 17/22
            # release in sst_world_gate_held reads flags written in the receiver's save).
            self.assertNotEqual(self.policy.get(need), 'shared', f'{flag} waits for {need}')
            self.assertIn('b == %d ? %d' % (flag, need), source)
    def test_scene_holds_travel_and_wait_for_the_receivers_own_scene(self):
        source = (ROOT / 'client/src/sst_world.c').read_text()
        for flag, need in SCENE_HOLDS.items():
            self.assertEqual(self.policy.get(flag), 'shared', flag)
            # The receiver's own step: an encounter flag or a flag with no TSV row (never sent).
            self.assertTrue(need in ENCOUNTER or need not in self.policy, need)
            self.assertNotEqual(self.policy.get(need), 'shared', f'{flag} waits for {need}')
            self.assertIn('b == %d ? %d' % (flag, need), source)
        for flag, done in SCENE_RELEASES.items():
            # A shared completion that leaves nothing for the scene to give releases the hold too.
            self.assertEqual(self.policy.get(done), 'shared', done)
            self.assertRegex(source, r'b == %d\) return !own_prereq && !set_here\(w, %d\)' % (flag, done))

    def test_levias_pair_is_shared_with_its_hold(self):
        # 200 (Levias' first talk) picks the layers with the Thunder Dragon and Imprisoned 3; a
        # receiver of 19/369 can no longer reach that talk. Held for 341 and 132 (engine 0146).
        for flag in (200, 368):
            self.assertEqual(self.policy.get(flag), 'shared', flag)
        source = (ROOT / 'client/src/sst_world.c').read_text()
        self.assertRegex(source, r'\|\| b == 200\) return 341')
        self.assertRegex(source, r'b == 200 \? 132')
        self.assertRegex(source, r'b == 368\) return 200')

    def test_held_flags_and_their_follow_ups_stay_local(self):
        for flag in HELD:
            self.assertEqual(self.policy.get(flag), 'local', flag)
        for follow, completion in FOLLOWS.items():
            if self.policy.get(completion) != 'shared':
                self.assertEqual(self.policy.get(follow), 'local', f'{follow} follows {completion}')

    def test_paired_flags_are_never_shared_alone(self):
        for flag, partner in PAIRS.items():
            if self.policy.get(flag) == 'shared':
                self.assertEqual(self.policy.get(partner), 'shared', f'{flag} needs {partner}')

    def test_quest_hold_flags_and_releases_reach_every_player(self):
        source = (ROOT / 'client/src/sst_world.c').read_text()
        for collected, done in QUEST_HOLD.items():
            self.assertEqual(self.policy[collected], 'shared', collected)
            row = '{%d, {%d, %d}}' % (collected, done[0], done[1] if len(done) > 1 else 0)
            self.assertIn(row, source)
            for flag in done:
                # 477 travels as Beedle's personal crystal-pack transaction, which sets it.
                self.assertIn(self.policy[flag], ('shared', 'reserved-reward'), flag)
        self.assertEqual(len(re.findall(r'^    \{\d+, \{\d+, \d+\}\},', source, re.M)), len(QUEST_HOLD))

    def test_every_local_flag_is_refused_by_the_c_test(self):
        source = (ROOT / 'client/tests/world_test.c').read_text()
        refused = set()
        for array in re.findall(r'\(unsigned\[\]\)\{([\d,\s]+)\}\[i\];\s*assert\(!sst_world_flag_allowed\(SST_WORLD_STORY', source):
            refused |= {int(value) for value in array.split(',')}
        refused |= {int(value) for value in
                    re.findall(r'assert\(!sst_world_flag_allowed\(SST_WORLD_STORY, (\d+)\)\)', source)}
        local = {flag for flag, policy in self.policy.items() if policy == 'local'}
        self.assertFalse(local - refused, 'local IDs without a refusal assert in world_test.c')

    def test_player_guide_counts_match(self):
        count = {name: sum(policy == name for policy in self.policy.values())
                 for name in ('shared', 'reserved-reward', 'local')}
        guide = (ROOT / 'docs/playing.md').read_text()
        self.assertIn(f"({count['shared']} shared, {count['reserved-reward']} reserved-reward, "
                      f"{count['local']} local rows", guide)
        self.assertIn(f"{count['shared']} reviewed story flags are shared", guide)

    def test_drifted_trees_are_refused(self):
        # (exact row text, drifted row text, expected message)
        drifts = [
            ('292\tSet after delivering hot pumpkin soup\tlocal\tlocal:', '292\tSet after delivering hot pumpkin soup\tshared\t',
             'stale'),
            ('46\tFaron light pillar\tshared\t', '46\tFaron light pillar\tlocal\tlocal: drift', 'stale'),
            ('399\tSets after you get a free try at Diveing game\tlocal\tlocal:',
             '399\tSets after you get a free try at Diveing game\tlocal\tno prefix:', "must start with 'local:'"),
            ('360\tBatreaux turns human\treserved-reward\t', '360\tBatreaux turns human\tshared\t', 'reserved in'),
            ('46\tFaron light pillar\tshared\t', '46\tFaron light pillar\tmaybe\t', 'unknown policy'),
        ]
        for exact, drifted, message in drifts:
            with self.subTest(drifted=drifted), tempfile.TemporaryDirectory() as temp:
                for name in FILES:
                    (Path(temp) / name).parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy(ROOT / name, Path(temp) / name)
                table = Path(temp) / 'docs/story-sync-policy.tsv'
                text = table.read_text()
                self.assertEqual(text.count(exact), 1, exact)
                table.write_text(text.replace(exact, drifted))
                result = run(temp, '--check')
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)


if __name__ == '__main__':
    unittest.main()
