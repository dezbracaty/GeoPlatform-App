"""Freeze, execute and settle the App platform workflows."""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import time
import uuid

from common import (API, build_log, freeze_published_sdk, git, git_env, machine_lock, owned_path as owned,
                    repository_url, require_sha, resolve_ref, run, sdk_repository, selected_platforms,
                    source_app_sha, test_assets_repository, text_git, write_json, write_outputs)
from run_ownership import mac_lease, owned_popen
from run_results import KINDS, Results, read
from runner_checkout import checkout_inputs, git_settings, runner_workspace
from update_sdk import build_sdk_package, validate_package


CONTROL = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(CONTROL / 'tools'))
from output_scope import WorkScope, absolute_directory, check_tree, identity as directory_identity, output_root, recover_output

JOB_NAMES = dict(sdk='sdk-build', installer='app-build', regression='regression')

def host_gate(host_ref, source_sha, declared_app_sha, app_sha):
    if declared_app_sha != app_sha:
        fix = ('Select a host_ref with the matching App gitlink' if host_ref == source_sha
               else f'Update {host_ref} to a host commit with the matching App gitlink')
        raise RuntimeError(f'Host {host_ref} ({source_sha}) fixes App {declared_app_sha}; selected App is {app_sha}. '
                           f'{fix}, then Re-run all jobs.')


def freeze(api, settings, identity):
    kind = settings['kind']
    if kind not in KINDS:
        raise ValueError('Unknown platform task')
    platforms = selected_platforms(settings['platform'])
    app_repo = settings['app_repository']
    app_ref = settings['app_ref']
    app_sha = resolve_ref(api, app_repo, app_ref)
    value = dict(schema=1, kind=kind, app_repository=app_repo, app_ref=app_ref, app_sha=app_sha,
                 workflow_sha=require_sha(identity['workflow_sha']), run=identity['run'],
                 attempt=str(identity['attempt']), platforms={name: {} for name in platforms})
    if kind != 'installer':
        host_repo, host_ref = settings['host_repository'], settings['host_ref']
        host_sha = resolve_ref(api, host_repo, host_ref)
        declared = source_app_sha(api, host_repo, host_sha, app_repo)
        if kind == 'regression':
            host_gate(host_ref, host_sha, declared, app_sha)
        value.update(host_repository=host_repo, host_ref=host_ref, source_sha=host_sha, declared_app_sha=declared)
    sdk = value['sdk_repository'] = sdk_repository(api, app_repo, app_sha)
    if kind != 'sdk':
        frozen = freeze_published_sdk(api, sdk, app_ref, platform=settings['platform'],
                                      app_branch=settings.get('app_branch', ''),
                                      macos_sdk_ref=settings.get('macos_sdk_ref', ''),
                                      windows_sdk_ref=settings.get('windows_sdk_ref', ''), include_refs=True)
        for name, row in value['platforms'].items():
            row.update(sdk_sha=frozen[name + '_sdk_sha'], sdk_ref=frozen[name + '_sdk_ref'])
    if kind == 'regression':
        assets = value['assets_repository'] = test_assets_repository()
        for name, row in value['platforms'].items():
            ref = settings.get(name + '_test_assets_ref', 'macmini' if name == 'macos' else 'windows')
            row.update(assets_ref=ref, assets_sha=resolve_ref(api, assets, ref))
    return value


def verify(value, identity, kind, platform):
    if (value.get('schema') != 1 or value.get('kind') != kind
            or any(value.get(key) != item for key, item in identity.items())):
        raise RuntimeError('Frozen input is stale or belongs to another run; Re-run all jobs')
    row = value['platforms'].get(platform)
    if row is None or any(name not in ('windows', 'macos') for name in value['platforms']):
        raise RuntimeError('Frozen platform does not match this job')
    require_sha(value['app_sha'])
    for name in ('app_repository', 'sdk_repository'):
        repository_url(value[name])
    if kind != 'installer':
        repository_url(value['host_repository'])
        require_sha(value['source_sha'])
        require_sha(value['declared_app_sha'])
    if kind != 'sdk':
        require_sha(row['sdk_sha'])
    if kind == 'regression':
        host_gate(value['host_ref'], value['source_sha'], value['declared_app_sha'], value['app_sha'])
        require_sha(row['assets_sha'])
        if value['assets_repository'] != test_assets_repository():
            raise RuntimeError('Frozen TestAssets repository differs from the control revision')
    return row


