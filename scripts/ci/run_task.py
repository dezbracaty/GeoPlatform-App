"""Run a project CMake task inside the Runner's execution guard."""

import argparse
import base64
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools' / 'journal'))
from session_repository import discover_scenarios


RESULT_PREFIX = 'GEOPLATFORM_TASK_RESULT='
BUILD_DIRECTORY_PREFIX = 'GEOPLATFORM_TASK_BUILD_DIRECTORY='
TASKS = ('regression', 'installer')


def git_environment():
    env = os.environ.copy()
    token = env.pop('GEOPLATFORM_SOURCE_TOKEN', '')
    env['GIT_TERMINAL_PROMPT'] = '0'
    if token:
        credentials = base64.b64encode(f'x-access-token:{token}'.encode()).decode()
        env.update(GIT_CONFIG_COUNT='2',
                   GIT_CONFIG_KEY_0='http.https://github.com/.extraheader',
                   GIT_CONFIG_VALUE_0=f'Authorization: Basic {credentials}',
                   GIT_CONFIG_KEY_1='credential.helper', GIT_CONFIG_VALUE_1='')
    return env


def git(path, env, *arguments):
    process = subprocess.run(
        ['git', '-C', str(path), '-c', 'submodule.recurse=false', *arguments],
        env=env, capture_output=True, text=True, encoding='utf-8', errors='replace',
    )
    if process.returncode:
        raise RuntimeError(f'Git step failed: {arguments[0]}')
    return process.stdout.strip()


def git_ref(value):
    if re.fullmatch(r'[a-fA-F0-9]{40}', value or ''):
        return value
    if not value or not re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_./-]*', value):
        raise ValueError('Invalid source ref')
    ref = value if value.startswith(('refs/heads/', 'refs/tags/')) else f'refs/heads/{value}'
    if subprocess.run(['git', 'check-ref-format', ref], stdout=subprocess.DEVNULL,
                      stderr=subprocess.DEVNULL).returncode:
        raise ValueError('Invalid source ref')
    return ref


def checked_path(root, path, *, exists=True):
    if not path.is_absolute() or not path.is_relative_to(root):
        raise ValueError('Path is outside the configured source root')
    if path.resolve(strict=exists) != path:
        raise ValueError('Redirected CI path')
    return path


def cmake(path, task_key, *arguments, variables=None, keep_log=True, result_root=None):
    env = os.environ.copy()
    env.pop('GEOPLATFORM_SOURCE_TOKEN', None)
    env['GEOPLATFORM_CI_TASK_KEY'] = task_key
    env.update(variables or {})
    result_root = result_root or path
    executable = env.get('GEOPLATFORM_CMAKE', 'cmake')
    with tempfile.TemporaryFile() as output:
        process = subprocess.run([executable, *arguments], cwd=path, env=env,
                                 stdout=output, stderr=subprocess.STDOUT)
        output.seek(0)
        receipt = None
        build_directory = None
        for line in output:
            message = line.decode('utf-8', errors='replace').strip().removeprefix('-- ')
            if message.startswith(RESULT_PREFIX):
                receipt = checked_path(result_root, Path(message.removeprefix(RESULT_PREFIX)))
            if message.startswith(BUILD_DIRECTORY_PREFIX):
                build_directory = checked_path(result_root, Path(message.removeprefix(BUILD_DIRECTORY_PREFIX)))
        log_directory = receipt.parent if receipt else build_directory
        if log_directory and keep_log:
            log_name = 'ci-configure.log' if arguments[0] == '--preset' else 'ci-command.log'
            log = checked_path(log_directory, log_directory / log_name, exists=False)
            output.seek(0)
            with log.open('wb') as target:
                shutil.copyfileobj(output, target)
    return process.returncode, receipt


def read_json(path):
    with path.open(encoding='utf-8') as source:
        return json.load(source)


