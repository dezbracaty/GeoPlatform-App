import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts/ci'))
from common import machine_lock
from run_ownership import (boot_identity, mac_lease, owned_popen, process_identity,
                           processes, reap_groups)
from run_results import Results
from run_task import execute


@unittest.skipIf(os.name == 'nt', 'Mac archives and POSIX process ownership')
class RunResultsTests(unittest.TestCase):
    @contextmanager
    def completed_worker_with_helper(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            lock = root / 'machine.lock'
            lock.touch()
            release = root / 'release'
            helper = '''
import os, sys, time
from pathlib import Path
root = Path(sys.argv[1])
(root / 'helper').write_text(str(os.getpid()))
deadline = time.monotonic() + 8
while not (root / 'release').exists() and time.monotonic() < deadline:
    time.sleep(.01)
'''
            worker = '''
import subprocess, sys, time
from pathlib import Path
root = Path(sys.argv[1])
subprocess.Popen([sys.executable, '-c', sys.argv[2], str(root)])
deadline = time.monotonic() + 5
while not (root / 'helper').exists() and time.monotonic() < deadline:
    time.sleep(.01)
'''
            with mac_lease(lock) as env:
                child = owned_popen([sys.executable, '-c', worker, root, helper], env=env)
                self.assertEqual(child.wait(timeout=6), 0)
                owners = Path(env['GPLATFORM_OWNERSHIP_DIRECTORY'])
                receipt = owners / f'group-{child.pid}.json'
                pid = int((root / 'helper').read_text())
                self.assertEqual(processes()[pid][0], child.pid)
                self.assertNotIn(child.pid, processes())
                try:
                    yield lock, release, child.pid, pid, owners, receipt
                finally:
                    release.touch()
                    reap_groups(owners, boot_identity(), completed_group=child.pid)

    def test_completed_worker_helper_exits_naturally_under_physical_lock(self):
        with self.completed_worker_with_helper() as (lock, release, group, helper, owners, receipt):
            sleep = time.sleep

            def allow_exit(delay):
                with self.assertRaisesRegex(RuntimeError, 'Timed out'):
                    with machine_lock(0, path=lock):
                        self.fail('Another executor acquired the physical lock during drain')
                release.touch()
                sleep(delay)

            with patch('run_ownership.os.killpg') as send_signal:
                with self.assertRaisesRegex(RuntimeError, str(helper)):
                    reap_groups(owners, boot_identity())
                with patch('run_ownership.time.sleep', side_effect=allow_exit) as wait:
                    reap_groups(owners, boot_identity(), completed_group=group)
                    wait.assert_called()
                send_signal.assert_not_called()
            self.assertFalse(receipt.exists())
            self.assertNotIn(helper, processes())

    def test_completed_worker_refuses_persistent_unknown_helper(self):
        with self.completed_worker_with_helper() as (_, _, group, helper, owners, receipt):
            with patch('run_ownership.COMPLETED_GROUP_DRAIN_TIMEOUT', .15), \
                    patch('run_ownership.os.killpg') as send_signal:
                with self.assertRaisesRegex(RuntimeError, f'surviving process group {group}:.*{helper}'):
                    reap_groups(owners, boot_identity(), completed_group=group)
                send_signal.assert_not_called()
            self.assertTrue(receipt.is_file())
            self.assertEqual(processes()[helper][0], group)

    def test_execute_persists_handoff_before_unlock(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            lock = root / 'machine.lock'
            lock.touch()
            item = Results(root, 'installer', 'gh-42-5', 1)
            args = argparse.Namespace(kind='installer', platform='macos', workspace=root, local=False)

            @contextmanager
            def observe(path):
                with mac_lease(path) as env:
                    yield env
                    self.assertEqual(item.receipt(item.stage)['upload'], 'uploading')
                    with self.assertRaisesRegex(RuntimeError, 'Timed out'):
                        with machine_lock(0, path=path):
                            self.fail('Handoff was recorded after the physical unlock')

            def child(*args, **kwargs):
                package = item.stage / 'package'
                package.mkdir()
                (package / 'GPlatform.dmg').write_bytes(b'candidate package')
                (package / 'GPlatform.dmg.sha256').write_text('fixture checksum')
                (item.stage / 'build-result.json').write_text(json.dumps({'package': 'GPlatform.dmg'}))
                return Mock(wait=Mock(return_value=0))

            with (patch('run_task.verify', return_value={}), patch('run_task.runner_workspace', return_value=root),
                  patch('run_task.result_path', return_value=item), patch('run_task.configured_mac_lock', return_value=lock),
                  patch('run_task.mac_lease', side_effect=observe), patch('run_task.owned_popen', side_effect=child),
                  patch('run_task.write_outputs')):
                self.assertEqual(execute(args, {}, {'app_repository': 'org/app'}), 0)

    def test_recovery_after_exit_distinguishes_pending_from_uploading(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            lock = root / 'machine.lock'
            lock.touch()
            fixture = (
                'import os,sys; from pathlib import Path; from run_results import Results\n'
                'root=Path(sys.argv[1])\n'
                'for run in ("1","2"):\n'
                '    item=Results(root,"sdk","gh-42-"+run,1); item.begin({})\n'
                '    (item.stage/"file").write_bytes(b"sealed"); item.seal("passed",["file"])\n'
                '    if run=="2": item.start_upload()\n'
                'os._exit(0)\n'
            )
            subprocess.run([sys.executable, '-c', fixture, str(root)],
                           env=dict(os.environ, PYTHONPATH=sys.path[0]), check=True)
            with mac_lease(lock):
                new = Results(root, 'sdk', 'gh-42-3', 1)
                with new.lock():
                    new.recover_finished()
            pending = Results(root, 'sdk', 'gh-42-1', 1)
            uploading = Results(root, 'sdk', 'gh-42-2', 1)
            self.assertEqual(pending.receipt(pending.archive)['upload'], 'not_requested')
            self.assertEqual(uploading.receipt(uploading.stage)['upload'], 'uploading')
            self.assertIsNone(uploading.finalize())
            uploading.record_upload('failed', error='injected upload failure')
            self.assertEqual(uploading.finalize()['upload'], 'failed')
            self.assertEqual((uploading.archive / 'file').read_bytes(), b'sealed')

    def test_active_recording_blocks_and_prior_boot_recovers_without_touching_recording(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            lock = root / 'machine.lock'
            lock.touch()
            recording = root / 'Journal.json'
            recording.write_bytes(b'unsaved recording evidence')
            owner = process_identity()
            with mac_lease(lock) as env:
                owners = Path(env['GPLATFORM_OWNERSHIP_DIRECTORY'])
                marker = owners / 'recording.json'
                marker.write_text(json.dumps(dict(owner=owner, application=owner, recordings=str(recording))))
            with self.assertRaisesRegex(RuntimeError, 'unfinished Journal recording'):
                with mac_lease(lock):
                    self.fail('Active recording did not reserve the desktop')
            with patch('run_ownership.boot_identity', return_value='fixture-reboot'):
                with mac_lease(lock):
                    self.assertFalse(marker.exists())
                    self.assertEqual(len(list(owners.glob('recording-interrupted-*.json'))), 1)
            self.assertEqual(recording.read_bytes(), b'unsaved recording evidence')

    def test_workbench_compacts_passed_files_and_preserves_failed_images_and_exports(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            item = Results(root, 'regression', 'local-workbench', 1)
            item.begin({'workbench': True})
            session = item.stage / 'journals/run/session_fixture'
            cases = []
            for name, status in [('passed-case', 'passed'), ('failed-case', 'failed')]:
                case = session / name
                (case / 'screenshots').mkdir(parents=True)
                (case / 'reports').mkdir()
                picture = 'screenshots/screenshot_001.png'
                (case / picture).write_bytes(b'captured image')
                (case / 'reports/db_002_actual.bin').write_bytes(b'DB snapshot')
                (case / 'reports/db_002_comparison.json').write_text('{}')
                (case / 'case_result.json').write_text(json.dumps(dict(
                    id=name, status=status, executionResultPath='execution_result.json')))
                (case / 'execution_result.json').write_text(json.dumps(dict(acceptance=status, results=[
                    dict(index=1, kind='verify.screenshot', status=status, evidence=[picture]),
                    dict(index=2, kind='verify.db', status=status)])))
                cases.append(dict(id=name, status=status))
            summary = session / 'summary.json'
            summary.write_text(json.dumps(dict(status='failed', runComplete=True, stage='finished',
                plannedCases=[item['id'] for item in cases], completedCaseCount=2, cases=cases)))
            exported = item.stage / 'journals/exports/session_fixture/passed-case/output.gcode'
            exported.parent.mkdir(parents=True)
            exported.write_bytes(b'G28\n')
            relative = summary.relative_to(item.stage)
            item.seal('failed', [relative])
            item.record_upload('local')
            item.finalize()
            final = (item.archive / relative).parent
            self.assertFalse((final / 'passed-case/screenshots/screenshot_001.png').exists())
            self.assertFalse((final / 'passed-case/reports/db_002_actual.bin').exists())
            self.assertTrue((final / 'passed-case/reports/db_002_comparison.json').is_file())
            self.assertEqual((final / 'failed-case/screenshots/screenshot_001.png').read_bytes(), b'captured image')
            self.assertEqual((final / 'failed-case/reports/db_002_actual.bin').read_bytes(), b'DB snapshot')
            self.assertEqual((item.archive / 'journals/exports/session_fixture/passed-case/output.gcode').read_bytes(), b'G28\n')

    def test_incomplete_workbench_result_keeps_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            item = Results(Path(directory).resolve(), 'regression', 'local-incomplete', 1)
            item.begin({'workbench': True})
            session = item.stage / 'journals/run/session_fixture'
            session.mkdir(parents=True)
            summary = session / 'summary.json'
            summary.write_text(json.dumps(dict(status='failed', runComplete=False, plannedCases=['case'])))
            (session / 'actual.png').write_bytes(b'incomplete evidence')
            item.seal('failed', [summary.relative_to(item.stage)])
            item.record_upload('local')
            item.finalize()
            self.assertTrue((item.archive / 'journals/run/session_fixture/actual.png').is_file())
    def test_upload_states_and_two_runs_not_attempts(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()

            def sealed(run, attempt):
                item = Results(root, 'installer', f'gh-42-{run}', attempt)
                item.begin({'app_sha': 'a' * 40})
                package = item.stage / 'package'
                package.mkdir()
                (package / 'app.dmg').write_bytes(b'content')
                item.seal('passed', ['package/app.dmg'])
                item.start_upload()
                return item

            first = sealed(1, 1)
            self.assertIsNone(first.finalize())
            first.record_upload('failed', error='fixture upload failed')
            first.finalize()
            self.assertTrue((first.archive / 'package/app.dmg').is_file())
            retry = sealed(1, 2)
            retry.record_upload('succeeded', artifact_id='123', artifact_digest='a' * 64)
            first_status = retry.finalize()
            self.assertEqual(retry.finalize(), first_status)
            self.assertFalse((retry.archive / 'package').exists())
            self.assertTrue(first.archive.is_dir())
            waiting = sealed(2, 1)
            third = sealed(3, 1)
            third.record_upload('failed', error='fixture upload failed')
            third.finalize()
            self.assertTrue(waiting.stage.is_dir())
            fourth = sealed(4, 1)
            fourth.record_upload('failed', error='fixture upload failed')
            fourth.finalize()
            self.assertFalse(first.history.exists())
            self.assertTrue(waiting.stage.is_dir())

    def test_lock_conflict_and_session_after_owner_sigkill(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            lock = root / 'machine.lock'
            lock.touch()
            ready = root / 'ready'
            code = (
                'import sys,time; from pathlib import Path; '
                'from run_ownership import mac_lease, owned_popen; from run_results import Results\n'
                'root=Path(sys.argv[1])\n'
                'with mac_lease(root / "machine.lock") as env:\n'
                '    item=Results(root, "sdk", "local-abandoned", 1); item.begin({})\n'
                '    child=owned_popen(["/bin/sleep", "90"], env=env)\n'
                '    while not (Path(env["GPLATFORM_OWNERSHIP_DIRECTORY"])/f"group-{child.pid}.json").exists(): time.sleep(.02)\n'
                '    (root / "ready").write_text(str(child.pid)); child.wait()\n'
            )
            env = dict(os.environ, PYTHONPATH=sys.path[0])
            parent = subprocess.Popen([sys.executable, '-c', code, str(root)], env=env)
            try:
                limit = time.monotonic() + 5
                while not ready.exists() and parent.poll() is None and time.monotonic() < limit:
                    time.sleep(.02)
                pid = int(ready.read_text())
                self.assertEqual(processes()[pid][0], pid)
                with self.assertRaisesRegex(RuntimeError, 'Timed out'):
                    with machine_lock(0, path=lock):
                        self.fail('Another process already owns this inode')
                parent.send_signal(signal.SIGKILL)
                parent.wait(timeout=5)
                self.assertIn(pid, processes())
                with mac_lease(lock):
                    self.assertNotIn(pid, processes())
                    next_run = Results(root, 'sdk', 'local-next', 1)
                    with next_run.lock():
                        next_run.recover_finished()
                recovered = Results(root, 'sdk', 'local-abandoned', 1)
                self.assertEqual(recovered.receipt(recovered.archive)['execution'], 'interrupted')
            finally:
                if parent.poll() is None:
                    parent.kill()
                    parent.wait(timeout=5)
                with mac_lease(lock):
                    pass


if __name__ == '__main__':
    unittest.main()