def control_identity(local, session):
    head = text_git(CONTROL, 'rev-parse', 'HEAD')
    if local:
        return dict(run='local-' + session, attempt='1', workflow_sha=head)
    keys = ('GITHUB_REPOSITORY_ID', 'GITHUB_RUN_ID', 'GITHUB_RUN_ATTEMPT', 'GITHUB_WORKFLOW_SHA')
    repo, run_id, attempt, sha = (os.environ[name] for name in keys)
    if head != sha or text_git(CONTROL, 'status', '--porcelain', '--untracked-files=no'):
        raise RuntimeError('Actual control checkout differs from the workflow SHA')
    return dict(run=f'gh-{repo}-{run_id}', attempt=attempt, workflow_sha=sha)


def control_fingerprint():
    diff = git(CONTROL, 'diff', '--binary', 'HEAD')
    untracked = git(CONTROL, 'ls-files', '--others', '--exclude-standard', '-z').split(b'\0')
    files = [name for name in untracked if name]
    result = hashlib.sha256(diff)
    for name in sorted(files):
        path = CONTROL / os.fsdecode(name)
        data = os.fsencode(path.readlink()) if path.is_symlink() else path.read_bytes()
        result.update(name + b'\0' + hashlib.sha256(data).digest())
    return dict(control_dirty=bool(diff or files), control_worktree_sha256=result.hexdigest())


def work(value, row, workspace, output, platform):
    kind, app_sha = value['kind'], value['app_sha']
    source, app, sdk, assets = checkout_inputs(value, row, workspace, platform)
    # Git/LFS and the trusted asset fetcher are finished. No candidate build,
    # validator or Journal Server can inherit workflow or source credentials.
    for name in tuple(os.environ):
        if (name.startswith(('ACTIONS_RUNTIME_', 'ACTIONS_ID_TOKEN_', 'GIT_TRACE'))
                or name in ('GPLATFORM_SOURCE_TOKEN', 'GPLATFORM_WORKFLOW_TOKEN', 'GH_TOKEN', 'GITHUB_TOKEN',
                            'GITHUB_ENV', 'GITHUB_PATH', 'GITHUB_OUTPUT', 'GITHUB_STEP_SUMMARY')):
            del os.environ[name]
    if kind == 'sdk':
        package = output / 'package'
        package.mkdir()
        with build_log(output, 'sdk-build') as log:
            build_sdk_package(source, platform, package, git_env(), log=log)
        receipt = validate_package(source, value['source_sha'], platform, package,
                                   repository_url(value['sdk_repository']), app_sha=app_sha)
        write_json(package / 'source-receipt.json', receipt)
        write_json(output / 'source-receipt.json', receipt)
    elif kind == 'installer':
        from build import run_installer
        run_installer(app, platform, app_sha, sdk, output)
    else:
        from source_regression import run_regression
        run_regression(source, app, sdk, assets, platform, output, value, row)
        if platform == 'macos':
            evidence = output / 'native-evidence'
            evidence.mkdir()
            for arch in ('arm64', 'x86_64'):
                for file in ('ctest.xml', 'ctest-inventory.json'):
                    shutil.copy2(output / arch / file, evidence / (arch + '-' + file))


