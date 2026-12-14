"""scripts/story-diff.py on synthetic save images only (no game data): exact output for known flipped
bits, IDs only from a synthetic 'storydump defs' log, and the input files are never changed."""
import contextlib
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import stat
import struct
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('story_diff', ROOT / 'scripts/story-diff.py')
sd = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sd)

# Synthetic table: made-up ids, not the game's.
DEFS = ('noise 5:9.9/9 before the marker is ignored\n'
        '[sst-dev] storydump defs 1/2: 7:1.12/1 8:46.1/1 9:0.0/4\n'
        '[sst-dev] storydump defs 2/2: 10:118.14/2 11:127.15/1\n'
        '[sst-dev] storydump defs done: 5 ids in 2 lines\n')


def image(bits=(), populated=(3,), bad_crc=()):
    """A zero-filled save with the given (slot, word, bit) story bits set and valid slot checksums."""
    d = bytearray(sd.FILE_SIZE)
    d[:4] = sd.MAGIC
    for k in range(sd.SLOTS):
        d[sd.slot_off(k) + sd.OFF_NEW_FILE] = 0 if k in populated else 1
    for k, word, bit in bits:
        a = sd.slot_off(k) + sd.OFF_STORY + word * 2
        struct.pack_into('<H', d, a, struct.unpack_from('<H', d, a)[0] | 1 << bit)
    for k in range(sd.SLOTS):
        s, e, m = sd.slot_off(k), sd.EXTRA_BASE + k * sd.EXTRA_SIZE, sd.META_BASE + k * sd.META_SIZE
        c = zlib.crc32(d[m:m + sd.META_SIZE], zlib.crc32(d[e:e + sd.EXTRA_SIZE], zlib.crc32(d[s:s + sd.SLOT_BODY])))
        struct.pack_into('<I', d, s + sd.SLOT_BODY, c ^ (k in bad_crc))
    return bytes(d)


