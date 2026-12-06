"""Run the maintained acceptance entry on the deployed Windows App."""
from __future__ import annotations
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import re
import sys

from common import digest, text_git, write_json
from mac_regression import server_regression
from regression_reports import case_attempts
from windows_capture import attempt_file, decode_capture


EVIDENCE_PROTOCOL = 'attempt-evidence-v1'


def verify_capture(attempt, step):
    evidence = step.get('evidence')
    if not isinstance(evidence, list) or len(evidence) < 2:
        raise RuntimeError('Windows screenshot is missing its actual capture')
    size = decode_capture(attempt, evidence[1])['decodedSize']
    if size != [1382, 954]:
        raise RuntimeError(f'Windows screenshot size differs: {attempt / evidence[1]}: {size}')


def verify_receipts(directory, case, scene):
    expected = set()
    journal = json.loads((scene / 'events/Journal.json').read_text(encoding='utf-8'))
    entries = (entry for entry in journal['entries'] if isinstance(entry, dict))
    for index, entry in enumerate(entries, 1):
        if (entry['kind'] == 'verify.screenshot' or
                (entry['kind'] == 'action' and entry['payload'].get('code') == 'screenshot.capture')):
            expected.add(index)
    attempts = case_attempts(case)
    if not attempts:
        raise RuntimeError(f'Invalid screenshot attempt history: {case["id"]}')
    for relative in attempts:
        attempt = directory / relative
        stage = relative.parent.name or 'initial'
        execution = json.loads(attempt_file(attempt, 'execution_result.json').read_text(encoding='utf-8'))
        receipt = json.loads(attempt_file(attempt, 'evidence-receipt.json').read_text(encoding='utf-8'))
        identity = dict(protocol=EVIDENCE_PROTOCOL, run=directory.name, case=case['id'], attempt=stage)
        if receipt.get('settled') is not True or any(receipt.get(key) != value for key, value in identity.items()):
            raise RuntimeError(f'Screenshot receipt identity or settlement differs: {attempt}')
        captures = receipt['captures']
        rows = {row['step']: row for row in captures}
        if len(rows) != len(captures) or rows.keys() != expected:
            raise RuntimeError(f'Screenshot receipt inventory differs: {attempt}')
        results = {row['index']: row for row in execution['results']}
        for index in expected:
            row, step = rows[index], results.get(index, {})
            comparison = step.get('comparison', {})
            if (row.get('status') not in ('passed', 'failed', 'not_run', 'skipped') or
                    row['status'] != step.get('status', 'not_run') or
                    row.get('decodedSize') != comparison.get('actualSize') or
                    row.get('differentPixels') != comparison.get('differentPixels')):
                raise RuntimeError(f'Screenshot receipt disagrees with the original result: {attempt} step {index}')
            sha = row.get('sha256')
            if sha is not None and (not isinstance(sha, str) or not re.fullmatch(r'[a-f0-9]{64}', sha)):
                raise RuntimeError(f'Invalid screenshot SHA256: {attempt} step {index}')
            if row['status'] == 'passed':
                verify_window(execution, case['id'])
                if (not sha or sha != comparison.get('actualSha256') or row['decodedSize'] != [1382, 954] or
                        row['differentPixels'] != 0 or comparison.get('mode') != 'exact' or step.get('evidence')):
                    raise RuntimeError(f'Screenshot receipt lacks a completed exact capture: {attempt} step {index}')
            elif relative == attempts[-1]:
                raise RuntimeError(f'Windows screenshot did not pass: {attempt} step {index}')
            elif sha:
                reference = step.get('screenshotEvidence', {}).get('actual')
                if isinstance(reference, str) and reference.startswith('../'):
                    failure_dir = directory / 'failures' / stage / case['id']
                    absolute = Path(os.path.abspath(attempt / reference))
                    if not absolute.is_relative_to(failure_dir):
                        raise RuntimeError(f'Failed screenshot points outside its evidence: {attempt} step {index}')
                    capture = attempt_file(failure_dir, absolute.relative_to(failure_dir).as_posix())
                else:
                    capture = attempt_file(attempt, reference)
                if digest(capture) != sha:
                    raise RuntimeError(f'Failed screenshot attachment differs from its receipt: {attempt} step {index}')


def verify_window(execution, case):
    window = execution.get('actualWindow', {})
    if window.get('devicePixelRatio') != 1 or window.get('logicalSize') != [1382, 954]:
        raise RuntimeError(f'Windows regression display profile differs: {case}')


