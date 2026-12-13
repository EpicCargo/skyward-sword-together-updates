"""Release gate audit (docs/debug-switches.md): source text checks that need no engine checkout."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
DOC = (ROOT / "docs" / "debug-switches.md").read_text(encoding="utf-8")
TOOLS = (ROOT / "client" / "src" / "sst_dev_tools.c").read_text(encoding="utf-8")


def added_lines(file_suffix):
    """Lines the engine patch series adds to one engine file, in order."""
    lines = []
    for patch in sorted((ROOT / "engine-patches").glob("*.patch")):
        current = None
        for line in patch.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("+++ "):
                current = line[4:].strip()
            elif current and current.endswith(file_suffix) and line.startswith("+") and not line.startswith("+++"):
                lines.append(line[1:])
    return lines


class ReleaseGate(unittest.TestCase):
    def test_warning_table_is_documented(self):
        table = TOOLS[TOOLS.index("static const SstDebugSwitch switches[]"):]
        names = re.findall(r'\{"([A-Z0-9_]+)",SST_SWITCH_', table[:table.index("};")])
        self.assertGreater(len(names), 20)
        self.assertEqual(sorted(set(names)), sorted(names), "duplicate switch in the warning table")
        for name in names:
            self.assertIn(f"`{name}", DOC, f"{name} is in the warning table but not in docs/debug-switches.md")

    def test_every_client_environment_switch_is_documented(self):
        seen = set()
        for source in sorted((ROOT / "client" / "src").glob("*.c")):
            seen.update(re.findall(r'"((?:SST|LARECOMP)_[A-Z0-9_]+)"', source.read_text(encoding="utf-8")))
        self.assertIn("SST_TRACE", seen)
        for name in sorted(seen):
            self.assertIn(f"`{name}", DOC, f"{name} is read by client/src but not in docs/debug-switches.md")

    def test_developer_travel_is_gated_everywhere(self):
        # Client layer: every entry point of the movement and free-travel tools asks the gate.
        self.assertRegex(TOOLS, r"sst_dev_queue_destination\(size_t index\) \{\s*if\(!sst_dev_tools_unlocked\(\)")
        self.assertEqual(TOOLS.count("if(!sst_dev_tools_unlocked())"), 2, "controls getter and setter both mask")
        peer = TOOLS[TOOLS.index("bool sst_dev_queue_peer"):TOOLS.index("bool sst_dev_take_request")]
        self.assertNotIn("sst_dev_tools_unlocked", peer, "Teleport to player is a normal feature")
        # Engine layer: the tab hides the tools and the game thread refuses a queued destination.
        tab = "\n".join(added_lines("runtime/ui/developer_tab.mm"))
        self.assertRegex(tab, r"if\(sst_dev_tools_unlocked\(\)\) \{\s*ImGui::TextUnformatted\(\"Developer tools\"\);"
                              r"\s*draw_movement_tools\(scale\);\s*draw_destination_tools\(scale\);")
        self.assertIn("sst_debug_switches_banner(", tab)
        dev = "\n".join(added_lines("runtime/hle/sst_dev.c"))
        self.assertIn("request.kind!=SST_DEV_PEER && !sst_dev_tools_unlocked()", dev)
        # The dev command mailbox keeps its own switch pair, which the live harness sets.
        self.assertIn('if(!ENV("LARECOMP_DEBUG_DATA"))return;', dev)
        self.assertIn('ENV("SST_DEV_REQUEST_FILE")', dev)

    def test_links_awakening_save_hooks_cannot_touch_skyward_memory(self):
        editor = "\n".join(added_lines("runtime/ui/save_editor.mm"))
        self.assertIn("if (!g_is_las) return;", editor)
        cheats = "\n".join(added_lines("runtime/ui/cheats.mm"))
        self.assertIn("if (!g_is_las || !game_in_play()) return;", cheats)

    def test_randomizer_seed_is_links_awakening_only(self):
        # rando_seed (or LARECOMP_RANDO_SEED) applies a seed's pchtxt data patches into the main module.
        rando = "\n".join(added_lines("runtime/rando.c"))
        self.assertRegex(rando, r"if \(!g_is_las\) \{\s*if \(g_nmodules\) LOG\(\"\[rando\] rando_seed .*ignored")
        self.assertIn("`rando_seed`", DOC)
        self.assertNotIn("ungated", DOC, "docs/debug-switches.md still lists rando_seed as ungated")


if __name__ == "__main__":
    unittest.main()
