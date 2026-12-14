"""Patch-text check (no engine checkout): exec.c still asks sst_remote_body_receipt before a name-tag body receipt.

Engine 0121 added the receipt (sst_remote_body_drawn) at the peer draw site; 0128 gated it on
sst_remote_body_receipt so forced first-person draws keep the teammate's tag. A later patch that drops or
rewrites that call site would silently hide name tags again; avatar_events_test only covers the helper.
"""
from collections import Counter
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
EXEC = "runtime/nvn/vulkan/exec.c"


def net_lines(patches, file_path):
    """Lines the series leaves added to one file: every added line minus every later removed copy."""
    added, order = Counter(), []
    for patch in patches:
        current = None
        for line in patch.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("diff --git "):
                current = None
            elif line.startswith("+++ "):
                current = line[4:].strip()
            elif current == "b/" + file_path and line.startswith("+"):
                added[line[1:].strip()] += 1
                order.append(line[1:].strip())
            elif current == "b/" + file_path and line.startswith("-") and not line.startswith("---"):
                text = line[1:].strip()
                if added[text]:
                    added[text] -= 1
    kept, seen = [], Counter()
    for text in order:
        seen[text] += 1
        if seen[text] <= added[text]:
            kept.append(text)
    return kept


class NameTagReceiptPatch(unittest.TestCase):
    def setUp(self):
        self.patches = sorted((ROOT / "engine-patches").glob("[0-9][0-9][0-9][0-9]-*.patch"))
        self.assertTrue(self.patches)

    def test_call_site_guards_the_body_receipt(self):
        lines = net_lines(self.patches, EXEC)
        calls = [i for i, text in enumerate(lines) if re.search(r"\bsst_remote_body_receipt\s*\(", text)]
        self.assertEqual(len(calls), 1, "exec.c must call sst_remote_body_receipt exactly once (engine 0128)")
        guard = lines[calls[0]]
        self.assertTrue(guard.startswith("if(") or guard.startswith("if ("), guard)
        # The four inputs the helper decides on, in its parameter order (client/src/sst_remote.h).
        self.assertRegex(guard, r"sst_remote_body_receipt\(\s*fp\s*,\s*forced\s*,.*channel_mask.*,\s*own_fp\s*\)")
        self.assertRegex(lines[calls[0] + 1], r"^sst_remote_body_drawn\(&local\.scene,&remote\[peer\]\);$")
        drawn = [text for text in lines if "sst_remote_body_drawn(" in text]
        self.assertEqual(len(drawn), 1, "every name-tag body receipt must go through sst_remote_body_receipt")

    def test_unguarded_0121_receipt_is_gone(self):
        self.assertNotIn("if(fp || visible_source)sst_remote_body_drawn(&local.scene,&remote[peer]);",
                         net_lines(self.patches, EXEC))

    def test_helper_signature_matches_the_call(self):
        header = (ROOT / "client/src/sst_remote.h").read_text(encoding="utf-8")
        self.assertRegex(header, r"static inline bool sst_remote_body_receipt\(bool fp_replay, bool forced, "
                                 r"bool visible_pass, bool own_fp\)")

    def test_check_catches_a_dropped_call_site(self):
        import tempfile
        with tempfile.TemporaryDirectory() as folder:
            revert = Path(folder) / "9999-revert.patch"
            revert.write_text(
                "diff --git a/" + EXEC + " b/" + EXEC + "\n--- a/" + EXEC + "\n+++ b/" + EXEC + "\n"
                "@@ -1,2 +1,1 @@\n"
                "-                            if(sst_remote_body_receipt(fp,forced,st.ds[0] && st.ds[1] && "
                "(st.channel_mask & 0xF),own_fp))\n"
                "-                                sst_remote_body_drawn(&local.scene,&remote[peer]);\n")
            lines = net_lines(self.patches + [revert], EXEC)
        self.assertFalse(any("sst_remote_body_receipt(" in text for text in lines))


if __name__ == "__main__":
    unittest.main()
