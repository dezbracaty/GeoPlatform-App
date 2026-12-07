"""Maintained full-host native checks used by App platform regression."""
from __future__ import annotations
from collections import Counter
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

from xml.etree import ElementTree

from common import git_env, preset_build_path, require_sha, write_json
from run_ownership import owned_popen


def command(args, cwd, env, log, timeout=7200, input_data=None):
    """Retain output without retrying a build or test that fails."""
    print('RUN ' + json.dumps(list(map(str, args))), flush=True)
    with log.open('w', encoding='utf-8') as stream:
        process = owned_popen(args, cwd=cwd, env=env,
                                   stdout=stream, stderr=subprocess.STDOUT,
                                   stdin=subprocess.PIPE if input_data is not None else None)
        deadline = time.monotonic() + timeout
        try:
            if input_data is not None:
                process.stdin.write(input_data)
                process.stdin.close()
            while True:
                try:
                    return process.wait(timeout=min(30, max(0.01, deadline - time.monotonic())))
                except subprocess.TimeoutExpired:
                    print(f'Still running: {log.name}; {log.stat().st_size} log bytes', flush=True)
                    if time.monotonic() >= deadline:
                        raise TimeoutError(f'Command budget exhausted: {log}')
        finally:
            if os.name == 'nt':
                if process.poll() is None:
                    subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)
            else:
                # Reap this command's group even when its leader already exited.
                # A child can ignore TERM, so leader.wait() alone is insufficient.
                try:
                    os.killpg(process.pid, signal.SIGTERM)
                    until = time.monotonic() + 2
                    while time.monotonic() < until:
                        try:
                            os.killpg(process.pid, 0)
                        except ProcessLookupError:
                            break
                        time.sleep(0.05)
                    else:
                        os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            try:
                process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                if os.name != 'nt':
                    os.killpg(process.pid, signal.SIGKILL)
                else:
                    process.kill()
                process.wait(timeout=15)


def phase(report, name, operation):
    entry = {'name': name, 'status': 'running'}
    report['phases'].append(entry)
    started = time.monotonic()
    try:
        details = operation()
        entry.update(details or {})
        entry.setdefault('returncode', 0)
        entry['status'] = 'passed' if entry['returncode'] == 0 else 'failed'
    except Exception as error:
        entry.update(status='blocked', error=f'{type(error).__name__}: {error}')
    entry['elapsed_seconds'] = round(time.monotonic() - started, 2)
    write_json(Path(report['output']) / 'summary.json', report)
    print(json.dumps(entry), flush=True)
    return entry['status'] == 'passed'


def runtime(source, build, env):
    result = dict(env)
    qt = Path(env['Qt6_DIR']).resolve().parents[2]
    directories = [qt / 'bin', build / 'GPlatform', build]
    directories += sorted(build.glob('sdk-export/**/bin'))
    result['PATH'] = os.pathsep.join(map(str, directories)) + os.pathsep + env.get('PATH', '')
    return result


def build_environment():
    env = git_env(credential_reset_parameter=os.name == 'nt')
    # os.environ is case-insensitive on Windows, dict(os.environ) is not.
    # CPython exposes those copied keys in uppercase; preserve the CMake name.
    qt = os.environ.get('Qt6_DIR') or os.environ.get('QT6_DIR')
    if not qt:
        raise RuntimeError('Runner Qt6_DIR is missing; prepare Qt outside the workflow')
    env['Qt6_DIR'] = qt
    return env


NATIVE_TESTS = {
    'OrcaSupportOverlapCheck': 'OrcaSupportOverlapCheck',
    'OrcaMicroFillCoverageCheck': 'OrcaCandidateGCodeProbe',
    'OrcaNativeRegression_original48': 'OrcaNativeRegression',
    'OrcaNativeRegression_extended26': 'OrcaNativeRegression',
}


def verify_native_inventory(tests, build):
    names = Counter(test['name'] for test in tests)
    for name in NATIVE_TESTS:
        if names[name] != 1:
            raise RuntimeError(f'Expected exactly one registered CTest: {name}')
    for test in tests:
        name = test['name']
        if name not in NATIVE_TESTS:
            continue
        command = test.get('command', [])
        executable = Path(command[0]).resolve() if command else None
        if executable is None or executable.stem != NATIVE_TESTS[name] or not executable.is_relative_to(build.resolve()):
            raise RuntimeError(f'{name} must use the executable from this build')
        if name == 'OrcaMicroFillCoverageCheck' and command[1:] != ['--check-micro-fill-coverage']:
            raise RuntimeError('Incorrect CTest micro-fill mode')
        if name.startswith('OrcaNativeRegression_'):
            if len(command) != 9 or command[1] != name.split('_', 1)[1]:
                raise RuntimeError(f'Incorrect CTest arguments for {name}')
            probe = Path(command[5]).resolve()
            if probe.stem != 'OrcaCandidateGCodeProbe' or not probe.is_relative_to(build.resolve()):
                raise RuntimeError(f'{name} must use the Orca probe from this build')


def verify_native_junit(path):
    cases = ElementTree.parse(path).findall('.//testcase')
    for name in NATIVE_TESTS:
        matching = [case for case in cases if case.get('name') == name]
        if (len(matching) != 1 or matching[0].get('status') != 'run' or
                any(matching[0].find(tag) is not None for tag in ('failure', 'error', 'skipped'))):
            raise RuntimeError(f'Required native CTest did not pass exactly once: {name}')