def deliveries(kind, output, passed, *, managed_regression=False):
    if kind == 'sdk' and passed:
        return ['package/SDK', 'package/source-receipt.json', 'package/package-manifest.json']
    if kind == 'installer':
        files = ['build-result.json']
        if passed:
            name = read(output / files[0])['package']
            if Path(name).name != name:
                raise RuntimeError('Unsafe installer file name')
            files += ['package/' + name, 'package/' + name + '.sha256']
        return files
    if kind == 'regression':
        from regression_reports import settlement_deliveries
        files = ['source-regression.json']
        for folder in (('x64',) if managed_regression else ()):
            arch = output / folder
            for path in sorted(arch.glob('ctest*.xml')):
                files.append(path.relative_to(output).as_posix())
            for path in sorted((arch / 'orca-gcode').glob('*/report.json')):
                files.append(path.relative_to(output).as_posix())
                for attachment in sorted((path.parent / 'failures').rglob('*')):
                    if attachment.is_file() and not attachment.is_symlink() and attachment.resolve() == attachment:
                        files.append(attachment.relative_to(output).as_posix())
        for path in sorted(output.glob('journals/run/session_*/summary.json')):
            files.extend(item.relative_to(output).as_posix() for item in [path, *settlement_deliveries(path)])
        if managed_regression:
            files.extend(path.relative_to(output).as_posix() for path in sorted(output.rglob('*.log'))
                         if path.is_file() and path.resolve() == path and
                         (path.parent in (output, output / 'x64') or 'failures' in path.parts))
            files = list(dict.fromkeys(files))
        return files
    return []


def write_regression_delivery(output, files):
    destination = os.environ.get('GITHUB_OUTPUT')
    if not destination:
        return
    paths = [(output / name).as_posix() for name in files]
    if any('\r' in path or '\n' in path for path in paths):
        raise ValueError('Invalid regression delivery path')
    delimiter = uuid.uuid4().hex
    with open(destination, 'a', encoding='utf-8') as stream:
        stream.write(f'regression_files<<{delimiter}\n' + '\n'.join(paths) + f'\n{delimiter}\n')


def result_path(args, identity):
    if args.platform == 'macos':
        return Results(args.results_root, args.kind, identity['run'], identity['attempt'])
    return None


def windows_managed_scope(identity, kind):
    configured = os.environ.get('GPLATFORM_OUTPUT_ROOT')
    if not configured:
        raise RuntimeError('Register GPLATFORM_OUTPUT_ROOT for the Windows platform runner')
    root = output_root(CONTROL, configured)
    if not root.is_dir():
        raise RuntimeError(f'The Windows runner output root must be provisioned: {root}')
    scope = WorkScope(root, identity['run'], identity['attempt'])
    version = scope.run + '-' + scope.attempt
    paths = {'regression': root / 'regression', 'sdk': root / 'sdk/windows',
             'installer': root / 'installer/windows'}
    return scope, absolute_directory(paths[kind] / version)


def finish_windows_attempt(scope, output, expected, upload):
    receipt = reclaim_windows_attempt(scope, expected, upload)
    write_json(output / 'cleanup.json', receipt, durable=True)


def reclaim_windows_attempt(scope, expected, upload):
    scope.transfer(expected, 'finished', released=True, upload=upload)
    receipt = scope.reclaim()
    if receipt['phase'] != 'reclaimed':
        raise RuntimeError(f'Windows output cleanup blocked: {receipt.get("cleanup_blocked")}')
    return receipt