def selected_revisions(app, sdk, env, *, architectures=None):
    arches = architectures or (('arm64',) if sys.platform == 'darwin' else ('AMD64',))
    revisions = set()
    for arch in arches:
        metadata = read_json(checked_path(sdk, sdk / arch / 'Release' / 'sdk-build.json'))
        revisions.add((metadata['SOURCE_STATE']['HEAD'], metadata['APP_SOURCE_STATE']['HEAD'],
                       metadata['SOURCE_REVISIONS']['OrcaSlicer']))
    if len(revisions) != 1:
        raise ValueError('Selected SDK slots disagree on host, App or OrcaSlicer sources')
    host_sha, sdk_app_sha, sdk_orca_sha = revisions.pop()
    app_sha = git(app, env, 'rev-parse', 'HEAD')
    orca_sha = git(app / 'ThirdParty' / 'OrcaSlicer', env, 'rev-parse', 'HEAD')
    if (app_sha, orca_sha) != (sdk_app_sha, sdk_orca_sha):
        raise ValueError('Selected SDK was built for a different App or OrcaSlicer candidate')
    return {'host_sha': host_sha, 'app_sha': app_sha, 'libslicer_sha': orca_sha,
            'sdk_sha': git(sdk, env, 'rev-parse', 'HEAD')}


def result(task_key, receipt, execution, summary, installer=None, *, cleanup_expected=False):
    response = {'task_key': task_key, 'execution': execution, 'artifacts': [],
                'cleanup_expected': cleanup_expected}
    if receipt is None:
        return response
    public_summary = checked_path(receipt.parent, receipt.parent / 'ci-summary.json', exists=False)
    public_summary.write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    artifacts = [{'role': 'summary', 'path': public_summary.name}]
    if installer is not None:
        artifacts.append({'role': 'installer', 'path': installer.name})
    return dict(response, artifact_root=str(receipt.parent), artifacts=artifacts)


def source_inputs(root, args, env):
    # Validate required workflow inputs before CMake can change any checkout.
    refs = {'APP_REF': git_ref(args.source_ref), 'SDK_REF': git_ref(args.dependency_ref),
            'TEST_ASSETS_REF': '', 'GEOPLATFORM_TEST_ASSETS_SHA': ''}
    if args.task == 'regression':
        refs['TEST_ASSETS_REF'] = git_ref(args.test_assets_ref)
    if os.environ.get('LIBSLICER_REF'):
        refs['LIBSLICER_REF'] = git_ref(os.environ['LIBSLICER_REF'])
    control = Path(os.environ.get('GEOPLATFORM_CI_CONTROL_ROOT') or os.environ['GITHUB_WORKSPACE'])
    checked_path(control, control)
    app = checked_path(root, root / 'App', exists=False)
    sdk = checked_path(root, root / 'SDK', exists=False)
    # Pass the read credential only to the fixed controller's Git initializer.
    # CMake removes it before configuring the selected product.
    refs['GEOPLATFORM_SOURCE_GIT_AUTH'] = env.get('GIT_CONFIG_VALUE_0', '')
    return control, app, sdk, refs


def journal_succeeded(journal, assets):
    planned, cases = journal.get('plannedCases'), journal.get('cases')
    version = journal.get('schemaVersion')
    if (journal.get('assetsRoot') != str(assets) or type(version) is not int or version != 1
            or journal.get('candidateCollection') or journal.get('cancelled')
            or journal.get('error') or journal.get('cleanupError')
            or journal.get('selectionScope') != 'all'
            or not isinstance(planned, list) or not isinstance(cases, list)
            or journal.get('notRunCases') != []):
        return False
    for field, rows in (('plannedCaseCount', planned), ('completedCaseCount', cases)):
        if type(journal.get(field)) is not int or journal[field] != len(rows):
            return False
    expected = [path.name for path in discover_scenarios(assets / 'scenarios')]
    if planned != expected:
        return False
    return (journal.get('status') == 'passed' and journal.get('executionStatus') == 'passed'
            and 'skipReason' not in journal and journal.get('runComplete') is True and bool(planned)
            and len(planned) == len(cases)
            and all(isinstance(row, dict) and row.get('id') == name and row.get('status') == 'passed'
                    for name, row in zip(planned, cases)))


