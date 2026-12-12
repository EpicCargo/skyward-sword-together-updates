"""scripts/check-protocol.py: passes on this tree and catches deliberately drifted copies of it."""
import contextlib
import importlib.util
import io
from pathlib import Path
import re
import shutil
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PROTO = int(re.search(r'^#define SST_PROTO (\d+)$', (ROOT / 'client/src/sst_net.h').read_text(), re.M)[1])
spec = importlib.util.spec_from_file_location('check_protocol', ROOT / 'scripts/check-protocol.py')
checker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checker)

# (file, exact text, drifted text, fact that must be reported, sources the report must name)
DRIFTS = [
    ('server/relay.js', f'const PROTO = {PROTO};', f'const PROTO = {PROTO + 1};', 'proto', ('server/relay.js', 'client/src/sst_net.h')),
    ('launcher/sst_online.py', f'SST_PROTO = {PROTO} ', f'SST_PROTO = {PROTO - 1} ', 'proto', ('launcher/sst_online.py',)),
    ('docs/protocol.md', f'# Wire protocol (version {PROTO})', f'# Wire protocol (version {PROTO - 2})', 'proto', ('docs/protocol.md',)),
    ('client/src/sst_net.c', 'T_SKEL = 0x12', 'T_SKEL = 0x13', 'type.SKEL', ('client/src/sst_net.c', 'client/src/sst_host.c')),
    ('client/src/sst_host.c', 'PROPS_ALL = 0x34', 'PROPS_ALL = 0x37', 'type.PROPS_ALL', ('client/src/sst_host.c',)),
    # An inserted implicit enum member shifts every later auto-numbered type.
    ('client/src/sst_host.c', 'SCENE = 0x10, POSE, SKEL,', 'SCENE = 0x10, SCENE2, POSE, SKEL,', 'type.POSE',
     ('client/src/sst_host.c',)),
    ('server/relay.js', 'PROP: 0x32, PICKUP: 0x33', 'PROP: 0x32, PICKUP: 0x38', 'type.PICKUP', ('server/relay.js',)),
    ('server/relay.js', 'READY: 0x09', 'READY: 0x0b', 'type.UDP_READY', ('server/relay.js', 'client/src/sst_udp.h')),
    ('client/src/sst_net.c', 'T_PROP_EVENT = 0x36', 'T_PROP_EVENT = 0x35', 'type.unique-ids.client',
     ('client/src/sst_net.c', 'required')),
    ('docs/protocol.md', '| 0x12 | SKEL |', '| 0x13 | SKEL |', 'type.SKEL', ('docs/protocol.md',)),
    ('server/relay.js', 'body.length - r.o !== 19', 'body.length - r.o !== 20', 'body.ENEMY', ('server/relay.js',)),
    ('client/src/sst_host.c', 'n - off != 46', 'n - off != 45', 'body.MOTION', ('client/src/sst_host.c',)),
    ('client/src/sst_net.c', 'put16(&b, e->health); put8(&b, e->snapshot ? 1 : 0);', 'put16(&b, e->health); put16(&b, 0);',
     'body.ENEMY', ('client/src/sst_net.c',)),
    ('docs/protocol.md', 'u16 max_health\n', 'u16 max_health\nu16 stamina\n', 'body.POSE', ('docs/protocol.md',)),
    ('client/src/sst_enemy_anim.h', 'SST_ANIM_WIRE_SUFFIX 41', 'SST_ANIM_WIRE_SUFFIX 42', 'body.ANIM',
     ('client/src/sst_enemy_anim.c', 'server/relay.js')),
    ('server/relay.js', 'body.length > 510', 'body.length > 512', 'body.SKEL', ('server/relay.js', 'client/src/sst_rig.c')),
    ('client/src/sst_props.c', 'put8(w, p->key.room); put8(w, p->key.layer);',
     'put8(w, p->key.room); put8(w, p->key.layer); put8(w, 0);', 'prop.base', ('client/src/sst_props.c',)),
    ('server/relay.js', 'WIRE_MAX: 110', 'WIRE_MAX: 111', 'prop.wire_max', ('server/relay.js', 'client/src/sst_props.h')),
    ('server/relay.js', "[T.POSE]: 'Invalid pose'", "[T.POSE]: 'Bad pose'", 'error.POSE', ('server/relay.js',)),
    ('server/relay.js', 'HEADER: 29', 'HEADER: 30', 'udp.header', ('server/relay.js', 'client/src/sst_udp.h')),
    ('client/src/sst_props.h', 'SST_PROP_CONTEST_MS 250', 'SST_PROP_CONTEST_MS 300', 'prop.contest_ms',
     ('client/src/sst_props.h', 'server/relay.js')),
    ('docs/protocol.md', 'at most one per 100 ms) sets', 'at most one per 50 ms) sets', 'udp.probe_gap_ms',
     ('docs/protocol.md', 'client/src/sst_host.c')),
    ('client/src/sst_pickup.h', 'SST_PICKUP_WIRE_MAX 96', 'SST_PICKUP_WIRE_MAX 95', 'pickup.wire_max',
     ('client/src/sst_pickup.h',)),
    # Directions: the table's arrows against who parses, sends and emits each type.
    ('docs/protocol.md', '| 0x24 | WORLD_DONE | s→c |', '| 0x24 | WORLD_DONE | c→s→c |', 'dir.WORLD_DONE.up',
     ('docs/protocol.md', 'client/src/sst_host.c', 'server/relay.js')),
    ('client/src/sst_host.c', 'packet(p, WELCOME, &w);', 'packet(p, PONG, &w);', 'dir.WELCOME.down',
     ('client/src/sst_host.c', 'docs/protocol.md')),
    # ERROR texts and the fatal set.
    ('server/relay.js', "'no protocol sent'", "'no version sent'", 'error.proto.missing',
     ('server/relay.js', 'client/src/sst_host.c', 'docs/protocol.md')),
    ('server/relay.js', " [T.PING]: 'Invalid ping',", '', 'error.fatal_types', ('server/relay.js', 'client/src/sst_host.c')),
    ('docs/protocol.md', '`Invalid enemy movement` and `Invalid pickup request`',
     '`Invalid enemy movement`, `Invalid pickup request` and `Invalid prop event`', 'error.reason.relay.invalid_prop_event',
     ('docs/protocol.md', 'server/relay.js')),
    ('client/src/sst_host.c', '|| b[n - 1] > 1)', '|| b[n - 1] > 2)', 'enemy.mode_max', ('client/src/sst_host.c', 'server/relay.js')),
    # PLAYER_JOIN must re-send raw team bytes like the host, not a re-encoded string.
    ('server/relay.js', 'strBuf(o.teamBytes, 63)', 'strBuf(o.team, 63)', 'join.raw_strings', ('server/relay.js',)),
    ('client/src/sst_net.c', 's.reject = !strncmp(last_error, "Session full", 12)',
     's.reject = !strncmp(last_error, "Session full", 11)', 'error.session_full_prefix', ('client/src/sst_net.c',)),
    # Limits and timings repeated as literals.
    ('docs/protocol.md', 'rooms and teams are at most 63 bytes', 'rooms and teams are at most 64 bytes', 'str.max',
     ('docs/protocol.md', 'client/src/sst_net.h')),
    ('server/relay.js', 'history[nextHistory++ % 32]', 'history[nextHistory++ % 16]', 'host.history',
     ('server/relay.js', 'client/src/sst_host.c')),
    ('server/relay.js', 'b.rate + 500 : 24000', 'b.rate + 500 : 25000', 'udp.rate.max', ('server/relay.js', 'client/src/sst_udp.h')),
    ('docs/protocol.md', 'Probes run every 500 ms', 'Probes run every 250 ms', 'udp.probe_ms',
     ('docs/protocol.md', 'client/src/sst_udp.h')),
    ('server/relay.js', 'const MOTION_INCUMBENT_MS = 1000;', 'const MOTION_INCUMBENT_MS = 1200;', 'motion.incumbent_ms',
     ('server/relay.js', 'client/src/sst_enemy_motion.h')),
    ('server/relay.js', 'p.pose.readUInt16LE(30) > 0;', 'p.pose.readUInt16LE(32) > 0;', 'pose.offset.health',
     ('server/relay.js', 'docs/protocol.md')),
    ('server/relay.js', 'writableLength < 6144', 'writableLength < 8192', 'skel.drop_backlog',
     ('server/relay.js', 'client/src/sst_host.c')),
    ('client/src/sst_host.c', 'p->last_request >= 1000', 'p->last_request >= 500', 'resync.gap_ms',
     ('client/src/sst_host.c', 'server/relay.js')),
    ('docs/protocol.md', 'local claims retry every 250 ms', 'local claims retry every 500 ms', 'pickup.retry_ms',
     ('docs/protocol.md', 'client/src/sst_pickup.h')),
    # Room transport: worker, launcher bridge and the rooms README.
    ('server/rooms/worker.mjs', 'const MAX_GUESTS = 3;', 'const MAX_GUESTS = 4;', 'coop.players',
     ('server/rooms/worker.mjs', 'client/src/sst_host.h')),
    ('launcher/sst_online_transport.py', 'result.get("envelope_bytes") != 8', 'result.get("envelope_bytes") != 16',
     'rooms.nonce', ('launcher/sst_online_transport.py', 'server/rooms/worker.mjs')),
    ('server/rooms/README.md', '`room_full` 409', '`room_full` 403', 'rooms.error.room_full',
     ('server/rooms/README.md', 'server/rooms/worker.mjs')),
    ('launcher/sst_online_transport.py', '    "room_gone": ', '    "room_closed": "Closed.",\n    "room_gone": ',
     'rooms.error_mapped.room_closed', ('server/rooms/worker.mjs', 'launcher/sst_online_transport.py')),
]