def verify_uploaded_windows_sdk(scope, version, *, artifact_id, artifact_digest):
    from update_sdk import gh_json
    from windows_output_job import TaskJob

    record = version.read()
    repository = record['repository']
    artifact_id = int(artifact_id)
    env = dict(os.environ, GH_PROMPT_DISABLED='1')
    artifact = gh_json(f'repos/{repository}/actions/artifacts/{artifact_id}', env)
    digest_value = artifact_digest.removeprefix('sha256:')
    if (artifact['id'] != artifact_id or artifact['workflow_run']['id'] != record['run'] or artifact['expired']
            or artifact['name'] != f'sdk-windows-{record["run"]}-{record["attempt"]}'
            or artifact['digest'] != 'sha256:' + digest_value):
        raise RuntimeError('Uploaded SDK artifact differs from this run, attempt or digest')
    expiry = datetime.fromisoformat(artifact['expires_at'].replace('Z', '+00:00')).timestamp()
    verification = WorkScope(scope.root, scope.run, scope.attempt + '-sdk-' + uuid.uuid4().hex[:8])
    work = None
    try:
        with TaskJob('Global\\GPlatform-' + uuid.uuid4().hex) as job:
            work = verification.begin(owner='Windows SDK artifact verifier', job=job.name)
            retrieved = work / 'package'
            env['GPLATFORM_SDK_RETRIEVAL'] = json.dumps([repository, artifact, str(retrieved)])
            child = owned_popen([sys.executable, __file__, 'download-sdk-artifact'], env=env, stdin=subprocess.PIPE)
            try:
                job.admit(child)
                if child.wait():
                    raise RuntimeError(f'Uploaded SDK artifact {artifact_id} could not be retrieved')
            finally:
                if job.active():
                    job.terminate()
                child.wait()
            version.settle_upload('verified', artifact=dict(id=artifact_id, digest=artifact['digest'], expiresAt=expiry),
                                  retrieved=retrieved)
    finally:
        if work is not None:
            reclaim_windows_attempt(verification, 'executing', 'verification_finished')


def recover_windows_sdk(args):
    from run_queue import observe_upload
    from sdk_delivery import SDKVersion
    from output_scope import windows_process
    from windows_output_job import active_job

    scope, output = windows_managed_scope(dict(run=args.origin, attempt=args.attempt), 'sdk')
    version = SDKVersion(scope.root, 'windows', output.name)
    if scope.receipt.is_file():
        pending = scope.read()
        if pending['phase'] == 'sealed':
            recorded = pending['process']
            started, active = windows_process(recorded['pid'])
            if (active and started == recorded['started']) or active_job(pending['job']):
                raise RuntimeError('The SDK producer still owns its sealed staging')
            if not version.package.is_dir():
                version.seal(scope.directory / 'sdk/package')
            else:
                version.recover_sealed()
            reclaim_windows_attempt(scope, 'sealed', 'sealed_payload_only')
    record = version.read()
    if record['phase'] == 'sealed':
        return record
    if record.get('repository') != args.repository or record['phase'] not in ('uploading', 'unknown'):
        raise RuntimeError('No unresolved upload for the registered SDK source repository')
    repo_id, run_id = args.origin.removeprefix('gh-').split('-')
    if int(run_id) != record['run'] or int(args.attempt) != record['attempt']:
        raise RuntimeError('SDK recovery does not match the registered run or attempt')
    observed = observe_upload(API(), args.repository, repo_id, run_id, args.attempt, 'sdk-build-windows',
                              'Upload SDK delivery evidence', f'sdk-windows-{run_id}-{args.attempt}')
    if observed and observed['status'] == 'succeeded':
        verify_uploaded_windows_sdk(scope, version, artifact_id=observed['artifact_id'],
                                    artifact_digest=observed['artifact_digest'])
    elif observed and observed['status'] == 'failed':
        version.settle_upload('failed', error=observed['error'])
    else:
        version.settle_upload('unknown', error='No authoritative upload result yet')
    final = version.read()
    if final.get('publicationDeadlineExceeded') and final['phase'] == 'unknown':
        raise RuntimeError(f'SDK publication window expired without a confirmed substitute: {version.receipt}')
    return final


def configured_mac_lock():
    path = Path(os.environ.get('GPLATFORM_MACHINE_BUILD_LOCK', ''))
    expected = Path.home() / 'GPlatformCI/machine-build.lock'
    if path != expected or not expected.is_file():
        raise RuntimeError(f'The runner must configure the existing physical machine lock {expected}')
    return path


