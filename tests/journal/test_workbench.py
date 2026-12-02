"""Task ownership, saved evidence, and authenticated browser transport."""
import hashlib
import http.client
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/journal'))
from journal_workbench import JournalWorkbench, WorkbenchError
from journal_server import WorkbenchServer, connection_code, main as server_main


class ConnectionCodeTests(unittest.TestCase):
    def test_generated_codes_keep_leading_zeroes_and_six_digits(self):
        with patch('journal_server.secrets.randbelow', side_effect=[0, 42, 999999]) as random:
            self.assertEqual([connection_code() for _ in range(3)], ['000000', '000042', '999999'])
            self.assertEqual(random.call_count, 3)
            random.assert_called_with(1_000_000)

    def test_configured_code_requires_exact_ascii_digits(self):
        self.assertEqual(connection_code('012345'), '012345')
        for value in ('', '12345', '1234567', '１２３４５６', '12345a', ' 012345', 123456, True):
            with self.subTest(value=value), self.assertRaises(ValueError):
                connection_code(value)

    def test_invalid_cli_code_is_rejected_before_loading_workbench(self):
        with patch('journal_server.JournalWorkbench') as create, patch('sys.stderr', new_callable=io.StringIO):
            with self.assertRaises(SystemExit) as error:
                server_main(['--token', 'old-long-access-code', '--no-browser'])
        self.assertEqual(error.exception.code, 2)
        create.assert_not_called()

    def test_cli_passes_explicit_assets_to_workbench(self):
        with patch('journal_server.JournalWorkbench', side_effect=WorkbenchError('stop before serving')) as create, \
                patch('sys.stderr', new_callable=io.StringIO):
            with self.assertRaises(SystemExit) as error:
                server_main(['--assets', 'platform-assets', '--no-browser'])
        self.assertEqual(error.exception.code, 2)
        self.assertEqual(create.call_args.kwargs['assets'], Path('platform-assets'))


class WorkbenchTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        self.program = self.root / 'GPlatform'
        self.program.write_bytes(b'not executed')
        with patch.object(JournalWorkbench, 'load_cases'):
            self.workbench = JournalWorkbench(self.program, self.root / 'App', output_root=self.root / 'runs', parallelism=1)
        self.w = self.workbench
        self.w.repository.recordings = self.root / 'recordings'
        self.w.application_hash = hashlib.sha256(self.program.read_bytes()).hexdigest()
        self.w.cases = [dict(id=n, name=n, error=None, needsExports=False, latestStatus=None) for n in ('a', 'b')]
        self.w.case_hashes = {'a': {'journal': 'input-a'}, 'b': {'journal': 'input-b'}}

    def wait(self):
        self.w.worker.join(3)
        self.assertFalse(self.w.worker.is_alive())

    def summary(self, output, status='passed', planned=None, cases=None):
        output.mkdir(parents=True, exist_ok=True)
        data = dict(status=status, applicationPath=str(self.program), assetsRoot=str(self.w.assets),
            plannedCases=planned or ['a', 'b'], cases=cases or [], reviewRunId='test-run')
        (output / 'summary.json').write_text(json.dumps(data))
        return data

    def test_selected_batch_uses_formal_entry_and_browser_disconnection_does_not_cancel(self):
        entered, release = threading.Event(), threading.Event()
        def main(args, *, session, progress, between_cases):
            self.assertEqual(args[args.index('--cases') + 1], 'b,a')
            progress(dict(case='b', index=1, total=2, phase='begin'))
            entered.set()
            release.wait(2)
            self.assertFalse(session.cancel_event.is_set())
            output = Path(args[args.index('--output') + 1])
            self.summary(output, cases=[dict(id='b', status='passed'), dict(id='a', status='passed')])
            return 0
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['b', 'a']))
            self.assertTrue(entered.wait(2))
            self.assertEqual(self.w.state()['task']['caseIndex'], 1)
            with self.assertRaises(WorkbenchError):
                self.w.run(dict(cases=['a']))
            with self.assertRaises(WorkbenchError):
                self.w.configure(dict(exports=''))
            release.set()
            self.wait()
        state = self.w.state()
        self.assertEqual(state['task']['state'], 'completed')
        self.assertEqual([r['id'] for r in state['task']['rows']], ['b', 'a'])

    def test_complete_default_order_is_marked_all_without_changing_explicit_order(self):
        seen=[]
        def main(args,**kwargs):
            seen.append(args[args.index('--cases')+1])
            self.summary(Path(args[args.index('--output')+1]))
            return 0
        with patch('journal_workbench.run_acceptance.main',side_effect=main):
            self.w.run(dict(cases=['a','b']));self.wait()
            self.w.run(dict(cases=['b','a']));self.wait()
            self.w.run(dict(cases=['a']));self.wait()
        self.assertEqual(seen,['all','b,a','a'])

    def test_explicit_assets_are_used_for_discovery_execution_and_report(self):
        assets = self.root / 'windows-assets'
        scenario = assets / 'scenarios/a'
        (scenario / 'events').mkdir(parents=True)
        (assets / 'catalog.json').write_text('{}')
        (scenario / 'metadata.json').write_text(json.dumps(dict(name='Windows A', acceptanceTarget='platform fixture')))
        (scenario / 'events/Journal.json').write_text('{"formatVersion":2,"entries":[]}')
        case = dict(metadata=dict(verification=dict(requiredMethods=['db'])), verificationPlan=dict(checks=[]), hashes={})
        with patch('journal_workbench.run_acceptance.load_case', return_value=case) as load:
            self.w = JournalWorkbench(self.program, self.root / 'App', assets=assets,
                                      output_root=self.root / 'runs', parallelism=1)
        load.assert_called_once()
        self.assertEqual(load.call_args.args[:2], (assets, 'a'))
        self.assertEqual(self.w.repository.scenarios, assets / 'scenarios')
        self.assertEqual(self.w.state()['config']['assetsRoot'], str(assets))
        observed = []
        def main(args, **kwargs):
            observed.extend(args)
            self.summary(Path(args[args.index('--output') + 1]), planned=['a'], cases=[dict(id='a', status='passed')])
            return 0
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a']))
            self.wait()
        self.assertEqual(observed[observed.index('--assets') + 1], str(assets))
        summary = json.loads(next((self.root / 'runs').glob('*/summary.json')).read_text())
        self.assertEqual(summary['assetsRoot'], str(assets))

    def test_assets_default_stays_in_app_and_explicit_invalid_directory_fails(self):
        self.assertEqual(self.w.assets, self.root / 'App/tests/TestAssets')
        for assets in (self.root / 'missing', self.root):
            with self.subTest(assets=assets), self.assertRaises(WorkbenchError):
                JournalWorkbench(self.program, self.root / 'App', assets=assets)

    def test_pause_refreshes_background_comparisons_and_cancel_wakes_boundary(self):
        refreshed = threading.Event()
        def main(args, *, session, progress, between_cases):
            between_cases(refreshed.set)
            self.assertTrue(session.cancel_event.is_set())
            self.summary(Path(args[args.index('--output') + 1]), status='not_verified')
            return 2
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a', 'b'], pauseAfterEach=True))
            self.assertTrue(refreshed.wait(2))
            self.assertEqual(self.w.state()['task']['state'], 'paused')
            self.w.cancel()
            self.wait()
        self.assertEqual(self.w.task['state'], 'cancelled')
        self.assertTrue(all(row['status'] != 'passed' for row in self.w.state()['task']['rows']))

    def test_server_default_three_is_exposed_and_used_without_browser_override(self):
        self.w.parallelism = 3
        observed = []
        def main(args, *, session, session_factory, **kwargs):
            observed.extend(args)
            self.summary(Path(args[args.index('--output') + 1]), planned=['a'], cases=[dict(id='a', status='passed')])
            return 0
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a']))
            self.wait()
        self.assertEqual(self.w.state()['config']['parallelism'], 3)
        self.assertEqual(observed[observed.index('--jobs') + 1], '3')
        self.assertIn('--recheck-failed-serial', observed)
        self.assertEqual(self.w.task['parallelism'], 3)

    def test_parallel_batch_tracks_both_sessions_and_shares_cancellation(self):
        entered, release = threading.Event(), threading.Event()
        instances = []
        def main(args, *, session, session_factory, progress, between_cases, pause_requested):
            self.assertEqual(args[args.index('--jobs') + 1], '2')
            for index, name in enumerate(('a', 'b'), 1):
                progress(dict(case=name, index=index, total=2, phase='begin'))
                instance = session_factory(name)
                instance.progress(index, 5, dict(kind='input.mouse'))
                instances.append(instance)
            entered.set()
            release.wait(2)
            self.assertTrue(all(s.cancel_event.is_set() for s in instances))
            self.summary(Path(args[args.index('--output') + 1]), status='failed')
            return 1
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a', 'b'], parallelism=2))
            self.assertTrue(entered.wait(2))
            rows = self.w.state()['task']['rows']
            self.assertEqual([r['status'] for r in rows], ['running', 'running'])
            self.assertEqual([r['step'] for r in rows], [1, 2])
            self.assertIsNot(instances[0], instances[1])
            self.w.cancel()
            release.set()
            self.wait()
        self.assertEqual(self.w.state()['task']['state'], 'cancelled')

    def test_parallelism_validation_does_not_start_invalid_tasks(self):
        for value in (0, -1, True, '2'):
            with self.subTest(value=value), self.assertRaises(WorkbenchError):
                self.w.run(dict(cases=['a'], parallelism=value))
        with self.assertRaises(WorkbenchError):
            self.w.run(dict(cases=['a'], parallelism=2, pauseAfterEach=True))
        self.assertIsNone(self.w.worker)

    def test_default_exports_use_host_temp_and_isolate_repeated_single_case_runs(self):
        self.w.cases[0]['needsExports'] = True
        host_temp = self.root / 'host-system-temp'
        host_temp.mkdir()
        destinations = []
        def main(args, **kwargs):
            directory = Path(args[args.index('--exports') + 1])
            self.assertEqual(directory.parent, host_temp)
            self.assertTrue(directory.is_dir())
            self.assertFalse((directory / 'same-name.gcode').exists())
            (directory / 'same-name.gcode').write_text(str(len(destinations)))
            destinations.append(directory)
            self.summary(Path(args[args.index('--output') + 1]), planned=['a'])
            return 0
        with patch('journal_workbench.tempfile.gettempdir', return_value=str(host_temp)), \
                patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.assertEqual(self.w.state()['config']['defaultExports'], str(host_temp))
            for _ in range(2):
                self.w.run(dict(cases=['a']))
                self.wait()
                self.assertEqual(self.w.task['state'], 'completed', self.w.task.get('error'))
        self.assertNotEqual(destinations[0], destinations[1])
        self.assertEqual((destinations[0] / 'same-name.gcode').read_text(), '0')
        self.assertTrue(any(str(destinations[1]) in line for line in self.w.task['logs']))

    def test_explicit_export_directory_overrides_default(self):
        self.w.cases[0]['needsExports'] = True
        custom = self.root / 'custom-exports'
        custom.mkdir()
        self.w.configure(dict(exports=str(custom)))
        def main(args, **kwargs):
            self.assertEqual(args[args.index('--exports') + 1], str(custom))
            self.summary(Path(args[args.index('--output') + 1]))
            return 0
        with patch('journal_workbench.tempfile.mkdtemp') as create, \
                patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a']))
            self.wait()
            create.assert_not_called()
        self.assertEqual(self.w.task['state'], 'completed', self.w.task.get('error'))

    def test_clearing_export_override_restores_automatic_default(self):
        self.w.configure(dict(exports=str(self.root)))
        self.w.configure(dict(exports=''))
        self.assertEqual(self.w.state()['config']['exports'], '')
        self.assertEqual(self.w.state()['config']['defaultExports'], tempfile.gettempdir())
        with self.assertRaisesRegex(WorkbenchError, '导出目录不存在'):
            self.w.configure(dict(exports=str(self.root / 'missing')))

    def test_non_export_scene_does_not_allocate_temp_directory(self):
        def main(args, **kwargs):
            self.assertNotIn('--exports', args)
            self.summary(Path(args[args.index('--output') + 1]))
            return 0
        with patch('journal_workbench.tempfile.mkdtemp') as create, \
                patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a']))
            self.wait()
            create.assert_not_called()
        self.assertEqual(self.w.task['state'], 'completed', self.w.task.get('error'))

    def test_unwritable_system_temp_fails_without_starting_replay(self):
        self.w.cases[0]['needsExports'] = True
        with patch('journal_workbench.tempfile.mkdtemp', side_effect=PermissionError('temp is read-only')), \
                patch('journal_workbench.run_acceptance.main') as replay:
            self.w.run(dict(cases=['a']))
            self.wait()
            replay.assert_not_called()
        self.assertEqual(self.w.task['state'], 'failed')
        self.assertIn('temp is read-only', self.w.task['error'])

    def test_resume_keeps_same_batch_and_boundary_only_pauses_when_requested(self):
        paused, done = threading.Event(), threading.Event()
        def main(args, *, session, progress, between_cases):
            between_cases(paused.set)
            done.set()
            self.summary(Path(args[args.index('--output') + 1]))
            return 0
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a', 'b'], pauseAfterEach=True))
            self.assertTrue(paused.wait(2))
            identifier = self.w.task['id']
            self.w.resume()
            self.wait()
        self.assertTrue(done.is_set())
        self.assertEqual(self.w.task['id'], identifier)

    def test_recording_and_unsaved_checkpoint_session_block_batch_and_shutdown(self):
        self.w.runner = SimpleNamespace(recording=True, has_pending_save=False,
            session_path=self.root / 'active')
        with self.assertRaises(WorkbenchError):
            self.w.run(dict(cases=['a']))
        with self.assertRaises(WorkbenchError):
            self.w.close()
        self.assertTrue(self.w.runner.recording)

    def test_pending_local_save_can_be_retried_after_connection_loss(self):
        called = threading.Event()
        def save(metadata):
            called.set()
            self.w.runner.has_pending_save = False
            return self.root / 'Journal.json'
        self.w.runner = SimpleNamespace(recording=False, has_pending_save=True,
            session_path=self.root / 'active', stop_recording=save)
        self.w.record_stop({})
        self.wait()
        self.assertTrue(called.is_set())
        self.assertEqual(self.w.task['state'], 'completed')

    def test_record_operations_reuse_runner_and_keep_candidate_state(self):
        class Runner:
            recording = False
            has_pending_save = False
            session_path = self.root / 'session_1'
            def start_recording(s):
                s.recording = True
                return s.session_path
            def record_screenshot(s, label):
                return dict(atMs=123, sequence=1)
            def stop_recording(s, metadata):
                s.recording = False
                return s.session_path / 'events/Journal.json'
        self.w.client = SimpleNamespace(client=True)
        self.w.runner = Runner()
        self.w.record_start(dict(name='name'))
        self.wait()
        self.w.record_checkpoint(dict(kind='screenshot', label='image'))
        self.wait()
        self.assertEqual(self.w.state()['recording']['checkpoints'][0]['atMs'], 123)
        self.w.record_stop({})
        self.wait()
        self.assertFalse(self.w.state()['recording']['active'])
        self.assertEqual(self.w.task['kind'], 'record-stop')

    def test_evidence_cannot_escape_registered_run_even_via_symlink(self):
        output = self.root / 'run'
        output.mkdir()
        private = self.root / 'private'
        private.mkdir()
        secret = private / 'private.txt'
        secret.write_text('private')
        escape = output / 'escape'
        try:
            escape.symlink_to(private, target_is_directory=True)
        except OSError as error:
            if os.name != 'nt' or getattr(error, 'winerror', None) != 1314:
                raise
            # Directory junctions exercise the same real path escape on Windows
            # without requiring the symbolic-link privilege.
            subprocess.run(['cmd', '/c', 'mklink', '/J', str(escape), str(private)],
                           check=True, capture_output=True)
        identifier = self.w._register_run(output)
        for path in ('../private/private.txt', str(secret), 'escape/private.txt',
                     '..\\private\\private.txt'):
            with self.assertRaises((WorkbenchError, FileNotFoundError)):
                self.w.artifact(identifier, path)
        with self.assertRaises(FileNotFoundError):
            self.w.artifact('unregistered', 'private.txt')

    def test_result_uses_saved_status_includes_not_run_and_keeps_review_separate(self):
        output = self.root / 'run'
        data = self.summary(output, status='failed', cases=[dict(id='a', status='failed')])
        manifest = dict(schemaVersion=1, scope='batch-screenshot-review', runId='test-run',
            status='passed', cases=data['cases'], checkpoints=[dict(id='image-1', case='a', index=1,
            kind='verify.screenshot', automaticStatus='failed', comparisonStatus='different',
            reviewStatus='not_applicable', actual='image.png')])
        (output / 'screenshot_review.json').write_text(json.dumps(manifest))
        (output / 'image.png').write_bytes(b'image')
        identifier = self.w._register_run(output)
        result = self.w.result(identifier)
        self.assertEqual(result['status'], 'failed')
        self.assertEqual(result['cases'][1]['status'], 'not_run')
        self.assertIn('/api/artifact?', result['checkpoints'][0]['actualURL'])
        self.assertFalse(result['checkpoints'][0]['canReview'])
        self.assertEqual(json.loads((output / 'summary.json').read_text()), data)

    def test_recheck_result_exposes_all_db_attempts_and_latest_actual_result(self):
        output = self.w.repository.playbacks / 'session_recheck'
        attempts = [dict(stage='initial', status='failed', result='a/case_result.json'),
                    dict(stage='serial-recheck', status='failed', result='serial-recheck/a/case_result.json'),
                    dict(stage='serial-recheck-2', status='passed', result='serial-recheck-2/a/case_result.json')]
        case = dict(id='a', status='passed', outcome='passed_after_recheck', attempts=attempts, result=attempts[-1]['result'])
        data = self.summary(output, planned=['a'], cases=[case])
        (output / 'screenshot_review.json').write_text(json.dumps(dict(schemaVersion=1,
            scope='batch-screenshot-review', runId='test-run', status='passed', cases=[case], checkpoints=[])))
        for attempt in attempts:
            directory = (output / attempt['result']).parent
            directory.mkdir(parents=True)
            (directory / 'case_result.json').write_text(json.dumps(dict(status=attempt['status'],
                provenance=dict(applicationSha256=self.w.application_hash, inputs=self.w.case_hashes['a']))))
            (directory / 'execution_result.json').write_text(json.dumps(dict(results=[dict(index=2,
                kind='verify.db', status=attempt['status'], evidence=['raw.json'])])))
            (directory / 'raw.json').write_text(json.dumps(dict(status=attempt['status'])))
        result = self.w.result(self.w._register_run(output))
        self.assertEqual([p['automaticStatus'] for p in result['checkpoints']], ['failed', 'failed', 'passed'])
        self.assertEqual(len({checkpoint['id'] for checkpoint in result['checkpoints']}), 3)
        self.assertIn('serial-recheck', result['checkpoints'][1]['evidence'][0]['url'])
        self.assertIn('serial-recheck-2', result['checkpoints'][2]['evidence'][0]['url'])
        self.assertIn('串行复测第 2 轮', result['checkpoints'][2]['label'])
        self.assertEqual(self.w.state()['cases'][0]['latestStatus'], 'passed')
        self.assertEqual(self.w.state()['cases'][0]['latestOutcome'], 'passed_after_recheck')

    def test_latest_case_result_rejects_changed_binary_or_inputs(self):
        output = self.w.repository.playbacks / 'session_1'
        self.summary(output, cases=[dict(id='a', status='passed')])
        (output / 'a').mkdir()
        case = dict(status='passed', provenance=dict(applicationSha256='other', inputs=self.w.case_hashes['a']))
        case_file = output / 'a/case_result.json'
        case_file.write_text(json.dumps(case))
        self.assertIsNone(self.w.state()['cases'][0]['latestStatus'])
        case['provenance']['applicationSha256'] = self.w.application_hash
        case_file.write_text(json.dumps(case))
        self.assertEqual(self.w.state()['cases'][0]['latestStatus'], 'passed')
        case['provenance']['inputs'] = {'journal': 'changed'}
        case_file.write_text(json.dumps(case))
        self.assertIsNone(self.w.state()['cases'][0]['latestStatus'])

    def test_latest_cleanup_failure_overrides_pass_and_recheck_labels(self):
        for outcome in ('passed', 'passed_after_recheck'):
            with self.subTest(outcome=outcome):
                output = self.w.repository.playbacks / ('session_' + outcome)
                summary = self.summary(output, planned=['a'], cases=[dict(id='a', status='passed', outcome=outcome)])
                summary['cleanupError'] = 'Another owned process did not exit'
                (output / 'summary.json').write_text(json.dumps(summary))
                (output / 'a').mkdir()
                (output / 'a/case_result.json').write_text(json.dumps(dict(status='passed', provenance=dict(
                    applicationSha256=self.w.application_hash, inputs=self.w.case_hashes['a']))))
                case = self.w.state()['cases'][0]
                self.assertEqual(case['latestStatus'], 'failed')
                self.assertEqual(case['latestOutcome'], 'failed')
                self.assertEqual(case['latestError'], summary['cleanupError'])

    def test_active_batch_keeps_upcoming_cases_waiting_in_result_view(self):
        output = self.root / 'run'
        data = self.summary(output, status='not_verified', cases=[dict(id='a', status='passed')])
        (output / 'screenshot_review.json').write_text(json.dumps(dict(schemaVersion=1,
            scope='batch-screenshot-review', runId='test-run', status='not_verified',
            cases=data['cases'], checkpoints=[])))
        identifier = self.w._register_run(output)
        self.w.task.update(state='paused', resultId=identifier, plannedCases=['a', 'b'])
        self.assertEqual(self.w.result(identifier)['cases'][1]['status'], 'waiting')
        self.w.task['state'] = 'cancelled'
        self.assertEqual(self.w.result(identifier)['cases'][1]['status'], 'not_run')

    def test_explicit_saved_result_can_be_opened_without_moving_or_rewriting_it(self):
        output = self.root / 'outside-default-output'
        data = self.summary(output, status='failed', cases=[dict(id='a', status='failed')])
        (output / 'screenshot_review.json').write_text(json.dumps(dict(schemaVersion=1,
            scope='batch-screenshot-review', runId='test-run', status='failed',
            cases=data['cases'], checkpoints=[])))
        before = (output / 'summary.json').read_bytes()
        identifier = self.w.open_result(dict(path=str(output)))['id']
        self.assertEqual(self.w.result(identifier)['status'], 'failed')
        self.assertEqual((output / 'summary.json').read_bytes(), before)
        self.assertEqual(self.w._history()[0]['id'], identifier)
        with self.assertRaises((WorkbenchError, FileNotFoundError)):
            self.w.open_result(dict(path=str(self.root)))


