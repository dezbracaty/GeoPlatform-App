"""Exercise real CMake receipt/cleanup boundaries and the CI consumer."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('ci_task', ROOT / 'scripts/ci/run_task.py')
ci = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ci)
KEY = '1-2-1-installer'


class MacInstallerCI(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.build = Path(self.temporary.name).resolve()

    def cmake(self, mode, key=KEY):
        return subprocess.run([shutil.which('cmake'), f'-DBUILD_DIRECTORY={self.build}',
                               f'-DMODE={mode}', '-P', str(ROOT / 'cmake/MacInstallerTask.cmake')],
                              env=dict(os.environ, GPLATFORM_CI_TASK_KEY=key), capture_output=True, text=True)

    def test_prepare_invalidates_previous_success(self):
        for name in ('GPlatform.dmg', 'report.json', 'ci-installer.json'):
            (self.build / name).write_text('old success')
        self.assertEqual(self.cmake('prepare').returncode, 0)
        self.assertFalse((self.build / 'GPlatform.dmg').exists())
        self.assertFalse((self.build / 'report.json').exists())
        self.assertEqual(ci.read_json(self.build / 'ci-installer.json'), {'task_key': KEY})
        self.assertNotEqual(self.cmake('record').returncode, 0)

    def test_record_hashes_only_new_output(self):
        self.assertEqual(self.cmake('prepare').returncode, 0)
        (self.build / 'GPlatform.dmg').write_bytes(b'current installer')
        (self.build / 'report.json').write_text('{}')
        self.assertEqual(self.cmake('record').returncode, 0)
        value = ci.read_json(self.build / 'ci-installer.json')
        self.assertEqual(value['sha256'], hashlib.sha256(b'current installer').hexdigest())
        self.assertEqual(value['task_key'], KEY)

    def test_success_and_failure_cleanup_are_owned_and_idempotent(self):
        for success in (False, True):
            with self.subTest(success=success):
                self.assertEqual(self.cmake('prepare').returncode, 0)
                (self.build / 'GPlatform.app').mkdir()
                (self.build / f'assemble-{KEY}-interrupted').mkdir()
                foreign = self.build / 'assemble-another-task'
                foreign.mkdir(exist_ok=True)
                if success:
                    (self.build / 'GPlatform.dmg').write_bytes(b'new')
                    (self.build / 'report.json').write_text('{}')
                    self.assertEqual(self.cmake('record').returncode, 0)
                self.assertEqual(self.cmake('cleanup').returncode, 0)
                self.assertFalse((self.build / 'GPlatform.app').exists())
                self.assertFalse((self.build / f'assemble-{KEY}-interrupted').exists())
                self.assertTrue(foreign.is_dir())
                self.assertFalse((self.build / 'ci-installer-owner.txt').exists())
                self.assertEqual((self.build / 'GPlatform.dmg').exists(), success)
                self.assertEqual(self.cmake('cleanup').returncode, 0)

    def test_other_task_cannot_claim_or_clean_outputs(self):
        self.assertEqual(self.cmake('prepare').returncode, 0)
        (self.build / 'GPlatform.app').mkdir()
        self.assertEqual(self.cmake('cleanup', '1-3-1-installer').returncode, 0)
        self.assertTrue((self.build / 'GPlatform.app').is_dir())
        self.assertNotEqual(self.cmake('prepare', '1-3-1-installer').returncode, 0)

    def test_redirected_output_is_rejected(self):
        target = self.build / 'external'
        target.write_text('preserve')
        (self.build / 'GPlatform.dmg').symlink_to(target)
        self.assertNotEqual(self.cmake('prepare').returncode, 0)
        self.assertEqual(target.read_text(), 'preserve')

    def consume(self, *, source='a' * 40, digest=None):
        receipt = self.build / 'ci-installer.json'
        payload = b'current installer'
        (self.build / 'GPlatform.dmg').write_bytes(payload)
        receipt.write_text(json.dumps(dict(task_key=KEY, installer='GPlatform.dmg',
                                         sha256=digest or hashlib.sha256(payload).hexdigest())))
        (self.build / 'report.json').write_text(json.dumps(dict(status='passed', configuration='Release',
            architectures=['arm64', 'x86_64'], sourceCommit=source, binaries=[{}])))
        args = argparse.Namespace(task_key=KEY, preset='universal_release')
        with patch.object(ci, 'source_inputs', return_value=(ROOT, ROOT, self.build, {})), \
                patch.object(ci, 'cmake', side_effect=[(0, None), (0, receipt)]), \
                patch.object(ci, 'git', side_effect=['a' * 40, 'b' * 40]), \
                patch.object(ci.sys, 'platform', 'darwin'):
            return ci.run_installer(self.build, args, {})

    def test_consumer_returns_only_safe_summary_and_installer_roles(self):
        result = self.consume()
        self.assertEqual(result['execution'], 'success')
        self.assertTrue(result['cleanup_expected'])
        self.assertEqual(result['artifacts'], [dict(role='summary', path='ci-summary.json'),
                                               dict(role='installer', path='GPlatform.dmg')])
        summary = ci.read_json(self.build / 'ci-summary.json')
        self.assertEqual(summary['sdk_sha'], 'b' * 40)
        self.assertNotIn(str(self.build), json.dumps(summary))

    def test_consumer_rejects_wrong_source_and_hash(self):
        self.assertEqual(self.consume(source='c' * 40)['execution'], 'failed')
        self.assertEqual(self.consume(digest='0' * 64)['execution'], 'failed')

    def test_windows_retains_its_existing_receipt_contract(self):
        receipt = self.build / 'ci-installer.json'
        payload = b'Windows installer'
        (self.build / 'GPlatform.exe').write_bytes(payload)
        digest = hashlib.sha256(payload).hexdigest()
        receipt.write_text(json.dumps(dict(task_key=KEY, installer='GPlatform.exe', sha256=digest)))
        args = argparse.Namespace(task_key=KEY, preset='release')
        with patch.object(ci, 'source_inputs', return_value=(ROOT, ROOT, self.build, {})), \
                patch.object(ci, 'cmake', side_effect=[(0, None), (0, receipt)]), \
                patch.object(ci.sys, 'platform', 'win32'):
            result = ci.run_installer(self.build, args, {})
        self.assertEqual(result['execution'], 'success')
        self.assertEqual(ci.read_json(self.build / 'ci-summary.json'), dict(execution='success', sha256=digest))


if __name__ == '__main__':
    unittest.main()
