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


ORGANIZATION = 'https://github.com/dezbracaty/'
RESULT_PREFIX = 'GPLATFORM_TASK_RESULT='
BUILD_DIRECTORY_PREFIX = 'GPLATFORM_TASK_BUILD_DIRECTORY='
TASKS = ('regression', 'installer')


def git_environment():
    env = os.environ.copy()
    token = env.pop('GPLATFORM_SOURCE_TOKEN', '')
    env['GIT_TERMINAL_PROMPT'] = '0'
    if token:
        credentials = base64.b64encode(f'x-access-token:{token}'.encode()).decode()
        env.update(GIT_CONFIG_COUNT='2',
                   GIT_CONFIG_KEY_0='http.https://github.com/.extraheader',
                   GIT_CONFIG_VALUE_0=f'Authorization: Basic {credentials}',
                   GIT_CONFIG_KEY_1='credential.helper', GIT_CONFIG_VALUE_1='')
    return env


def git(path, env, *arguments, input_data=None, allow_missing=False):
    process = subprocess.run(
        ['git', '-C', str(path), '-c', 'submodule.recurse=false', *arguments],
        env=env, capture_output=True, text=True, encoding='utf-8', errors='replace',
        input=input_data,
    )
    if process.returncode and not (allow_missing and process.returncode == 1):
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


def checkout(root, path, repository, ref, env, *, initialize=False):
    checked_path(root, path, exists=not initialize)
    url = ORGANIZATION + repository
    if initialize and not (path / '.git').exists():
        path.mkdir(parents=True, exist_ok=True)
        if any(path.iterdir()):
            raise ValueError('Refusing to initialize a nonempty checkout')
        git(path, env, 'init')
        git(path, env, 'remote', 'add', 'origin', url + '.git')
    if (Path(git(path, env, 'rev-parse', '--show-toplevel')).resolve() != path
            or git(path, env, 'remote', 'get-url', 'origin').removesuffix('.git') != url):
        raise ValueError('Unexpected checkout root or remote')
    git(path, env, 'fetch', '--no-tags', 'origin', git_ref(ref))
    commit = git(path, env, 'rev-parse', '--verify', 'FETCH_HEAD^{commit}')
    options = ['--detach']
    if initialize and not git(path, env, 'rev-parse', '--verify', '--quiet', 'HEAD', allow_missing=True):
        # A cancelled first checkout can leave files before it installs its index.
        options.append('--force')
    git(path, env, 'checkout', *options, commit)
    return commit


def prepare_orca_sources(root, app, env):
    fork = checked_path(root, app / 'ThirdParty' / 'OrcaSlicer')
    policy = git(fork, env, 'config', '--local', '--get-regexp',
                 r'^core\.(autocrlf|eol)$', allow_missing=True)
    if (set(policy.splitlines()) == {'core.autocrlf false', 'core.eol lf'}
            and not git(fork, env, 'status', '--porcelain', '--untracked-files=no')):
        return
    # The SDK records the bytes of its checked-out files, including line endings.
    crlf_files = []
    for entry in git(fork, env, 'ls-files', '--eol', '-z').split('\0'):
        flags, separator, name = entry.partition('\t')
        if separator and flags.startswith('i/lf ') and 'w/crlf ' in flags and 'eol=crlf' not in flags:
            crlf_files.append(name)
    if git(fork, env, '-c', 'core.autocrlf=true', 'diff', '--name-only', 'HEAD'):
        raise ValueError('Refusing to replace modified OrcaSlicer sources')
    git_dir = checked_path(root, Path(git(fork, env, 'rev-parse', '--absolute-git-dir')))
    flags = ('-c', 'core.autocrlf=false', '-c', 'core.eol=lf')
    # Build a clean index from HEAD so no cached CRLF file size survives the conversion.
    with tempfile.TemporaryDirectory(prefix='ci-index-', dir=git_dir) as directory:
        temporary_index = Path(directory) / 'index'
        index = env | {'GIT_INDEX_FILE': str(temporary_index)}
        git(fork, index, 'read-tree', 'HEAD')
        if crlf_files:
            git(fork, index, *flags, 'checkout-index', '--force', '--index', '--stdin', '-z',
                input_data='\0'.join(crlf_files) + '\0')
        git(fork, index, *flags, 'update-index', '--refresh')
        temporary_index.replace(checked_path(git_dir, git_dir / 'index'))
    git(fork, env, 'config', '--local', 'core.autocrlf', 'false')
    git(fork, env, 'config', '--local', 'core.eol', 'lf')