def run_regression(root, args, env):
    control, app, sdk, refs = source_inputs(root, args, env)
    assets = checked_path(app, app / 'tests' / 'TestAssets', exists=False)
    status, receipt = cmake(control, args.task_key, '--workflow', '--preset', args.preset,
                            variables=refs, result_root=app)
    if receipt is None:
        return result(args.task_key, None, 'failed', {})
    summary = read_json(receipt)
    if (not isinstance(summary, dict) or summary.get('task_key') != args.task_key
            or type(summary.get('journal_verified')) is not bool
            or any(type(summary.get(key)) is not int for key in ('native_exit', 'journal_exit'))):
        return result(args.task_key, None, 'failed', {})
    native_junit = checked_path(receipt.parent, receipt.parent / 'ci-native.xml', exists=False)
    native_rows = list(ET.parse(native_junit).iter('testcase')) if native_junit.is_file() else []
    journal_pointer = checked_path(receipt.parent, receipt.parent / 'ci-journal.json', exists=False)
    journal = {}
    journal_verified = False
    if journal_pointer.is_file():
        journal_root = checked_path(app, app / 'output' / 'regression')
        journal_result = read_json(journal_pointer)
        if (isinstance(journal_result, dict) and journal_result.get('task_key') == args.task_key
                and type(journal_result.get('full_passed')) is bool
                and isinstance(journal_result.get('session'), str)):
            session = checked_path(journal_root, Path(journal_result['session']))
            report = checked_path(session, session / 'summary.json').read_bytes()
            journal = json.loads(report)
            journal_verified = (journal_result['full_passed']
                                and journal_result.get('summary_sha256') == hashlib.sha256(report).hexdigest())
    if not isinstance(journal, dict):
        journal = {}
    native_failed = sum(row.find('failure') is not None or row.find('error') is not None
                        for row in native_rows)
    successful = (status == 0 and summary['journal_verified'] and journal_verified
                  and bool(native_rows) and not native_failed and journal_succeeded(journal, assets)
                  and summary['native_exit'] == 0 and summary['journal_exit'] == 0
                  and not (sys.platform == 'darwin' and os.environ.get('GEOPLATFORM_REGRESSION_CASES')))
    execution = 'success' if successful else 'failed'
    planned = journal.get('plannedCases')
    planned = planned if isinstance(planned, list) else []
    cases = journal.get('cases')
    cases = [row for row in cases if isinstance(row, dict)] if isinstance(cases, list) else []
    public = {
        'execution': execution,
        'native_exit': summary['native_exit'],
        'native_tests': len(native_rows),
        'native_failed': native_failed,
        'journal_exit': summary['journal_exit'],
        'journal_verified': journal_verified and summary['journal_verified'],
        'journal_status': journal.get('status'),
        'journal_cases': len(planned),
        'journal_completed_cases': len(cases),
        'journal_outcomes': dict(Counter(
            row['status'] if row.get('status') in ('passed', 'failed', 'blocked', 'not_verified')
            else 'other' for row in cases
        )),
        'test_assets_sha': git(assets, env, 'rev-parse', 'HEAD'),
    }
    public.update(selected_revisions(app, sdk, env))
    if journal.get('status') == 'skipped':
        public['journal_skip_reason'] = journal.get('skipReason')
    if sys.platform == 'darwin':
        public.update(planned_cases=planned,
                      selection_scope=journal.get('selectionScope'))
    return result(args.task_key, receipt, execution, public)


