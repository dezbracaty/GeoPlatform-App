import base64
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts/ci'))
from run_task import freeze, verify
from runner_checkout import checkout, git_settings
from run_queue import guard, preflight


class FrozenTaskTests(unittest.TestCase):
    app, host, sdk, assets, control = (char * 40 for char in 'abcde')
    identity = dict(run='gh-42-123', attempt='2', workflow_sha=control)
    settings = dict(kind='regression', platform='macos', app_repository='org/app',
                    host_repository='org/host', app_ref=app, host_ref=host, macos_sdk_ref=sdk,
                    macos_test_assets_ref=assets)

    def test_selected_candidate_and_stale_attempt(self):
        paths = []

        def request(method, path):
            paths.append(path)
            if 'contents/App?' in path:
                return 200, dict(sha=self.app, submodule_git_url='https://github.com/org/app')
            if 'sdk-repository.json' in path:
                return 200, dict(type='file', encoding='base64',
                                 content=base64.b64encode(b'{"repository":"org/sdk"}').decode())
            return 200, dict(sha=path.rsplit('/', 1)[-1])

        with patch('run_task.test_assets_repository', return_value='org/assets'):
            api = type('API', (), {'request': staticmethod(request)})
            value = freeze(api, self.settings, self.identity)
            self.assertEqual(verify(value, self.identity, 'regression', 'macos'),
                             dict(sdk_sha=self.sdk, sdk_ref=self.sdk, assets_sha=self.assets, assets_ref=self.assets))
            with self.assertRaisesRegex(RuntimeError, 'stale'):
                verify(value, dict(self.identity, attempt='3'), 'regression', 'macos')
        self.assertEqual(len(paths), 6)
        self.assertTrue(all('windows' not in path for path in paths))

    def test_host_mismatch_stops_before_sdk_or_assets(self):
        def request(method, path):
            if 'contents/App?' in path:
                return 200, dict(sha='f' * 40, submodule_git_url='https://github.com/org/app')
            if '/commits/' in path:
                return 200, dict(sha=path.rsplit('/', 1)[-1])
            self.fail(f'Unexpected dependency lookup {path}')

        with self.assertRaisesRegex(RuntimeError, f'{self.host}.*{"f" * 40}.*{self.app}'):
            freeze(type('API', (), {'request': staticmethod(request)}), self.settings, self.identity)

    def test_exact_cached_checkout_and_byte_attributes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            source = Path(__file__).resolve().parents[2]
            repo = root / 'source'
            subprocess.run(['git', 'clone', '-q', '--no-checkout', str(source), str(repo)], check=True)
            sha = subprocess.check_output(['git', '-C', str(repo), 'rev-parse', 'HEAD'], text=True).strip()
            config = root / 'gitconfig'
            config.write_text('[core]\n\tautocrlf = true\n')
            for platform in ('macos', 'windows'):
                env = git_settings(root, platform, 'installer', base=dict(os.environ, GIT_CONFIG_GLOBAL=str(config),
                                                                          GIT_CONFIG_NOSYSTEM='1'))
                with patch.dict(os.environ, env, clear=True):
                    checkout(root, 'source', str(source), sha)
                    (repo / '.gitattributes').write_text('explicit.txt text eol=crlf\n')
                    (repo / 'explicit.txt').write_bytes(b'attribute controlled\n')
                    (repo / 'ordinary.txt').write_bytes(b'int value;\n')
                    subprocess.run(['git', '-C', str(repo), 'add', '.gitattributes', 'ordinary.txt', 'explicit.txt'],
                                   check=True, capture_output=True)
                    for name in ('ordinary.txt', 'explicit.txt'):
                        (repo / name).unlink()
                    subprocess.run(['git', '-C', str(repo), 'checkout-index', 'ordinary.txt', 'explicit.txt'], check=True)
                    self.assertEqual((repo / 'ordinary.txt').read_bytes(), b'int value;\n')
                    self.assertEqual((repo / 'explicit.txt').read_bytes(), b'attribute controlled\r\n')
                    subprocess.run(['git', '-C', str(repo), 'reset', '--hard', '-q'], check=True)

    def test_windows_trust_only_owned_checkouts(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            allowed = root / 'host-source/ThirdParty/SmoothUI'
            other = root / 'host-source/ThirdParty/other'
            for path in (allowed, other):
                path.mkdir(parents=True)
                subprocess.run(['git', '-C', str(path), 'init', '-q'], check=True)
            base = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM='1',
                        GIT_CONFIG_COUNT='0', GIT_TEST_ASSUME_DIFFERENT_OWNER='1')
            command = lambda path: ['git', '-C', str(path), 'rev-parse', '--show-toplevel']
            rejected = subprocess.run(command(allowed), env=base, capture_output=True)
            self.assertIn(b'dubious ownership', rejected.stderr)
            env = git_settings(root, 'windows', 'regression', base=base)
            self.assertEqual(subprocess.run(command(allowed), env=env, capture_output=True).returncode, 0)
            self.assertNotEqual(subprocess.run(command(other), env=env, capture_output=True).returncode, 0)

    def test_guard_uses_only_current_attempt_and_accepts_busy_runner(self):
        requests = []

        def request(method, path):
            requests.append((method, path))
            if '/runners?' in path:
                return 200, {'runners': [dict(name='fixture', status='online', busy=True, labels=[{'name': 'MACOS'}])]}
            return 200, {'jobs': [dict(name='regression / regression-macos', status='in_progress')]}

        api = type('API', (), {'request': staticmethod(request)})
        with patch.dict(os.environ, dict(MACOS_LABELS='["macOS"]', GITHUB_RUN_ID='123', GITHUB_RUN_ATTEMPT='2',
                                        EXPECTED_JOBS='["regression-macos"]', PREPARED_AT='1')):
            self.assertEqual(preflight(api, 'org/app', ['macos']), {'include': [dict(platform='macos', labels=['macOS'])]})
            guard(api, 'org/app')
        self.assertIn('/runs/123/attempts/2/jobs?', requests[-1][1])

    def test_guard_on_expired_partial_matrix_cancels_only_current_attempt(self):
        for active in (2, 3):
            requests = []

            def request(method, path):
                requests.append((method, path))
                if '/jobs?' in path:
                    return 200, {'jobs': [dict(name='regression-macos', status='completed')]}
                if method == 'GET':
                    return 200, dict(run_attempt=active, status='in_progress')
                return 202, None

            api = type('API', (), {'request': staticmethod(request)})
            with patch.dict(os.environ, dict(GITHUB_RUN_ID='123', GITHUB_RUN_ATTEMPT='2',
                    EXPECTED_JOBS='["regression-macos","regression-windows"]', PREPARED_AT='1')):
                with self.assertRaises(TimeoutError):
                    guard(api, 'org/app')
            posts = [path for method, path in requests if method == 'POST']
            self.assertEqual(posts, ['/repos/org/app/actions/runs/123/cancel'] if active == 2 else [])

    def test_public_workflow_contracts(self):
        directory = Path(__file__).resolve().parents[2] / '.github/workflows'
        expected = {
            'build-sdk': ('Build SDK', 'build', 'sdk-build', 'windows', {'app_ref', 'host_ref', 'platform'}),
            'build-installer': ('Build Installer', 'build', 'app-build', 'windows',
                                {'app_ref', 'platform', 'macos_sdk_ref', 'windows_sdk_ref'}),
            'run-regression': ('Run Regression', 'regression', 'regression', 'all',
                               {'app_ref', 'host_ref', 'platform', 'macos_sdk_ref', 'windows_sdk_ref',
                                'macos_test_assets_ref', 'windows_test_assets_ref'}),
        }
        self.assertEqual({p.stem for p in directory.glob('*.yml')}, {*expected, 'pr-checks'})
        for file, (title, job, job_name, default, parameters) in expected.items():
            config = yaml.load((directory / (file + '.yml')).read_text(), Loader=yaml.BaseLoader)
            self.assertEqual(config['name'], title)
            inputs = config['on']['workflow_dispatch']['inputs']
            self.assertEqual(set(inputs), parameters)
            self.assertEqual(inputs['platform']['default'], default)
            self.assertEqual(set(inputs['platform']['options']), {'macos', 'windows', 'all'})
            runner = config['jobs'][job]
            self.assertTrue(runner['name'].startswith(job_name + '-'))
            self.assertEqual(runner['strategy']['fail-fast'], 'false')
            self.assertIn('github.run_attempt', runner['if'])
            self.assertTrue(all('path:' not in step.get('run', '') for step in runner['steps']))
            if file == 'run-regression':
                call_inputs = config['on']['workflow_call']['inputs']
                for platform in ('macos', 'windows'):
                    name = f'{platform}_test_assets_ref'
                    self.assertEqual(inputs[name]['default'], 'main')
                    self.assertEqual(call_inputs[name]['default'], 'main')
            if file == 'build-sdk':
                steps = {step.get('name'): step for step in runner['steps']}
                self.assertIn('Build and export selected SDK', steps)
                sdk = steps['Upload SDK delivery evidence']['with']
                self.assertEqual(sdk['retention-days'], '7')
                self.assertEqual(sdk['include-hidden-files'], 'true')
                self.assertEqual([row.rsplit('/', 1)[-1] for row in sdk['path'].splitlines()],
                                 ['SDK', 'source-receipt.json', 'package-manifest.json'])


if __name__ == '__main__':
    unittest.main()
