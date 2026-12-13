"""scripts/check-ui-strings.py: passes on this tree and catches deliberately drifted copies of it."""
import contextlib
import importlib.util
import io
from pathlib import Path
import shutil
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('check_ui_strings', ROOT / 'scripts/check-ui-strings.py')
checker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checker)
TAB = ROOT / checker.FILES['tab']

# (file, exact text, drifted text, finding that must be reported)
DRIFTS = [
    # A doc names a checkbox with other wording, and a tab checkbox the doc does not name.
    ('docs/playing.md', '**Hide teammates during my cutscenes** in', '**Hide teammates during cutscenes** in', 'doc.label.bold'),
    ('engine/runtime/ui/multiplayer_tab.mm', '"Show connection notices"', '"Show co-op notices"', 'doc.label.undocumented'),
    ('docs/playing.md', '"Only share progress with\nthe save file I joined with"', '"Only share progress with\nmy joined save"',
     'doc.label.quote'),
    # A tab button or launcher label renamed under a doc that still names the old one.
    ('engine/runtime/ui/multiplayer_tab.mm', 'ImGui::Button("Resync and reload area")', 'ImGui::Button("Reload area")',
     'doc.label.bold'),
    ('docs/playing.md', '**Show backups**', '**List backups**', 'doc.label.bold'),
    # A notice quoted in the doc that the code no longer says, or a teammate status.
    ('client/src/sst_notice.c', '"Co-op link restored."', '"Co-op link is back."', 'doc.text.notice'),
    ('docs/playing.md', '| `Co-op connected.` |', '| `Co-op joined.` |', 'doc.text.notice'),
    ('client/src/sst_teammate.c', 'return "Carrying an object";', 'return "Carrying something";', 'doc.text.status'),
    ('docs/hosting.md', '`Team must match the host` |', '`Team does not match the host` |', 'doc.text.message'),
    ('launcher/sst_online_transport.py', '"This room is full (the host plus 3 guests)."', '"This room is full."',
     'doc.text.message'),
    # Length, endings, terms and spelling.
    ('client/src/sst_notice.c', '"Co-op link dropped briefly and is back."',
     '"Co-op link dropped briefly and is back again after a short automatic reconnect to the host or relay."', 'len.notice'),
    ('client/src/sst_host.c', 'fail(p, "Invalid ping");', 'fail(p, "Invalid ping.");', 'end.refusal'),
    ('client/src/sst_teleport.c', 'return "Teleport cancelled";', 'return "Teleport cancelled.";', 'end.teleport'),
    ('engine/runtime/ui/multiplayer_tab.mm', 'can still reconnect or join again.");', 'can still reconnect or join again");',
     'end.tooltip'),
    ('client/src/sst_teleport.c', 'Finish or leave your boss fight first', 'Finish or leave your boss encounter first',
     'term.boss_fight'),
    ('docs/playing.md', 'during your cutscenes and NPC dialogue', 'during your cut-scenes and NPC dialogue', 'term.cutscene'),
    ('client/src/sst_teammate.c', '"In another area"', '"In another area area"', 'spell.doubled'),
    ('client/src/sst_world.c', 'return "Boss fight";', 'return "Boss encounter";', 'term.boss_fight'),
    ('docs/playing.md', '| Looks | Teammates currently', '| Looks | Remote players currently', 'term.teammates'),
    ('launcher/sst_online_transport.py', '"The room server is currently disabled."',
     '"The online room service is currently disabled."', 'term.room_server'),
    # A launcher message quoted in the hosting table that the launcher no longer says.
    ('docs/hosting.md', '`The SST room server could not be reached...`', '`The SST rooms could not be reached...`',
     'doc.text.message'),
    ('server/relay.js', "'Invalid resync request'", "'Invalid resync reqeust recieved'", 'spell.word'),
]


def run(root):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = checker.main(['--root', str(root)])
    return code, out.getvalue(), err.getvalue()


@unittest.skipUnless(TAB.exists(), 'engine/ is not restored (scripts/restore-engine.py)')
class CheckUiStringsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='sst-check-ui-strings-')
        self.root = Path(self.temp.name)
        for rel in checker.FILES.values():
            (self.root / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / rel, self.root / rel)

    def tearDown(self):
        self.temp.cleanup()

    def edit(self, rel, old, new):
        path = self.root / rel
        text = path.read_text(encoding='utf-8')
        self.assertEqual(text.count(old), 1, f'{old!r} must occur once in {rel}')
        path.write_text(text.replace(old, new), encoding='utf-8')

    def test_tree_passes(self):
        code, out, err = run(self.root)
        self.assertEqual(code, 0, err)
        self.assertIn('check-ui-strings: OK', out)

    def test_drifts_are_named(self):
        for rel, old, new, finding in DRIFTS:
            with self.subTest(finding=finding, file=rel, new=new):
                original = (self.root / rel).read_text(encoding='utf-8')
                try:
                    self.edit(rel, old, new)
                    code, _, err = run(self.root)
                    self.assertEqual(code, 1, err)
                    self.assertIn(f'  {finding}:', err.splitlines())
                finally:
                    (self.root / rel).write_text(original, encoding='utf-8')

    def test_lost_extraction_is_an_error(self):
        # A refactor that hides the teleport texts must not silently pass.
        self.edit('client/src/sst_teleport.c', 'case SST_TELEPORT_REASON_NONE:return', 'case SST_TELEPORT_REASON_NONE: /**/ return')
        text = (self.root / 'client/src/sst_teleport.c').read_text(encoding='utf-8')
        (self.root / 'client/src/sst_teleport.c').write_text(text.replace(':return "', ': /**/ return "'), encoding='utf-8')
        code, _, err = run(self.root)
        self.assertEqual(code, 2, err)
        self.assertIn('teleport', err)

    def test_missing_engine_is_an_error(self):
        (self.root / checker.FILES['tab']).unlink()
        code, _, err = run(self.root)
        self.assertEqual(code, 2)
        self.assertIn('restore-engine.py', err)


if __name__ == '__main__':
    unittest.main()