def run_installer(root, args, env):
    control, app, sdk, refs = source_inputs(root, args, env)
    try:
        status, receipt = cmake(control, args.task_key, '--workflow', '--preset', args.preset,
                                variables=refs, result_root=app)
        if receipt is None:
            return result(args.task_key, None, 'failed', {})
        installer_result = read_json(receipt)
        if installer_result.get('task_key') != args.task_key:
            return result(args.task_key, None, 'failed', {}, cleanup_expected=True)
        if status or 'installer' not in installer_result:
            return result(args.task_key, receipt, 'failed', {'execution': 'failed'}, cleanup_expected=True)
        installer = checked_path(receipt.parent, receipt.parent / installer_result['installer'])
        with installer.open('rb') as package:
            digest = hashlib.file_digest(package, 'sha256').hexdigest()
        if digest == installer_result['sha256']:
            public = {'execution': 'success', 'sha256': digest}
            if sys.platform == 'darwin':
                audit = read_json(checked_path(receipt.parent, receipt.parent / 'report.json'))
                expected_architectures = {'installer': ['arm64', 'x86_64'],
                                          'installer-arm64': ['arm64'],
                                          'installer-x86_64': ['x86_64']}[args.preset]
                public.update(selected_revisions(app, sdk, env, architectures=expected_architectures))
                slot_manifests = {}
                for arch in expected_architectures:
                    manifest = checked_path(sdk, sdk / arch / 'Release' / 'sdk-manifest.json')
                    slot_manifests[arch] = hashlib.sha256(manifest.read_bytes()).hexdigest()
                if (audit.get('status') != 'passed' or audit.get('configuration') != 'Release'
                        or audit.get('architectures') != expected_architectures
                        or audit.get('sourceCommit') != public['app_sha'] or audit.get('sourceDirectory') != str(app)
                        or audit.get('sdkRoot') != str(sdk) or audit.get('sdkSlotManifests') != slot_manifests):
                    raise ValueError('macOS audit does not match the selected App, SDK and installer preset')
                public.update(architectures=audit['architectures'], binaries=len(audit['binaries']))
            else:
                public.update(selected_revisions(app, sdk, env))
            return result(args.task_key, receipt, 'success', public,
                          installer, cleanup_expected=True)
    except (OSError, ValueError, KeyError):
        pass
    return result(args.task_key, None, 'failed', {}, cleanup_expected=True)


def finish(root, args):
    cleanup = 'skipped'
    if args.task == 'installer':
        app = checked_path(root, root / 'App')
        control = Path(os.environ.get('GEOPLATFORM_CI_CONTROL_ROOT') or os.environ['GITHUB_WORKSPACE'])
        checked_path(control, control)
        if (app / 'cmake' / 'InstallerTask.cmake').is_file():
            status, _ = cmake(control, args.task_key, '--build', '--preset', args.preset,
                              '--target', 'GeoPlatform_installer_cleanup', keep_log=False, result_root=app)
            cleanup = 'failed' if status else 'success'
    return {'task_key': args.task_key, 'cleanup': cleanup}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('phase', choices=('produce', 'finish'))
    parser.add_argument('--task', required=True, choices=TASKS)
    parser.add_argument('--task-key', required=True)
    parser.add_argument('--preset', required=True)
    parser.add_argument('--source-ref')
    parser.add_argument('--dependency-ref')
    parser.add_argument('--test-assets-ref')
    args = parser.parse_args()
    try:
        if not re.fullmatch(rf'\d+-\d+-\d+-{args.task}', args.task_key):
            raise ValueError('Invalid task identity')
        if not re.fullmatch(r'[a-zA-Z0-9][a-zA-Z0-9_-]*', args.preset):
            raise ValueError('Invalid CMake preset')
        root = Path(os.environ['GEOPLATFORM_CI_SOURCE_ROOT'])
        if not root.is_absolute() or root.resolve(strict=True) != root:
            raise ValueError('Invalid GeoPlatform CI source root')
        if args.phase == 'finish':
            response = finish(root, args)
        else:
            task = run_regression if args.task == 'regression' else run_installer
            response = task(root, args, git_environment())
    except (OSError, ValueError, RuntimeError, KeyError, TypeError, ET.ParseError):
        if args.phase == 'finish':
            response = {'task_key': args.task_key, 'cleanup': 'failed'}
        else:
            response = result(args.task_key, None, 'failed', {})
    print(json.dumps(response))


if __name__ == '__main__':
    main()
