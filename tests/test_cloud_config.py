"""Board-side contract tests; only synthetic inputs, no SDK, firmware checkout or network."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from fwsrc_lock import FW_PATHS, archive, git
from public_build import check_env_file, prepare_cloud_config

# Stand-in for the firmware-owned CLI. Deliberately noisy, and refuses leaked BOBO_* variables.
GEN = '''import argparse, os, sys
from pathlib import Path
p = argparse.ArgumentParser()
p.add_argument('--env-file', type=Path)
p.add_argument('--output', type=Path, required=True)
a = p.parse_args()
assert not any(k.startswith('BOBO_') for k in os.environ)
assert not Path('.env').exists()
text = a.env_file.read_text(encoding='ascii') if a.env_file else ''
print('private-test-output', text, file=sys.stderr)
if 'bad-input' in text:
    a.output.write_text('partial', encoding='ascii')
    sys.exit(2)
a.output.write_text('// ' + (text or 'disabled') + '\\n', encoding='ascii')
'''


class CloudConfigTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()
        self.repo = self.base / 'source'
        self.shared = self.base / 'export'
        self.out = self.base / 'work/generated/cloud'
        self.repo.mkdir()
        self.env = self.repo / '.env'
        self.env.write_text('BOBO_CLOUD_URL=https://test.invalid:8443', encoding='ascii')

        # Including an accidentally TRACKED dotenv; write a tree object, not a commit.
        for rel in FW_PATHS:
            path = self.repo / rel
            if not path.suffix:
                path = path / 'fixture'
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_text('placeholder', encoding='ascii')
        script = self.repo / 'scripts/gen_cloud_config.py'
        script.write_text(GEN, encoding='ascii')
        (self.repo / 'src/.env.private').write_text('synthetic', encoding='ascii')
        (self.repo / 'lib/demo.env').write_text('synthetic', encoding='ascii')
        git(self.repo, 'init', '-q')
        git(self.repo, '-c', 'core.autocrlf=false', 'add', '-f', '.')
        self.tree = git(self.repo, 'write-tree')
        script.write_text("raise AssertionError('worktree generator was used')", encoding='ascii')
        archive(self.repo, self.shared, self.tree, *FW_PATHS)

    def test_both_exports_exclude_dotenv(self):
        board = self.base / 'board'
        archive(self.repo, board, self.tree)  # board HEAD uses the unrestricted path list
        for root in (board, self.shared):
            self.assertTrue((root / 'scripts/gen_cloud_config.py').is_file())
            for rel in ('.env', 'src/.env.private', 'lib/demo.env'):
                self.assertFalse((root / rel).exists())

    def test_modes_and_header_location(self):
        with patch.dict(os.environ, BOBO_CLOUD_URL='https://ambient.invalid'):
            for mode, path in [('disabled', None), ('env-file', self.env)]:
                out = self.out / mode
                receipt_mode = prepare_cloud_config(self.shared, out, check_env_file(path))
                self.assertEqual(mode, receipt_mode)  # sole cloud field written to inputs.json
                self.assertEqual([p.name for p in out.iterdir()], ['BoboCloudConfig.h'])
                expected = self.env.read_text('ascii') if path else 'disabled'
                self.assertEqual((out / 'BoboCloudConfig.h').read_text('ascii'), '// ' + expected + '\n')
            self.assertFalse(list(self.shared.rglob('BoboCloudConfig.h')))

    def test_missing_input_precedes_sdk_and_output(self):
        for flag in (['--check'], ['--version', '1']):
            result = subprocess.run([sys.executable, '-B', ROOT / 'tools/public_build.py', *flag, '--work', self.out,
                                     '--env-file', self.base / 'missing.env'], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('--env-file must name an existing file', result.stderr)
            self.assertFalse(self.out.exists())

    def test_invalid_input_is_redacted_and_partial_header_removed(self):
        self.env.write_text('bad-input', encoding='ascii')
        with self.assertRaisesRegex(ValueError, '^cloud config generation failed;') as error:
            prepare_cloud_config(self.shared, self.out, self.env)
        self.assertNotIn(str(self.env), str(error.exception))
        self.assertNotIn('bad-input', str(error.exception))
        self.assertFalse((self.out / 'BoboCloudConfig.h').exists())


@unittest.skipUnless(shutil.which('cc') and shutil.which('c++'), 'requires host C/C++ compilers')
class DiagnosticTest(unittest.TestCase):
    def test_configured_disabled_and_ports(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            parser = ROOT / 'third_party/http_parser'
            subprocess.run(['cc', '-c', parser / 'http_parser.c', '-I', parser, '-o', out / 'parser.o'], check=True)
            (out / 'BoBoVersion.h').write_text('#include <BoboCloudConfig.h>\n', encoding='ascii')
            for port, host in [(443, ''), (443, 'cloud.invalid'), (8443, 'cloud.invalid')]:
                origin = f'https://{host}' + (f':{port}' if port != 443 else '') if host else ''
                (out / 'BoboCloudConfig.h').write_text(
                    f'#define BOBO_CLOUD_URL "{origin}"\n#define BOBO_CLOUD_HOST "{host}"\n#define BOBO_CLOUD_PORT {port}\n',
                    encoding='ascii')
                test = out / 'test'
                subprocess.run(['c++', '-std=c++20', '-I', out, '-I', parser, '-I', ROOT / 'app',
                                ROOT / 'tests/cloud_diagnostic_test.cpp', out / 'parser.o', '-o', test], check=True)
                subprocess.run([test], check=True)


if __name__ == '__main__':
    unittest.main()
