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


def cmake(path, task_key, *arguments, variables=None, keep_log=True, result_root=None, early_log_root=None):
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
        log_name = 'ci-configure.log' if arguments[0] == '--preset' else 'ci-command.log'
        if log_directory is None and process.returncode and early_log_root is not None:
            log_directory = early_log_root
            log_name = f'ci-{task_key}-command.log'
        if log_directory and keep_log:
            log = checked_path(log_directory, log_directory / log_name, exists=False)
            auth = env.get('GEOPLATFORM_SOURCE_GIT_AUTH', '')
            credential = auth.removeprefix('Authorization: Basic ').encode()
            output.seek(0)
            with log.open('wb') as target:
                if credential:
                    for line in output:
                        target.write(line.replace(credential, b'[redacted]'))
                else:
                    shutil.copyfileobj(output, target)
    return process.returncode, receipt


def read_json(path):
    with path.open(encoding='utf-8') as source:
        return json.load(source)


def selected_revisions(app, sdk, env):
    return {'app_sha': git(app, env, 'rev-parse', 'HEAD'),
            'libslicer_sha': git(app / 'ThirdParty' / 'OrcaSlicer', env, 'rev-parse', 'HEAD'),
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
                            variables=refs, result_root=app, early_log_root=root)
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
                                variables=refs, result_root=app, early_log_root=root)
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
            public.update(selected_revisions(app, sdk, env))
            if sys.platform == 'darwin':
                audit = read_json(checked_path(receipt.parent, receipt.parent / 'report.json'))
                expected_architectures = {'installer': ['arm64', 'x86_64'],
                                          'installer-arm64': ['arm64'],
                                          'installer-x86_64': ['x86_64']}[args.preset]
                if (audit.get('status') != 'passed' or audit.get('configuration') != 'Release'
                        or audit.get('architectures') != expected_architectures
                        or audit.get('sourceCommit') != public['app_sha'] or audit.get('sourceDirectory') != str(app)
                        or audit.get('sdkRoot') != str(sdk)):
                    raise ValueError('macOS audit does not match the selected App, SDK and installer preset')
                public.update(architectures=audit['architectures'], binaries=len(audit['binaries']))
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


def checked_directory(path):
    if not path.is_absolute() or path.resolve(strict=True) != path or not path.is_dir():
        raise ValueError('Invalid or redirected CI directory')
    return path


def windows_runner_paths(env):
    temp = checked_directory(Path(env['RUNNER_TEMP']))
    workspace = checked_directory(Path(env['GITHUB_WORKSPACE']))
    control = checked_directory(Path(env.get('GEOPLATFORM_CI_CONTROL_ROOT') or workspace))
    work = temp.parent
    if (not workspace.is_relative_to(work) or not control.is_relative_to(workspace)
            or workspace.is_relative_to(temp) or temp.is_relative_to(workspace)):
        raise ValueError('Expected a control checkout in the Runner work directory')
    product_parent = work / '_gp'
    for directory in (workspace, temp):
        if product_parent.is_relative_to(directory) or directory.is_relative_to(product_parent):
            raise ValueError('The Runner must keep control, temp and product directories separate')
    product_parent.mkdir(exist_ok=True)
    checked_directory(product_parent)

    # This byte lock is shared with the current SDK launcher on machines that
    # use the same dependency cache. Otherwise the App Runner owns its cache.
    configured = env.get('GPLATFORM_MACHINE_BUILD_LOCK') or env.get('GEOPLATFORM_MACHINE_BUILD_LOCK')
    lock = Path(configured) if configured else product_parent / 'task.lock'
    if not lock.is_absolute():
        raise ValueError('Invalid Windows machine task lock')
    checked_directory(lock.parent)
    if not configured:
        cache = product_parent / 'cache'
        cache.mkdir(exist_ok=True)
        env['CMAKE_FETCH_CACHE'] = str(checked_directory(cache))
    return control, product_parent, lock