def recover(args):
    item = Results(args.results_root, args.kind, args.origin, args.attempt)
    if not item.stage.is_dir():
        return item.finalize()
    with mac_lease(configured_mac_lock(), timeout=0):
        receipt = item.receipt(item.stage)
        if receipt['upload'] == 'uploading' and args.repository:
            recover_upload(item, API(), args.repository)
        with item.lock():
            if item.commit(recover=True):
                item.index()
                item.prune()
    final = item.finalize()
    if not final:
        raise RuntimeError('Execution or upload is unresolved; staged evidence retained')
    return final


def recover_upload(item, api, repository):
    from run_queue import observe_upload
    if item.receipt(item.stage)['versions']['app_repository'] != repository:
        raise RuntimeError('Upload recovery repository differs from the frozen workflow origin')
    repo_id, run_id = item.identity['origin'].removeprefix('gh-').split('-')
    attempt, kind = item.identity['attempt'], item.identity['kind']
    title = {'sdk': 'Upload SDK delivery evidence', 'installer': 'Upload installer results',
             'regression': 'Upload regression summaries'}[kind]
    prefix = 'app' if kind == 'installer' else kind
    result = observe_upload(api, repository, repo_id, run_id, attempt, JOB_NAMES[kind] + '-macos',
                            title, f'{prefix}-macos-{run_id}-{attempt}')
    if result:
        item.record_upload(**result)