def cmake(path, task_key, *arguments, variables=None, keep_log=True):
    env = os.environ.copy()
    env.pop('GPLATFORM_SOURCE_TOKEN', None)
    env['GPLATFORM_CI_TASK_KEY'] = task_key
    env.update(variables or {})
    executable = env.get('GPLATFORM_CMAKE', 'cmake')
    with tempfile.TemporaryFile() as output:
        process = subprocess.run([executable, *arguments], cwd=path, env=env,
                                 stdout=output, stderr=subprocess.STDOUT)
        output.seek(0)
        receipt = None
        build_directory = None
        for line in output:
            message = line.decode('utf-8', errors='replace').strip().removeprefix('-- ')
            if message.startswith(RESULT_PREFIX):
                receipt = checked_path(path, Path(message.removeprefix(RESULT_PREFIX)))
            if message.startswith(BUILD_DIRECTORY_PREFIX):
                build_directory = checked_path(path, Path(message.removeprefix(BUILD_DIRECTORY_PREFIX)))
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


def prepare_app(root, args, env):
    app = checked_path(root, root / 'App')
    if sys.platform == 'darwin' and git(app, env, 'status', '--porcelain', '--untracked-files=all'):
        raise ValueError('Refusing to change modified Mac App sources')
    checkout(root, app, 'GeoPlatform-App', args.source_ref, env)
    git(app, env, '-c', 'core.autocrlf=false', '-c', 'core.eol=lf',
        'submodule', 'update', '--init', '--recursive', '--checkout')
    prepare_orca_sources(root, app, env)
    sdk = checked_path(root, root / 'SDK', exists=False)
    if sys.platform == 'darwin' and (sdk / '.git').exists() and git(sdk, env, 'status', '--porcelain'):
        raise ValueError('Refusing to change modified Mac SDK checkout')
    checkout(root, sdk, 'GeoPlatform-SDK', args.dependency_ref,
             env | {'GIT_LFS_SKIP_SMUDGE': '1'}, initialize=True)
    if sys.platform == 'darwin':
        git(sdk, env, 'lfs', 'pull', '--include=arm64/Release/**,x86_64/Release/**', '--exclude=')
    else:
        git(sdk, env, 'lfs', 'pull')
    return app, sdk


