#!/usr/bin/env python3
"""Run versioned App acceptance assets through JournalSystem and business checks."""
import argparse
import json
import os
from pathlib import Path
import shutil
import signal
import sys
import tempfile
import threading
import uuid
from datetime import datetime
from concurrent.futures import ThreadPoolExecutor, FIRST_COMPLETED, wait
from xml.etree import ElementTree

from acceptance import (application_dependencies, digest, load_case, read_json, run_case,
                        refresh_case_comparisons, write_case_result, write_json, write_summary)
from acceptance_configuration import (INITIALIZATION_JOURNAL, cleanup_configuration,
                                      configuration_environment, configuration_files,
                                      owned_application_exited, prepare_theme, seal_configuration)
from acceptance_artifacts import settle_journal, settle_log, write_receipt
from output_scope import WorkScope, absolute_directory, output_root, project_root, recover_output
from verification_methods import METHODS, SUPPLEMENTAL_VALIDATORS, VALIDATORS
from screenshot_review import checkpoint_declarations, collect_screenshots


DEFAULT_PARALLELISM = 3
SERIAL_RECHECK_STAGES = ('serial-recheck', 'serial-recheck-2')


def case_directory(root, name, stage):
    return (root if stage == 'initial' else root / stage) / name


def validate_parallelism(value):
    if type(value) is not int or value < 1:
        raise ValueError('并行数量必须为正整数')
    return value


def regression_environment(*, background=False):
    """All children render while inactive. Only parallel Mac children avoid focus."""
    environment = dict(GPLATFORM_BACKGROUND_RENDERING='1')
    if sys.platform == 'win32':
        environment.update(QT_ENABLE_HIGHDPI_SCALING='0', QT_SCALE_FACTOR='1', QT_FONT_DPI='96')
    elif sys.platform == 'darwin':
        environment['QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM'] = '1' if background else '0'
    return environment


def select_cases(names, cases=None, *, exclude=''):
    """Keep explicit filters effective and distinguish them from the full manifest."""
    requested = cases if cases is not None else 'p3_height_color_export'
    selected = names[:] if requested == 'all' else requested.split(',')
    selected = [name for name in selected if name not in exclude.split(',')]
    if not selected or len(selected) != len(set(selected)) or set(selected) - set(names):
        raise ValueError('Select distinct existing scenario IDs')
    return selected


def update_run_summary(summary):
    cases, planned = summary['cases'], summary['plannedCases']
    summary.update(completedCaseCount=len(cases), plannedCaseCount=len(planned),
        runComplete=len(cases) == len(planned), notRunCases=[name for name in planned if name not in {c['id'] for c in cases}])
    statuses = [case['status'] for case in cases]
    summary['status'] = ('failed' if 'failed' in statuses else 'blocked' if 'blocked' in statuses else
                         'pending' if 'pending' in statuses else
                         'not_verified' if not summary['runComplete'] or 'not_verified' in statuses else
                         'needs_review' if 'needs_review' in statuses else 'passed')
    initial = [(c['id'], c.get('attempts', [c])[0]['status']) for c in cases]
    summary['initialFullyPassedCases'] = [name for name, status in initial if status == 'passed']
    summary['initialNeedsReviewCases'] = [name for name, status in initial if status == 'needs_review']
    summary['initialExecutionPassedCases'] = [name for name, status in initial if status in ('passed', 'needs_review')]
    summary['initialHardFailedCases'] = [name for name, status in initial if status in ('failed', 'blocked')]
    summary['initialNotRunCases'] = summary['notRunCases']
    summary['finalFullyPassedCases'] = [c['id'] for c in cases if c['status'] == 'passed']
    summary['finalNeedsReviewCases'] = [c['id'] for c in cases if c['status'] == 'needs_review']
    summary['finalExecutionFailedCases'] = [c['id'] for c in cases if c['status'] in ('failed', 'blocked')]
    summary['finalNotFullyPassedCases'] = [name for name in planned if name not in summary['finalFullyPassedCases']]
    for field in ('initialFullyPassed', 'initialNeedsReview', 'initialExecutionPassed', 'initialHardFailed',
                  'initialNotRun', 'finalFullyPassed', 'finalNeedsReview', 'finalExecutionFailed', 'finalNotFullyPassed'):
        summary[field + 'Count'] = len(summary[field + 'Cases'])
    summary['executionStatus'] = ('passed' if summary['status'] in ('passed', 'needs_review') else summary['status'])