def require_desktop():
    if sys.platform != 'win32':
        raise RuntimeError('Windows Journal regression requires Windows')
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    session = wintypes.DWORD()
    if not kernel.ProcessIdToSessionId(os.getpid(), ctypes.byref(session)) or session.value == 0:
        raise RuntimeError('Run the Windows runner in a logged-in desktop session, not Session 0')
    user = ctypes.WinDLL('user32', use_last_error=True)
    user.OpenInputDesktop.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    user.OpenInputDesktop.restype = wintypes.HANDLE
    user.SwitchDesktop.argtypes = (wintypes.HANDLE,)
    user.CloseDesktop.argtypes = (wintypes.HANDLE,)
    desktop = user.OpenInputDesktop(0, False, 0x0100)
    if not desktop:
        raise RuntimeError('Windows regression requires an accessible, unlocked input desktop')
    try:
        if not user.SwitchDesktop(desktop):
            raise RuntimeError('Windows regression requires an unlocked desktop')
    finally:
        user.CloseDesktop(desktop)


def regression(source, executable, output, env, *, assets, assets_sha):
    source, executable, output = Path(source), Path(executable), Path(output)
    require_desktop()
    if not executable.is_file():
        raise RuntimeError('Windows regression executable is missing from the deployed App')
    output.mkdir(parents=True, exist_ok=True)
    tools = source / 'tools/journal'
    write_json(output / 'regression-inputs.json', dict(application=str(executable),
        application_sha256=digest(executable), app_sha=text_git(source, 'rev-parse', 'HEAD'),
        assets_sha=assets_sha, assets_path=str(assets), journalTools={name: digest(tools / name) for name in
        ('journal_runner.py', 'journal_execution_session.py', 'journal_display_profile.py')}))
    sys.path.insert(0, str(tools))
    from session_repository import discover_scenarios
    scenes = [directory / 'metadata.json' for directory in discover_scenarios(assets / 'scenarios')]
    pending = []
    for metadata in scenes:
        declaration = json.loads(metadata.read_text(encoding='utf-8'))
        review = declaration.get('baselineReview', {})
        if review.get('platform') != 'Windows amd64' or review.get('status') != 'approved':
            pending.append(metadata.parent.name)
        directory = declaration.get('preconditions', {}).get('applicationDirectory')
        if (directory and Path(directory).resolve() != executable.parent.resolve()
                and not declaration.get('deploymentResources')):
            raise RuntimeError(f'Windows DB baseline deployment directory differs for '
                               f'{metadata.parent.name}: expected {directory}; actual {executable.parent}')
    if not scenes or pending:
        raise RuntimeError(f'Windows standards require reviewed baselines before CI: {pending}')
    native = dict(env)
    native.pop('QT_QPA_PLATFORM', None)
    native['PYTHONIOENCODING'] = 'utf-8'
    native['GPLATFORM_SCREENSHOT_VERIFIER'] = str(Path(__file__).with_name('windows_capture.py').resolve())
    # The existing Server owns scheduling, display policy and serial rechecks.
    summary, directory = server_regression(source, executable, output, native, assets=assets,
                                           evidence_protocol=EVIDENCE_PROTOCOL)
    if (summary.get('status') != 'passed' or not summary.get('runComplete')
            or summary.get('selectionScope') != 'all' or summary.get('candidateCollection') or summary.get('cleanupError')):
        raise RuntimeError('Windows regression did not pass the complete Server task')
    names = [scene.parent.name for scene in scenes]
    if (summary.get('plannedCases') != names or summary.get('completedCaseCount') != len(names)
            or sorted(case['id'] for case in summary['cases']) != names
            or any(case.get('status') != 'passed' for case in summary['cases'])):
        raise RuntimeError('Windows regression did not pass every scene in the fixed asset inventory')
    by_name = {scene.parent.name: scene.parent for scene in scenes}
    for case in summary['cases']:
        if summary.get('evidenceProtocol') == EVIDENCE_PROTOCOL:
            verify_receipts(directory, case, by_name[case['id']])
        attempts = case_attempts(case)
        if not attempts:
            raise RuntimeError(f'Invalid Windows regression attempt history: {case["id"]}')
        result = attempt_file(directory / attempts[-1], 'execution_result.json')
        execution = json.loads(result.read_text(encoding='utf-8'))
        verify_window(execution, case['id'])
        if summary.get('evidenceProtocol') == EVIDENCE_PROTOCOL:
            continue
        for step in execution.get('results', []):
            if step['kind'] == 'verify.screenshot' or step.get('actionCode') == 'screenshot.capture':
                verify_capture(result.parent, step)
    return dict(status='passed', assets_sha=assets_sha, assets_path=str(assets), case_count=summary['completedCaseCount'],
                summary_path=str(directory / 'summary.json'))