class TransportTests(unittest.TestCase):
    def setUp(self):
        WorkbenchTests.setUp(self)
        self.server = WorkbenchServer(('127.0.0.1', 0), self.w, '012345')
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)

    def request(self, method, path, data=None, *, auth=False, headers=None):
        connection = http.client.HTTPConnection(*self.server.server_address, timeout=3)
        values = {'Content-Type': 'application/json'}
        if auth:
            values['Authorization'] = 'Bearer ' + self.server.session_token
        values.update(headers or {})
        connection.request(method, path, json.dumps(data) if data is not None else None, values)
        response = connection.getresponse()
        result = response.status, dict(response.headers), response.read()
        connection.close()
        return result

    @unittest.skipIf(os.name == 'nt', 'Mac owned Journal archive')
    def test_archived_result_image_and_export_survive_fresh_workbench(self):
        from journal_archive import JournalArchive
        lock = self.root / 'machine.lock'
        lock.touch()
        archive = JournalArchive(self.root / 'archive', lock)
        self.w.archive = archive
        item, identifier, output = archive.allocate()
        item.begin({'workbench': True})
        data = WorkbenchTests.summary(self, output, status='failed', planned=['a'],
                                       cases=[dict(id='a', status='failed')])
        (output / 'screenshot_review.json').write_text(json.dumps(dict(schemaVersion=1,
            scope='batch-screenshot-review', runId='test-run', status='failed', cases=data['cases'],
            checkpoints=[dict(id='image', case='a', index=1, kind='verify.screenshot',
            automaticStatus='failed', comparisonStatus='different', actual='actual.png')])))
        (output / 'actual.png').write_bytes(b'fixture image')
        exports = archive.exports(identifier)
        exports.mkdir(parents=True)
        (exports / 'result.gcode').write_text('G28\n')
        url = '/api/result?id=' + identifier
        self.assertEqual(self.request('GET', url, auth=True)[0], 200)
        item.seal('failed', [(output / 'summary.json').relative_to(item.stage)])
        item.record_upload('local')
        item.finalize()
        self.assertFalse(output.exists())
        with patch.object(JournalWorkbench, 'load_cases'):
            self.server.workbench = JournalWorkbench(self.program, self.root / 'App', archive=archive)
        code, _, body = self.request('GET', '/api/state', auth=True)
        self.assertEqual(code, 200)
        self.assertEqual(json.loads(body)['history'][0]['id'], identifier)
        code, _, body = self.request('GET', url, auth=True)
        self.assertEqual(code, 200)
        result = json.loads(body)
        self.assertEqual(result['status'], 'failed')
        self.assertEqual(self.request('GET', result['checkpoints'][0]['actualURL'], auth=True)[2], b'fixture image')
        self.assertEqual(self.request('GET', result['exports'][0]['url'], auth=True)[2], b'G28\n')
        self.assertFalse(archive.reviewable(item))
        for _ in range(2):
            later, _, _ = archive.allocate()
            later.begin({'workbench': True})
            later.seal('failed', [])
            later.record_upload('local')
            later.finalize()
        code, _, body = self.request('GET', url, auth=True)
        self.assertEqual(code, 404)
        self.assertIn('已过期', json.loads(body)['error'])

    @unittest.skipIf(os.name == 'nt', 'Mac workspace recording lease')
    def test_failed_record_start_releases_only_after_same_app_confirms_idle(self):
        from journal_archive import JournalArchive, process_identity
        from run_ownership import mac_lease
        lock = self.root / 'machine.lock'
        lock.touch()
        archive = JournalArchive(self.root / 'archive', lock)
        app = process_identity()
        with patch('journal_archive.listener_identity', return_value=app):
            with self.assertRaisesRegex(RuntimeError, 'failed before recording'):
                with archive.recording(9999, self.root, lambda: True):
                    raise RuntimeError('failed before recording')
            with mac_lease(lock):
                pass
            with self.assertRaisesRegex(RuntimeError, 'unknown outcome'):
                with archive.recording(9999, self.root, lambda: False):
                    raise RuntimeError('unknown outcome')
            with self.assertRaisesRegex(RuntimeError, 'unfinished Journal recording'):
                with mac_lease(lock):
                    self.fail('Uncertain recorder must preserve the desktop reservation')

    def test_login_cookie_and_cross_origin_commands(self):
        self.assertEqual(self.request('GET', '/api/state')[0], 401)
        self.assertEqual(self.request('POST', '/api/login', dict(token='错误'))[0], 401)
        code, headers, body = self.request('POST', '/api/login', dict(token='012345'))
        self.assertEqual(code, 200)
        self.assertIn('HttpOnly', headers['Set-Cookie'])
        self.assertEqual(self.request('GET', '/api/state', headers={'Cookie': headers['Set-Cookie']})[0], 200)
        self.assertEqual(self.request('POST', '/api/config', dict(commandId='one'), auth=True,
            headers={'Origin': 'http://unrelated.example'})[0], 403)

    def test_record_export_preserves_json_and_requires_login(self):
        session = self.w.repository.recordings / 'session_export'
        journal = session / 'events/Journal.json'
        journal.parent.mkdir(parents=True)
        source = b'{"formatVersion":2,"entries":[{"atMs":0,"kind":"verify.screenshot",' \
                 b'"payload":{"baseline":"../screenshots/baseline.png","tolerance":1}}]}\n'
        journal.write_bytes(source)
        (session / 'metadata.json').write_text('{"name":"回放 样本"}', encoding='utf-8')
        endpoint = '/api/record/export?id=' + self.w.identity(session)
        self.assertEqual(self.request('GET', endpoint)[0], 401)
        code, headers, body = self.request('GET', endpoint, auth=True)
        self.assertEqual(code, 200)
        self.assertIn("filename*=UTF-8''%E5%9B%9E%E6%94%BE%20%E6%A0%B7%E6%9C%AC.gpjournal",
                      headers['Content-Disposition'])
        self.assertEqual(body, source)
        self.assertEqual(journal.read_bytes(), source)

    def test_short_code_cannot_authorize_api_without_login_and_cookie_survives_reload(self):
        self.assertEqual(self.request('GET', '/api/state', headers={'Authorization': 'Bearer 012345'})[0], 401)
        code, headers, _ = self.request('POST', '/api/login', dict(token='012345'))
        self.assertEqual(code, 200)
        cookie = headers['Set-Cookie']
        self.assertIn('HttpOnly', cookie)
        self.assertIn('SameSite=Strict', cookie)
        self.assertNotIn('012345', cookie)
        self.assertGreater(len(self.server.session_token), 30)
        for _ in range(2):
            self.assertEqual(self.request('GET', '/api/state', headers={'Cookie': cookie})[0], 200)

    def test_fifth_wrong_code_blocks_login_for_sixty_seconds_without_invalidating_session(self):
        _, headers, _ = self.request('POST', '/api/login', dict(token='012345'))
        cookie = headers['Set-Cookie']
        with patch('journal_server.time.monotonic', return_value=100) as clock:
            for _ in range(4):
                self.assertEqual(self.request('POST', '/api/login', dict(token='999999'))[0], 401)
            code, headers, _ = self.request('POST', '/api/login', dict(token='999999'))
            self.assertEqual(code, 429)
            self.assertEqual(headers['Retry-After'], '60')
            clock.return_value = 101
            code, headers, _ = self.request('POST', '/api/login', dict(token='012345'),
                headers={'X-Forwarded-For': '192.0.2.1'})
            self.assertEqual(code, 429)
            self.assertEqual(headers['Retry-After'], '59')
            self.assertEqual(self.request('GET', '/api/state', headers={'Cookie': cookie})[0], 200)
            self.assertEqual(self.server.login('012345', '192.0.2.1'), (True, 0))
            clock.return_value = 160
            self.assertEqual(self.request('POST', '/api/login', dict(token='012345'))[0], 200)

    def test_successful_login_resets_consecutive_failures(self):
        for _ in range(2):
            for _ in range(4):
                self.assertEqual(self.request('POST', '/api/login', dict(token='999999'))[0], 401)
            self.assertEqual(self.request('POST', '/api/login', dict(token='012345'))[0], 200)

    def test_duplicate_commands_are_not_executed_twice_and_mismatch_rejected(self):
        body = dict(commandId='same', application=str(self.program))
        with patch.object(self.w, 'configure') as configure:
            self.assertEqual(self.request('POST', '/api/config', body, auth=True)[0], 202)
            self.assertEqual(self.request('POST', '/api/config', body, auth=True)[0], 202)
            configure.assert_called_once()
            body['exports'] = 'different'
            self.assertEqual(self.request('POST', '/api/config', body, auth=True)[0], 409)

    def test_static_paths_and_artifact_registration(self):
        self.assertEqual(self.request('GET', '/../../requirements.txt')[0], 404)
        self.assertEqual(self.request('GET', '/api/artifact?run=bad&path=private.txt', auth=True)[0], 404)
        self.assertEqual(self.request('POST', '/api/config', {}, auth=True)[0], 400)


if __name__ == '__main__':
    unittest.main()
