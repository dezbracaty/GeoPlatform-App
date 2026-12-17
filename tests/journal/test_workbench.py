"""Task ownership, saved evidence, and local browser transport."""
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
from unittest.mock import MagicMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/journal'))
from journal_workbench import JournalWorkbench, WorkbenchError
from journal_server import WorkbenchServer, main as server_main, run_regression


class ServerEntryTests(unittest.TestCase):
    def test_optional_mac_regression_selection_keeps_default_and_windows_full(self):
        for platform, selected, expected in [('darwin', '', None), ('darwin', 'model_color_paint', ['model_color_paint']),
                                              ('win32', 'model_color_paint', None)]:
            with self.subTest(platform=platform, selected=selected):
                workbench = MagicMock()
                workbench.worker.is_alive.return_value = False
                workbench.task = dict(state='completed', output='fixture', summary=dict(status='passed', runComplete=True, plannedCaseCount=1))
                with patch('journal_server.sys.platform', platform), \
                        patch.dict(os.environ, {'GPLATFORM_REGRESSION_CASES': selected}, clear=True), \
                        patch('sys.stdout', new_callable=io.StringIO):
                    self.assertEqual(run_regression(workbench), 0)
                request = {'compactEvidence': True}
                if expected:
                    request['cases'] = expected
                workbench.run.assert_called_once_with(request, full_regression=expected is None)
                workbench.close.assert_called_once_with()

    def test_cli_passes_explicit_assets_and_ignores_legacy_token(self):
        with patch('journal_server.JournalWorkbench', side_effect=WorkbenchError('stop before serving')) as create, \
                patch('sys.stderr', new_callable=io.StringIO):
            with self.assertRaises(SystemExit) as error:
                server_main(['--assets', 'platform-assets', '--token', 'old-long-access-code', '--no-browser'])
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
        self.w.cases = [dict(id=n, name=n, error=None, needsExports=False, latestStatus=None) for n in ('a', 'b', 'c')]
        self.w.case_hashes = {name: {'journal': 'input-' + name} for name in ('a', 'b', 'c')}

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
        self.w.configure(dict(freshReplayConfig=False))
        entered, release = threading.Event(), threading.Event()
        def main(args, *, session, progress, between_cases, compact_evidence, **kwargs):
            self.assertTrue(compact_evidence)
            self.assertEqual(args[args.index('--cases') + 1], 'b,a')
            progress(dict(case='b', index=1, total=2, phase='begin'))
            entered.set()
            release.wait(2)
            self.assertFalse(session.cancel_event.is_set())
            output = Path(args[args.index('--output') + 1])
            self.summary(output, cases=[dict(id='b', status='passed'), dict(id='a', status='passed')])
            return 0
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['b', 'a'], compactEvidence=True))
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

    def test_complete_batch_uses_the_cmake_entry(self):
        servers = []

        def create_server(*args):
            server = WorkbenchServer(*args)
            servers.append(server)
            return server

        def main(args, *, compact_evidence, **kwargs):
            self.assertTrue(compact_evidence)
            self.assertEqual(args[args.index('--cases') + 1], 'all')
            conn = http.client.HTTPConnection(*servers[0].server_address, timeout=3)
            try:
                conn.request('GET', '/api/state')
                response = conn.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(json.load(response)['task']['plannedCases'], ['a', 'b', 'c'])
            finally:
                conn.close()
            self.summary(Path(args[args.index('--output') + 1]), status='failed', planned=['a', 'b', 'c'])
            return 1
        with patch('journal_workbench.run_acceptance.main', side_effect=main), \
                patch('journal_server.JournalWorkbench', return_value=self.w), \
                patch('journal_server.WorkbenchServer', side_effect=create_server), \
                patch('sys.stdout', new_callable=io.StringIO) as console:
            if sys.platform == 'win32':
                with self.assertRaisesRegex(WorkbenchError, 'cmake --workflow --preset regression'):
                    self.w.run(dict(cases=['b', 'a', 'c']))
            self.assertEqual(server_main(['--regression', '--port', '0', '--token', '012345']), 1)
            self.assertIn('Journal report:', console.getvalue())
            self.assertNotIn('Connection code:', console.getvalue())
        self.assertEqual(servers[0].fileno(), -1)
        self.assertEqual(self.w.task['plannedCases'], ['a', 'b', 'c'])
        self.assertEqual(self.w.task['state'], 'failed')
        self.assertEqual(self.w.task['summary']['status'], 'failed')

    def test_explicit_assets_are_used_for_discovery_execution_and_report(self):
        assets = self.root / 'windows-assets'
        scenario = assets / 'scenarios/a'
        (scenario / 'events').mkdir(parents=True)
        (assets / 'catalog.json').write_text('{}')
        (scenario / 'metadata.json').write_text(json.dumps(dict(name='Windows A', acceptanceTarget='platform fixture')))
        (scenario / 'events/Journal.gpjournal').write_text('{"entries":[]}')
        case = dict(metadata=dict(verification=dict(requiredMethods=['db'])), verificationPlan=dict(checks=[]), hashes={})
        with patch('journal_workbench.run_acceptance.load_case', return_value=case) as load:
            self.w = JournalWorkbench(self.program, self.root / 'App', assets=assets,
                                      output_root=self.root / 'runs', parallelism=1)
        load.assert_called_once()
        self.assertEqual(load.call_args.args[:2], (assets, 'a'))
        self.assertEqual(self.w.repository.scenarios, assets / 'scenarios')
        self.assertEqual(self.w.state()['config']['assetsRoot'], str(assets))
        observed = []
        def main(args, *, prepared_cases, **kwargs):
            self.assertIs(prepared_cases['a'], case)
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
        with self.assertRaises(WorkbenchError):
            JournalWorkbench(self.program, self.root / 'App', assets=self.root / 'missing')
        models_only = JournalWorkbench(self.program, self.root / 'App', assets=self.root,
                                       output_root=self.root / 'runs')
        self.addCleanup(models_only.close)
        self.assertEqual(models_only.cases, [])
        with self.assertRaises(WorkbenchError):
            models_only.run({}, full_regression=True)

    def test_pause_refreshes_background_comparisons_and_cancel_wakes_boundary(self):
        refreshed = threading.Event()
        def main(args, *, session, progress, between_cases, **kwargs):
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
        self.w.cases.append(dict(id='d', name='d', error=None, needsExports=False, latestStatus=None))
        def main(args, *, session, session_factory, progress, between_cases, pause_requested, **kwargs):
            self.assertEqual(args[args.index('--jobs') + 1], '2')
            for index, name in enumerate(('a', 'b'), 1):
                progress(dict(case=name, index=index, total=2, phase='begin'))
                instance = session_factory(name)
                instance.progress(index, 5, dict(kind='input.mouse'))
                instances.append(instance)
            instances[0].progress(3, 5, dict(kind='input.mouse'))
            entered.set()
            release.wait(2)
            self.assertTrue(all(s.cancel_event.is_set() for s in instances))
            self.summary(Path(args[args.index('--output') + 1]), status='failed')
            return 1
        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a', 'b', 'c'], parallelism=2))
            self.assertTrue(entered.wait(2))
            task = self.w.state()['task']
            self.assertEqual(task['case'], 'b')
            self.assertEqual(task['plannedCases'], ['a', 'b', 'c'])
            for rows in (task['rows'], self.w.result(task['resultId'])['cases']):
                self.assertEqual([r['status'] for r in rows], ['running', 'running', 'waiting'])
                self.assertEqual([r['active'] for r in rows], [True, True, False])
                self.assertEqual([r.get('step', 0) for r in rows], [3, 2, 0])
            self.assertIsNot(instances[0], instances[1])
            self.w.cancel()
            release.set()
            self.wait()
        self.assertEqual(self.w.state()['task']['state'], 'cancelled')

    def test_serial_recheck_exposes_progress_and_keeps_previous_verdict_until_end(self):
        entered, release = threading.Event(), threading.Event()

        def main(args, *, session, progress, **kwargs):
            output = Path(args[args.index('--output') + 1])
            self.summary(output, status='failed', planned=['a', 'b'], cases=[dict(id='a', status='failed')])
            progress(dict(case='a', index=1, total=2, phase='begin', stage='serial-recheck'))
            session.progress(4, 9, dict(kind='input.mouse'))
            entered.set()
            release.wait(2)
            self.summary(output, status='passed', planned=['a', 'b'], cases=[dict(id='a', status='passed')])
            return 0

        with patch('journal_workbench.run_acceptance.main', side_effect=main):
            self.w.run(dict(cases=['a', 'b'], parallelism=1))
            self.assertTrue(entered.wait(2))
            task = self.w.state()['task']
            for rows in (task['rows'], self.w.result(task['resultId'])['cases']):
                row = rows[0]
                self.assertEqual((row['status'], row['active'], row['stage'], row['step'], row['totalSteps']),
                                 ('failed', True, 'serial-recheck', 4, 9))
            release.set()
            self.wait()
        self.assertFalse(self.w.state()['task']['rows'][0]['active'])
        self.assertEqual(self.w.state()['task']['rows'][0]['status'], 'passed')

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
        def main(args, *, session, progress, between_cases, **kwargs):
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
            return self.root / 'Journal.gpjournal'
        self.w.runner = SimpleNamespace(recording=False, has_pending_save=True,
            session_path=self.root / 'active', stop_recording=save)
        self.w.record_stop({})
        self.wait()
        self.assertTrue(called.is_set())
        self.assertEqual(self.w.task['state'], 'completed')

    def test_record_operations_use_owned_process_and_keep_candidate_state(self):
        class Runner:
            recording = False
            has_pending_save = False
            session_path = self.root / 'session_1'
            def start_recording(s, *, recordings):
                self.assertEqual(recordings, self.w.repository.recordings)
                s.recording = True
                return s.session_path
            def record_screenshot(s, label):
                return dict(atMs=123, sequence=1)
            def stop_recording(s, metadata):
                s.recording = False
                return s.session_path / 'events/Journal.gpjournal'
        self.w.application = str(Path(sys.executable))
        client = MagicMock()
        client.process_id.return_value = 42
        process = MagicMock(pid=42)
        process.poll.return_value = None
        with (patch('journal_workbench.managed_output_root', return_value=self.root),
              patch('journal_workbench.subprocess.Popen', return_value=process) as launch,
              patch('journal_workbench._terminate_owned_application') as terminate,
              patch('journal_workbench.connect_owned_application') as connect,
              patch('journal_workbench._identify_owned_macos_application'),
              patch('journal_workbench.JournalSystem', return_value=client),
              patch('journal_workbench.JournalRunner', return_value=Runner())):
            self.w.record_start(dict(name='name'))
            self.wait()
            self.assertEqual(launch.call_args.args[0][:2], [self.w.application, '--ghost-port'])
            self.assertEqual(len(launch.call_args.args[0]), 3)
            config = Path(launch.call_args.kwargs['env']['GPLATFORM_CONFIG_ROOT'])
            self.assertEqual((config / 'GPlatform.ini').read_text(encoding='utf-8'), '[printGuide]\nhandled=true\n')
            self.assertIs(connect.call_args.args[1], process)
            self.w.record_checkpoint(dict(kind='screenshot', label='image'))
            self.wait()
            self.assertEqual(self.w.state()['recording']['checkpoints'][0]['atMs'], 123)
            scratch = self.w.record_scope.directory
            self.w.record_stop({})
            self.wait()
            self.assertEqual(self.w.task['state'], 'completed')
            terminate.assert_called_once_with(process, {})
            self.assertFalse(scratch.exists())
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

    def test_batch_cleanup_failure_preserves_case_verdict_and_recheck_label(self):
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
                self.assertEqual(case['latestStatus'], 'passed')
                self.assertEqual(case['latestOutcome'], outcome)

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
        self.server = WorkbenchServer(('127.0.0.1', 0), self.w)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)

    def request(self, method, path, data=None, *, headers=None):
        connection = http.client.HTTPConnection(*self.server.server_address, timeout=3)
        values = {'Content-Type': 'application/json'}
        values.update(headers or {})
        connection.request(method, path, json.dumps(data) if data is not None else None, values)
        response = connection.getresponse()
        result = response.status, dict(response.headers), response.read()
        connection.close()
        return result

    def test_page_state_and_commands_without_login(self):
        code, _, body = self.request('GET', '/')
        self.assertEqual(code, 200)
        self.assertNotIn(b'login-form', body)
        self.assertEqual(self.request('GET', '/api/state')[0], 200)
        origin = 'http://127.0.0.1:' + str(self.server.server_port)
        self.assertEqual(self.request('POST', '/api/config', dict(commandId='one', application=str(self.program)),
            headers={'Origin': origin})[0], 202)
        self.assertEqual(self.request('POST', '/api/config', dict(commandId='two'),
            headers={'Origin': 'http://unrelated.example'})[0], 403)
        self.assertEqual(self.request('GET', '/api/state', headers={'Host': 'unrelated.example'})[0], 403)

    def test_record_replay_config_applies_only_to_owned_replay_and_keeps_recorded_size(self):
        session = self.w.repository.recordings / 'session_mouse'
        journal = session / 'events/Journal.gpjournal'
        journal.parent.mkdir(parents=True)
        journal.write_text(json.dumps(dict(mainWindowLogicalSize=[1240, 810], entries=[
            dict(atMs=0, kind='action', payload=dict(code='ui.ai.close', params={}))])))
        (session / 'metadata.json').write_text(json.dumps(dict(mainWindowLogicalSize=[1382, 954])))
        starts = []

        def replay(path, *, application, output_dir, startup_timeout, environment_overrides):
            self.assertEqual(path, journal)
            self.assertEqual(Path(application), self.program)
            self.assertEqual(json.loads(path.read_text())['mainWindowLogicalSize'], [1240, 810])
            starts.append(environment_overrides)
            if environment_overrides is not None:
                config = Path(environment_overrides['GPLATFORM_CONFIG_ROOT'])
                scratch = Path(environment_overrides['TMPDIR'])
                self.assertEqual(list(config.iterdir()), [])
                self.assertEqual(list(scratch.iterdir()), [])
                self.assertEqual(config.parent, scratch.parent)
                (config / 'GPlatform.ini').touch()
                (scratch / 'app-file').touch()
            output_dir.mkdir(parents=True)
            (output_dir / 'verification_report.html').touch()
            return dict(success=True, acceptance='not_verified', applicationPid=123,
                        applicationExitCode=0, applicationKeptOpen=False)

        self.assertTrue(json.loads(self.request('GET', '/api/state')[2])['config']['freshReplayConfig'])
        with patch.dict(os.environ, {'GPLATFORM_OUTPUT_ROOT': str(self.root / 'managed')}), \
                patch('journal_workbench.JournalExecutionSession') as instance:
            instance.return_value.run.side_effect = replay
            for index in range(3):
                if index == 2:
                    self.assertEqual(self.request('POST', '/api/config', dict(commandId='off', freshReplayConfig=False))[0], 202)
                    self.assertEqual(self.request('POST', '/api/config', dict(commandId='invalid', freshReplayConfig='true'))[0], 409)
                    self.assertEqual(self.request('POST', '/api/config', dict(commandId='legacy'))[0], 202)
                    self.assertIs(json.loads(self.request('GET', '/api/state')[2])['config']['freshReplayConfig'], False)
                self.assertEqual(self.request('POST', '/api/record/replay',
                    dict(commandId='replay-' + str(index), id=self.w.identity(session)))[0], 202)
                self.w.worker.join(3)
                self.assertFalse(self.w.worker.is_alive())
                self.assertEqual(self.w.task['state'], 'completed', self.w.task)
                self.assertTrue((Path(self.w.task['output']) / 'verification_report.html').is_file())
        self.assertEqual(len(starts), 3)
        self.assertIsNone(starts[-1])
        roots = [Path(start['GPLATFORM_CONFIG_ROOT']) for start in starts[:2]]
        self.assertEqual(len(set(roots)), 2)
        self.assertTrue(all(not root.parent.exists() for root in roots))
        self.assertTrue(journal.is_file())

    def test_record_export_preserves_json_without_login(self):
        session = self.w.repository.recordings / 'session_export'
        journal = session / 'events/Journal.gpjournal'
        journal.parent.mkdir(parents=True)
        source = b'{"entries":[{"atMs":0,"kind":"verify.screenshot",' \
                 b'"payload":{"baseline":"../screenshots/baseline.png","tolerance":1}}]}\n'
        journal.write_bytes(source)
        (session / 'metadata.json').write_text('{"name":"回放 样本"}', encoding='utf-8')
        endpoint = '/api/record/export?id=' + self.w.identity(session)
        code, headers, body = self.request('GET', endpoint)
        self.assertEqual(code, 200)
        self.assertIn("filename*=UTF-8''%E5%9B%9E%E6%94%BE%20%E6%A0%B7%E6%9C%AC.gpjournal",
                      headers['Content-Disposition'])
        self.assertEqual(body, source)
        self.assertEqual(journal.read_bytes(), source)

    def test_legacy_login_callers_can_still_read_state(self):
        code, headers, _ = self.request('POST', '/api/login', dict(token='old-code'))
        self.assertEqual(code, 200)
        cookie = headers['Set-Cookie']
        self.assertIn('HttpOnly', cookie)
        self.assertIn('SameSite=Strict', cookie)
        self.assertNotIn('old-code', cookie)
        for _ in range(2):
            self.assertEqual(self.request('GET', '/api/state', headers={'Cookie': cookie})[0], 200)

    def test_diagnostic_runs_preserve_regression_verdicts_and_attempts(self):
        read = lambda path: json.loads(self.request('GET', path)[2])

        def save_batch(output, names, verdicts, scope, *, repeat_failure=False):
            cases = []
            for name, status in zip(names, verdicts):
                stages = ('initial', 'serial-recheck', 'serial-recheck-2') if repeat_failure and status == 'failed' else ('initial',)
                attempts = []
                for stage in stages:
                    relative = (Path(name) if stage == 'initial' else Path(stage) / name) / 'case_result.json'
                    case_file = output / relative
                    case_file.parent.mkdir(parents=True)
                    case_file.write_text(json.dumps(dict(status=status, provenance=dict(
                        applicationSha256=self.w.application_hash, inputs=self.w.case_hashes[name]))))
                    attempts.append(dict(stage=stage, status=status, result=relative.as_posix()))
                cases.append(dict(id=name, status=status, outcome=status, result=attempts[-1]['result'], attempts=attempts))
            summary = WorkbenchTests.summary(self, output, 'failed' if 'failed' in verdicts else 'passed', names, cases)
            summary['selectionScope'] = scope
            (output / 'summary.json').write_text(json.dumps(summary))
            (output / 'screenshot_review.json').write_text(json.dumps(dict(schemaVersion=1,
                scope='batch-screenshot-review', runId='test-run', status=summary['status'], cases=cases, checkpoints=[])))

        full = self.w.repository.playbacks / 'session_full'
        save_batch(full, ['a', 'b', 'c'], ['failed', 'passed', 'passed'], 'all', repeat_failure=True)
        full_id = self.w.identity(full)
        endpoint = '/api/result?id=' + full_id
        original = (full / 'summary.json').read_bytes()

        def verify_regression():
            result = read(endpoint)
            self.assertFalse(result['diagnostic'])
            self.assertEqual([c['id'] for c in result['cases'] if c['status'] == 'failed'], ['a'])
            self.assertEqual([a['status'] for a in result['cases'][0]['attempts']], ['failed'] * 3)
            self.assertEqual([(c['id'], c['latestStatus']) for c in read('/api/state')['cases']],
                             [('a', 'failed'), ('b', 'passed'), ('c', 'passed')])
            self.assertEqual((full / 'summary.json').read_bytes(), original)

        verify_regression()
        for index, name in enumerate(('a', 'a', 'b', 'a')):
            with self.subTest(replay=index, case=name):
                def main(args, **kwargs):
                    self.assertEqual(args[args.index('--cases') + 1], name)
                    path = Path(args[args.index('--output') + 1])
                    save_batch(path, [name], ['failed'], 'explicit')
                    return 1

                with patch('journal_workbench.run_acceptance.main', side_effect=main):
                    status, _, _ = self.request('POST', '/api/run', dict(commandId=f'replay-{index}', cases=[name]))
                    self.assertEqual(status, 202)
                    WorkbenchTests.wait(self)
                state = read('/api/state')
                replay_id = state['task']['resultId']
                self.assertNotEqual(replay_id, full_id)
                self.assertTrue(next(run for run in state['history'] if run['id'] == replay_id)['diagnostic'])
                diagnostic = read('/api/result?id=' + replay_id)
                self.assertTrue(diagnostic['diagnostic'])
                self.assertEqual([(c['id'], c['status']) for c in diagnostic['cases']], [(name, 'failed')])
                verify_regression()

        # Resolve both verdicts from persisted files after a service restart.
        with patch.object(JournalWorkbench, 'load_cases'):
            restarted = JournalWorkbench(self.program, self.root / 'App', output_root=self.w.output_root)
        restarted.repository.recordings = self.w.repository.recordings
        restarted.cases, restarted.case_hashes = self.w.cases, self.w.case_hashes
        restarted.application_hash = self.w.application_hash
        self.server.workbench = restarted
        verify_regression()

    def test_duplicate_commands_are_not_executed_twice_and_mismatch_rejected(self):
        body = dict(commandId='same', application=str(self.program))
        with patch.object(self.w, 'configure') as configure:
            self.assertEqual(self.request('POST', '/api/config', body)[0], 202)
            self.assertEqual(self.request('POST', '/api/config', body)[0], 202)
            configure.assert_called_once()
            body['exports'] = 'different'
            self.assertEqual(self.request('POST', '/api/config', body)[0], 409)

    def test_static_paths_and_artifact_registration(self):
        self.assertEqual(self.request('GET', '/../../requirements.txt')[0], 404)
        self.assertEqual(self.request('GET', '/api/artifact?run=bad&path=private.txt')[0], 404)
        self.assertEqual(self.request('POST', '/api/config', {})[0], 400)


if __name__ == '__main__':
    unittest.main()
