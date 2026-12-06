import json
from contextlib import nullcontext
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

APP = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(APP / 'tools'), str(APP / 'scripts/ci')]
from output_scope import RECOVERY_SECONDS, SCAN_SECONDS, WorkScope, lock_file, recover_output
from recover_windows_output import scan
import run_task


@unittest.skipUnless(os.name == 'nt', 'Windows ownership and handle behavior')
class WindowsOutputScopeTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.scope = WorkScope(self.root, 'ci-focus')

    def finish(self):
        self.scope.transfer('executing', 'finished', released=True)

    def test_failed_and_passed_tasks_reclaim_only_the_registered_work(self):
        for state in ('passed', 'failed'):
            with self.subTest(state=state):
                scope = WorkScope(self.root, state)
                work = scope.begin(owner='test')
                artifacts = self.root / 'regression' / state
                artifacts.mkdir(parents=True)
                (artifacts / 'summary.json').write_text(state)
                (work / 'intermediate').write_text(state)
                scope.transfer('executing', 'finished', released=True, execution=state)
                self.assertEqual(scope.reclaim()['phase'], 'reclaimed')
                self.assertFalse(work.exists())
                self.assertEqual((artifacts / 'summary.json').read_text(), state)

    def test_locked_upload_and_same_scope_concurrency_prevent_reclaim(self):
        work = self.scope.begin(owner='test')
        (work / 'payload').write_text('only good copy')
        with lock_file(self.scope.lock):
            self.assertEqual(recover_output(self.root), [])
        self.scope.transfer('executing', 'uploading')
        report = scan(self.root)
        self.assertIn('Consumer lease remains uploading', report['blocked'][0]['reason'])
        self.assertTrue(work.exists())
        self.scope.transfer('uploading', 'finished', released=True)
        self.assertEqual(self.scope.reclaim()['phase'], 'reclaimed')

    def test_link_and_open_handle_block_then_original_identity_can_reclaim(self):
        work = self.scope.begin(owner='test')
        outside = self.root / 'user-file'
        outside.write_text('outside startup and retirement')
        link = work / 'link'
        os.link(outside, link)
        self.finish()
        receipt = self.scope.reclaim()
        self.assertIn('Unowned output entry', receipt['cleanup_blocked']['reason'])
        self.assertEqual(receipt['cleanup_blocked']['owner'], 'test')
        self.assertEqual(receipt['cleanup_blocked']['nextCheck'] - receipt['cleanup_blocked']['checked'], SCAN_SECONDS)
        link.unlink()
        with (work / 'held').open('wb') as stream:
            stream.write(b'shared reader')
            stream.flush()
            self.assertIn('cleanup_blocked', self.scope.reclaim())
            self.assertTrue(work.exists())
        self.assertEqual(self.scope.reclaim()['phase'], 'reclaimed')
        self.assertEqual(outside.read_text(), 'outside startup and retirement')

    def test_cannot_reclaim_a_replaced_directory_or_write_before_receipt(self):
        with patch('output_scope.write_receipt', side_effect=OSError('simulated full volume')):
            with self.assertRaisesRegex(OSError, 'full volume'):
                self.scope.begin(owner='test')
        self.assertFalse(self.scope.directory.exists())
        work = self.scope.begin(owner='test')
        self.finish()
        work.rename(work.with_name('before'))
        work.mkdir()
        (work / 'occupant').write_text('different owner')
        self.assertIn('registered work directory was replaced', self.scope.reclaim()['cleanup_blocked']['reason'].lower())
        self.assertTrue((work / 'occupant').is_file())

    def test_independent_scanner_reclaims_after_owner_is_killed(self):
        owner_code = """
from pathlib import Path
import subprocess, sys, time, uuid
from output_scope import WorkScope
from windows_output_job import TaskJob
root = Path(sys.argv[1])
name = "Global\\\\GPlatform-test-" + uuid.uuid4().hex
with TaskJob(name) as job:
    work = WorkScope(root, "ci-focus").begin(owner="test", job=name)
    code = "from pathlib import Path; import sys,time; assert sys.stdin.buffer.read(1)==b'1'; Path(sys.argv[1]).write_text('owned'); time.sleep(60)"
    child = subprocess.Popen([sys.executable, "-c", code, str(work / "child-write")], stdin=subprocess.PIPE)
    job.admit(child)
    child.wait()
"""
        env = dict(os.environ, PYTHONPATH=str(APP / 'tools'))
        owner = subprocess.Popen([sys.executable, '-c', owner_code, str(self.root)], env=env)
        try:
            expires = time.monotonic() + 10
            marker = self.scope.directory / 'child-write'
            while not marker.is_file() and owner.poll() is None and time.monotonic() < expires:
                time.sleep(.05)
            self.assertTrue(marker.is_file())
        finally:
            if owner.poll() is None:
                owner.kill()
            owner.wait(timeout=10)
        ended = time.time()
        scanner = APP / 'scripts/ci/recover_windows_output.py'
        scanned = subprocess.check_output([sys.executable, scanner, '--root', self.root], text=True, env=env)
        receipt = json.loads(scanned)
        self.assertIn('ci-focus/1', receipt['reclaimed'])
        self.assertLess(receipt['started'] - ended, SCAN_SECONDS)
        self.assertLess(receipt['finished'] - ended, RECOVERY_SECONDS)
        self.assertFalse(self.scope.directory.exists())

    def test_runner_handoff_retains_registered_staging_until_upload_is_terminal(self):
        checkout = self.root / 'workflow'
        checkout.mkdir()
        command = [sys.executable, '-c', "from pathlib import Path; import os,sys; "
                   "assert sys.stdin.buffer.read(1)==b'1'; "
                   "Path(os.environ['GPLATFORM_WORK_DIRECTORY'], 'owned-payload').write_text('check'); "
                   "raise SystemExit(1)"]

        def start(_args, **options):
            return subprocess.Popen(command, **options)

        args = SimpleNamespace(platform='windows', kind='regression', workspace=checkout, local=False)
        identity = dict(run='ci-focus', attempt='1')
        with patch.dict(os.environ, GPLATFORM_OUTPUT_ROOT=str(self.root), GITHUB_OUTPUT=''), \
                patch.object(run_task, 'verify', return_value={}), \
                patch.object(run_task, 'runner_workspace', return_value=checkout), \
                patch.object(run_task, 'control_fingerprint', return_value={}), \
                patch.object(run_task, 'machine_lock', return_value=nullcontext()), \
                patch.object(run_task, 'owned_popen', side_effect=start):
            self.assertEqual(run_task.execute(args, identity, {'app_repository': 'owner/app'}), 1)
            scope, output = run_task.windows_managed_scope(identity, 'regression')
            self.assertTrue((scope.directory / 'owned-payload').is_file())
            self.assertEqual(scope.read()['phase'], 'uploading')
            self.assertTrue((output / 'source-regression.json').is_file())
            run_task.finish_windows_attempt(scope, output, 'uploading', 'failure')
            self.assertFalse(scope.directory.exists())
            self.assertTrue((output / 'source-regression.json').is_file())
            self.assertEqual(json.loads((output / 'cleanup.json').read_text())['upload'], 'failure')

    def test_installer_publishes_only_final_files_and_reclaims_before_upload(self):
        checkout = self.root / 'workflow'
        checkout.mkdir()
        worker = """
from pathlib import Path
import json, os, sys
assert sys.stdin.buffer.read(1) == b'1'
output = Path(json.loads(os.environ['GPLATFORM_WORK_INPUT'])[3])
(output / 'build-result.json').write_text(json.dumps({'package': 'GPlatform.exe'}))
(output / 'installer-checks.json').write_text('{}')
package = output / 'package'
package.mkdir()
(package / 'GPlatform.exe').write_bytes(b'MZ fixture')
(package / 'GPlatform.exe.sha256').write_text('checksum fixture')
(output / 'scratch.log').write_text('temporary')
raise SystemExit(int(sys.argv[1]))
"""
        for code in (0, 1):
            args = SimpleNamespace(platform='windows', kind='installer', workspace=checkout, local=False)
            identity = dict(run=f'installer-{code}', attempt='1')

            def start(_args, **options):
                return subprocess.Popen([sys.executable, '-c', worker, str(code)], **options)

            with patch.dict(os.environ, GPLATFORM_OUTPUT_ROOT=str(self.root), GITHUB_OUTPUT=''), \
                    patch.object(run_task, 'verify', return_value={}), \
                    patch.object(run_task, 'runner_workspace', return_value=checkout), \
                    patch.object(run_task, 'control_fingerprint', return_value={}), \
                    patch.object(run_task, 'machine_lock', return_value=nullcontext()), \
                    patch.object(run_task, 'owned_popen', side_effect=start):
                self.assertEqual(run_task.execute(args, identity, {'app_repository': 'owner/app'}), code)
                scope, output = run_task.windows_managed_scope(identity, 'installer')
            self.assertFalse(scope.directory.exists())
            self.assertEqual(scope.read()['phase'], 'reclaimed')
            self.assertTrue((output / 'installer-checks.json').is_file())
            self.assertFalse((output / 'scratch.log').exists())
            self.assertEqual((output / 'package/GPlatform.exe').is_file(), code == 0)
            final = json.loads((output / 'delivery.json').read_text())
            self.assertEqual(final['upload'], 'pending')
            self.assertEqual(len(final['files']), 1 if code else 3)
