"""Check source selection, fixed-control execution and product receipt boundaries."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('source_ci', ROOT / 'scripts/ci/run_task.py')
ci = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ci)
KEY = '1-2-1-regression'


class RegressionSources(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.control = self.root / 'control'
        self.control.mkdir()
        self.source = self.root / 'source'
        self.source.mkdir()
        self.app = self.source / 'App'
        self.args = argparse.Namespace(task='regression', task_key=KEY, preset='regression',
            source_ref='feature/candidate', dependency_ref='b' * 40, test_assets_ref='macmini')
        self.environment = patch.dict(os.environ, GITHUB_WORKSPACE=str(self.control),
            GPLATFORM_CI_CONTROL_ROOT=str(self.control), LIBSLICER_REF='')
        self.environment.start()
        self.addCleanup(self.environment.stop)

    def test_workflow_defaults_to_main_for_both_platforms(self):
        workflow = (ROOT / '.github/workflows/run-regression.yml').read_text(encoding='utf-8')
        self.assertRegex(workflow, r'(?m)^      test_assets_ref:\n(?:^        .*\n)*?^        default: main$')
        self.assertEqual(workflow.count('test-assets-ref: ${{ inputs.test_assets_ref }}'), 2)

    def test_required_assets_ref_rejected_before_cmake_or_git_mutation(self):
        for value in (None, '', ' ', '\t\n', '--invalid', 'branch~1', 'bad..ref'):
            with self.subTest(value=value), patch.object(ci, 'cmake') as cmake:
                self.args.test_assets_ref = value
                with self.assertRaises(ValueError):
                    ci.run_regression(self.source, self.args, {})
                cmake.assert_not_called()
                self.assertEqual(list(self.source.iterdir()), [])

    def test_existing_ref_syntax_and_installer_does_not_select_assets(self):
        for ref, expected in [('macmini', 'refs/heads/macmini'), ('refs/tags/v1', 'refs/tags/v1'),
                              ('a' * 40, 'a' * 40)]:
            self.assertEqual(ci.git_ref(ref), expected)
        self.args.task = 'installer'
        self.args.test_assets_ref = 'must-not-be-used'
        control, app, sdk, refs = ci.source_inputs(self.source, self.args, {})
        self.assertEqual((control, app, sdk), (self.control, self.app, self.source / 'SDK'))
        self.assertEqual(refs['TEST_ASSETS_REF'], '')

    def test_real_produce_entry_rejects_blank_assets_without_creating_product(self):
        for value in ('', ' \t '):
            process = subprocess.run([sys.executable, str(ROOT / 'scripts/ci/run_task.py'),
                'produce', '--task', 'regression', '--task-key', KEY, '--preset', 'regression',
                '--source-ref', self.args.source_ref, '--dependency-ref', self.args.dependency_ref,
                '--test-assets-ref', value], env=dict(os.environ, GPLATFORM_CI_SOURCE_ROOT=str(self.source)),
                capture_output=True, text=True, check=True)
            self.assertEqual(json.loads(process.stdout)['execution'], 'failed')
            self.assertEqual(list(self.source.iterdir()), [])

    def test_asset_preflight_never_prepares_missing_or_unknown_directory_without_ref(self):
        self.app.mkdir()
        script = self.root / 'assets.cmake'
        script.write_text(f'include("{ROOT.as_posix()}/cmake/thirdparty/fetch_test_assets.cmake")\n'
                          f'_test_assets_prepare("{self.app.as_posix()}")\n')
        assets = self.app / 'tests/TestAssets'
        for old_sha in ('', 'a' * 40):
            process = subprocess.run([shutil.which('cmake'), f'-DGPLATFORM_TEST_ASSETS_SHA={old_sha}',
                '-P', str(script)], capture_output=True, text=True)
            self.assertNotEqual(process.returncode, 0)
            self.assertIn('Regression requires ready test assets', process.stderr)
            self.assertEqual(list(self.app.iterdir()), [])
        assets.mkdir(parents=True)
        marker = assets / '.keep'
        marker.write_text('existing data')
        process = subprocess.run([shutil.which('cmake'), '-P', str(script)], capture_output=True, text=True)
        self.assertNotEqual(process.returncode, 0)
        self.assertEqual(list(assets.iterdir()), [marker])
        self.assertEqual(marker.read_text(), 'existing data')

    def test_cmake_preserves_canonical_orca_bytes_when_windows_git_uses_crlf(self):
        repository = self.source / 'Orca'
        repository.mkdir()
        def git(*arguments):
            return subprocess.check_output(['git', '-C', str(repository), *arguments], text=True).strip()
        git('init', '--quiet')
        git('config', 'user.name', 'Test')
        git('config', 'user.email', 'test@example.invalid')
        (repository / 'source.cpp').write_bytes(b'first\nsecond\n')
        git('add', '.')
        git('commit', '--quiet', '-m', 'Fixture')
        git('config', 'core.autocrlf', 'true')
        (repository / 'source.cpp').unlink()
        git('checkout', '--', 'source.cpp')
        self.assertEqual((repository / 'source.cpp').read_bytes(), b'first\r\nsecond\r\n')
        script = self.root / 'normalize.cmake'
        script.write_text(f'include("{ROOT.as_posix()}/cmake/GPlatformBuildInputs.cmake")\n'
                          f'find_package(Git REQUIRED)\n_gplatform_prepare_orca("{repository.as_posix()}")\n')
        process = subprocess.run([shutil.which('cmake'), '-P', str(script)], capture_output=True, text=True)
        self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
        self.assertEqual((repository / 'source.cpp').read_bytes(), b'first\nsecond\n')
        self.assertEqual(git('status', '--porcelain'), '')

    def test_regression_executes_fixed_control_and_forwards_only_source_inputs(self):
        for asset_ref in ('main', 'candidate-assets'):
            with self.subTest(asset_ref=asset_ref), patch.dict(os.environ, LIBSLICER_REF='feature/slicer'), \
                    patch.object(ci, 'cmake', return_value=(1, None)) as cmake, \
                    patch.object(ci, 'git') as git:
                self.args.test_assets_ref = asset_ref
                response = ci.run_regression(self.source, self.args,
                    {'GIT_CONFIG_VALUE_0': 'private-header'})
                self.assertEqual(response['execution'], 'failed')
                git.assert_not_called()
                cmake.assert_called_once_with(self.control, KEY, '--workflow', '--preset', 'regression',
                    result_root=self.app, variables=dict(APP_REF='refs/heads/feature/candidate',
                        SDK_REF='b' * 40, TEST_ASSETS_REF=f'refs/heads/{asset_ref}',
                        LIBSLICER_REF='refs/heads/feature/slicer', GPLATFORM_TEST_ASSETS_SHA='',
                        GPLATFORM_SOURCE_GIT_AUTH='private-header'))

    def test_cmake_receipts_belong_to_product_not_controller_or_sibling(self):
        self.app.mkdir()
        build = self.app / 'build-Release'
        build.mkdir()
        receipt = build / 'ci-regression.json'
        receipt.write_text('{}')
        launcher = self.control / 'cmake.py'
        launcher.write_text('import os\nprint("-- GPLATFORM_TASK_RESULT=" + os.environ["FIXTURE_RECEIPT"])\n')
        with patch.dict(os.environ, GPLATFORM_CMAKE=sys.executable, FIXTURE_RECEIPT=str(receipt)):
            status, actual = ci.cmake(self.control, KEY, str(launcher),
                                      result_root=self.app)
            self.assertEqual((status, actual), (0, receipt))
            self.assertTrue((build / 'ci-command.log').is_file())
            with patch.dict(os.environ, FIXTURE_RECEIPT=str(launcher)):
                with self.assertRaises(ValueError):
                    ci.cmake(self.control, KEY, str(launcher), result_root=self.app)

    def regression_receipts(self):
        testing = self.app / 'build-Release/Testing'
        testing.mkdir(parents=True)
        session = self.app / 'output/regression/session'
        session.mkdir(parents=True)
        receipt = testing / 'ci-regression.json'
        receipt.write_text(json.dumps(dict(task_key=KEY, native_exit=0, journal_exit=0)))
        (testing / 'ci-native.xml').write_text('<testsuite><testcase name="native"/></testsuite>')
        (testing / 'ci-journal.json').write_text(json.dumps(dict(task_key=KEY, session=str(session))))
        return receipt, session / 'summary.json'

    def run_with_receipts(self, receipt, platform, *, selected='', workflow_exit=0):
        with patch.object(ci.sys, 'platform', platform), \
                patch.dict(os.environ, GPLATFORM_REGRESSION_CASES=selected), \
                patch.object(ci, 'cmake', return_value=(workflow_exit, receipt)), \
                patch.object(ci, 'git', side_effect=['a' * 40, 'b' * 40, 'c' * 40]):
            return ci.run_regression(self.source, self.args, {})

    def test_windows_and_mac_collect_only_current_product_results(self):
        receipt, journal = self.regression_receipts()
        journal.write_text(json.dumps(dict(schemaVersion=1, assetsRoot=str(self.app / 'tests/TestAssets'),
            status='passed', executionStatus='passed', selectionScope='all', runComplete=True, notRunCases=[],
            plannedCaseCount=1, completedCaseCount=1, plannedCases=['case'], cases=[dict(id='case', status='passed')])))
        for platform in ('win32', 'darwin'):
            with self.subTest(platform=platform):
                response = self.run_with_receipts(receipt, platform)
                self.assertEqual(response['execution'], 'success')
                summary = ci.read_json(receipt.parent / 'ci-summary.json')
                self.assertEqual(summary['test_assets_sha'], 'c' * 40)
                self.assertEqual(summary['journal_cases'], 1)
                self.assertNotIn(str(self.root), json.dumps(summary))
        self.assertEqual(self.run_with_receipts(receipt, 'darwin', selected='case')['execution'], 'success')
        self.assertEqual(self.run_with_receipts(receipt, 'darwin', selected='other')['execution'], 'failed')
        complete = ci.read_json(journal)
        for changes in ({'runComplete': False}, {'status': 'needs_review'},
                        {'cases': [{'id': 'wrong', 'status': 'passed'}]}, {'cases': [{'id': 'case', 'status': 'failed'}]}):
            with self.subTest(changes=changes):
                journal.write_text(json.dumps(dict(complete, **changes)))
                self.assertEqual(self.run_with_receipts(receipt, 'win32')['execution'], 'failed')
        receipt.write_text(json.dumps(dict(task_key='another-run', native_exit=0, journal_exit=0)))
        self.assertEqual(self.run_with_receipts(receipt, 'win32')['artifacts'], [])

    def test_zero_scenario_ci_skip_requires_exact_current_evidence_on_both_platforms(self):
        receipt, journal = self.regression_receipts()
        empty = dict(schemaVersion=1, assetsRoot=str(self.app / 'tests/TestAssets'), status='skipped',
            executionStatus='skipped', skipReason='no_scenarios', selectionScope='all', runComplete=False,
            plannedCaseCount=0, completedCaseCount=0, plannedCases=[], cases=[], notRunCases=[])
        for platform in ('win32', 'darwin'):
            with self.subTest(platform=platform):
                journal.write_text(json.dumps(empty))
                self.assertEqual(self.run_with_receipts(receipt, platform)['execution'], 'success')
                public = ci.read_json(receipt.parent / 'ci-summary.json')
                self.assertEqual((public['journal_status'], public['journal_skip_reason']), ('skipped', 'no_scenarios'))
                self.assertEqual((public['journal_cases'], public['journal_completed_cases'], public['journal_outcomes']), (0, 0, {}))
                self.assertEqual(self.run_with_receipts(receipt, platform, workflow_exit=1)['execution'], 'failed')
                for bad in ({'status': 'passed', 'executionStatus': 'passed', 'runComplete': True},
                            {'skipReason': 'other'}, {'selectionScope': 'explicit'}, {'plannedCases': ['a']},
                            {'completedCaseCount': False}, {'cases': [{'status': 'passed'}]}, {'cases': None},
                            {'schemaVersion': True}, {'assetsRoot': str(self.root)}, {'runComplete': True},
                            {'cleanupError': 'not clean'}):
                    with self.subTest(bad=bad):
                        journal.write_text(json.dumps(dict(empty, **bad)))
                        self.assertEqual(self.run_with_receipts(receipt, platform)['execution'], 'failed')
        journal.write_text(json.dumps(empty))
        self.assertEqual(self.run_with_receipts(receipt, 'darwin', selected='missing')['execution'], 'failed')
        native = receipt.parent / 'ci-native.xml'
        good_native = native.read_text()
        for platform in ('win32', 'darwin'):
            for status, expected in (('skipped', 'success'), ('failure', 'failed'), ('error', 'failed')):
                with self.subTest(platform=platform, native_result=status):
                    native.write_text(f'<testsuite><testcase name="native"/>'
                                      f'<testcase name="optional"><{status}/></testcase></testsuite>')
                    self.assertEqual(self.run_with_receipts(receipt, platform)['execution'], expected)
        native.unlink()
        self.assertEqual(self.run_with_receipts(receipt, 'win32')['execution'], 'failed')
        native.write_text(good_native)
        receipt.write_text(json.dumps(dict(task_key=KEY, native_exit=8, journal_exit=0)))
        self.assertEqual(self.run_with_receipts(receipt, 'win32')['execution'], 'failed')
        receipt.write_text(json.dumps(dict(task_key=KEY, native_exit=0, journal_exit=0)))
        (receipt.parent / 'ci-journal.json').unlink()
        self.assertEqual(self.run_with_receipts(receipt, 'win32')['execution'], 'failed')


if __name__ == '__main__':
    unittest.main()