def recheck_cases(summary, previous_stage):
    return [c['id'] for c in summary['cases']
            if c['attempts'][0]['status'] == 'needs_review'
            and c['attempts'][-1]['stage'] == previous_stage
            and c['status'] in ('needs_review', 'failed', 'blocked')
            and not c['attempts'][-1].get('cleanupError')]


def write_junit(output, summary):
    cases = {case['id']: case for case in summary['cases']}
    suite = ElementTree.Element('testsuite', name='Journal acceptance', tests=str(len(summary['plannedCases'])))
    failed = skipped = 0
    for name in summary['plannedCases']:
        row = cases.get(name, {})
        case = ElementTree.SubElement(suite, 'testcase', name=name, classname='Journal')
        if row.get('status') in ('failed', 'blocked', 'needs_review'):
            failed += 1
            ElementTree.SubElement(case, 'failure', message=row['status']).text = row['result']
        elif row.get('status') != 'passed':
            skipped += 1
            ElementTree.SubElement(case, 'skipped', message=row.get('status', 'not_run'))
    suite.set('failures', str(failed))
    suite.set('skipped', str(skipped))
    ElementTree.ElementTree(suite).write(output / 'junit.xml', encoding='utf-8', xml_declaration=True)


def main(argv=None, *, session=None, session_factory=None, progress=None, between_cases=None,
         pause_requested=None, cancel_event=None, compact_evidence=False, from_cli=False):
    app_root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, help='Complete host source (compatibility entry)')
    parser.add_argument('--assets', type=Path, default=app_root / 'tests/TestAssets')
    parser.add_argument('--journal-tools', type=Path, default=app_root / 'tools/journal',
                        help='Override the bundled Journal tools directory for development')
    parser.add_argument('--list', action='store_true')
    parser.add_argument('--list-methods', action='store_true', help='Print the fixed method and adapter registry')
    parser.add_argument('--application', type=Path)
    parser.add_argument('--cases', help='Comma-separated IDs, or all; defaults to all for --list, otherwise p3_height_color_export')
    parser.add_argument('--exclude', default='')
    parser.add_argument('--jobs', type=int, default=1,
                        help='Maximum simultaneous independent App instances')
    parser.add_argument('--recheck-failed-serial', action='store_true',
                        help='Re-run completed scenarios needing review serially in up to two rounds')
    parser.add_argument('--capture-candidates', action='store_true',
                        help='Capture DB/screenshots at existing checkpoints for review; never adopts standards or passes formal acceptance')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--exports', type=Path, help='Actual App export directory; files must be generated in this run')
    args = parser.parse_args(argv)
    try:
        validate_parallelism(args.jobs)
    except ValueError as exc:
        parser.error(str(exc))
    if args.jobs > 1 and session is not None and session_factory is None:
        parser.error('Parallel replay requires an independent session for each case')
    if args.list_methods:
        print(json.dumps(dict(schemaVersion=2, methods=METHODS, validators=VALIDATORS,
                              supplementalChecks=SUPPLEMENTAL_VALIDATORS), ensure_ascii=True, indent=2))
        return 0
    if args.source:
        args.assets = args.source / 'App/tests/TestAssets'
        args.journal_tools = args.source / 'App/tools/journal'
    if not (args.assets / 'catalog.json').is_file():
        parser.error('TestAssets catalog missing. Configure native tests or run from the App root: '
                     'cmake -P cmake/thirdparty/fetch_test_assets.cmake')
    if not (args.journal_tools / 'journal_execution_session.py').is_file():
        parser.error(f'Journal tools not found at {args.journal_tools}; use the bundled App tools/journal directory')
    sys.path.insert(0, str(args.journal_tools.resolve()))
    from journal_runner import load_journal
    from journal_execution_session import JournalExecutionSession
    from journal_runner import ScreenshotComparisons, write_report
    from session_repository import JournalSessionRepository, discover_scenarios
    try:
        names = [directory.name for directory in discover_scenarios(args.assets / 'scenarios')]
    except ValueError as exc:
        parser.error(str(exc))
    if args.list:
        try:
            listed = select_cases(names, args.cases or 'all', exclude=args.exclude)
        except ValueError as exc:
            parser.error(str(exc))
        for name in listed:
            row = dict(case=name, journal=str((args.assets / 'scenarios' / name / 'events/Journal.json').resolve()), missingFixtures=[])
            try:
                case = load_case(args.assets, name, load_journal)
                row.update(entries=len(case['document']['entries']), durationMs=case['document']['entries'][-1]['atMs'],
                           checks=[c['id'] for c in case['metadata'].get('checks', [])], preflight='ready',
                           scope=case['metadata']['scope'], testPurpose=case['metadata']['testPurpose'],
                           verificationPlan=case['verificationPlan'])
            except Exception as exc:
                row.update(preflight='blocked', error=str(exc))
            print(json.dumps(row, ensure_ascii=True), flush=True)
        return 0
    if not args.application:
        parser.error('--application is required')
    try:
        selected = select_cases(names, args.cases, exclude=args.exclude)
    except ValueError as exc:
        parser.error(str(exc))
    if (sys.platform == 'win32' and from_cli and set(selected) == set(names)
            and (args.cases == 'all' or len(names) > 1)):
        parser.error('Full regression: cmake --workflow --preset regression')
    root = output_root(args.source.resolve() if args.source else project_root(app_root))
    output = (args.output or root / 'regression' / datetime.now().strftime('local-%Y%m%d_%H%M%S_%f')).absolute()
    absolute_directory(output)
    output.mkdir(parents=True, exist_ok=False)
    summary = dict(schemaVersion=1, status='not_verified', plannedCases=selected, cases=[],
                   applicationPath=str(args.application.resolve()), assetsRoot=str(args.assets.resolve()),
                   selectionScope='all' if args.cases == 'all' and selected == names else 'explicit')
    if args.capture_candidates:
        summary['candidateCollection'] = True
    compact = compact_evidence and not args.capture_candidates
    summary['environmentOverrides'] = regression_environment(background=args.jobs > 1)
    update_run_summary(summary)
    summary.update(parallelism=args.jobs, stage='initial', serialRecheck=args.recheck_failed_serial,
                   applicationSha256=None)
    summary['screenshotCheckpoints'] = {}
    for name in selected:
        try:
            document = read_json(args.assets / 'scenarios' / name / 'events/Journal.json')
            summary['screenshotCheckpoints'][name] = checkpoint_declarations(document)
        except Exception:
            pass  # run_case records the declaration/preflight failure.
    if cancel_event is None:
        cancel_event = getattr(session, 'cancel_event', None)
    initialization = summary['initialization'] = dict(status='not_started')
    workspace = None
    scope = None
    seed_workspace = None
    seed_safe_to_remove = True
    reviews = ThreadPoolExecutor(max_workers=1, thread_name_prefix='journal-review')
    comparisons = ScreenshotComparisons()
    pending_reviews = []
    waiting_reviews = []
    finished_outputs = set()

    def submit_review(checkpoints, execution, case_output):
        waiting_reviews.append((checkpoints, execution, case_output))

    def finish_comparisons(changed):
        for case in summary['cases']:
            for attempt in case.get('attempts', [case]):
                case_output = (output / attempt['result']).parent
                if str(case_output) in changed:
                    attempt['status'] = refresh_case_comparisons(case_output)['status']
            case['status'] = case['attempts'][-1]['status']
            case['outcome'] = ('passed_after_recheck' if len(case['attempts']) > 1 and
                               case['status'] == 'passed' else case['status'])
        update_run_summary(summary)

    def finish_reviews():
        changed = False
        for request in waiting_reviews[:]:
            checkpoints, execution, case_output = request
            if (str(case_output) not in finished_outputs or
                    any(step.get('status') == 'pending' for step in execution.get('results', []))):
                continue
            pending_reviews.append((case_output, reviews.submit(
                finish_review, case_output, checkpoints, execution)))
            waiting_reviews.remove(request)
        for case_output, future in pending_reviews[:]:
            if not future.done():
                continue
            result = json.loads((case_output / 'case_result.json').read_text(encoding='utf-8'))
            try:
                result['screenshotReview'] = future.result()
                result['reviewStatus'] = 'pending' if result['screenshotReview']['pendingCount'] else 'not_applicable'
            except Exception as exc:
                result.update(reviewStatus='failed', screenshotReviewError=str(exc))
                if compact:
                    result.setdefault('evidenceCleanupErrors', []).append(str(exc))
            checks = json.loads((case_output / 'checks.json').read_text(encoding='utf-8'))
            write_case_result(case_output, result, checks)
            pending_reviews.remove((case_output, future))
            changed = True
        return changed

    def finish_review(case_output, checkpoints, execution):
        if not compact:
            return collect_screenshots(checkpoints, execution, case_output)
        if execution.get('applicationKeptOpen') or execution.get('cleanupErrors'):
            raise RuntimeError('Replay evidence still has an application writer')
        relative = case_output.relative_to(output)
        stage = relative.parts[0] if len(relative.parts) > 1 else 'initial'
        failure_dir = output / 'failures' / stage / case_output.name
        execution_path = case_output / 'execution_result.json'
        execution = read_json(execution_path)
        receipt = settle_journal(case_output, execution, checkpoints, failure_dir=failure_dir)
        status = read_json(case_output / 'case_result.json')['status']
        settle_log(case_output, execution, status, failure_dir=failure_dir)
        write_json(execution_path, execution)
        write_report(case_output / 'verification_report.html', execution)
        review = collect_screenshots(checkpoints, execution, case_output, compact=True, evidence_root=output)
        receipt['settled'] = True
        write_receipt(case_output / 'evidence-receipt.json', receipt)
        return review

    def refresh_pending():
        changed = comparisons.collect(outputs=finished_outputs)
        finish_comparisons(changed)
        reviews_changed = finish_reviews()
        if changed or reviews_changed:
            write_summary(output, summary)

    def cancelled():
        return cancel_event is not None and cancel_event.is_set()

    def check_cancelled():
        if cancelled():
            raise InterruptedError('Replay cancelled by caller')

    def initialize():
        nonlocal seed_safe_to_remove
        document = load_journal(INITIALIZATION_JOURNAL)
        seed = seed_workspace / 'config'
        seed.mkdir(parents=True)
        dependencies = sorted(application_dependencies(args.application), key=lambda row: row['path'])
        initialization.update(journal=str(INITIALIZATION_JOURNAL), journalSha256=document['journalSha256'],
                              applicationSha256=summary['applicationSha256'], deployedDependencies=dependencies,
                              configurationRoot=str(seed), totalEntries=len(document['entries']))
        write_summary(output, summary)
        instance = session
        if instance is None:
            instance = session_factory(None) if session_factory else JournalExecutionSession(cancel_event=cancel_event)
        overrides = configuration_environment(seed, regression_environment())
        check_cancelled()
        seed_safe_to_remove = False
        result_dir = output / '.initialization'
        execution = instance.run(INITIALIZATION_JOURNAL, application=args.application, output_dir=result_dir,
                                 startup_timeout=120, replay_timeout=30, environment_overrides=overrides)
        exited = owned_application_exited(execution)
        seed_safe_to_remove = exited or ('applicationPid' not in execution and
                                         not execution.get('applicationKeptOpen') and not execution.get('success'))
        actual_output = Path(execution['outputPath']) if execution.get('outputPath') else None
        if actual_output == result_dir and (result_dir / 'execution_result.json').is_file():
            initialization['result'] = '.initialization/execution_result.json'
        elif actual_output is not None:
            initialization['diagnosticOutput'] = str(actual_output)
        initialization.update(completedEntries=execution.get('completedEntries', 0),
                              journalAcceptance=execution.get('acceptance'), applicationExitConfirmed=exited)
        if execution.get('cleanupErrors'):
            summary['cleanupError'] = '; '.join(execution['cleanupErrors'])
        check_cancelled()
        if not execution.get('success') or summary.get('cleanupError'):
            raise RuntimeError(execution.get('error') or summary.get('cleanupError') or
                               'Initialization Journal execution failed')
        if not exited:
            raise RuntimeError('Initialization App exit could not be confirmed')
        if ('result' not in initialization or execution.get('completedEntries') != len(document['entries']) or
                execution.get('journalSha256') != document['journalSha256'] or
                digest(INITIALIZATION_JOURNAL) != document['journalSha256']):
            raise RuntimeError('Initialization Journal did not complete with the frozen input')
        if (digest(args.application) != summary['applicationSha256'] or
                sorted(application_dependencies(args.application), key=lambda row: row['path']) != dependencies):
            raise RuntimeError('Application or deployed dependencies changed during initialization')
        initialization.update(seal_configuration(seed), status='ready')

    def execute_case(case_index, name, stage, jobs, expected_inputs):
        check_cancelled()
        if progress:
            progress(dict(case=name, index=case_index, total=len(selected), phase='begin', stage=stage))
        print('BEGIN ' + name, flush=True)
        case_output = case_directory(output, name, stage)
        case_exports = args.exports
        owned_exports = case_directory(workspace / 'exports', name, stage) if case_exports is None and compact else None
        attempt = None
        safe_to_remove = True
        config = dict(stage=stage, seedSha256=initialization['seedSha256'])
        try:
            try:
                if expected_inputs is not None and load_case(args.assets, name, load_journal)['hashes'] != expected_inputs:
                    raise RuntimeError('Scenario inputs changed before serial recheck: ' + name)
                if args.exports is not None and (len(selected) > 1 or args.recheck_failed_serial):
                    case_exports = case_directory(args.exports / output.name, name, stage)
                    case_exports.mkdir(parents=True, exist_ok=False)
                attempt = Path(tempfile.mkdtemp(dir=workspace, prefix='attempt-'))
                root = attempt / 'config'
                config['configurationRoot'] = str(root)
                seed = seed_workspace / 'config'
                if configuration_files(seed) != initialization['files']:
                    raise RuntimeError('Sealed configuration changed before copying')
                shutil.copytree(seed, root)
                if configuration_files(root) != initialization['files']:
                    raise RuntimeError('Attempt configuration differs from the sealed state')
                prepare_theme(root / 'GPlatform.ini', case_theme(name))
                config['initialFiles'] = configuration_files(root)
                overrides = configuration_environment(root, regression_environment(background=jobs > 1))
            except Exception as exc:
                case_output.mkdir(parents=True)
                result = dict(schemaVersion=3, id=name, status='blocked', executionStatus='not_started',
                              executionResultPath=None, error=f'Configuration preparation failed: {exc}',
                              methodResults=[], batchReportPath=Path(os.path.relpath(output / 'report.html', case_output)).as_posix())
                write_case_result(case_output, result, [])
            else:
                check_cancelled()
                instance = session_factory(name) if session_factory else session
                if instance is None:
                    instance = JournalExecutionSession(cancel_event=cancel_event)
                safe_to_remove = False
                result = run_case(args.assets, name, args.application, case_output, case_exports,
                                  instance, load_journal, review_screenshots=True, environment_overrides=overrides,
                                  review_submit=submit_review, comparisons=comparisons, batch_report=output / 'report.html',
                                  capture_candidates=args.capture_candidates, compact_evidence=compact,
                                  owned_exports=owned_exports,
                                  failure_dir=output / 'failures' / stage / name,
                                  declarations=case_directory(workspace / 'declarations', name, stage))
                if result['executionStatus'] == 'not_started':
                    safe_to_remove = True
                elif (case_output / 'execution_result.json').is_file():
                    execution = read_json(case_output / 'execution_result.json')
                    config['applicationExitConfirmed'] = owned_application_exited(execution)
                    safe_to_remove = config['applicationExitConfirmed'] or ('applicationPid' not in execution and
                                        not execution.get('applicationKeptOpen') and not execution.get('success'))
                if config.get('applicationExitConfirmed'):
                    try:
                        config['finalFiles'] = configuration_files(root)
                    except (OSError, ValueError) as exc:
                        config['fileEvidenceError'] = str(exc)
        except Exception as exc:
            if isinstance(exc, InterruptedError) and cancelled():
                raise
            case_output.mkdir(parents=True, exist_ok=True)
            result_file = case_output / 'case_result.json'
            checks_file = case_output / 'checks.json'
            result = read_json(result_file) if result_file.is_file() else dict(
                schemaVersion=3, id=name, executionResultPath=None, methodResults=[])
            result.update(status='blocked' if safe_to_remove else 'failed', error=str(exc))
            write_case_result(case_output, result, read_json(checks_file) if checks_file.is_file() else [])
        finally:
            if attempt is not None:
                cleanup_configuration(attempt, config, safe=safe_to_remove)
            if config.get('cleanupError') and not (case_output / 'case_result.json').is_file():
                raise RuntimeError(config['cleanupError'])
        result['configuration'] = config
        write_json(case_output / 'case_result.json', result)
        return result

    def case_theme(name):
        try:
            metadata = json.loads((args.assets / 'scenarios' / name / 'metadata.json').read_text(encoding='utf-8'))
            return metadata.get('preconditions', {}).get('theme')
        except (OSError, ValueError, TypeError, AttributeError):
            return None  # run_case records preparation blockers.

    def record_cleanup_failures():
        reviewing = {path for path, _ in pending_reviews}
        for case in summary['cases']:
            attempt = case['attempts'][-1]
            case_path = output / attempt['result']
            if case_path.parent in reviewing:
                # The background evidence review can still rewrite the execution result.
                continue
            path = case_path.parent / 'execution_result.json'
            execution = read_json(path) if path.is_file() else {}
            result = read_json(case_path)
            errors = list(execution.get('cleanupErrors', []))
            errors.extend(str(error) for error in result.get('evidenceCleanupErrors', []))
            config_error = result.get('configuration', {}).get('cleanupError')
            if config_error:
                errors.append(config_error)
            if errors:
                message = '; '.join(errors)
                attempt.update(status='failed', cleanupError=message)
                case.update(status='failed', outcome='failed')
                if result.get('cleanupError') != message or result['status'] != 'failed':
                    result.update(status='failed', cleanupError=message, error=result.get('error') or message)
                    write_case_result(case_path.parent, result, read_json(case_path.with_name('checks.json')))
        update_run_summary(summary)

    def run_stage(names, jobs, stage):
        nonlocal comparisons
        summary['stage'] = stage
        write_summary(output, summary)
        index = 0
        futures = {}

        with ThreadPoolExecutor(max_workers=jobs, thread_name_prefix='journal-replay') as replays:
            while index < len(names) or futures:
                drained = not futures
                if drained:
                    check_cancelled()
                    if index >= len(names):
                        break
                    if index and between_cases is not None:
                        between_cases(refresh_pending)
                        check_cancelled()
                # A pause request stops refilling, then waits for active peers to drain.
                pause_pending = (not drained and between_cases is not None and
                                 (pause_requested is None or pause_requested()))
                while (not cancelled() and not pause_pending and
                       len(futures) < jobs and index < len(names)):
                    name = names[index]
                    expected_inputs = None
                    if stage in SERIAL_RECHECK_STAGES:
                        first = next(c for c in summary['cases'] if c['id'] == name)['attempts'][0]
                        original = json.loads((output / first['result']).read_text(encoding='utf-8'))
                        if (digest(args.application) != summary['applicationSha256'] or
                                sorted(application_dependencies(args.application), key=lambda d: d['path']) !=
                                sorted(original['provenance']['deployedDependencies'], key=lambda d: d['path'])):
                            raise RuntimeError('Program or deployed dependencies changed before serial recheck: ' + name)
                        expected_inputs = original['provenance']['inputs']
                    futures[replays.submit(execute_case, selected.index(name) + 1, name, stage, jobs,
                                           expected_inputs)] = name
                    index += 1
                if not futures:
                    check_cancelled()
                    continue
                completed, _ = wait(futures, return_when=FIRST_COMPLETED)
                for future in completed:
                    name = futures.pop(future)
                    try:
                        result = future.result()
                    except InterruptedError:
                        if cancelled():
                            continue
                        raise
                    relative = (case_directory(Path(), name, stage) / 'case_result.json').as_posix()
                    attempt = dict(stage=stage, parallelism=jobs, status=result['status'], result=relative)
                    case = next((c for c in summary['cases'] if c['id'] == name), None)
                    if case is None:
                        case = dict(id=name, attempts=[])
                        summary['cases'].append(case)
                    case['attempts'].append(attempt)
                    case.update(status=result['status'], result=relative)
                    finished_outputs.add(str((output / relative).parent.resolve()))
                    summary['cases'].sort(key=lambda c: selected.index(c['id']))
                    finish_reviews()
                    record_cleanup_failures()
                    write_summary(output, summary)
                    print('END ' + stage + ' ' + name + ': ' + case['status'], flush=True)
                    if progress:
                        progress(dict(case=name, index=selected.index(name) + 1, total=len(selected),
                                      phase='end', status=case['status'], stage=stage))
                # Finished scenes can be finalized while other writers replay;
                # their output identities prevent mutating a live execution.
                finish_comparisons(comparisons.collect(outputs=finished_outputs))
                finish_reviews()
                record_cleanup_failures()
                write_summary(output, summary)
        # Failure selection must see completed pixel checks, not pending results.
        finish_comparisons(comparisons.close())
        finish_reviews()
        wait([future for _, future in pending_reviews])
        finish_reviews()
        record_cleanup_failures()
        write_summary(output, summary)
        check_cancelled()

    try:
        summary['stage'] = 'initialization'
        write_summary(output, summary)
        check_cancelled()
        initialization['status'] = 'running'
        summary['applicationSha256'] = digest(args.application)
        recover_output(root)
        scope = WorkScope(root, 'journal-' + uuid.uuid4().hex)
        workspace = scope.begin(owner='local Journal acceptance')
        seed_workspace = workspace / 'seed'
        print('BEGIN initialization', flush=True)
        initialize()
        print('END initialization: ready', flush=True)
        run_stage(selected, args.jobs, 'initial')
        summary['initialFailedCases'] = [c['id'] for c in summary['cases'] if c['status'] == 'failed']
        if args.recheck_failed_serial and not args.capture_candidates:
            previous_stage = 'initial'
            for stage in SERIAL_RECHECK_STAGES:
                failed = recheck_cases(summary, previous_stage)
                if not failed:
                    break
                if between_cases is not None:
                    between_cases(refresh_pending)
                check_cancelled()
                comparisons = ScreenshotComparisons()
                round_result = dict(stage=stage, plannedCases=failed[:], plannedCount=len(failed))
                summary.setdefault('recheckRounds', []).append(round_result)
                run_stage(failed, 1, stage)
                attempts = [c for c in summary['cases'] if c['id'] in failed and c['attempts'][-1]['stage'] == stage]
                round_result.update(completedCount=len(attempts),
                    fixedCount=sum(c['status'] == 'passed' for c in attempts),
                    needsReviewCount=sum(c['status'] == 'needs_review' for c in attempts),
                    executionFailedCount=sum(c['status'] in ('failed', 'blocked') for c in attempts))
                previous_stage = stage
        summary['stage'] = 'finished'
    except Exception as exc:
        summary.update(status='failed', error=str(exc))
        if isinstance(exc, InterruptedError) or cancelled():
            summary['cancelled'] = True
        if summary['stage'] == 'initialization':
            initialization.update(status='cancelled' if summary.get('cancelled') else 'failed', error=str(exc))
    finally:
        try:
            finish_comparisons(comparisons.close())
            finish_reviews()
            reviews.shutdown(wait=True)
            finish_reviews()
            record_cleanup_failures()
        except Exception as exc:
            summary.update(status='failed', screenshotReviewError=str(exc))
        finally:
            reviews.shutdown(wait=True)
        if seed_workspace is not None and seed_workspace.exists():
            cleanup_configuration(seed_workspace, initialization, safe=seed_safe_to_remove)
            if initialization.get('cleanupError'):
                summary.setdefault('cleanupError', initialization['cleanupError'])
        retained = any(a.get('cleanupError') for c in summary['cases'] for a in c['attempts'])
        if retained:
            summary['retainedWorkDirectory'] = str(workspace)
        elif scope and workspace is not None and not summary.get('cleanupError'):
            try:
                scope.transfer('executing', 'finished', released=True, result=str(output))
                receipt = scope.reclaim()
                if receipt['phase'] != 'reclaimed':
                    raise RuntimeError(receipt['cleanup_blocked']['reason'])
            except (OSError, RuntimeError, ValueError) as exc:
                summary.setdefault('cleanupError', str(exc))
        if summary.get('error') or summary.get('cleanupError'):
            summary['status'] = 'failed'
        summary['recheckPassedCount'] = sum(c.get('outcome') == 'passed_after_recheck' for c in summary['cases'])
        write_summary(output, summary)
        write_junit(output, summary)
        try:
            JournalSessionRepository(playbacks=output.parent).remember_result(output)
        except OSError as exc:
            print(f'无法记录最近结果入口：{exc}', file=sys.stderr)
    return 0 if summary['status'] in {'passed', 'needs_review'} else 1 if summary['status'] in {'failed', 'blocked'} else 2


if __name__ == '__main__':
    stop = threading.Event()
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    sys.exit(main(cancel_event=stop, from_cli=True))