def report(err, fact):
    """The value/source lines listed under one mismatching fact."""
    lines = err.splitlines()
    if f'  {fact}:' not in lines:
        raise AssertionError(f'{fact} not reported:\n{err}')
    block = []
    for line in lines[lines.index(f'  {fact}:') + 1:]:
        if not line.startswith('    '):
            break
        block.append(line.strip())
    return block


def value(line):
    """The value column of a report line: padded to 24 characters (it may hold spaces, like an
    ERROR text), or a longer single token."""
    return line[:24].rstrip() if len(line) > 24 and line[24] == ' ' else line.split()[0]


def run(root):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = checker.main(['--root', str(root)])
    return code, out.getvalue(), err.getvalue()


class CheckProtocolTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='sst-check-protocol-')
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

    def test_current_tree_agrees(self):
        code, out, err = run(ROOT)
        self.assertEqual(code, 0, err)
        self.assertIn('protocol facts agree', out)

    def test_copy_agrees(self):
        code, _, err = run(self.root)
        self.assertEqual(code, 0, err)

    def test_drifted_copies_fail_with_a_diff(self):
        for rel, old, new, fact, sources in DRIFTS:
            with self.subTest(file=rel, drift=new):
                shutil.copyfile(ROOT / rel, self.root / rel)
                self.edit(rel, old, new)
                code, _, err = run(self.root)
                shutil.copyfile(ROOT / rel, self.root / rel)
                self.assertEqual(code, 1, err)
                block = report(err, fact)
                self.assertGreater(len({value(line) for line in block}), 1, err)
                for source in sources:
                    self.assertTrue(any(source in line for line in block), f'{source} not in {block}')

    def test_missing_table_is_an_extraction_error(self):
        self.edit('server/relay.js', 'const T = {', 'const TYPES = {')
        code, _, err = run(self.root)
        self.assertEqual(code, 2)
        self.assertIn('extraction failed', err)
        self.assertIn('server/relay.js', err)

    def test_missing_doc_row_is_reported(self):
        text = (self.root / 'docs/protocol.md').read_text(encoding='utf-8')
        row = next(line for line in text.splitlines(True) if line.startswith('| 0x36 | PROP_EVENT |'))
        self.edit('docs/protocol.md', row, '')
        code, _, err = run(self.root)
        self.assertEqual(code, 1)
        self.assertIn('type.PROP_EVENT', err)
        self.assertIn('absent', err)

    def test_unchecked_relay_constant_is_an_extraction_error(self):
        self.edit('server/relay.js', 'PROBE_GAP_MS: 100 };', 'PROBE_GAP_MS: 100, RETRY_MS: 7 };')
        code, _, err = run(self.root)
        self.assertEqual(code, 2)
        self.assertIn('UDP.RETRY_MS', err)

    def test_reworded_doc_row_is_an_extraction_error(self):
        self.edit('docs/protocol.md', '| 0x06 | PING | c→s | `u32 token` |', '| 0x06 | PING | c→s | see Diagnostics |')
        code, _, err = run(self.root)
        self.assertEqual(code, 2)
        self.assertIn('PING', err)

    def test_missing_host_case_is_an_extraction_error(self):
        self.edit('client/src/sst_host.c', '    case CHEST: {', '    case CHEST_RENAMED: {')
        code, _, err = run(self.root)
        self.assertEqual(code, 2)
        self.assertIn('CHEST', err)


if __name__ == '__main__':
    unittest.main()
