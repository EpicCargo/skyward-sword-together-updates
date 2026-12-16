"""The Wine network harness retries only Wine's own client/wineserver failures; no Wine needed."""
import importlib.util
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

spec = importlib.util.spec_from_file_location(
    'windows_network', Path(__file__).resolve().parents[1] / 'test-windows-network.py')
harness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(harness)

# Seen in CI run 49812121323: the pure-math motion_test died before main() because the Wine
# loader lost its socket to wineserver. That is the Wine setup failing, not the test.
WINE_LOST_SERVER = 'wine client error:0: recvmsg: Connection reset by peer'


def flaky(counter, first_output, first_code, then_code=0):
    """A command that prints first_output and exits first_code once, then prints ok and exits then_code."""
    script = ('import pathlib,sys;p=pathlib.Path(sys.argv[1]);n=int(p.read_text() or 0) if p.exists() else 0;'
              'p.write_text(str(n+1));'
              f'print({first_output!r} if n==0 else "ok");sys.exit({first_code} if n==0 else {then_code})')
    return [sys.executable, '-c', script, str(counter)]


class WineInfrastructureRetryTests(unittest.TestCase):
    def setUp(self):
        self.work = Path(tempfile.mkdtemp())
        self.counter = self.work / 'count'
        self.addCleanup(shutil.rmtree, self.work, ignore_errors=True)

    def run_test(self, command, **kw):
        return harness.run_test('windows-x', command, out=self.work, env=None, cwd=self.work, timeout=30, **kw)

    def test_signature_is_wine_loader_only(self):
        self.assertTrue(harness.wine_infrastructure_failure(WINE_LOST_SERVER + '\n'))
        self.assertTrue(harness.wine_infrastructure_failure('wine client error:1a: write: Bad file descriptor'))
        # A test's own socket error text must never be mistaken for Wine's.
        self.assertFalse(harness.wine_infrastructure_failure('recv: Connection reset by peer'))
        self.assertFalse(harness.wine_infrastructure_failure('Assertion failed: x == 1'))

    def test_lost_wineserver_is_retried_once_and_passes(self):
        self.run_test(flaky(self.counter, WINE_LOST_SERVER, 1))
        self.assertEqual(self.counter.read_text(), '2')
        self.assertIn('ok', (self.work / 'windows-x.log').read_text())

    def test_real_test_failure_is_not_retried(self):
        with self.assertRaisesRegex(RuntimeError, 'exit 1, expected 0'):
            self.run_test(flaky(self.counter, 'Assertion failed', 1))
        self.assertEqual(self.counter.read_text(), '1')

    def test_second_wine_failure_is_reported(self):
        command = [sys.executable, '-c', f'print({WINE_LOST_SERVER!r});raise SystemExit(1)']
        with self.assertRaisesRegex(RuntimeError, 'exit 1, expected 0'):
            self.run_test(command)

    def test_expected_nonzero_with_wine_signature_is_retried(self):
        # A refused-connection check expects exit 1; a lost wineserver must not pass it by accident.
        self.run_test(flaky(self.counter, WINE_LOST_SERVER, 1, then_code=1), expected=1, expect_text='ok')
        self.assertEqual(self.counter.read_text(), '2')


if __name__ == '__main__':
    unittest.main()