class StoryDiff(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)

    def put(self, name, data):
        path = self.dir / name
        path.write_bytes(data) if isinstance(data, bytes) else path.write_text(data)
        return str(path)

    def run_tool(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            try:
                code = sd.main(list(argv))
            except SystemExit as stop:
                code = stop.code
        return code, out.getvalue(), err.getvalue()

    def test_word_and_bit_without_definitions(self):
        a = self.put('a.sav', image([(3, 1, 12)]))
        b = self.put('b.sav', image([(3, 46, 1), (3, 127, 15)]))
        code, out, _ = self.run_tool(a, b)
        self.assertEqual(code, 1)
        self.assertEqual(out, 'slot 0 (file 1): skipped, empty in both\n'
                              'slot 1 (file 2): skipped, empty in both\n'
                              'slot 2 (file 3): skipped, empty in both\n'
                              'slot 3 (autosave): 3 story bit(s) differ\n'
                              '  word   1 bit 12  1 -> 0\n'
                              '  word  46 bit  1  0 -> 1\n'
                              '  word 127 bit 15  0 -> 1\n'
                              'total: 3 story bit(s) differ\n')

    def test_ids_come_only_from_the_definitions_log(self):
        a = self.put('a.sav', image([(3, 1, 12)]))
        b = self.put('b.sav', image([(3, 46, 1), (3, 118, 15), (3, 0, 2), (3, 5, 5)]))
        defs = self.put('run.log', DEFS)
        code, out, _ = self.run_tool(a, b, '--slot', '3', '--defs', defs)
        self.assertEqual(code, 1)
        self.assertEqual(out, 'definitions: 5 story ids (incomplete, expected 1202)\n'
                              'slot 3 (autosave): 5 story bit(s) differ\n'
                              '  word   0 bit  2  0 -> 1  story id 9 (not boolean, 4 bits wide)\n'
                              '  word   1 bit 12  1 -> 0  story id 7\n'
                              '  word   5 bit  5  0 -> 1  no story id\n'
                              '  word  46 bit  1  0 -> 1  story id 8\n'
                              '  word 118 bit 15  0 -> 1  story id 10 (not boolean, 2 bits wide)\n'
                              '  set: 8\n'
                              '  cleared: 7\n'
                              'total: 5 story bit(s) differ\n')

    def test_identical_and_cross_slot(self):
        a = self.put('a.sav', image([(3, 46, 1)]))
        b = self.put('b.sav', image([(0, 46, 1), (0, 2, 0)], populated=(0,)))
        self.assertEqual(self.run_tool(a, a, '--slot', '3'),
                         (0, 'slot 3 (autosave): 0 story bit(s) differ\nno story flag differences\n', ''))
        code, out, _ = self.run_tool(a, b, '--slot-a', '3', '--slot-b', '0')
        self.assertEqual((code, out), (1, 'slot 3 (autosave) -> slot 0 (file 1): 1 story bit(s) differ\n'
                                          '  word   2 bit  0  0 -> 1\n'
                                          'total: 1 story bit(s) differ\n'))

    def test_bad_checksum_and_empty_slot_warn_but_still_diff(self):
        a = self.put('a.sav', image(bad_crc=(3,)))
        b = self.put('b.sav', image([(3, 0, 0)], populated=()))
        code, out, _ = self.run_tool(a, b, '--slot', '3')
        self.assertEqual((code, out), (1, 'slot 3 (autosave): 1 story bit(s) differ '
                                          '[warning: before has a bad checksum; after is empty]\n'
                                          '  word   0 bit  0  0 -> 1\n'
                                          'total: 1 story bit(s) differ\n'))

    def test_unusable_input_is_refused(self):
        good = self.put('a.sav', image())
        short = self.put('short.sav', image()[:-1])
        magic = self.put('magic.sav', b'XXXX' + image()[4:])
        empty_log = self.put('empty.log', 'nothing here 1:2.3/1\n')
        clash = self.put('clash.log', '[sst-dev] storydump defs 1/1: 7:1.12/1 7:1.13/1\n')
        for argv in ((good, short), (magic, good), (good, str(self.dir / 'missing.sav')),
                     (good, good, '--defs', empty_log), (good, good, '--defs', clash),
                     (good, good, '--slot-a', '1'), (good, good, '--slot', '4')):
            code, out, err = self.run_tool(*argv)
            self.assertEqual((code, out), (2, ''), argv)
            self.assertTrue(err)

    def test_inputs_are_never_written(self):
        paths = [self.put('a.sav', image([(3, 1, 12)])), self.put('b.sav', image([(3, 46, 1)], bad_crc=(3,))),
                 self.put('run.log', DEFS)]
        for path in paths:
            os.utime(path, ns=(10**18, 10**18))
            os.chmod(path, stat.S_IRUSR)  # a write attempt would fail loudly
        before = [(hashlib.sha256(Path(p).read_bytes()).hexdigest(), os.stat(p).st_mtime_ns, os.stat(p).st_size)
                  for p in paths]
        listing = sorted(os.listdir(self.dir))
        for argv in ((), ('--slot', '3'), ('--slot-a', '3', '--slot-b', '0'), ('--defs', paths[2])):
            self.assertEqual(self.run_tool(paths[0], paths[1], *argv)[0], 1)
        after = [(hashlib.sha256(Path(p).read_bytes()).hexdigest(), os.stat(p).st_mtime_ns, os.stat(p).st_size)
                 for p in paths]
        self.assertEqual(before, after)
        self.assertEqual(listing, sorted(os.listdir(self.dir)))

    def test_out_of_range_definitions_are_counted_not_dropped(self):
        a = self.put('a.sav', image())
        log = self.put('run.log', '[sst-dev] storydump defs 1/1: 7:1.12/1 8:200.0/1 9:3.15/2\n')
        code, out, _ = self.run_tool(a, a, '--slot', '3', '--defs', log)
        self.assertEqual((code, out.splitlines()[0]),
                         (0, 'definitions: 3 story ids (incomplete, expected 1202), 2 outside the story words'))

    def test_source_has_no_write_path(self):
        source = (ROOT / 'scripts/story-diff.py').read_text()
        modes = set(__import__('re').findall(r"open\([^)]*?,\s*'([^']*)'", source))
        self.assertEqual(modes, {'rb', 'r'})
        for word in ('write', 'unlink', 'remove', 'rename', 'shutil', 'truncate', 'os.'):
            self.assertNotIn(word, source.replace('writes nothing', ''))


if __name__ == '__main__':
    unittest.main()
