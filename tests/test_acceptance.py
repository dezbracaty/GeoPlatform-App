"""Failure-oriented tests of asset contracts, collected artifacts and final gates."""
import hashlib
import base64
from io import BytesIO
import json
import math
import os
import struct
import shutil
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from acceptance import digest, final_status, load_case, read_json, run_case, write_json, materialize_journal, bind_deployment_resources
from acceptance_configuration import read_ini
from acceptance_checks import verify_project_gcode, project_arc_points
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/journal'))
from journal_runner import ScreenshotComparisons, load_journal as load_replay_journal


def load_journal(path, *, source=None):
    return read_json(path) if source is None else json.loads(source)


PORTABLE_DB_FIXTURE = b'\x01' + struct.pack('<IIQ', 0x54444253, 1, 0)


def register_test_baseline(root, case, kind, source):
    relative = Path('baselines') / kind / case / 'common' / source.name
    baseline = root / relative
    baseline.parent.mkdir(parents=True, exist_ok=True)
    if baseline != source:
        baseline.write_bytes(source.read_bytes())
    manifest = root / 'baselines/manifest.json'
    data = read_json(manifest) if manifest.is_file() else dict(schemaVersion=1, cases=[])
    row = next((row for row in data['cases'] if row['case'] == case), None)
    if row is None:
        row = dict(case=case, files=[])
        data['cases'].append(row)
    key = relative.as_posix()
    row['files'] = [item for item in row['files'] if item['path'] != key]
    row['files'].append(dict(path=key, sha256=digest(baseline), byteCount=baseline.stat().st_size))
    write_json(manifest, data)
    return baseline


def print_files(directory):
    lines = ['G90', 'M83', '; external perimeters extrusion width = 0.42mm']
    for layer in range(1, 10):
        tool = (layer - 1) // 3 + 1
        lines += [f'T{tool}', 'M109 S210', f';Z:{layer*.2:.1f}', f'G1 Z{layer*.2:.1f}', ';TYPE:Outer wall',
                  'G1 X.21 Y.21', 'G1 X9.79 E.1', 'G1 Y9.79 E.1', 'G1 X.21 E.1', 'G1 Y.21 E.1']
    raw = ('\n'.join(lines) + '\n').encode()
    config = dict(printer_settings_id='P3 0.4 nozzle', single_extruder_multi_material=0,
                  filament_map=[1, 2, 3], physical_extruder_map=[1, 2, 3], filament_type=['PLA']*3, filament_diameter=['1.75']*3)
    (directory / 'job.gcode').write_bytes(raw)
    with zipfile.ZipFile(directory / 'job.gcode.3mf', 'w') as archive:
        archive.writestr('Metadata/plate_1.gcode', raw)
        archive.writestr('Metadata/plate_1.gcode.md5', hashlib.md5(raw).hexdigest())
        archive.writestr('Metadata/project_settings.config', json.dumps(config))


class SessionFixture:
    def __init__(self, writer=None, overrides=None):
        self.writer, self.overrides, self.calls = writer, overrides or {}, 0
        self.environments = []

    @staticmethod
    def execution(journal, output_dir, journal_source=None):
        source = journal.read_bytes() if journal_source is None else journal_source
        entries = [entry for entry in json.loads(source)['entries'] if not isinstance(entry, str)]
        return dict(success=True, acceptance='passed' if any(e['kind'].startswith('verify.') for e in entries) else 'not_verified',
                    results=[dict(index=i, kind=e['kind'], status='passed') for i, e in enumerate(entries, 1)],
                    outputPath=str(output_dir), completedEntries=len(entries), journalSha256=hashlib.sha256(source).hexdigest(),
                    applicationPid=123, applicationExitCode=-15, applicationKeptOpen=False)

    def run(self, journal, *, application, output_dir, startup_timeout, environment_overrides=None,
            comparisons=None, validate=True, replay_timeout=None, scenario_directory=None, journal_source=None):
        output_dir.mkdir(parents=True)
        if scenario_directory != journal.parent.parent and journal.parent.parent.parent.name != 'initialization':
            raise AssertionError('Acceptance must pass the materialized scenario directory')
        self.calls += 1
        self.environments.append(environment_overrides)
        if self.writer:
            self.writer()
        result = self.execution(journal, output_dir, journal_source)
        result.update(self.overrides)
        write_json(output_dir / 'execution_result.json', result)
        return result