def run_windows(command):
    """Own the Windows product directory and process tree through upload and finish."""
    if sys.platform != 'win32' or not command or not Path(command[0]).is_absolute():
        raise ValueError('Expected a Windows protected task')

    import _winapi
    from contextlib import ExitStack, contextmanager
    import ctypes
    from ctypes import wintypes
    import errno
    import msvcrt
    import signal
    import stat
    import threading
    import time

    CREATE_SUSPENDED = 0x00000004
    JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000
    JOB_OBJECT_BASIC_ACCOUNTING_INFORMATION = 1
    JOB_OBJECT_EXTENDED_LIMIT_INFORMATION = 9
    OPEN_ALWAYS = 4
    FILE_SHARE_READ_WRITE = 3
    FILE_FLAG_OPEN_REPARSE_POINT = 0x00200000


    class BasicLimits(ctypes.Structure):
        _fields_ = [
            ('per_process_time', ctypes.c_int64), ('per_job_time', ctypes.c_int64),
            ('flags', wintypes.DWORD), ('min_working_set', ctypes.c_size_t),
            ('max_working_set', ctypes.c_size_t), ('active_process_limit', wintypes.DWORD),
            ('affinity', ctypes.c_size_t), ('priority_class', wintypes.DWORD),
            ('scheduling_class', wintypes.DWORD),
        ]


    class ExtendedLimits(ctypes.Structure):
        _fields_ = [
            ('basic', BasicLimits), ('io_counters', ctypes.c_uint64 * 6),
            ('process_memory_limit', ctypes.c_size_t), ('job_memory_limit', ctypes.c_size_t),
            ('peak_process_memory', ctypes.c_size_t), ('peak_job_memory', ctypes.c_size_t),
        ]


    class Accounting(ctypes.Structure):
        _fields_ = [
            ('times', ctypes.c_int64 * 4), ('page_faults', wintypes.DWORD),
            ('total_processes', wintypes.DWORD), ('active_processes', wintypes.DWORD),
            ('terminated_processes', wintypes.DWORD),
        ]


    kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)


    def winapi(name, return_type, *argument_types):
        function = getattr(kernel32, name)
        function.restype = return_type
        function.argtypes = argument_types
        return function


    create_job = winapi('CreateJobObjectW', wintypes.HANDLE, ctypes.c_void_p, wintypes.LPCWSTR)
    set_job_information = winapi('SetInformationJobObject', wintypes.BOOL, wintypes.HANDLE,
                                 ctypes.c_int, ctypes.c_void_p, wintypes.DWORD)
    query_job_information = winapi('QueryInformationJobObject', wintypes.BOOL, wintypes.HANDLE,
                                   ctypes.c_int, ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p)
    assign_process = winapi('AssignProcessToJobObject', wintypes.BOOL, wintypes.HANDLE, wintypes.HANDLE)
    terminate_job = winapi('TerminateJobObject', wintypes.BOOL, wintypes.HANDLE, wintypes.UINT)
    resume_thread = winapi('ResumeThread', wintypes.DWORD, wintypes.HANDLE)


    @contextmanager
    def lock_file(path):
        handle = _winapi.CreateFile(str(path), _winapi.GENERIC_READ | _winapi.GENERIC_WRITE,
                                    FILE_SHARE_READ_WRITE, 0, OPEN_ALWAYS,
                                    FILE_FLAG_OPEN_REPARSE_POINT, 0)
        try:
            fd = msvcrt.open_osfhandle(handle, os.O_RDWR | os.O_BINARY)
        except OSError:
            _winapi.CloseHandle(handle)
            raise
        try:
            info = os.fstat(fd)
            if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1
                    or info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT):
                raise ValueError('Invalid Windows machine task lock')
            yield fd
        finally:
            os.close(fd)


    def acquire_lock(fd, cancelled):
        while not cancelled.is_set():
            try:
                msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
                return True
            except OSError as error:
                if error.errno not in (errno.EACCES, errno.EDEADLK):
                    raise
                cancelled.wait(0.25)
        return False


    def start_suspended(command, env, control):
        with ExitStack() as handles:
            null = handles.enter_context(open(os.devnull, 'rb'))
            child_handles = []
            for fd in (null.fileno(), sys.stdout.fileno(), sys.stderr.fileno()):
                duplicate = os.dup(fd)
                handles.callback(os.close, duplicate)
                os.set_inheritable(duplicate, True)
                child_handles.append(msvcrt.get_osfhandle(duplicate))
            startup = subprocess.STARTUPINFO(
                dwFlags=subprocess.STARTF_USESTDHANDLES, hStdInput=child_handles[0],
                hStdOutput=child_handles[1], hStdError=child_handles[2],
                lpAttributeList={'handle_list': child_handles},
            )
            return _winapi.CreateProcess(
                command[0], subprocess.list2cmdline(command), None, None, True,
                CREATE_SUSPENDED | subprocess.CREATE_NEW_PROCESS_GROUP, env, str(control), startup,
            )


    def active_processes(job):
        info = Accounting()
        if not query_job_information(job, JOB_OBJECT_BASIC_ACCOUNTING_INFORMATION,
                                     ctypes.byref(info), ctypes.sizeof(info), None):
            raise ctypes.WinError(ctypes.get_last_error())
        return info.active_processes


    def stop_job(job):
        if not terminate_job(job, 1):
            raise ctypes.WinError(ctypes.get_last_error())
        while active_processes(job):
            time.sleep(0.1)


    def wait_for_task(job, process, pid, cancelled):
        deadline = None
        while active_processes(job):
            root_exited = _winapi.WaitForSingleObject(process, 0) == _winapi.WAIT_OBJECT_0
            if deadline is None and (root_exited or cancelled.is_set()):
                deadline = time.monotonic() + 5
                try:
                    os.kill(pid, signal.CTRL_BREAK_EVENT)
                except OSError:
                    # A hidden Runner session may have no console for CTRL_BREAK.
                    pass
            if deadline is not None and time.monotonic() >= deadline:
                stop_job(job)
                break
            time.sleep(0.1)
        return 1 if cancelled.is_set() else _winapi.GetExitCodeProcess(process)


    def run_owned(command, env, control, cancelled):
        with ExitStack() as handles:
            job = create_job(None, None)
            if not job:
                raise ctypes.WinError(ctypes.get_last_error())
            handles.callback(_winapi.CloseHandle, job)
            limits = ExtendedLimits()
            limits.basic.flags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            if not set_job_information(job, JOB_OBJECT_EXTENDED_LIMIT_INFORMATION,
                                       ctypes.byref(limits), ctypes.sizeof(limits)):
                raise ctypes.WinError(ctypes.get_last_error())
            process, thread, pid, _ = start_suspended(command, env, control)
            handles.callback(_winapi.CloseHandle, process)
            handles.callback(_winapi.CloseHandle, thread)
            if not assign_process(job, process):
                error = ctypes.WinError(ctypes.get_last_error())
                _winapi.TerminateProcess(process, 1)
                _winapi.WaitForSingleObject(process, _winapi.INFINITE)
                raise error
            try:
                if resume_thread(thread) == 0xffffffff:
                    raise ctypes.WinError(ctypes.get_last_error())
                return wait_for_task(job, process, pid, cancelled)
            except BaseException:
                stop_job(job)
                raise


    env = os.environ.copy()
    run_id = env['GITHUB_RUN_ID']
    attempt = env['GITHUB_RUN_ATTEMPT']
    task = env['INPUT_TASK']
    if not re.fullmatch(r'[0-9]+-[0-9]+-(regression|installer)', f'{run_id}-{attempt}-{task}'):
        raise ValueError('Invalid task identity')
    control, product_parent, lock = windows_runner_paths(env)
    cancelled = threading.Event()

    def cancel(*_):
        cancelled.set()

    def cancellation_input():
        os.read(sys.stdin.fileno(), 1)
        cancel()

    for signo in (signal.SIGINT, signal.SIGTERM, signal.SIGBREAK):
        signal.signal(signo, cancel)
    if _winapi.GetFileType(msvcrt.get_osfhandle(sys.stdin.fileno())) == _winapi.FILE_TYPE_PIPE:
        threading.Thread(target=cancellation_input, daemon=True).start()

    with lock_file(lock) as fd:
        if not acquire_lock(fd, cancelled) or cancelled.is_set():
            return 1
        checked_directory(product_parent)
        source = product_parent / f'{run_id}-{attempt}-{task}'
        try:
            source.mkdir()
        except FileExistsError:
            raise ValueError('The Windows product directory already exists for this run and attempt') from None
        env['GEOPLATFORM_CI_SOURCE_ROOT'] = str(checked_directory(source))
        return run_owned(command, env, control, cancelled)


def main():
    if sys.argv[1:2] == ['run']:
        try:
            if sys.argv[2:3] != ['--']:
                raise ValueError('Expected a Windows protected task')
            return run_windows(sys.argv[3:])
        except (ValueError, KeyError) as error:
            raise SystemExit(f'The protected Windows task could not finish: {error}') from None
        except OSError as error:
            code = getattr(error, 'winerror', None) or error.errno
            raise SystemExit(f'The protected Windows task could not finish (system error {code}).') from None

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
    sys.exit(main())