def run_regression(root, args, env):
    git_ref(args.test_assets_ref)
    app, sdk = prepare_app(root, args, env)
    assets = checked_path(app, app / 'tests' / 'TestAssets', exists=False)
    assets_sha = checkout(app, assets, 'GeoPlatform-TestAssets', args.test_assets_ref,
                          env | {'GIT_LFS_SKIP_SMUDGE': '1'}, initialize=True)
    git(assets, env, 'lfs', 'pull')
    status, receipt = cmake(app, args.task_key, '--workflow', '--preset', args.preset,
                            variables={'GPLATFORM_SDK_ROOT': sdk.as_posix(),
                                       'GPLATFORM_TEST_ASSETS_SHA': assets_sha})
    if receipt is None:
        return result(args.task_key, None, 'failed', {})
    summary = read_json(receipt)
    if summary.get('task_key') != args.task_key:
        return result(args.task_key, None, 'failed', {})
    native_junit = checked_path(receipt.parent, receipt.parent / 'ci-native.xml', exists=False)
    native_rows = list(ET.parse(native_junit).iter('testcase')) if native_junit.is_file() else []
    journal_pointer = checked_path(receipt.parent, receipt.parent / 'ci-journal.json', exists=False)
    journal = {}
    if journal_pointer.is_file():
        journal_root = checked_path(app, app / 'output' / 'regression')
        journal_result = read_json(journal_pointer)
        if journal_result['task_key'] == args.task_key:
            session = checked_path(journal_root, Path(journal_result['session']))
            journal = read_json(checked_path(session, session / 'summary.json'))
    successful = (status == 0 and summary['native_exit'] == 0 and summary['journal_exit'] == 0
                  and bool(native_rows) and journal.get('status') == 'passed')
    execution = 'success' if successful else 'failed'
    public = {
        'execution': execution,
        'native_exit': summary['native_exit'],
        'native_tests': len(native_rows),
        'native_failed': sum(row.find('failure') is not None or row.find('error') is not None
                             for row in native_rows),
        'journal_exit': summary['journal_exit'],
        'journal_cases': len(journal.get('plannedCases', [])),
        'journal_outcomes': dict(Counter(
            row['status'] if row.get('status') in ('passed', 'failed', 'blocked', 'not_verified')
            else 'other' for row in journal.get('cases', [])
        )),
    }
    if sys.platform == 'darwin':
        public.update(app_sha=git(app, env, 'rev-parse', 'HEAD'),
                      sdk_sha=git(sdk, env, 'rev-parse', 'HEAD'), test_assets_sha=assets_sha,
                      planned_cases=journal.get('plannedCases', []),
                      selection_scope=journal.get('selectionScope'))
    return result(args.task_key, receipt, execution, public)


def run_installer(root, args, env):
    app, sdk = prepare_app(root, args, env)
    if not (app / 'cmake' / 'InstallerTask.cmake').is_file():
        raise ValueError('The selected App does not provide CI installer results')
    status, _ = cmake(app, args.task_key, '--preset', args.preset,
                      f'-DGPLATFORM_SDK_ROOT:PATH={sdk.as_posix()}')
    if status:
        return result(args.task_key, None, 'failed', {})
    try:
        status, receipt = cmake(app, args.task_key, '--build', '--preset', args.preset,
                                '--target', 'GPlatform_installer')
        if receipt is None:
            return result(args.task_key, None, 'failed', {}, cleanup_expected=True)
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
                app_sha = git(app, env, 'rev-parse', 'HEAD')
                if (audit.get('status') != 'passed' or audit.get('configuration') != 'Release'
                        or audit.get('architectures') != ['arm64', 'x86_64']
                        or audit.get('sourceCommit') != app_sha):
                    raise ValueError('Universal audit does not match the selected App')
                public.update(app_sha=app_sha, sdk_sha=git(sdk, env, 'rev-parse', 'HEAD'),
                              architectures=audit['architectures'], binaries=len(audit['binaries']))
            return result(args.task_key, receipt, 'success', public,
                          installer, cleanup_expected=True)
    except (OSError, ValueError, KeyError):
        pass
    return result(args.task_key, None, 'failed', {}, cleanup_expected=True)


def finish(root, args):
    cleanup = 'skipped'
    if args.task == 'installer':
        app = checked_path(root, root / 'App')
        if (app / 'cmake' / 'InstallerTask.cmake').is_file():
            status, _ = cmake(app, args.task_key, '--build', '--preset', args.preset,
                              '--target', 'GPlatform_installer_cleanup', keep_log=False)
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
        root = Path(os.environ['GPLATFORM_CI_SOURCE_ROOT'])
        if not root.is_absolute() or root.resolve(strict=True) != root:
            raise ValueError('Invalid GPlatform CI source root')
        if args.phase == 'finish':
            response = finish(root, args)
        else:
            task = run_regression if args.task == 'regression' else run_installer
            response = task(root, args, git_environment())
    except (OSError, ValueError, RuntimeError, KeyError, ET.ParseError):
        if args.phase == 'finish':
            response = {'task_key': args.task_key, 'cleanup': 'failed'}
        else:
            response = result(args.task_key, None, 'failed', {})
    print(json.dumps(response))


if __name__ == '__main__':
    main()