def execute(args, identity, value):
    row = verify(value, identity, args.kind, args.platform)
    workspace = runner_workspace(args.workspace, args.platform, value['app_repository'], CONTROL)
    versions = dict(value, platform_inputs=row, **control_fingerprint())
    results = result_path(args, identity)
    scope = None
    if args.platform == 'windows':
        scope, output = windows_managed_scope(identity, args.kind)
    else:
        output = results.stage
    if args.platform == 'macos':
        lease = mac_lease(configured_mac_lock())
    else:
        lease = machine_lock()
    with lease as registered, ExitStack() as resources:
        if results:
            with results.lock():
                results.recover_finished()
            results.begin(versions)
        elif scope is not None:
            from windows_output_job import TaskJob
            recover_output(scope.root)
            job_name = 'Global\\GPlatform-' + uuid.uuid4().hex
            job = resources.enter_context(TaskJob(job_name))
            work_directory = scope.begin(owner='Windows GPlatform runner operations', job=job_name)
            workspace = work_directory / 'checkout'
            workspace.mkdir()
            if args.kind != 'sdk':
                output.mkdir(parents=True)
        else:
            output.mkdir(parents=True)
        env = git_settings(workspace, args.platform, args.kind, base=registered if results else None)
        env.pop('GITHUB_OUTPUT', None)
        worker_output = output
        if scope and args.kind in ('sdk', 'installer'):
            worker_output = work_directory / args.kind
            worker_output.mkdir()
        env['GPLATFORM_WORK_INPUT'] = json.dumps([value, row, str(workspace), str(worker_output), args.platform])
        if scope is not None:
            temporary = work_directory / 'tmp'
            temporary.mkdir()
            env.update(GPLATFORM_WORK_DIRECTORY=str(work_directory), GPLATFORM_WINDOWS_JOB_GATE='1',
                       TMP=str(temporary), TEMP=str(temporary), TMPDIR=str(temporary))
        status, error = 'failed', None
        child = owned_popen([sys.executable, __file__, 'work'], env=env,
                            **({'stdin': subprocess.PIPE} if scope else {}))
        completed_group = None
        try:
            if scope:
                job.admit(child)
            code = child.wait()
            completed_group = child.pid
            if code:
                detail = worker_output / 'execution-error.json'
                error = read(detail)['error'] if detail.is_file() else f'Platform execution exited with status {code}'
            else:
                status = 'passed'
        except KeyboardInterrupt:
            status, error = 'cancelled', 'Execution interrupted by operator or runner'
            if args.platform == 'windows':
                if scope:
                    job.terminate()
                else:
                    run(['taskkill', '/PID', str(child.pid), '/T', '/F'])
                child.wait(timeout=15)
        if scope and job.active():
            job.terminate()
            deadline = time.monotonic() + 15
            while job.active() and time.monotonic() < deadline:
                time.sleep(.1)
            if job.active():
                raise RuntimeError('Windows job still owns live descendants')
        if scope and args.kind == 'installer':
            expected = deliveries('installer', worker_output, status == 'passed')
            for name in expected:
                if status == 'passed' and not owned(worker_output, name).is_file():
                    raise RuntimeError(f'Installer delivery is incomplete: {name}')
            if status == 'passed':
                package = absolute_directory(worker_output / 'package')
                check_tree(package, directory_identity(scope.root)[0])
                if {item.name for item in package.iterdir()} != {Path(name).name for name in expected[1:]}:
                    raise RuntimeError('Installer package directory contains unlisted entries')
                package.rename(output / 'package')
            for name in ('build-result.json', 'installer-checks.json'):
                evidence = owned(worker_output, name)
                if evidence.is_file() and evidence.stat().st_nlink == 1:
                    evidence.rename(output / name)
        if scope and args.kind == 'sdk':
            from sdk_delivery import SDKVersion
            version = SDKVersion(scope.root, args.platform, output.name)
            if status == 'passed':
                scope.transfer('executing', 'sealed', released=False, sdkVersion=output.name)
                version.seal(worker_output / 'package')
                version.begin_upload(repository=value['app_repository'], run=int(os.environ['GITHUB_RUN_ID']),
                                     attempt=int(identity['attempt']))
            else:
                from acceptance_artifacts import write_receipt
                version.receipt.parent.mkdir(parents=True, exist_ok=True)
                write_receipt(version.receipt, dict(platform=args.platform, version=version.version, phase='failed',
                                                    owner='SDK delivery operations', error=error))
        report_name = {'installer': 'build-result.json', 'regression': 'source-regression.json'}.get(args.kind)
        if report_name and not (output / report_name).is_file():
            write_json(output / report_name, dict(status=status, error=error, inputs=versions))
        if scope and args.kind == 'sdk':
            files = ['SDK', 'package-manifest.json', 'source-receipt.json'] if status == 'passed' else []
        else:
            files = deliveries(args.kind, output, status == 'passed', managed_regression=scope is not None)
        if results:
            # Drain independent CTest/Journal groups before touching their evidence.
            from run_ownership import boot_identity, reap_groups
            try:
                reap_groups(Path(env['GPLATFORM_OWNERSHIP_DIRECTORY']), boot_identity(),
                            completed_group=completed_group)
            except RuntimeError as failure:
                write_json(output / 'ownership-error.json', dict(error=str(failure)), durable=True)
                raise
            results.seal(status, files, error)
            if args.local:
                results.record_upload('local')
            elif files and status != 'cancelled':
                results.start_upload()
            else:
                results.record_upload('not_requested')
        elif scope:
            if args.kind == 'sdk':
                if status == 'passed':
                    reclaim_windows_attempt(scope, 'sealed', 'sealed_payload_only')
                else:
                    reclaim_windows_attempt(scope, 'executing', 'not_requested')
            elif args.kind == 'installer':
                upload = 'not_requested' if status == 'cancelled' else 'pending'
                write_json(output / 'delivery.json', dict(execution=status, upload=upload, files=files), durable=True)
                finish_windows_attempt(scope, output, 'executing', 'installer_results_only')
            elif status == 'cancelled':
                finish_windows_attempt(scope, output, 'executing', 'not_requested')
            else:
                scope.transfer('executing', 'uploading', execution=status, files=files,
                               upload='pending', released=False)
    # Upload reads only sealed files. A vanished uploader leaves an unresolved receipt.
    if results and args.local:
        final = results.finalize()
        print(json.dumps(dict(archive=str(results.archive), execution=final['execution'],
                              files=len(final['files']), upload=final['upload']), ensure_ascii=False), flush=True)
    if files and status != 'cancelled' and not args.local:
        if args.kind == 'regression':
            write_regression_delivery(output, files)
        write_outputs(dict(directory=output.as_posix(), report=(output / report_name).as_posix() if report_name else '',
                           package_directory=(output if scope else output / 'package').as_posix() if args.kind == 'sdk' else '',
                           package=(output / files[1]).as_posix() if args.kind == 'installer' and len(files) > 1 else '',
                           checksum=(output / files[2]).as_posix() if args.kind == 'installer' and len(files) > 2 else ''))
    return 0 if status == 'passed' else 1