def architecture(source, arch, output, report, env, *, assets_sha):
    preset = {'x64': 'release', 'arm64': 'arm_release', 'x86_64': 'x86_release'}[arch]
    build = preset_build_path(source, preset)
    output.mkdir(parents=True)
    workspace = Path(env['GPLATFORM_WORK_DIRECTORY']) / ('native-' + arch) if env.get('GPLATFORM_WORK_DIRECTORY') else output
    if workspace != output:
        workspace.mkdir()
    arguments = ['-DGPLATFORM_BUILD_TESTS=ON', '-DGPLATFORM_BUILD_SDK_CHECKS=ON',
                 '-DGPLATFORM_TEST_ASSETS_SHA=' + require_sha(assets_sha),
                 '-DJOURNALSYSTEM_BUILD_TESTS=ON',
                 '-DGPLATFORM_BUILD_ORCA_NATIVE_PROBES=ON',
                 '-DQt6_DIR=' + env['Qt6_DIR'],
                 '-DPython3_EXECUTABLE=' + sys.executable]
    if env.get('GPLATFORM_REGISTERED_TEST_ASSETS'):
        arguments.append('-DGPLATFORM_TEST_ASSETS_PATH=' + env['GPLATFORM_REGISTERED_TEST_ASSETS'])
    if os.name == 'nt':
        invocation = ("$ErrorActionPreference = 'Stop'; try { $global:LASTEXITCODE = 0; "
                      "& $env:CI_BUILD_ENTRY -SourceDir $env:CI_SOURCE_DIR -Preset release -Targets all "
                      "-CMakeArgs @($env:CI_CMAKE_ARGS | ConvertFrom-Json); exit $LASTEXITCODE "
                      "} catch { [Console]::Error.WriteLine($_); exit 1 }")
        build_env = dict(env, CI_BUILD_ENTRY=str(Path(__file__).resolve().parents[1] / 'build.ps1'), CI_SOURCE_DIR=str(source), CI_CMAKE_ARGS=json.dumps(arguments))
        build_args = ['pwsh', '-NoProfile', '-Command', invocation]
    else:
        build_env = env
        build_args = ['bash', Path(__file__).resolve().parents[1] / 'build.sh', '--source-dir', source, '--preset', preset, '--configure-only', '--', *arguments]
    def build_tests():
        code = command(build_args, source, build_env, workspace / 'configure-build.log')
        if code == 0 and os.name != 'nt':
            code = command(['cmake', '--build', '--preset', preset, '--target', 'all'], source, env, workspace / 'build.log')
        return {'returncode': code}
    built = phase(report, arch + '/build-tests', build_tests)
    test_env = runtime(source, build, env)
    if not built:
        if workspace != output:
            retain_native_logs(workspace, output)
        return {'returncode': 1}

    def ctest():
        inventory = subprocess.check_output(['ctest', '--test-dir', str(build), '--show-only=json-v1'], env=test_env)
        (output / 'ctest-inventory.json').write_bytes(inventory)
        tests = json.loads(inventory)['tests']
        verify_native_inventory(tests, build)
        junit = output / 'ctest.xml'
        test_env['GPLATFORM_NATIVE_REGRESSION_REPORT_DIR'] = str((output / 'orca-gcode').resolve())
        test_env['GPLATFORM_NATIVE_REGRESSION_WORK_DIR'] = str((workspace / 'probe-work').resolve())
        code = command(['ctest', '--test-dir', build, '--output-on-failure', '--no-tests=error',
                        '--timeout', '180', '--parallel', '1', '--output-junit', junit],
                       source, test_env, workspace / 'ctest.log')
        if code == 0:
            verify_native_junit(junit)
        return {'returncode': code, 'registered_tests': len(tests)}

    passed = phase(report, arch + '/ctest', ctest)
    if not passed and workspace != output:
        retain_native_logs(workspace, output)
    return {'returncode': 0 if passed else 1}


def retain_native_logs(workspace, output):
    for path in sorted(workspace.glob('*.log')):
        with path.open('rb') as stream:
            stream.seek(max(0, path.stat().st_size - 128 * 1024))
            (output / path.name).write_bytes(stream.read())


def windows_environment(*, script=None):
    if os.name != 'nt' or os.environ.get('VSCMD_ARG_TGT_ARCH') == 'x64':
        return None
    # Use already-installed VS, without installing tools or changing the service.
    vswhere = Path(os.environ['ProgramFiles(x86)']) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    root = os.environ.get('GPLATFORM_VS_ROOT') or subprocess.check_output([str(vswhere), '-latest', '-products', '*',
        '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'], text=True).strip()
    command_text = '''$ErrorActionPreference = 'Stop'
$dev = Join-Path $env:CI_VS_ROOT 'Common7/Tools/VsDevCmd.bat'
if ($dev -match '[%"\\r\\n]') { throw 'Unsupported VS path' }
$lines = & $env:ComSpec /d /c "`"$dev`" -arch=x64 -host_arch=x64 >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'VS environment failed' }
foreach ($line in $lines) { if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') } }
& $env:CI_PYTHON $env:CI_REGRESSION_SCRIPT @($env:CI_REGRESSION_ARGS | ConvertFrom-Json)
exit $LASTEXITCODE'''
    env = dict(os.environ, CI_VS_ROOT=root, CI_PYTHON=sys.executable,
               CI_REGRESSION_SCRIPT=str(Path(script or __file__).resolve()), CI_REGRESSION_ARGS=json.dumps(sys.argv[1:]))
    return wait_windows_tree(subprocess.Popen(['pwsh', '-NoProfile', '-Command', command_text], env=env))


def wait_windows_tree(process):
    try:
        return process.wait()
    finally:
        if process.poll() is None:
            subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)
            process.wait(timeout=15)