class AcceptanceCheck(unittest.TestCase):
    def test_mac_bundle_binds_only_hash_pinned_resource_token(self):
        with tempfile.TemporaryDirectory() as temporary:
            bundle = (Path(temporary) / 'GPlatform.app/Contents').resolve()
            application = bundle / 'MacOS/GPlatform'
            application.parent.mkdir(parents=True)
            application.touch()
            resource = bundle / 'Resources/libslicer/bed.stl'
            resource.parent.mkdir(parents=True)
            resource.write_bytes(b'controlled bed geometry')
            captured = (Path(temporary) / 'recorded/GPlatform.app/Contents').resolve()
            def token(path):
                value = str(path).encode()
                return struct.pack('<Q', 11) + b'string.utf8' + struct.pack('<Q', len(value)) + value
            prefix, suffix = b'\x01SBDT\x00before', b'after\x00unchanged'
            raw = prefix + token(captured / 'Resources/libslicer/bed.stl') + suffix
            payload = dict(serializationFormat='transdb.cereal-portable-binary.v1',
                           expectedSerialized=base64.b64encode(raw).decode())
            document = dict(entries=[dict(kind='verify.db', payload=payload)])
            metadata = dict(preconditions=dict(applicationDirectory=str(captured / 'MacOS')),
                            deploymentResources={'resources/libslicer/bed.stl': digest(resource)})
            self.assertTrue(bind_deployment_resources(document, metadata, application))
            self.assertEqual(base64.b64decode(payload['expectedSerialized']),
                             prefix + token(resource) + suffix)
            resource.write_bytes(b'changed geometry')
            with self.assertRaisesRegex(ValueError, 'resource hash differs'):
                bind_deployment_resources(document, metadata, application)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.assets = self.root / 'assets'
        self.scenario = self.assets / 'scenarios/job'
        (self.scenario / 'events').mkdir(parents=True)
        self.exports = self.root / 'exports'
        self.exports.mkdir()
        self.application = self.root / 'test-program.exe'
        self.application.write_bytes(b'Unit-test fixture; never executed')
        write_json(self.assets / 'catalog.json', dict(schemaVersion=1, scenarioRoot='scenarios', modelCatalogs=[]))
        db = self.root / 'state.bin'
        db.write_bytes(PORTABLE_DB_FIXTURE)
        register_test_baseline(self.assets, 'job', 'db', db)
        write_json(self.scenario / 'events/Journal.gpjournal', dict(entries=[dict(atMs=0, kind='action', payload=dict(code='ui.ai.close', params={})),
                            dict(atMs=1, kind='verify.db', payload=dict(dbInstanceId='42',
                                 serializationFormat='transdb.cereal-portable-binary.v1', baselineId='state.bin'))]))
        self.metadata = dict(schemaVersion=3, id='job', name='Job', testPurpose='Verify nine-layer output',
            verification=dict(requiredMethods=['db']), acceptanceTarget='Expected DB state',
            scope='software-print-export', unverifiedScopes=['physical-printing'], inputs=[],
            artifacts={k: dict(location='exports', fileName=v) for k, v in
                       [('gcode', 'job.gcode'), ('package', 'job.gcode.3mf')]},
            checks=[dict(id='print-job', validator='gcode-job', required=True, artifacts=['gcode', 'package'])],
            expected=dict(cubeDimensionsMm=[10, 10, 1.8], layerHeightMm=.2, layerCount=9, filament='PLA',
                          physicalToolBands=[dict(minHeightMm=a, maxHeightMm=b, tool=t)
                                             for a, b, t in [(0, .6, 1), (.6, 1.2, 2), (1.2, 1.8, 3)]]))
        self.save_metadata()

    def copy_test_case(self, name):
        shutil.copytree(self.scenario, self.assets / 'scenarios' / name)
        for kind in ('db', 'screenshots'):
            for source in (self.assets / 'baselines' / kind / 'job/common').glob('*'):
                register_test_baseline(self.assets, name, kind, source)

    def save_metadata(self):
        write_json(self.scenario / 'metadata.json', self.metadata)

    def run_job(self, session):
        return run_case(self.assets, 'job', self.application, self.root/'result', self.exports, session, load_journal)

    def writer(self):
        print_files(self.exports)

    def test_cli_keeps_business_checks_and_ignores_inherited_configuration(self):
        import run_acceptance
        from unittest.mock import patch
        settings = self.root / 'GPlatform.ini'
        settings.write_bytes(b'original settings')
        def writer():
            self.writer()
            path = Path(session.environments[-1]['GPLATFORM_CONFIG_ROOT']) / 'GPlatform.ini'
            path.write_bytes(b'[General]\ndarkMode=1\n')
        session = SessionFixture(writer)
        # The same bundled tools must work in a standalone App checkout.
        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        self.assertTrue((tools / 'journal_execution_session.py').is_file())
        output = self.root / 'cli-result'
        with patch('builtins.print'), patch.dict(os.environ, {'GPLATFORM_CONFIG_ROOT': str(settings.parent)}):
            code = run_acceptance.main([
                '--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'job',
                '--exports', str(self.exports), '--output', str(output)], session=session)
        self.assertEqual(code, 0)
        self.assertEqual(session.calls, 1)
        self.assertEqual(session.environments[0]['GPLATFORM_BACKGROUND_RENDERING'], '1')
        self.assertEqual(settings.read_bytes(), b'original settings')
        configuration = read_json(output / 'job/case_result.json')['configuration']
        self.assertTrue(configuration['configurationRemoved'])
        self.assertEqual(configuration['initialFiles'], {})
        self.assertIn('GPlatform.ini', configuration['finalFiles'])
        self.assertFalse(Path(configuration['configurationRoot']).parent.exists())
        self.assertEqual(read_json(output / 'job/case_result.json')['status'], 'passed')
        self.assertNotIn('settingsRestored', read_json(output / 'summary.json'))

    def test_batch_preflight_rejects_unregistered_replay_even_with_explicit_selection(self):
        import run_acceptance
        from unittest.mock import patch
        journal = self.assets / 'scenarios/handoff/replay/omitted/Journal.gpjournal'
        journal.parent.mkdir(parents=True)
        write_json(journal, dict(entries=[]))
        for selected in ('all', 'job'):
            with self.subTest(selected=selected), patch('sys.stderr'), self.assertRaises(SystemExit) as raised:
                run_acceptance.main(['--assets', str(self.assets), '--list', '--cases', selected])
            self.assertEqual(raised.exception.code, 2)

    def test_batch_cancellation_stops_before_next_case_and_keeps_results(self):
        import run_acceptance
        import threading
        from unittest.mock import patch
        self.metadata['artifacts'] = {}
        self.metadata['checks'] = []
        self.save_metadata()
        clone = self.assets / 'scenarios/job2'
        self.copy_test_case(clone.name)
        copied = dict(self.metadata, id='job2', name='Second case')
        write_json(clone / 'metadata.json', copied)
        cancelled = threading.Event()
        session = SessionFixture(writer=cancelled.set)
        session.cancel_event = cancelled
        output = self.root / 'cancelled-batch'
        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        events = []
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'all', '--output', str(output)],
                session=session, progress=events.append)
        self.assertEqual(code, 1)
        self.assertEqual(session.calls, 1)
        summary = read_json(output / 'summary.json')
        self.assertTrue(summary['cancelled'])
        self.assertEqual(summary['completedCaseCount'], 1)
        self.assertEqual(summary['notRunCases'], ['job2'])
        self.assertEqual([e['phase'] for e in events], ['begin', 'end'])
        manifest = read_json(output / 'screenshot_review.json')
        self.assertEqual([c['status'] for c in manifest['cases']], ['passed', 'not_run'])

    def test_next_session_starts_before_background_review_finishes(self):
        import run_acceptance
        import threading
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        self.copy_test_case('job2')
        write_json(self.assets / 'scenarios/job2/metadata.json', dict(self.metadata, id='job2'))
        started, release, finished = threading.Event(), threading.Event(), threading.Event()
        observations = []
        calls = []

        def review(checkpoints, execution, output):
            if output.name == 'job':
                started.set()
                if not release.wait(3):
                    raise RuntimeError('Next session never released the review')
                finished.set()
            return dict(path='review/screenshots.json', pendingCount=0)

        def writer():
            calls.append(True)
            if len(calls) == 2:
                observations.append((started.wait(2), finished.is_set()))
                release.set()

        # The report index is independent of this scheduling barrier fixture.
        output = self.root / 'background-batch'
        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        with patch('run_acceptance.collect_screenshots', side_effect=review), \
                patch('run_acceptance.write_summary'), patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'all', '--output', str(output)],
                session=SessionFixture(writer))
        self.assertEqual(code, 0)
        self.assertEqual(observations, [(True, False)])
        self.assertTrue(finished.is_set())
        for name in ('job', 'job2'):
            self.assertEqual(read_json(output / name / 'case_result.json')['reviewStatus'], 'not_applicable')

    def test_background_pixel_collection_updates_next_case_and_final_results(self):
        import run_acceptance
        import threading
        from io import BytesIO
        from PIL import Image
        from unittest.mock import Mock, patch
        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        sys.path.insert(0, str(tools))
        from journal_runner import JournalRunner, ScreenshotComparisons, finish_result, load_journal as formal_loader
        self.metadata.update(artifacts={}, checks=[], verification=dict(requiredMethods=['screenshot']))
        self.save_metadata()
        baseline = self.assets / 'approved.png'
        Image.new('RGBA', (8, 8), 'white').save(baseline)
        register_test_baseline(self.assets, 'job', 'screenshots', baseline)
        document = dict(entries=[
            dict(atMs=0, kind='verify.screenshot', payload=dict(baselineId='approved.png')),
            dict(atMs=0, kind='action', payload=dict(code='following.input')),
            dict(atMs=0, kind='verify.screenshot', payload=dict(baselineId='approved.png'))])
        write_json(self.scenario / 'events/Journal.gpjournal', document)
        self.copy_test_case('job2')
        write_json(self.assets / 'scenarios/job2/metadata.json', dict(self.metadata, id='job2'))
        started = [threading.Event(), threading.Event()]
        release = threading.Event()
        self.addCleanup(release.set)
        observations = []
        original_compare = ScreenshotComparisons._compare

        def compare(expected, actual, diff, error):
            if expected.parent.parent.name == 'job':
                started[0 if '001' in expected.name else 1].set()
                if not release.wait(3):
                    raise RuntimeError('Foreground waited for image comparison')
            return original_compare(expected, actual, diff, error)

        output = self.root / 'pixel-batch'
        class ReplaySession:
            def run(inner, journal, *, output_dir, comparisons, **kwargs):
                if output_dir.name == 'job2':
                    observations.append((all(event.wait(2) for event in started),
                        read_json(output / 'job/case_result.json')['status']))
                    release.set()
                (output_dir / 'screenshots').mkdir(parents=True)
                (output_dir / 'reports').mkdir()
                image = Image.new('RGBA', (8, 8), 'white')
                if output_dir.name == 'job':
                    image.putpixel((7, 7), (254, 255, 255, 255))
                png = BytesIO()
                image.save(png, format='PNG')
                steps = []
                for index, entry in enumerate(formal_loader(journal)['entries'], 1):
                    step = dict(index=index, kind=entry['kind'], atMs=0, status='passed')
                    if entry['kind'] == 'verify.screenshot':
                        actual = output_dir / 'screenshots' / f'screenshot_{index:03d}_actual.png'
                        actual.write_bytes(png.getvalue())
                        prepared = comparisons.prepare(Path(journal), output_dir, entry['payload'], index, actual)
                        comparisons.submit(output_dir, prepared, actual, step)
                    steps.append(step)
                execution = dict(outputPath=str(output_dir), journalPath=str(journal), journalSha256=digest(journal),
                    results=steps, totalEntries=3, applicationPid=123, applicationExitCode=-15,
                    applicationKeptOpen=False)
                comparisons.track(execution)
                return finish_result(execution)

        with patch.object(ScreenshotComparisons, '_compare', side_effect=compare), \
                patch('run_acceptance.collect_screenshots', return_value=dict(pendingCount=0)), patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'all', '--output', str(output)], session=SessionFixture(), session_factory=lambda _: ReplaySession())
        self.assertEqual(observations, [(True, 'pending')])
        self.assertEqual(code, 0)
        summary = read_json(output / 'summary.json')
        self.assertEqual([case['status'] for case in summary['cases']], ['needs_review', 'passed'])
        for name, status, differences in [('job', 'needs_review', 1), ('job2', 'passed', 0)]:
            case = read_json(output / name / 'case_result.json')
            self.assertEqual(case['status'], status)
            execution = read_json(output / name / 'execution_result.json')
            self.assertEqual(execution['completedEntries'], 3)
            for index in (0, 2):
                self.assertEqual(execution['results'][index]['comparison']['differentPixels'], differences)
                self.assertEqual(execution['results'][index]['status'], 'failed' if status == 'needs_review' else status)

    def test_cancelled_batch_drains_review_and_keeps_background_errors(self):
        import run_acceptance
        import threading
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        self.copy_test_case('job2')
        write_json(self.assets / 'scenarios/job2/metadata.json', dict(self.metadata, id='job2'))
        started, release = threading.Event(), threading.Event()
        session = SessionFixture()
        session.cancel_event = threading.Event()

        def review(*_args):
            started.set()
            if not release.wait(3):
                raise RuntimeError('Review was awaited before case completion')
            raise RuntimeError('Background review diagnostic')

        def progress(event):
            if event['phase'] == 'end':
                self.assertTrue(started.wait(2))
                session.cancel_event.set()
                release.set()

        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        output = self.root / 'background-error'
        with patch('run_acceptance.collect_screenshots', side_effect=review), patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'all', '--output', str(output)],
                session=session, progress=progress)
        self.assertEqual(code, 1)
        self.assertEqual(session.calls, 1)
        self.assertTrue(read_json(output / 'summary.json')['cancelled'])
        result = read_json(output / 'job/case_result.json')
        self.assertEqual(result['status'], 'passed')
        self.assertEqual(result['reviewStatus'], 'failed')
        self.assertEqual(result['screenshotReviewError'], 'Background review diagnostic')
        manifest = read_json(output / 'screenshot_review.json')
        self.assertEqual(manifest['cases'][0]['message'], 'Background review diagnostic')

    def test_batch_boundary_refreshes_saved_results_before_next_app_starts(self):
        import run_acceptance
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        self.copy_test_case('job2')
        write_json(self.assets / 'scenarios/job2/metadata.json', dict(self.metadata, id='job2'))
        session = SessionFixture()
        output = self.root / 'boundary'
        calls = []

        def boundary(refresh):
            self.assertEqual(session.calls, 1, 'Next application must not start before this boundary')
            refresh()
            summary = read_json(output / 'summary.json')
            self.assertEqual([c['id'] for c in summary['cases']], ['job'])
            self.assertFalse(summary['runComplete'])
            calls.append('boundary')

        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        with patch('builtins.print'):
            run_acceptance.main(['--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'job,job2', '--output', str(output)],
                session=session, between_cases=boundary)
        self.assertEqual(calls, ['boundary'])
        self.assertEqual(session.calls, 2)
        self.assertTrue(read_json(output / 'summary.json')['runComplete'])

    def initialization_fixture(self):
        path = 'initialization/01-a500-guide/events/Journal.gpjournal'
        catalog = read_json(self.assets / 'catalog.json')
        write_json(self.assets / 'catalog.json', dict(catalog, initializationJournal=path))
        journal = self.assets / path
        journal.parent.mkdir(parents=True)
        write_json(journal, dict(entries=[dict(atMs=0, kind='input.key', payload={
            'event': 'press', 'key': 16777216, 'window': {'objectName': 'gplatform.main'},
        })]))
        return journal

    def test_parallel_themes_and_serial_retry_copy_the_a500_configuration(self):
        import run_acceptance
        import threading
        from PIL import Image
        from unittest.mock import patch
        journal = self.initialization_fixture()
        screenshot = self.root / 'guide.png'
        Image.new('RGB', (2, 2), 'green').save(screenshot)
        baseline = register_test_baseline(self.assets, '01-a500-guide', 'screenshots', screenshot)
        write_json(journal, dict(entries=[
            dict(atMs=0, kind='action', payload=dict(code='screenshot.capture', baselineId='guide.png')),
        ]))
        self.metadata.update(artifacts={}, checks=[], preconditions={'theme': 'light'})
        self.save_metadata()
        clone = self.assets / 'scenarios/job2'
        self.copy_test_case(clone.name)
        write_json(clone / 'metadata.json', dict(self.metadata, id='job2', preconditions={'theme': 'dark'}))
        ready = threading.Barrier(2, timeout=5)
        output = self.root / 'themed-batch'
        selection = dict(active=dict(model='CFSYS Alpha500 Printer'))
        def initialize():
            root = Path(initializer.environments[-1]['GPLATFORM_CONFIG_ROOT'])
            self.assertEqual(list(root.iterdir()), [])
            (root / 'slicing').mkdir()
            write_json(root / 'slicing/selection.conf', selection)
            (root / 'GPlatform.ini').write_text('[General]\ndarkMode=0\n[printGuide]\nhandled=true\n')
            (root / 'not-a-setting.log').touch()
        initializer = SessionFixture(initialize, overrides=dict(acceptance='passed', totalEntries=1))

        def factory(name):
            if name is None:
                return initializer
            self.assertIn(name, ('job', 'job2'))
            retry = (output / name / 'case_result.json').exists()
            def writer():
                environment = instance.environments[-1]
                root = Path(environment['GPLATFORM_CONFIG_ROOT'])
                scratch = Path(environment['TMPDIR'])
                self.assertEqual(scratch.parent, root.parent)
                self.assertEqual(list(scratch.iterdir()), [])
                self.assertEqual({path.name for path in root.iterdir()}, {'GPlatform.ini', 'slicing'})
                self.assertEqual(read_json(root / 'slicing/selection.conf'), selection)
                write_json(root / 'slicing/selection.conf', dict(active=dict(model='Scenario changed this')))
                (scratch / 'libslicer-work').touch()
                config = read_ini(root / 'GPlatform.ini')
                self.assertTrue(config.getboolean('printGuide', 'handled'))
                self.assertEqual(config['General']['darkMode'], '0' if name == 'job' else '1')
                self.assertNotIn('GeneralMutation', config)
                with (root / 'GPlatform.ini').open('a', encoding='utf-8') as stream:
                    stream.write('\n[GeneralMutation]\napplicationChanged=1\n')
                if not retry:
                    ready.wait()
            failure = dict(success=True, acceptance='needs_review', reviewIssues=[dict(kind='unexpected_tail_signals')])
            instance = SessionFixture(writer, overrides=failure if not retry and name == 'job' else {})
            return instance

        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--jobs', '2', '--recheck-failed-serial', '--output', str(output)],
                session_factory=factory)
        summary = read_json(output / 'summary.json')
        self.assertEqual(code, 0, summary)
        self.assertEqual(initializer.calls, 1)
        self.assertEqual(summary['initialization']['status'], 'passed')
        self.assertEqual(summary['initialization']['selectedBaselines'][0]['path'],
                         baseline.relative_to(self.assets).as_posix())
        self.assertNotEqual(summary['initialization']['runtimeJournalSha256'], digest(journal))
        self.assertEqual(summary['recheckPassedCount'], 1)
        configs = [read_json(output / name / 'case_result.json')['configuration']
                   for name in ('job', 'job2', 'serial-recheck/job')]
        roots = [Path(config['configurationRoot']) for config in configs]
        self.assertEqual(len(set(roots)), 3)
        self.assertTrue((output / '.initialization/execution_result.json').is_file())
        self.assertTrue(all(config['initializationJournalSha256'] == digest(journal) for config in configs))
        self.assertTrue(all(config['configurationRemoved'] for config in configs))
        self.assertTrue(all(not root.parent.exists() for root in roots))
        self.assertTrue(all(config['initialFiles'] != config['finalFiles'] for config in configs))

    def test_initialization_without_persisted_settings_blocks_the_dependent_queue(self):
        import run_acceptance
        self.initialization_fixture()
        output = self.root / 'uninitialized-batch'
        initializer = SessionFixture(overrides=dict(acceptance='passed', totalEntries=1))
        def factory(name):
            self.assertIsNone(name)
            return initializer
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--output', str(output)], session_factory=factory)
        summary = read_json(output / 'summary.json')
        self.assertNotEqual(code, 0)
        self.assertEqual(initializer.calls, 1)
        self.assertEqual(summary['initialization']['status'], 'failed')
        self.assertIn('did not write', summary['initialization']['error'])
        self.assertEqual(summary['notRunCases'], ['job'])

    def test_empty_configuration_scene_does_not_run_or_copy_the_initializer(self):
        import run_acceptance
        self.initialization_fixture().unlink()
        self.metadata.update(preconditions={'configuration': 'empty'}, artifacts={}, checks=[])
        self.save_metadata()
        output = self.root / 'empty-batch'
        def check_empty():
            root = Path(instance.environments[-1]['GPLATFORM_CONFIG_ROOT'])
            self.assertEqual(list(root.iterdir()), [])
        instance = SessionFixture(check_empty)
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--output', str(output)], session=instance)
        self.assertEqual(code, 0)
        self.assertEqual(instance.calls, 1)
        self.assertNotIn('initialization', read_json(output / 'summary.json'))

    def test_cancelled_before_batch_starts_no_cases(self):
        import run_acceptance
        import threading
        cancel = threading.Event()
        cancel.set()
        session = SessionFixture()
        output = self.root / 'cancelled-before-batch'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'job', '--output', str(output)], session=session, cancel_event=cancel)
        summary = read_json(output / 'summary.json')
        self.assertEqual(code, 1, summary)
        self.assertEqual(session.calls, 0)
        self.assertTrue(summary['cancelled'])
        self.assertFalse(summary['runComplete'])
        self.assertEqual(summary['notRunCases'], ['job'])

    def test_matching_theme_does_not_rewrite_settings(self):
        import run_acceptance
        settings = self.root / 'GPlatform.ini'
        original = b'; retain application-owned bytes\r\n[General]\r\ndarkMode=0\r\nlocale=zh_CN\r\n'
        settings.write_bytes(original)
        run_acceptance.prepare_theme(settings, 'light')
        self.assertEqual(settings.read_bytes(), original)

    def test_missing_program_is_reported_before_case_launch(self):
        import run_acceptance
        from unittest.mock import patch
        self.application.unlink()
        output = self.root / 'missing-program'
        instance = SessionFixture()
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'job', '--output', str(output)],
                session=instance)
        self.assertEqual(code, 1)
        self.assertEqual(instance.calls, 0)
        summary = read_json(output / 'summary.json')
        self.assertEqual(summary['status'], 'failed')
        self.assertIn(self.application.name, summary['error'])
        self.assertEqual(summary['notRunCases'], ['job'])

    def test_serial_case_reports_link_to_actual_batch_directory(self):
        import run_acceptance
        import re
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        instances = []
        def factory(name):
            instance = SessionFixture(overrides=dict(success=True, acceptance='needs_review') if not instances else {})
            instances.append(instance)
            return instance
        output = self.root / 'return-links'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'job', '--recheck-failed-serial', '--output', str(output)], session=SessionFixture(), session_factory=factory)
        self.assertEqual(code, 0)
        for directory in (output / 'job', output / 'serial-recheck/job'):
            html = (directory / 'case_report.html').read_text(encoding='utf-8')
            link = re.search(r'<a href="([^"]+)">批次结果索引</a>', html)
            self.assertIsNotNone(link)
            self.assertEqual((directory / link[1]).resolve(), (output / 'report.html').resolve())
            self.assertTrue((directory / link[1]).is_file())

    def test_parallel_scheduler_refills_slot_before_slow_peer_finishes(self):
        import run_acceptance
        import threading
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        for name in ('job2', 'job3', 'job4'):
            self.copy_test_case(name)
            write_json(self.assets / 'scenarios' / name / 'metadata.json', dict(self.metadata, id=name))
        started = threading.Barrier(3, timeout=3)
        release = threading.Event()
        lock = threading.Lock()
        active = set()
        peak, observations = [], []
        def factory(name):
            def writer():
                with lock:
                    active.add(name)
                    peak.append(len(active))
                try:
                    if name != 'job4':
                        started.wait()
                    if name == 'job':
                        self.assertTrue(release.wait(3), 'Free slot was not refilled while a peer remained active')
                    elif name == 'job4':
                        with lock:
                            observations.append('job' in active)
                        release.set()
                finally:
                    with lock:
                        active.remove(name)
            return SessionFixture(writer)
        output = self.root / 'refill'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--jobs', '3', '--output', str(output)], session=SessionFixture(), session_factory=factory)
        self.assertEqual(code, 0, read_json(output / 'summary.json'))
        self.assertEqual(max(peak), 3)
        self.assertEqual(observations, [True])

    def test_rolling_scheduler_honors_pause_and_cancel_but_continues_after_case_cleanup_failure(self):
        import run_acceptance
        import threading
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        for name in ('job2', 'job3'):
            self.copy_test_case(name)
            write_json(self.assets / 'scenarios' / name / 'metadata.json', dict(self.metadata, id=name))
        for mode in ('pause', 'cancel', 'cleanup'):
            with self.subTest(mode=mode):
                barrier = threading.Barrier(2, timeout=3)
                release, pause, boundary_seen = threading.Event(), threading.Event(), threading.Event()
                lock = threading.Lock()
                active, created = set(), []
                control = SessionFixture()
                control.cancel_event = threading.Event()
                def factory(name):
                    created.append(name)
                    def writer():
                        with lock:
                            active.add(name)
                        try:
                            if name in ('job', 'job2'):
                                barrier.wait()
                            if name == 'job':
                                self.assertTrue(release.wait(3))
                            if name == 'job3' and mode == 'pause':
                                self.assertTrue(boundary_seen.is_set())
                        finally:
                            with lock:
                                active.remove(name)
                    return SessionFixture(writer, overrides=dict(success=False, acceptance='failed',
                        applicationExitCode=None, applicationKeptOpen=True,
                        cleanupErrors=['owned process remained']) if mode == 'cleanup' and name == 'job2' else {})
                def progress(event):
                    if event['phase'] == 'end' and event['case'] == 'job2':
                        if mode == 'pause':
                            pause.set()
                        if mode == 'cancel':
                            control.cancel_event.set()
                        release.set()
                def boundary(refresh):
                    if pause.is_set():
                        with lock:
                            self.assertFalse(active)
                        self.assertNotIn('job3', created)
                        boundary_seen.set()
                        pause.clear()
                        refresh()
                output = self.root / ('rolling-' + mode)
                with patch('builtins.print'):
                    code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                        '--cases', 'all', '--jobs', '2', '--recheck-failed-serial', '--output', str(output)],
                        session=control, session_factory=factory, progress=progress,
                        between_cases=boundary, pause_requested=pause.is_set)
                summary = read_json(output / 'summary.json')
                self.assertEqual(code, 0 if mode == 'pause' else 1, summary)
                if mode == 'pause':
                    self.assertTrue(boundary_seen.is_set())
                    self.assertEqual(set(created), {'job', 'job2', 'job3'})
                elif mode == 'cleanup':
                    self.assertEqual(set(created), {'job', 'job2', 'job3'})
                    self.assertTrue(summary['runComplete'])
                    self.assertEqual([c['status'] for c in summary['cases']], ['passed', 'failed', 'passed'])
                    self.assertIn('owned process remained', summary['cases'][1]['attempts'][0]['cleanupError'])
                    self.assertTrue(Path(summary['retainedWorkDirectory']).is_dir())
                else:
                    self.assertEqual(set(created), {'job', 'job2'})
                    self.assertEqual(summary['notRunCases'], ['job3'])
                    self.assertEqual(len(summary['cases']), 2, 'Completed peer evidence was discarded')

    def test_comparison_collection_defers_outputs_with_active_replay_writers(self):
        from concurrent.futures import wait
        from PIL import Image
        from journal_runner import ScreenshotComparisons
        comparisons = ScreenshotComparisons()
        self.addCleanup(comparisons.close)
        baseline = self.root / 'approved.png'
        Image.new('RGBA', (8, 8), 'white').save(baseline)
        steps, outputs = [], []
        for name in ('finished', 'active'):
            output = self.root / name
            (output / 'screenshots').mkdir(parents=True)
            actual = output / 'screenshots/actual.png'
            Image.new('RGBA', (8, 8), 'white').save(actual)
            prepared = comparisons.prepare(self.root / 'Journal.gpjournal', output, dict(baseline='approved.png'), 1, actual)
            step = {}
            comparisons.submit(output, prepared, actual, step)
            steps.append(step)
            outputs.append(str(output.resolve()))
        wait([job[0] for job in comparisons._jobs])
        self.assertEqual(comparisons.collect(outputs={outputs[0]}), {outputs[0]})
        self.assertEqual(steps[0]['status'], 'passed')
        self.assertEqual(steps[1]['status'], 'pending', 'A live replay result was mutated by the batch owner')
        self.assertEqual(comparisons.collect(outputs=set(outputs)), {outputs[1]})
        self.assertEqual(steps[1]['status'], 'passed')

    def test_parallel_batch_uses_three_independent_sessions_and_complete_summary(self):
        import run_acceptance
        import threading
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        clone = self.assets / 'scenarios/job2'
        self.copy_test_case(clone.name)
        write_json(clone / 'metadata.json', dict(self.metadata, id='job2'))
        self.copy_test_case('job3')
        write_json(self.assets / 'scenarios/job3/metadata.json', dict(self.metadata, id='job3'))
        barrier = threading.Barrier(3, timeout=5)
        sessions = []
        def factory(name):
            instance = SessionFixture(lambda: barrier.wait())
            sessions.append(instance)
            return instance
        output = self.root / 'parallel'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--jobs', '3', '--output', str(output)], session=SessionFixture(), session_factory=factory)
        self.assertEqual(code, 0, read_json(output / 'summary.json'))
        self.assertEqual(len(sessions), 3)
        self.assertIsNot(sessions[0], sessions[1])
        summary = read_json(output / 'summary.json')
        self.assertTrue(summary['runComplete'])
        self.assertEqual(summary['completedCaseCount'], 3)
        self.assertEqual([c['id'] for c in summary['cases']], ['job', 'job2', 'job3'])
        self.assertEqual([c['status'] for c in summary['cases']], ['passed', 'passed', 'passed'])

    def test_non_main_window_input_does_not_reduce_concurrency(self):
        import run_acceptance
        import threading
        import time
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        clone = self.assets / 'scenarios/job2'
        self.copy_test_case(clone.name)
        write_json(clone / 'metadata.json', dict(self.metadata, id='job2'))
        journal = self.scenario / 'events/Journal.gpjournal'
        document = read_json(journal)
        document['entries'].insert(0, dict(atMs=0, kind='input.mouse', payload=dict(
            window=dict(objectName='smoothui.fileBrowser'), event='press', button=1, buttons=1)))
        write_json(journal, document)
        lock = threading.Lock()
        active, peak = [0], [0]
        barrier = threading.Barrier(2, timeout=5)
        def writer():
            with lock:
                active[0] += 1
                peak[0] = max(peak[0], active[0])
            barrier.wait()
            with lock:
                active[0] -= 1
        output = self.root / 'non-main-parallel'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--jobs', '2', '--output', str(output)],
                session=SessionFixture(), session_factory=lambda name: SessionFixture(writer))
        self.assertEqual(code, 0, read_json(output / 'summary.json'))
        self.assertEqual(peak[0], 2)
        self.assertEqual(read_json(output / 'summary.json')['completedCaseCount'], 2)

    def test_two_serial_rechecks_only_retry_remaining_failures(self):
        import run_acceptance
        import collections
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        for name in ('job2', 'job3', 'job4'):
            self.copy_test_case(name)
            write_json(self.assets / 'scenarios' / name / 'metadata.json', dict(self.metadata, id=name))
        counts = collections.Counter()
        instances = []
        output = self.root / 'recheck'
        exports = self.root / 'exports'
        def factory(name):
            counts[name] += 1
            if counts[name] > 1:
                self.assertEqual(counts['job3'], 1, 'Recheck started before initial replay drained')
                self.assertEqual(read_json(output / 'job/case_result.json')['status'], 'needs_review')
            failed = (name == 'job4' or (name == 'job2' and counts[name] < 3) or
                      (name == 'job' and counts[name] == 1))
            instance = SessionFixture(overrides=dict(success=True, acceptance='needs_review' if failed else 'passed') if failed else {})
            instances.append((counts[name], instance))
            return instance
        events = []
        with patch('builtins.print'), patch('run_acceptance.sys.platform', 'darwin'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--jobs', '3', '--recheck-failed-serial', '--output', str(output),
                '--exports', str(exports)], session_factory=factory, progress=events.append)
        environments = [instance.environments[0] for _, instance in instances]
        for environment in environments:
            self.assertEqual(environment['GPLATFORM_BACKGROUND_RENDERING'], '1')
            self.assertEqual(environment['QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM'],
                             '1')
        self.assertEqual(len({environment['GPLATFORM_CONFIG_ROOT'] for environment in environments}), 9)
        self.assertEqual(len({environment['TMPDIR'] for environment in environments}), 9)
        summary = read_json(output / 'summary.json')
        self.assertEqual(code, 0, summary)
        self.assertEqual(dict(counts), dict(job=2, job2=3, job3=1, job4=3))
        self.assertEqual(summary['initialNeedsReviewCases'], ['job', 'job2', 'job4'])
        self.assertEqual(summary['recheckPassedCount'], 2)
        self.assertEqual(summary['completedCaseCount'], 4)
        self.assertTrue(summary['runComplete'])
        recovered = summary['cases'][0]
        self.assertEqual(recovered['status'], 'passed')
        self.assertEqual(recovered['outcome'], 'passed_after_recheck')
        self.assertEqual([a['status'] for a in recovered['attempts']], ['needs_review', 'passed'])
        self.assertEqual([a['parallelism'] for a in recovered['attempts']], [3, 1])
        self.assertEqual(read_json(output / 'job/case_result.json')['status'], 'needs_review')
        self.assertEqual(read_json(output / recovered['result'])['status'], 'passed')
        self.assertEqual([(e['stage'], e['case']) for e in events
                          if e['stage'] != 'initial' and e['phase'] == 'begin'],
                         [('serial-recheck', 'job'), ('serial-recheck', 'job2'), ('serial-recheck', 'job4'),
                          ('serial-recheck-2', 'job2'), ('serial-recheck-2', 'job4')])
        second, persistent = summary['cases'][1], summary['cases'][3]
        self.assertEqual(second['result'], 'serial-recheck-2/job2/case_result.json')
        self.assertEqual([a['status'] for a in second['attempts']], ['needs_review', 'needs_review', 'passed'])
        self.assertEqual([a['status'] for a in persistent['attempts']], ['needs_review', 'needs_review', 'needs_review'])
        for relative in ('job2', 'serial-recheck/job2', 'serial-recheck-2/job2'):
            self.assertTrue((exports / output.name / relative).is_dir())
        from review_model import ReviewBatch
        document = ReviewBatch(output).document
        self.assertEqual(document['cases'][0]['result'], recovered['result'])
        html = (output / 'report.html').read_text(encoding='utf-8')
        self.assertIn('serial-recheck/job/case_report.html', html)
        self.assertIn('serial-recheck-2/job2/case_report.html', html)
        self.assertIn('串行复测第 2 轮', html)

    def test_serial_rechecks_wait_for_pixels_and_keep_all_image_attempts(self):
        import run_acceptance
        import threading
        from io import BytesIO
        from PIL import Image
        from unittest.mock import Mock, patch
        from journal_runner import JournalRunner, ScreenshotComparisons, finish_result, load_journal as formal_loader
        self.metadata.update(artifacts={}, checks=[], verification=dict(requiredMethods=['screenshot']))
        self.save_metadata()
        Image.new('RGBA', (8, 8), 'white').save(self.assets / 'approved.png')
        register_test_baseline(self.assets, 'job', 'screenshots', self.assets / 'approved.png')
        write_json(self.scenario / 'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='verify.screenshot', payload=dict(baselineId='approved.png'))]))
        released = {directory: threading.Event() for directory in ('job', 'serial-recheck')}
        original_compare = ScreenshotComparisons._compare
        output = self.root / 'pending-recheck'
        attempts = []
        def compare(expected, actual, *args):
            directory = Path(actual).relative_to(output).parts[0]
            if directory in released:
                self.assertTrue(released[directory].wait(3), 'Comparison must run behind replay')
            return original_compare(expected, actual, *args)
        class ReplaySession:
            def run(inner, journal, *, output_dir, comparisons, **kwargs):
                relative = output_dir.relative_to(output)
                if attempts:
                    self.assertEqual(read_json(output / attempts[-1] / 'case_result.json')['status'], 'needs_review')
                attempts.append(relative)
                (output_dir / 'screenshots').mkdir(parents=True)
                (output_dir / 'reports').mkdir()
                image = Image.new('RGBA', (8, 8), 'white' if relative.parts[0] == 'serial-recheck-2' else 'black')
                png = BytesIO()
                image.save(png, format='PNG')
                actual = output_dir / 'screenshots/screenshot_001_actual.png'
                actual.write_bytes(png.getvalue())
                entry = formal_loader(journal)['entries'][0]
                prepared = comparisons.prepare(Path(journal), output_dir, entry['payload'], 1, actual)
                step = dict(index=1, kind='verify.screenshot', atMs=0)
                comparisons.submit(output_dir, prepared, actual, step)
                execution = dict(outputPath=str(output_dir), journalPath=str(journal), journalSha256=digest(journal),
                    results=[step], totalEntries=1, applicationPid=123, applicationExitCode=-15,
                    applicationKeptOpen=False)
                comparisons.track(execution)
                return finish_result(execution)
        def progress(event):
            if event['phase'] == 'end':
                relative = attempts[-1]
                directory = relative.parts[0]
                if directory in released:
                    self.assertEqual(read_json(output / relative / 'case_result.json')['status'], 'pending')
                    released[directory].set()
        with patch.object(ScreenshotComparisons, '_compare', side_effect=compare), patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'job', '--jobs', '3', '--recheck-failed-serial', '--output', str(output)],
                session=SessionFixture(), session_factory=lambda _: ReplaySession(), progress=progress)
        self.assertEqual(code, 0, read_json(output / 'summary.json'))
        self.assertEqual(attempts, [Path('job'), Path('serial-recheck/job'), Path('serial-recheck-2/job')])
        summary = read_json(output / 'summary.json')
        self.assertEqual(summary['recheckPassedCount'], 1)
        manifest = read_json(output / 'screenshot_review.json')
        rows = manifest['checkpoints']
        self.assertEqual(len(rows), 3)
        self.assertEqual(len({row['id'] for row in rows}), 3)
        self.assertEqual([r['executionStatus'] for r in rows], ['failed', 'failed', 'passed'])
        self.assertEqual([r['attemptStage'] for r in rows], ['initial', 'serial-recheck', 'serial-recheck-2'])
        self.assertIn('串行复测第 2 轮', rows[2]['label'])
        self.assertTrue(all((output / r['actual']).is_file() for r in rows))

    def test_changed_program_prevents_serial_recheck(self):
        import run_acceptance
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        instance = SessionFixture(overrides=dict(success=True, acceptance='needs_review'))
        def progress(event):
            if event['phase'] == 'end':
                self.application.write_bytes(b'changed program')
        output = self.root / 'changed-program'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'job', '--recheck-failed-serial', '--output', str(output)],
                session=instance, progress=progress)
        self.assertEqual(code, 1)
        self.assertEqual(instance.calls, 1)
        self.assertIn('changed before serial recheck', read_json(output / 'summary.json')['error'])
        self.assertFalse((output / 'serial-recheck').exists())

    def test_changed_deployed_library_prevents_second_serial_recheck(self):
        import run_acceptance
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        library = self.application.parent / 'liblibslicer.dylib'
        library.write_bytes(b'original runtime library')
        instance = SessionFixture(overrides=dict(success=True, acceptance='needs_review'))
        def progress(event):
            if event['phase'] == 'end' and event['stage'] == 'serial-recheck':
                library.write_bytes(b'changed runtime library')
        output = self.root / 'changed-library'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'job', '--recheck-failed-serial', '--output', str(output)],
                session=instance, progress=progress)
        self.assertEqual(code, 1)
        self.assertEqual(instance.calls, 2)
        self.assertFalse((output / 'serial-recheck-2').exists())
        self.assertIn('changed before serial recheck', read_json(output / 'summary.json')['error'])

    def test_fallback_report_links_both_attempts(self):
        from acceptance import write_summary
        from unittest.mock import patch
        output = self.root / 'fallback-report'
        output.mkdir()
        summary = dict(status='passed', plannedCases=['job'], cases=[dict(id='job', status='passed',
            outcome='passed_after_recheck', result='serial-recheck/job/case_result.json', attempts=[
                dict(stage='initial', result='job/case_result.json', status='failed'),
                dict(stage='serial-recheck', result='serial-recheck/job/case_result.json', status='passed')])])
        with patch('acceptance.write_batch_report', side_effect=OSError('report unavailable')):
            write_summary(output, summary)
        html = (output / 'report.html').read_text(encoding='utf-8')
        self.assertIn('href="job/case_report.html"', html)
        self.assertIn('href="serial-recheck/job/case_report.html"', html)
        self.assertIn('复测通过', html)

    def test_attempt_report_urls_use_forward_slashes_on_windows(self):
        from pathlib import PureWindowsPath
        from unittest.mock import patch
        from screenshot_review import write_batch_report
        output = self.root / 'windows-report-urls'
        output.mkdir()
        attempts = [dict(stage='initial', result='job/case_result.json'),
                    dict(stage='serial-recheck', result='serial-recheck/job/case_result.json')]
        for attempt in attempts:
            path = output / attempt['result']
            path.parent.mkdir(parents=True)
            write_json(path, dict(status='passed'))
        summary = dict(status='passed', plannedCases=['job'], cases=[dict(id='job', status='passed',
            result=attempts[-1]['result'], attempts=attempts)])
        # Filesystem I/O stays on the host; URL formatting uses Windows Path semantics.
        def report_path(value):
            return PureWindowsPath(value) if isinstance(value, str) and value.endswith('case_result.json') else Path(value)
        with patch('screenshot_review.Path', side_effect=report_path):
            write_batch_report(output, summary)
        html = (output / 'report.html').read_text(encoding='utf-8')
        self.assertIn('href="job/case_report.html"', html)
        self.assertIn('href="serial-recheck/job/case_report.html"', html)
        self.assertNotIn('%5C', html)

    def test_worker_startup_failure_is_recorded_and_next_case_runs(self):
        import run_acceptance
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        self.copy_test_case('job2')
        write_json(self.assets / 'scenarios/job2/metadata.json', dict(self.metadata, id='job2'))
        def factory(name):
            if name == 'job':
                raise RuntimeError('worker startup failed')
            return SessionFixture()
        output = self.root / 'peer-failure'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                '--cases', 'all', '--jobs', '1', '--recheck-failed-serial', '--output', str(output)],
                session_factory=factory)
        summary = read_json(output / 'summary.json')
        self.assertEqual(code, 1)
        self.assertTrue(summary['runComplete'])
        self.assertEqual([(c['id'], c['status']) for c in summary['cases']], [('job', 'blocked'), ('job2', 'passed')])
        self.assertEqual(read_json(output / 'job/case_result.json')['error'], 'worker startup failed')

    def test_cancelled_or_unclean_batch_stops_before_the_next_round(self):
        import run_acceptance
        import threading
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        for mode, stop_attempt in (('cancel', 1), ('cleanup', 1), ('cancel', 2), ('cleanup', 2)):
            with self.subTest(mode=mode, stop_attempt=stop_attempt):
                control = SessionFixture()
                control.cancel_event = threading.Event()
                instances = []
                def factory(name):
                    overrides = dict(success=True, acceptance='needs_review')
                    if mode == 'cleanup' and len(instances) + 1 == stop_attempt:
                        overrides['cleanupErrors'] = ['owned process did not exit']
                    instance = SessionFixture(overrides=overrides)
                    instances.append(instance)
                    return instance
                def progress(event):
                    if mode == 'cancel' and event['phase'] == 'end' and len(instances) == stop_attempt:
                        control.cancel_event.set()
                output = self.root / f'{mode}-{stop_attempt}'
                with patch('builtins.print'):
                    code = run_acceptance.main(['--assets', str(self.assets), '--application', str(self.application),
                        '--cases', 'job', '--recheck-failed-serial', '--output', str(output)],
                        session=control, session_factory=factory, progress=progress)
                self.assertEqual(code, 1)
                self.assertEqual(len(instances), stop_attempt)
                self.assertEqual((output / 'serial-recheck').exists(), stop_attempt == 2)
                self.assertFalse((output / 'serial-recheck-2').exists())
                summary = read_json(output / 'summary.json')
                if mode == 'cancel':
                    self.assertTrue(summary.get('cancelled'))
                else:
                    self.assertTrue(summary['cases'][0]['attempts'][-1]['cleanupError'])

    def test_pass_archives_real_files_and_preserves_original_acceptance(self):
        result = self.run_job(SessionFixture(self.writer))
        self.assertEqual(result['status'], 'passed')
        self.assertEqual(result['journalAcceptance'], 'passed')
        self.assertEqual(read_json(self.root/'result/execution_result.json')['acceptance'], 'passed')
        self.assertEqual(result['requiredCheckCount'], 2)
        self.assertEqual({m['method']: m['status'] for m in result['methodResults']},
                         dict(db='passed'))
        self.assertEqual(result['unverifiedScopes'], ['physical-printing'])
        for artifact in result['artifacts'].values():
            archived = self.root/'result'/artifact['path']
            self.assertTrue(archived.is_file())
            self.assertEqual(digest(archived), artifact['sha256'])
        # Re-evaluating a previously failed image must remove the stale
        # failure summary as well as update the final status.
        from acceptance import refresh_case_comparisons
        result['failedStep'] = dict(index=1, kind='verify.screenshot', message='Old pixel difference')
        write_json(self.root/'result/case_result.json', result)
        refreshed = refresh_case_comparisons(self.root/'result')
        self.assertEqual(refreshed['status'], 'passed')
        self.assertNotIn('failedStep', refreshed)

    def test_batch_exports_with_identical_names_are_isolated_and_archived(self):
        import run_acceptance
        from unittest.mock import patch
        document = read_json(self.scenario / 'events/Journal.gpjournal')
        document['entries'].insert(0, dict(atMs=0, kind='input.key', payload=dict(
            event='press', key=0, target='fileBrowserLocation', text='${exports}')))
        write_json(self.scenario / 'events/Journal.gpjournal', document)
        clone = self.assets / 'scenarios/job2'
        self.copy_test_case(clone.name)
        write_json(clone / 'metadata.json', dict(self.metadata, id='job2', name='Second case'))
        destinations = []

        class ExportSession(SessionFixture):
            def run(inner, journal, **kwargs):
                destination = Path(read_json(journal)['entries'][0]['payload']['text'])
                destinations.append(destination)
                inner.writer = lambda: print_files(destination)
                return super().run(journal, **kwargs)

        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        output = self.root / 'batch-exports'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'all', '--output', str(output),
                '--exports', str(self.exports)], session=ExportSession())
        self.assertEqual(code, 0)
        self.assertEqual(len(set(destinations)), 2)
        self.assertFalse((self.exports / 'job.gcode').exists())
        for name in ['job', 'job2']:
            result = read_json(output / name / 'case_result.json')
            self.assertEqual(result['status'], 'passed')
            archived = output / name / result['artifacts']['gcode']['path']
            self.assertEqual(archived.read_bytes(), (self.exports / output.name / name / 'job.gcode').read_bytes())

    def test_excluded_batch_is_not_labeled_as_complete_asset_selection(self):
        import run_acceptance
        from unittest.mock import patch
        self.metadata.update(artifacts={}, checks=[])
        self.save_metadata()
        clone = self.assets / 'scenarios/job2'
        self.copy_test_case(clone.name)
        write_json(clone / 'metadata.json', dict(self.metadata, id='job2', name='Second case'))
        tools = Path(__file__).resolve().parents[1] / 'tools/journal'
        output = self.root / 'filtered-batch'
        with patch('builtins.print'):
            code = run_acceptance.main(['--assets', str(self.assets), '--journal-tools', str(tools),
                '--application', str(self.application), '--cases', 'all', '--exclude', 'job2',
                '--output', str(output)], session=SessionFixture())
        self.assertEqual(code, 0)
        summary = read_json(output / 'summary.json')
        self.assertEqual(summary['selectionScope'], 'explicit')
        self.assertEqual(summary['plannedCases'], ['job'])

    def test_wrong_tool_band_fails_even_when_every_step_completes(self):
        self.metadata['expected']['physicalToolBands'][0]['tool'] = 2
        self.save_metadata()
        self.assertEqual(self.run_job(SessionFixture(self.writer))['status'], 'failed')
        check = next(c for c in read_json(self.root/'result/checks.json') if c['validator']=='gcode-job')
        self.assertIn('expected T2', check['message'])

    def test_finished_pixel_failure_still_collects_files_and_fails_acceptance(self):
        from PIL import Image
        baseline = self.assets / 'approved.png'
        Image.new('RGBA', (8, 8), 'white').save(baseline)
        register_test_baseline(self.assets, 'job', 'screenshots', baseline)
        journal = self.scenario / 'events/Journal.gpjournal'
        document = read_json(journal)
        document['entries'].append(dict(atMs=2, kind='verify.screenshot',
            payload=dict(baselineId='approved.png')))
        write_json(journal, document)
        session = SessionFixture(self.writer, dict(success=False, acceptance='failed', results=[
            dict(index=1, kind='action', status='passed'),
            dict(index=2, kind='verify.db', status='passed'),
            dict(index=3, kind='verify.screenshot', status='failed',
                 comparison=dict(status='failed', differentPixels=1))]))
        result = self.run_job(session)
        self.assertEqual(result['executionStatus'], 'completed')
        self.assertEqual(result['status'], 'failed')
        self.assertEqual(result['journalAcceptance'], 'failed')
        self.assertEqual(result['supplementalResults'][0]['status'], 'passed')
        self.assertTrue((self.root/'result/artifacts/job.gcode').is_file())

    def test_old_valid_artifacts_cannot_pass(self):
        self.writer()
        for p in self.exports.iterdir():
            os.utime(p, ns=(1_000_000_000, 1_000_000_000))
        result = self.run_job(SessionFixture())
        self.assertEqual(result['status'], 'blocked')
        self.assertIn('destination already exists', result['error'])

    def test_missing_artifacts_fail_after_successful_replay(self):
        result = self.run_job(SessionFixture())
        self.assertEqual(result['status'], 'failed')
        self.assertIn('Missing exported', result['error'])

    def test_corrupt_package_fails(self):
        def writer():
            self.writer()
            (self.exports/'job.gcode.3mf').write_bytes(b'invalid zip')
        self.assertEqual(self.run_job(SessionFixture(writer))['status'], 'failed')

    def test_unknown_validator_blocks_before_start(self):
        self.metadata['checks'][0]['validator'] = 'run-arbitrary-command'
        self.save_metadata()
        session = SessionFixture(self.writer)
        self.assertEqual(self.run_job(session)['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_malformed_expected_geometry_blocks_before_start(self):
        self.metadata['expected']['layerHeightMm'] = 0
        self.save_metadata()
        session = SessionFixture()
        self.assertEqual(self.run_job(session)['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_unsupported_expectation_is_never_silently_ignored(self):
        self.metadata['expected']['unimplementedRequirement'] = True
        self.save_metadata()
        session = SessionFixture()
        self.assertEqual(self.run_job(session)['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_declared_mmu_mode_must_match_serialized_mode(self):
        self.metadata['expected']['singleExtruderMultiMaterial'] = True
        self.save_metadata()
        self.assertEqual(self.run_job(SessionFixture(self.writer))['status'], 'failed')

    def test_declared_filament_diameter_must_match_package(self):
        self.metadata['expected']['filamentDiameterMm'] = 2.85
        self.save_metadata()
        self.assertEqual(self.run_job(SessionFixture(self.writer))['status'], 'failed')

    def test_model_input_uses_manifest_path_and_size_without_checking_sha(self):
        model = self.assets / 'models/cube.stl'
        model.parent.mkdir()
        model.write_bytes(b'original')
        write_json(self.assets / 'models/manifest.json', dict(fixtures=[
            dict(id='cube', path='cube.stl', byteCount=8, sha256=digest(model)),
        ]))
        write_json(self.assets / 'catalog.json', dict(schemaVersion=1, scenarioRoot='scenarios',
            modelCatalogs=[dict(namespace='basic', path='models/manifest.json')]))
        self.metadata['inputs'] = [dict(modelId='basic/cube')]
        self.save_metadata()
        journal = self.scenario / 'events/Journal.gpjournal'
        document = read_json(journal)
        document['entries'].insert(0, dict(atMs=0, kind='action',
            payload=dict(code='file.import', params=dict(filePath='../../../models/cube.stl'))))
        write_json(journal, document)

        model.write_bytes(b'changed!')
        case = load_case(self.assets, 'job', load_replay_journal)
        self.assertEqual(case['modelPaths'], {'basic/cube': model})

        model.write_bytes(b'short')
        with self.assertRaisesRegex(ValueError, 'Model size differs from manifest'):
            load_case(self.assets, 'job', load_replay_journal)

    def test_input_path_escape_blocks_before_start(self):
        write_json(self.assets/'catalog.json', dict(schemaVersion=1, scenarioRoot='scenarios', modelCatalogs=[dict(namespace='x', path='../outside.json')]))
        self.metadata['inputs'] = [dict(modelId='x/cube')]
        self.save_metadata()
        session = SessionFixture()
        self.assertEqual(self.run_job(session)['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_changed_expectation_during_replay_fails(self):
        def writer():
            self.writer()
            self.metadata['testPurpose'] = 'Modified while replay was running'
            self.save_metadata()
        result = self.run_job(SessionFixture(writer))
        self.assertEqual(result['status'], 'failed')
        self.assertIn('changed during execution', result['error'])

    def test_cleanup_failure_cannot_pass(self):
        result = self.run_job(SessionFixture(self.writer, dict(success=False, acceptance='failed', cleanupErrors=['failed cleanup'])))
        self.assertEqual(result['status'], 'failed')
        self.assertEqual(next(c for c in read_json(self.root/'result/checks.json') if c['validator']=='gcode-job')['status'], 'not_run')
        self.assertEqual(final_status(dict(success=True, acceptance='not_verified'), [dict(required=True, status='not_run')], []), 'not_verified')

    def test_failed_ui_step_reason_is_preserved_in_business_result(self):
        result = self.run_job(SessionFixture(overrides=dict(success=False, acceptance='failed', results=[
            dict(index=2, kind='input.mouse', status='failed', message='UI target not found: removed.control')
        ])))
        self.assertEqual(result['status'], 'failed')
        self.assertIn('removed.control', result['error'])
        self.assertEqual(result['failedStep']['index'], 2)

    def test_incomplete_replay_cannot_pass(self):
        result = self.run_job(SessionFixture(self.writer, dict(completedEntries=0)))
        self.assertEqual(result['status'], 'failed')
        self.assertIn('did not complete every step', result['error'])

    def test_no_checks_is_unverified(self):
        write_json(self.scenario/'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='action', payload=dict(code='ui.ai.close', params={}))]))
        for field in ['checks', 'artifacts', 'expected']:
            self.metadata.pop(field)
        self.save_metadata()
        self.assertEqual(self.run_job(SessionFixture())['status'], 'not_verified')

    def test_unknown_method_blocks_before_start(self):
        self.metadata['verification']['requiredMethods'] = ['one-off-job-check']
        self.save_metadata()
        session = SessionFixture()
        self.assertEqual(self.run_job(session)['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_empty_method_plan_blocks_before_start(self):
        self.metadata['verification']['requiredMethods'] = []
        self.save_metadata()
        session = SessionFixture()
        self.assertEqual(self.run_job(session)['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_special_file_checks_cannot_replace_db_acceptance(self):
        write_json(self.scenario/'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='action', payload=dict(code='ui.ai.close', params={}))]))
        result = self.run_job(SessionFixture(self.writer))
        self.assertEqual(result['status'], 'not_verified')
        self.assertEqual(result['journalAcceptance'], 'not_verified')
        self.assertEqual(result['verificationPlan']['missingMethods'], ['db'])
        self.assertEqual(result['methodResults'], [dict(method='db', status='not_verified', checkIds=[])])
        self.assertEqual(result['supplementalResults'][0]['status'], 'passed')

    def test_optional_file_check_cannot_replace_db_acceptance(self):
        self.metadata['checks'][0]['required'] = False
        self.save_metadata()
        self.test_special_file_checks_cannot_replace_db_acceptance()

    def state_case(self):
        for field in ['checks', 'artifacts', 'expected']:
            self.metadata.pop(field)
        self.metadata['verification']['requiredMethods'] = ['db']
        self.save_metadata()
        write_json(self.scenario/'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='verify.db', payload=dict(dbInstanceId='42',
                 serializationFormat='transdb.cereal-portable-binary.v1', baselineId='state.bin'))]))

    def test_state_method_uses_formal_per_entry_assertion(self):
        self.state_case()
        result = self.run_job(SessionFixture(overrides=dict(acceptance='passed', results=[
            dict(index=1, kind='verify.db', status='passed')
        ])))
        self.assertEqual(result['status'], 'passed')
        self.assertEqual(result['methodResults'], [dict(method='db', status='passed', checkIds=['journal-db'])])

    def test_journal_acceptance_alone_cannot_substitute_for_declared_checks(self):
        self.state_case()
        result = self.run_job(SessionFixture(overrides=dict(acceptance='passed', results=[])))
        self.assertEqual(result['status'], 'not_verified')

    def test_changed_standard_db_blocks_before_launch(self):
        self.state_case()
        standard = self.assets / 'baselines/db/job/common/state.bin'
        standard.write_bytes(b'wrong DB')
        session = SessionFixture()
        self.assertEqual(self.run_job(session)['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_wrong_assertion_kind_cannot_fulfil_state_method(self):
        self.state_case()
        result = self.run_job(SessionFixture(overrides=dict(acceptance='passed', results=[
            dict(index=1, kind='action', status='passed')
        ])))
        self.assertEqual(result['status'], 'not_verified')

    def test_screenshot_capture_cannot_fulfil_visual_method(self):
        for field in ['checks', 'artifacts', 'expected']:
            self.metadata.pop(field)
        self.metadata['verification']['requiredMethods'] = ['screenshot']
        self.save_metadata()
        write_json(self.scenario/'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='action', payload=dict(code='screenshot.capture', params={}))]))
        result = self.run_job(SessionFixture())
        self.assertEqual(result['status'], 'not_verified')
        self.assertEqual(result['verificationPlan']['missingMethods'], ['screenshot'])
        self.assertEqual(result['methodResults'][0]['status'], 'not_verified')

    def test_visual_comparison_uses_formal_assertion_and_tracks_baseline(self):
        for field in ['checks', 'artifacts', 'expected']:
            self.metadata.pop(field)
        self.metadata['verification']['requiredMethods'] = ['screenshot']
        self.save_metadata()
        from PIL import Image
        baseline = self.root / 'approved.png'
        Image.new('RGBA', (8, 8), 'white').save(baseline)
        baseline = register_test_baseline(self.assets, 'job', 'screenshots', baseline)
        write_json(self.scenario/'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='verify.screenshot', payload=dict(baselineId='approved.png', tolerance=.99))]))
        result = self.run_job(SessionFixture(overrides=dict(acceptance='passed', results=[
            dict(index=1, kind='verify.screenshot', status='passed', comparison=dict(status='passed'))
        ])))
        self.assertEqual(result['status'], 'passed')
        self.assertEqual(result['provenance']['inputs']['baselines'], {baseline.relative_to(self.assets).as_posix(): digest(baseline)})

    def test_failed_state_assertion_is_preserved(self):
        self.state_case()
        result = self.run_job(SessionFixture(overrides=dict(success=False, acceptance='failed', results=[
            dict(index=1, kind='verify.db', status='failed', message='DB state differs')
        ])))
        self.assertEqual(result['status'], 'failed')
        self.assertEqual(result['methodResults'][0]['status'], 'failed')

    def test_skipped_journal_assertion_cannot_pass(self):
        self.state_case()
        result = self.run_job(SessionFixture(overrides=dict(acceptance='not_verified', results=[
            dict(index=1, kind='verify.db', status='skipped')
        ])))
        self.assertEqual(result['status'], 'not_verified')

    def test_capture_only_does_not_fulfil_state_method(self):
        self.state_case()
        write_json(self.scenario/'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='capture.db', payload=dict(dbInstanceId='42'))]))
        result = self.run_job(SessionFixture())
        self.assertEqual(result['status'], 'not_verified')
        self.assertEqual(result['verificationPlan']['missingMethods'], ['db'])

    def test_external_visual_baseline_blocks_before_start(self):
        self.state_case()
        self.metadata['verification']['requiredMethods'] = ['screenshot']
        self.save_metadata()
        outside = self.root/'outside.png'
        outside.write_bytes(b'Not an asset')
        write_json(self.scenario/'events/Journal.gpjournal', dict(entries=[
            dict(atMs=0, kind='verify.screenshot', payload=dict(baselineId='../../../../outside.png'))]))
        session = SessionFixture()
        result = self.run_job(session)
        self.assertEqual(result['status'], 'blocked')
        self.assertEqual(session.calls, 0)

    def test_existing_output_directory_is_never_overwritten(self):
        (self.root/'result').mkdir()
        with self.assertRaises(FileExistsError):
            self.run_job(SessionFixture())

    def test_file_browser_location_binding_keeps_filename_separate(self):
        journal = self.scenario / 'events/Journal.gpjournal'
        write_json(journal, dict(entries=[dict(atMs=n, kind='input.key', payload=dict(
            event='press', key=0, target=target, text=text)) for n, (target, text) in enumerate([
                ('fileBrowserLocation', '${exports}'), ('fileBrowserFileName', 'snapshot.json')])]))
        self.metadata['artifacts'] = dict(snapshot=dict(location='exports', fileName='snapshot.json'))
        self.metadata.pop('checks'); self.metadata.pop('expected'); self.save_metadata()
        result = self.run_job(SessionFixture(lambda: write_json(self.exports / 'snapshot.json', {})))
        self.assertEqual(result['status'], 'not_verified')
        entries = read_json(self.root / 'result/inputs/executed-Journal.gpjournal')['entries']
        self.assertEqual(entries[0]['payload']['text'], str(self.exports.resolve()))
        self.assertEqual(entries[1]['payload']['text'], 'snapshot.json')

    def test_picker_and_qt_drop_only_bind_declared_input_files(self):
        journal = self.scenario / 'events/Journal.gpjournal'
        encoded = base64.b64encode(b'${inputUri:fixture}\r\n').decode()
        write_json(journal, dict(entries=[
            dict(atMs=0, kind='input.key', payload=dict(target='fileBrowserLocation', text='${inputDirectory:fixture}')),
            dict(atMs=1, kind='input.dragDrop', payload=dict(event='drop', mime={'text/uri-list': encoded}))]))
        model = self.root / 'Folder with spaces/模型.3mf'
        case = dict(journal=journal, metadata=dict(artifacts={}), modelPaths={'fixture': model})
        runtime, _ = materialize_journal(case, self.root / 'binding-result', self.exports)
        entries = read_json(runtime)['entries']
        self.assertEqual(entries[0]['payload']['text'], str(model.parent))
        self.assertEqual(base64.b64decode(entries[1]['payload']['mime']['text/uri-list']).decode(), model.as_uri() + '\r\n')
        case['modelPaths'] = {}
        with self.assertRaisesRegex(ValueError, 'Undeclared picker'):
            materialize_journal(case, self.root / 'bad-binding-result', self.exports)

    def test_materialized_picker_keeps_source_baseline_and_session_setup(self):
        journal = self.scenario / 'events/Journal.gpjournal'
        reference = self.assets / 'baselines/screenshots/imported.png'
        reference.parent.mkdir(parents=True)
        reference.write_bytes(b'independently-reviewed-reference')
        write_json(journal, dict(entries=[
            dict(atMs=0, kind='input.key', payload=dict(target='fileBrowserLocation',
                 text='${inputDirectory:fixture}')),
            dict(atMs=1, kind='verify.screenshot', payload=dict(
                 baseline=str(reference.resolve()), tolerance=1.0))]))
        metadata = dict(artifacts={}, applicationEnvironment={'GP_LOG_CONSOLE': '1'},
                        preconditions={'devicePixelRatio': 1, 'mainWindowLogicalSize': [1382, 954]})
        original = journal.read_bytes()
        case = dict(journal=journal, metadata=metadata, modelPaths={'fixture': self.root / 'fixture.3mf'})
        runtime, _ = materialize_journal(case, self.root / 'display-binding-result', self.exports)
        resolved = Path(read_json(runtime)['entries'][1]['payload']['baseline'])
        self.assertEqual(resolved, reference.resolve())
        self.assertEqual(resolved.read_bytes(), b'independently-reviewed-reference')
        self.assertEqual(read_json(runtime.parent.parent / 'metadata.json'), metadata)
        self.assertEqual(journal.read_bytes(), original)

    def shared_baseline_case(self):
        from PIL import Image

        self.state_case()
        journal = self.scenario / 'events/Journal.gpjournal'
        write_json(journal, dict(entries=[
            '#ready',
            dict(atMs=0, kind='verify.db', payload=dict(dbInstanceId='42',
                 serializationFormat='transdb.cereal-portable-binary.v1', baselineId='state.bin')),
            dict(atMs=1, kind='verify.screenshot', payload=dict(baselineId='reference.png'))]))
        files = []
        for scope, color in [('common', 'white'), ('windows', 'black')]:
            raw = BytesIO()
            Image.new('RGBA', (2, 2), color).save(raw, 'PNG')
            db = (b'\x01' + struct.pack('<IIQ', 0x54444253, 1, 0) if scope == 'common'
                  else b'\x00' + struct.pack('>IIQ', 0x54444253, 1, 0))
            for kind, filename, data in [('screenshots', 'reference.png', raw.getvalue()), ('db', 'state.bin', db)]:
                relative = f'baselines/{kind}/job/{scope}/{filename}'
                baseline = self.assets / relative
                baseline.parent.mkdir(parents=True, exist_ok=True)
                baseline.write_bytes(data)
                files.append(dict(path=relative, sha256=digest(baseline), byteCount=len(data)))
        write_json(self.assets / 'baselines/manifest.json', dict(schemaVersion=1, cases=[dict(case='job', files=files)]))
        return journal

    def test_shared_source_selects_per_platform_and_preserves_signals_and_provenance(self):
        journal = self.shared_baseline_case()
        source_sha = digest(journal)
        results = {}
        for platform, scope in [('darwin', 'common'), ('linux', 'common'), ('win32', 'windows')]:
            with self.subTest(platform=platform), patch('acceptance.sys.platform', platform):
                case = load_case(self.assets, 'job', load_replay_journal)
                runtime, runtime_sha = materialize_journal(case, self.root / platform, None)
                resolved = read_json(runtime)
                self.assertEqual(resolved['entries'][0], '#ready')
                db = self.assets / f'baselines/db/job/{scope}/state.bin'
                expected = self.assets / f'baselines/screenshots/job/{scope}/reference.png'
                self.assertEqual(base64.b64decode(resolved['entries'][1]['payload']['expectedSerialized']), db.read_bytes())
                self.assertEqual(resolved['entries'][2]['payload']['baseline'], str(expected.resolve()))
                self.assertEqual(case['hashes']['journal'], source_sha)
                self.assertEqual(case['selectedBaselines'][1], dict(
                    entryIndex=2, baselineId='reference.png', path=expected.relative_to(self.assets).as_posix(),
                    sha256=digest(expected)))
                self.assertEqual(runtime_sha, digest(runtime))
                results[platform] = runtime_sha
        self.assertEqual(results['darwin'], results['linux'])
        self.assertNotEqual(results['darwin'], results['win32'])
        with patch('acceptance.sys.platform', 'darwin'):
            result = run_case(self.assets, 'job', self.application, self.root / 'result', None,
                              SessionFixture(), load_replay_journal)
        provenance = result['provenance']
        self.assertEqual(provenance['sourceJournal']['sha256'], source_sha)
        self.assertEqual(provenance['runtimeJournal']['sha256'], results['darwin'])
        self.assertEqual(len(provenance['selectedBaselines']), 2)
        self.assertEqual(digest(journal), source_sha)

    def test_existing_invalid_platform_baseline_cannot_fall_back(self):
        self.shared_baseline_case()
        baseline = self.assets / 'baselines/screenshots/job/windows/reference.png'
        common = self.assets / 'baselines/screenshots/job/common/reference.png'
        outside = self.root / 'outside.png'
        outside.write_bytes(common.read_bytes())
        for problem, expected in [('directory', 'regular file'), ('dangling', 'No such file'),
                                  ('escape', 'escapes its repository'), ('invalid', 'cannot identify image'),
                                  ('lfs', 'Unmaterialized Git LFS'), ('hash', 'SHA-256 or byte count')]:
            with self.subTest(problem=problem), patch('acceptance.sys.platform', 'win32'):
                baseline.unlink(missing_ok=True)
                if problem == 'directory':
                    baseline.mkdir()
                elif problem in ['dangling', 'escape']:
                    try:
                        baseline.symlink_to(outside if problem == 'escape' else self.assets / 'absent.png')
                    except OSError as exc:
                        if getattr(exc, 'winerror', None) == 1314:
                            self.skipTest('This Windows account cannot create symbolic links')
                        raise
                else:
                    errors = {'invalid': b'not a PNG', 'lfs': b'version https://git-lfs.github.com/spec/v1',
                              'hash': common.read_bytes()}
                    baseline.write_bytes(errors[problem])
                with self.assertRaisesRegex(ValueError, f'job checkpoint 2 .*windows/reference.png: .*{expected}'):
                    load_case(self.assets, 'job', load_replay_journal)
                if problem == 'directory':
                    baseline.rmdir()
        original_read = Path.read_bytes

        def unreadable(path):
            if path == baseline.resolve():
                raise PermissionError('denied')
            return original_read(path)

        with patch('acceptance.sys.platform', 'win32'), patch.object(Path, 'read_bytes', unreadable):
            with self.assertRaisesRegex(ValueError, 'windows/reference.png: denied'):
                load_case(self.assets, 'job', load_replay_journal)
        baseline.unlink()
        with patch('acceptance.sys.platform', 'win32'):
            self.assertIn('/common/', load_case(self.assets, 'job', load_replay_journal)['selectedBaselines'][1]['path'])
            common.unlink()
            with self.assertRaisesRegex(ValueError, 'job checkpoint 2 .*windows/reference.png, .*common/reference.png'):
                load_case(self.assets, 'job', load_replay_journal)

    def test_formal_screenshot_mismatch_does_not_use_matching_common_image(self):
        self.shared_baseline_case()
        with patch('acceptance.sys.platform', 'win32'):
            case = load_case(self.assets, 'job', load_replay_journal)
        runtime, _ = materialize_journal(case, self.root / 'runtime', None)
        output = self.root / 'comparison'
        (output / 'screenshots').mkdir(parents=True)
        actual = output / 'screenshots/screenshot_002_actual.png'
        actual.write_bytes((self.assets / 'baselines/screenshots/job/common/reference.png').read_bytes())
        comparisons = ScreenshotComparisons()
        self.addCleanup(comparisons.close)
        payload = read_json(runtime)['entries'][2]['payload']
        prepared = comparisons.prepare(runtime, output, payload, 2, actual)
        result = comparisons.compare_checkpoint(prepared, actual)
        self.assertEqual(result['status'], 'failed')
        self.assertEqual(result['comparison']['differentPixels'], 4)

    def test_shared_db_rejects_invalid_archive_even_with_matching_hash(self):
        self.shared_baseline_case()
        manifest = self.assets / 'baselines/manifest.json'
        index = read_json(manifest)
        for item in index['cases'][0]['files']:
            if item['path'] == 'baselines/db/job/windows/state.bin':
                baseline = self.assets / item['path']
                baseline.write_bytes(b'\x01' + struct.pack('<IIQ', 0x54444253, 1, 1))
                item.update(sha256=digest(baseline), byteCount=baseline.stat().st_size)
        write_json(manifest, index)
        with patch('acceptance.sys.platform', 'win32'):
            with self.assertRaisesRegex(ValueError, 'job checkpoint 1 .*windows/state.bin: Invalid TransDB'):
                load_case(self.assets, 'job', load_replay_journal)

    def test_project_gcode_checks_model_bounds_and_packaged_bytes(self):
        self.writer()
        expected = dict(requiredMarkers=[';TYPE:Outer wall'], modelBoundsXYZ=[0, 0, 0, 10, 10, 1.8], minimumLayerCount=9,
                        configurationValues={'printer_settings_id': 'P3 0.4 nozzle'})
        self.assertTrue(verify_project_gcode(self.exports/'job.gcode', self.exports/'job.gcode.3mf', expected)['verified'])
        with self.assertRaisesRegex(ValueError, 'outside plate-local'):
            verify_project_gcode(self.exports/'job.gcode', self.exports/'job.gcode.3mf', dict(expected, modelBoundsXYZ=[200, 0, 0, 210, 10, 1.8]))
        with self.assertRaisesRegex(ValueError, 'Missing source-plate'):
            verify_project_gcode(self.exports/'job.gcode', self.exports/'job.gcode.3mf', dict(expected, requiredMarkers=[';OTHER_PLATE']))
        self.exports.joinpath('job.gcode').write_text(self.exports.joinpath('job.gcode').read_text()+'\n;different\n')
        with self.assertRaisesRegex(ValueError, 'Packaged and standalone'):
            verify_project_gcode(self.exports/'job.gcode', self.exports/'job.gcode.3mf', expected)

    def test_arc_bounds_include_interior_extrema_direction_full_circle_and_helix(self):
        start, end = dict(X=1., Y=0., Z=.2), dict(X=0., Y=1., Z=.4)
        ccw = project_arc_points(start, end, dict(I=-1., J=0.), False)
        cw = project_arc_points(start, end, dict(I=-1., J=0.), True)
        self.assertGreaterEqual(min(p[0] for p in ccw), -1e-12)
        self.assertEqual(min(p[0] for p in cw), -1.)
        self.assertEqual(min(p[1] for p in cw), -1.)
        self.assertTrue(any(abs(p[2] - (.2 + .2 / 3)) < 1e-12 for p in cw))
        circle = project_arc_points(start, start, dict(I=-1.), False)
        self.assertEqual(min(p[0] for p in circle), -1.)
        self.assertEqual(min(p[1] for p in circle), -1.)
        near = lambda angle: dict(X=math.cos(math.radians(angle)), Y=math.sin(math.radians(angle)), Z=.2)
        for first, last, clockwise in [(350,10,False),(10,350,True)]:
            a,b=near(first),near(last)
            arc=project_arc_points(a,b,dict(I=-a['X'],J=-a['Y']),clockwise)
            self.assertEqual(max(p[0] for p in arc),1.)
            self.assertGreater(min(p[0] for p in arc),.98)
        with self.assertRaisesRegex(ValueError, 'center encoding'):
            project_arc_points(start, end, dict(R=1.), False)
        with self.assertRaisesRegex(ValueError, 'radius'):
            project_arc_points(start, dict(end, Y=4.), dict(I=-1.), False)

    def test_project_feature_tags_distinguish_model_from_support_and_custom_paths(self):
        expected = dict(requiredMarkers=[], modelBoundsXYZ=[0,0,0,10,10,.2], minimumLayerCount=1,
                        layerPolicy=dict(initialLayerHeightMm=.2, layerHeightMm=.16))
        for tag in [';TYPE:Outer wall', '; FEATURE: Outer wall', '; FEATURE: Support', '; FEATURE: Custom']:
            raw = ('G90\nM83\nG0 X0 Y0 Z.2\n' + tag +
                   '\nG1 X10 Y0 E1\nG1 X10 Y10 E1\nG1 X0 Y10 E1\n').encode()
            gcode, package = self.exports/'job.gcode', self.exports/'job.gcode.3mf'
            gcode.write_bytes(raw)
            with zipfile.ZipFile(package, 'w') as archive:
                archive.writestr('Metadata/plate_1.gcode', raw)
                archive.writestr('Metadata/plate_1.gcode.md5', hashlib.md5(raw).hexdigest())
                archive.writestr('Metadata/project_settings.config',
                                 json.dumps(dict(initial_layer_print_height='0.2', layer_height='0.16')))
            with self.subTest(tag=tag):
                if 'Outer wall' in tag:
                    self.assertTrue(verify_project_gcode(gcode, package, expected)['verified'])
                else:
                    with self.assertRaisesRegex(ValueError, 'No actual model'):
                        verify_project_gcode(gcode, package, expected)

    def test_native_project_package_requires_its_matching_checksum(self):
        for replacement in [None, '0' * 32]:
            self.writer()
            package=self.exports/'job.gcode.3mf'
            with zipfile.ZipFile(package) as archive:
                members={name:archive.read(name) for name in archive.namelist() if not name.endswith('.md5')}
            if replacement is not None:
                members['Metadata/plate_1.gcode.md5']=replacement.encode()
            with zipfile.ZipFile(package,'w') as archive:
                for name,raw in members.items(): archive.writestr(name,raw)
            with self.assertRaisesRegex(ValueError,'checksum'):
                verify_project_gcode(self.exports/'job.gcode',package,dict(requiredMarkers=[],
                    modelBoundsXYZ=[0,0,0,10,10,1.8],minimumLayerCount=9))

    def test_thin_and_multilayer_outputs_use_independent_source_layer_policy(self):
        def verify(zs, height=.2, first=.2, *, extra='', markers=None):
            raw = ('G90\nM83\nG0 Z0\n;TYPE:Outer wall\n' + ''.join(
                f'G0 X0 Y0 Z{z}\nG1 X10 Y0 E1\nG1 X10 Y10 E1\nG1 X0 Y10 E1\n' for z in zs) + extra).encode()
            self.exports.mkdir(exist_ok=True)
            gcode, package = self.exports/'thin.gcode', self.exports/'thin.gcode.3mf'
            gcode.write_bytes(raw)
            with zipfile.ZipFile(package, 'w') as archive:
                archive.writestr('Metadata/plate_1.gcode', raw)
                archive.writestr('Metadata/plate_1.gcode.md5', hashlib.md5(raw).hexdigest())
                archive.writestr('Metadata/project_settings.config', json.dumps(dict(initial_layer_print_height=str(first), layer_height='0.16')))
            count = 1 + max(0, math.ceil((height - first) / .16 - .5 - 1e-6))
            return verify_project_gcode(gcode, package, dict(requiredMarkers=markers or [], modelBoundsXYZ=[0,0,0,10,10,height],
                minimumLayerCount=count, layerPolicy=dict(initialLayerHeightMm=first, layerHeightMm=.16)))
        result = verify([.2])
        self.assertEqual(result['layerCount'], 1)
        self.assertEqual(result['customGcodeStatus'], 'not-evaluated-no-source-markers')
        self.assertTrue(verify([.25], first=.25)['verified'])
        self.assertTrue(verify([.2,.36,.52,.68,.84], height=.85)['verified'])
        self.assertTrue(verify([.2],height=.28)['verified'])
        self.assertTrue(verify([.2,.36],height=.2802)['verified'])
        self.assertTrue(verify([.2,.36],height=.3)['verified'])
        for height in [.2802,.3]:
            with self.assertRaisesRegex(ValueError,'layer generation'):
                verify([.2],height=height)
        for zs, height, first in [([.2], .2, .25), ([.4], .2, .25), ([.2], .85, .2), ([.2,.36,.52,.68,1.2], .85, .2)]:
            with self.assertRaises(ValueError): verify(zs, height, first)
        with self.assertRaisesRegex(ValueError, 'exactly one'):
            verify([.2,.25])
        with self.assertRaisesRegex(ValueError, 'outside plate-local'):
            verify([.2], extra='G1 X50 Y50 E1\n')
        with self.assertRaisesRegex(ValueError, 'No actual model'):
            verify([])
        with self.assertRaisesRegex(ValueError, 'nonplanar'):
            verify([.2], extra='G1 X0 Y0 Z.25 E1\n')
        with self.assertRaisesRegex(ValueError,'uniform layer spacing'):
            verify([.2,.32,.44,.56,.68,.8],height=.85)
        with self.assertRaisesRegex(ValueError, 'Missing source-plate'):
            verify([.2], markers=[';SOURCE_CUSTOM'])
        verify([.2])
        package=self.exports/'thin.gcode.3mf'
        with zipfile.ZipFile(package) as archive:
            raw=archive.read('Metadata/plate_1.gcode')
        with zipfile.ZipFile(package,'w') as archive:
            archive.writestr('Metadata/plate_1.gcode',raw)
            archive.writestr('Metadata/plate_1.gcode.md5', hashlib.md5(raw).hexdigest())
            archive.writestr('Metadata/project_settings.config','{"initial_layer_print_height":"0.25","layer_height":"0.16"}')
        with self.assertRaisesRegex(ValueError,'Packaged layer height'):
            verify_project_gcode(self.exports/'thin.gcode',package,dict(requiredMarkers=[],modelBoundsXYZ=[0,0,0,10,10,.2],
                minimumLayerCount=1,layerPolicy=dict(initialLayerHeightMm=.2,layerHeightMm=.16)))

    def test_extruding_arc_cannot_hide_outside_source_bounds_at_its_endpoints(self):
        self.exports.mkdir(exist_ok=True)
        raw = b'G90\nM83\nG0 X1 Y0 Z.2\n;TYPE:Outer wall\nG2 X0 Y1 I-1 J0 E1\n'
        gcode, package = self.exports/'arc.gcode', self.exports/'arc.gcode.3mf'
        gcode.write_bytes(raw)
        with zipfile.ZipFile(package, 'w') as archive:
            archive.writestr('Metadata/plate_1.gcode', raw)
            archive.writestr('Metadata/plate_1.gcode.md5', hashlib.md5(raw).hexdigest())
            archive.writestr('Metadata/project_settings.config', '{"initial_layer_print_height":"0.2","layer_height":"0.16"}')
        expected = dict(requiredMarkers=[],modelBoundsXYZ=[0,0,0,1,1,.2],minimumLayerCount=1,
                        layerPolicy=dict(initialLayerHeightMm=.2,layerHeightMm=.16))
        with self.assertRaisesRegex(ValueError, 'outside plate-local'):
            verify_project_gcode(gcode,package,expected)
        expected['modelBoundsXYZ']=[-1,-1,0,1,1,.2]
        self.assertTrue(verify_project_gcode(gcode,package,expected)['verified'])
        def replace_raw(changed):
            gcode.write_bytes(changed)
            with zipfile.ZipFile(package,'w') as archive:
                archive.writestr('Metadata/plate_1.gcode',changed)
                archive.writestr('Metadata/plate_1.gcode.md5', hashlib.md5(changed).hexdigest())
                archive.writestr('Metadata/project_settings.config','{"initial_layer_print_height":"0.2","layer_height":"0.16"}')
        replace_raw(raw.replace(b'G2 X0 Y1',b'G2 X1 Y0'))
        self.assertTrue(verify_project_gcode(gcode,package,expected)['verified'])
        with self.assertRaisesRegex(ValueError,'outside plate-local'):
            verify_project_gcode(gcode,package,dict(expected,modelBoundsXYZ=[0,0,0,1,1,.2]))
        for changed in [raw.replace(b'G2 ',b'G90.1\nG2 '),raw.replace(b'G2 ',b'G18\nG2 '),
                        raw.replace(b'G2 ',b'G19\nG2 '),raw.replace(b'I-1 J0',b'R1'),
                        raw.replace(b'I-1 J0',b'I-1 J0 P2'),raw.replace(b'I-1 J0',b'I-1 J0 K0')]:
            replace_raw(changed)
            with self.assertRaisesRegex(ValueError,'Unsupported project arc'):
                verify_project_gcode(gcode,package,expected)


if __name__ == '__main__':
    unittest.main()