def main():
    if sys.argv[1:] == ['download-sdk-artifact']:
        if sys.stdin.buffer.read(1) != b'1':
            return 1
        from update_sdk import download_artifact
        repository, artifact, destination = json.loads(os.environ.pop('GPLATFORM_SDK_RETRIEVAL'))
        download_artifact(repository, artifact, Path(destination), dict(os.environ))
        return 0
    if sys.argv[1:] == ['work']:
        if os.environ.pop('GPLATFORM_WINDOWS_JOB_GATE', None) and sys.stdin.buffer.read(1) != b'1':
            return 1
        value, row, workspace, output, platform = json.loads(os.environ.pop('GPLATFORM_WORK_INPUT'))
        try:
            work(value, row, Path(workspace), Path(output), platform)
        except Exception as error:
            write_json(Path(output) / 'execution-error.json', dict(error=f'{type(error).__name__}: {error}'))
            raise
        return 0
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('prepare', 'execute', 'finalize', 'guard', 'recover'))
    parser.add_argument('--kind', choices=KINDS, required=True)
    parser.add_argument('--platform', choices=('macos', 'windows'))
    parser.add_argument('--workspace', type=Path, default=os.environ.get('GITHUB_WORKSPACE'))
    parser.set_defaults(results_root=Path.home() / 'GPlatformCI/results')
    parser.add_argument('--settings', type=Path)
    parser.add_argument('--candidate', type=Path)
    parser.add_argument('--session', default='')
    parser.add_argument('--local', action='store_true')
    parser.add_argument('--origin')
    parser.add_argument('--attempt')
    parser.add_argument('--repository')
    args = parser.parse_args()
    if sys.version_info < (3, 12):
        raise RuntimeError('Prepare Python 3.12+ outside the workflow')
    if args.command == 'recover':
        if not (args.origin and args.attempt):
            parser.error('Recovery requires --origin and --attempt')
        if args.platform == 'windows':
            if args.kind != 'sdk' or not args.repository:
                parser.error('Windows SDK delivery recovery requires --kind sdk and --repository')
            print(json.dumps(recover_windows_sdk(args), ensure_ascii=False))
            return 0
        final = recover(args)
        if final:
            print(json.dumps({key: final[key] for key in ('execution', 'upload', 'settled')}))
        return 0
    if args.local and not args.session:
        parser.error('Local runs require a stable --session')
    identity = control_identity(args.local, args.session)
    if args.command == 'prepare':
        settings = read(args.settings) if args.settings else json.loads(os.environ['TASK_SETTINGS'])
        if not args.local:
            settings.update(app_repository=os.environ['GITHUB_REPOSITORY'],
                            host_repository=os.environ['HOST_REPOSITORY'])
        frozen = freeze(API(os.environ['GPLATFORM_SOURCE_TOKEN']), dict(settings, kind=args.kind), identity)
        if args.local:
            if not args.candidate:
                parser.error('Local prepare requires --candidate')
            write_json(args.candidate, frozen)
        else:
            from run_queue import preflight
            matrix = preflight(API(), frozen['app_repository'], frozen['platforms'])
            write_outputs(dict(candidate=frozen, matrix=matrix, attempt=identity['attempt'],
                               expected_jobs=[JOB_NAMES[args.kind] + '-' + p for p in frozen['platforms']],
                               prepared_at=int(time.time())))
        return 0
    if args.command == 'guard':
        from run_queue import guard
        guard(API(), os.environ['GITHUB_REPOSITORY'])
        return 0
    if not args.platform or (args.local and args.platform != 'macos'):
        parser.error('Choose an execution platform; local validation uses macOS')
    if args.command == 'execute':
        if not args.local and not os.environ.get('GPLATFORM_SOURCE_TOKEN'):
            raise RuntimeError('GPLATFORM_SOURCE_TOKEN is required to obtain frozen source inputs')
        if args.platform == 'windows':
            from native_regression import windows_environment
            delegated = windows_environment(script=__file__)
            if delegated is not None:
                return delegated
        value = read(args.candidate) if args.candidate else json.loads(os.environ['FROZEN_TASK'])
        return execute(args, identity, value)
    results = result_path(args, identity)
    outcome = os.environ.get('UPLOAD_OUTCOME', '')
    if results:
        if results.stage.is_dir() and (results.stage / 'attempt.json').is_file():
            if outcome in ('success', 'failure'):
                results.record_upload('succeeded' if outcome == 'success' else 'failed',
                                      artifact_id=os.environ.get('ARTIFACT_ID', ''),
                                      artifact_digest=os.environ.get('ARTIFACT_DIGEST', ''),
                                      error='' if outcome == 'success' else 'GitHub upload step failed')
            final = results.finalize()
            if final is None:
                raise RuntimeError('Attempt is still active or upload outcome is unresolved; staged files retained')
            write_outputs(dict(execution=final['execution'], upload=final['upload'], archive=str(results.archive)))
        elif results.archive.is_dir():
            results.finalize()
    elif args.platform == 'windows' and args.kind == 'sdk':
        from sdk_delivery import SDKVersion
        scope, output = windows_managed_scope(identity, 'sdk')
        version = SDKVersion(scope.root, 'windows', output.name)
        if version.receipt.is_file() and version.read()['phase'] == 'uploading':
            if outcome == 'success':
                try:
                    verify_uploaded_windows_sdk(scope, version, artifact_id=os.environ['ARTIFACT_ID'],
                                                artifact_digest=os.environ['ARTIFACT_DIGEST'])
                except Exception as error:
                    if version.read()['phase'] == 'uploading':
                        version.settle_upload('unknown', error=str(error))
                    raise
            else:
                version.settle_upload('failed' if outcome == 'failure' else 'unknown', error=outcome)
    elif args.platform == 'windows' and args.kind == 'regression':
        scope, output = windows_managed_scope(identity, args.kind)
        if scope.receipt.is_file() and scope.read()['phase'] == 'uploading':
            if outcome not in ('success', 'failure', 'cancelled'):
                raise RuntimeError('Windows regression upload outcome is unresolved')
            finish_windows_attempt(scope, output, 'uploading', outcome)
    elif args.platform == 'windows' and args.kind == 'installer':
        _, output = windows_managed_scope(identity, 'installer')
        delivery = owned(output, 'delivery.json')
        if delivery.is_file():
            receipt = read(delivery)
            if receipt['upload'] == 'pending':
                receipt.update(upload=outcome if outcome in ('success', 'failure', 'cancelled') else 'unknown',
                               artifact_id=os.environ.get('ARTIFACT_ID', ''),
                               artifact_digest=os.environ.get('ARTIFACT_DIGEST', ''))
                write_json(delivery, receipt, durable=True)
    if not args.local:
        from common import remove_owned_tree
        workspace = Path(os.environ['GITHUB_WORKSPACE']).resolve()
        expected = owned(workspace, '.gplatform-control', os.environ['GITHUB_RUN_ID'],
                         os.environ['GITHUB_RUN_ATTEMPT'], args.platform)
        if CONTROL != expected:
            raise RuntimeError('Refusing to remove a control checkout outside the current attempt')
        remove_owned_tree(CONTROL, expected.parent, require_git=True)
    return 0


if __name__ == '__main__':
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    sys.exit(main())
