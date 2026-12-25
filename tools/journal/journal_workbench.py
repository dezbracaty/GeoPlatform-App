"""Machine-local task owner shared by every browser connected to the workbench."""
import copy
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlencode
import uuid

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS.parent))
from journalsystem import JournalSystem
from journal_runner import JournalRunner, finish_result, load_journal
from journal_execution_session import (JournalExecutionSession, _child_environment,
    _identify_owned_macos_application, _terminate_owned_application, connect_owned_application)
from session_repository import JournalSessionRepository, discover_scenarios
from review_model import ReviewBatch
from screenshot_review import attempt_stage_label
from acceptance import deployment_digest
from acceptance_configuration import configuration_environment, configuration_released
import run_acceptance
from output_scope import WorkScope, output_root as managed_output_root, project_root, recover_output


DEFAULT_PARALLELISM = run_acceptance.DEFAULT_PARALLELISM


def is_diagnostic(summary):
    return summary is None or summary.get('selectionScope') == 'explicit' or bool(summary.get('candidateCollection'))


class WorkbenchError(ValueError):
    pass


class JournalWorkbench:
    def __init__(self, application=None, app_root=None, exports=None, *, assets=None, output_root=None,
                 parallelism=DEFAULT_PARALLELISM):
        self.parallelism = run_acceptance.validate_parallelism(parallelism)
        self.app_root = Path(app_root or TOOLS.parents[1]).resolve()
        self.assets = Path(assets).resolve() if assets is not None else self.app_root / 'tests/TestAssets'
        if assets is not None and not self.assets.is_dir():
            raise WorkbenchError(f'测试资产目录不存在：{self.assets}')
        self.application = str(Path(application).resolve()) if application else ''
        self.exports = str(Path(exports).resolve()) if exports else ''
        self.fresh_replay_config = True
        defaults = JournalSessionRepository.default_paths(self.application or '.')
        self.output_root = (Path(output_root).resolve() if output_root else
                            managed_output_root(project_root(self.app_root)) / 'regression')
        self.repository = JournalSessionRepository(recordings=defaults['recordings'],
            playbacks=self.output_root, scenarios=self.assets / 'scenarios')
        self.lock = threading.RLock()
        self.condition = threading.Condition(self.lock)
        self.cancel_event = threading.Event()
        self.worker = None
        self.client = self.runner = None
        self.record_process = self.record_scope = None
        self.connection_error = ''
        self.record_port = None
        self.record_name = ''
        self.record_started = None
        self.record_points = []
        self.record_ids = {}
        self.run_ids = {}
        self.cases = []
        self.case_hashes = {}
        self.prepared_cases = {}
        self.application_hash = ''
        self.pause_requested = False
        self.closing = False
        self.task = dict(id=None, kind=None, state='idle', rows=[], logs=[], plannedCases=[])
        self.load_cases()

    @staticmethod
    def identity(path):
        return hashlib.sha256(str(Path(path).resolve()).encode()).hexdigest()[:24]

    def load_cases(self):
        paths = discover_scenarios(self.repository.scenarios)
        prepared = dict(run_acceptance.prepare_cases(self.assets, [path.name for path in paths], load_journal))
        cases, hashes = [], {}
        for path in paths:
            name = path.name
            case = prepared[name]
            failed = isinstance(case, str)
            metadata = self.repository.describe_session(path, '场景')['metadata'] if failed else case['metadata']
            methods = metadata.get('verification', {}).get('requiredMethods', []) if not failed else []
            cases.append(dict(id=name, name=metadata.get('name') or name, description=metadata.get('acceptanceTarget', ''),
                error=case if failed else None, checkpointCount=0 if failed else len(case['verificationPlan']['checks']),
                method=' + '.join({'db': 'DB', 'screenshot': '截图'}.get(m, m) for m in methods), latestStatus=None,
                needsExports=bool(metadata.get('artifacts'))))
            if not failed:
                hashes[name] = case['hashes']
        with self.lock:
            self.cases, self.case_hashes, self.prepared_cases = cases, hashes, prepared
            if self.application and Path(self.application).is_file():
                self.application_hash = deployment_digest(self.application)

    def _active_recording(self):
        return bool(self.runner and (self.runner.recording or self.runner.has_pending_save))

    def _busy(self):
        return self.task['state'] in ('running', 'paused', 'cancelling')

    def _idle(self, *, allow_record=False):
        if self.closing:
            raise WorkbenchError('工作台正在关闭')
        if self._busy():
            raise WorkbenchError('当前任务尚未结束，请先停止或等待完成')
        if self._active_recording() and not allow_record:
            raise WorkbenchError('请先停止并保存当前录制')

    def log(self, message):
        with self.lock:
            self.task['logs'].append(time.strftime('%H:%M:%S') + '  ' + str(message))
            self.task['logs'] = self.task['logs'][-1000:]

    def _submit(self, kind, operation, *, allow_record=False, **fields):
        with self.lock:
            self._idle(allow_record=allow_record)
            self.cancel_event.clear()
            self.pause_requested = False
            self.task = dict(id=uuid.uuid4().hex, kind=kind, state='running', rows=[], logs=[],
                plannedCases=[], caseIndex=0, step=0, totalSteps=0, error=None)
            self.task.update(fields)
            def run():
                try:
                    operation()
                    with self.lock:
                        if self.task['state'] not in ('failed', 'cancelled'):
                            self.task['state'] = 'cancelled' if self.cancel_event.is_set() else 'completed'
                except Exception as exc:
                    with self.lock:
                        self.task.update(state='cancelled' if self.cancel_event.is_set() else 'failed', error=str(exc))
                    self.log(str(exc))
                finally:
                    with self.condition:
                        self.condition.notify_all()
            self.worker = threading.Thread(target=run, name='journal-task', daemon=False)
            self.worker.start()

    def configure(self, data):
        with self.lock:
            self._idle()
            application = data.get('application', self.application)
            exports = data.get('exports', self.exports)
            fresh_replay_config = data.get('freshReplayConfig', self.fresh_replay_config)
            if not isinstance(application, str) or not isinstance(exports, str):
                raise WorkbenchError('程序和导出目录必须是 A 电脑上的路径')
            if type(fresh_replay_config) is not bool:
                raise WorkbenchError('回放使用新配置选项必须为布尔值')
            if application and not Path(application).is_file():
                raise WorkbenchError('程序路径必须指向 A 电脑上实际的可执行文件')
            if exports and not Path(exports).is_dir():
                raise WorkbenchError('导出目录不存在')
            self.application = str(Path(application).resolve()) if application else ''
            self.exports = str(Path(exports).resolve()) if exports else ''
            self.fresh_replay_config = fresh_replay_config
            self.application_hash = deployment_digest(application) if application else ''

    def _register_run(self, directory):
        directory = Path(directory).resolve()
        identifier = self.identity(directory)
        with self.lock:
            self.run_ids[identifier] = directory
        return identifier

    def _history(self):
        rows = []
        for path in self.repository.result_directories():
            try:
                summary_file = path / 'summary.json'
                is_batch = summary_file.is_file()
                report = summary_file if is_batch else path / 'execution_result.json'
                summary = json.loads(report.read_text(encoding='utf8'))
                if not self.application or Path(summary.get('applicationPath', '')).resolve() != Path(self.application):
                    continue
                if is_batch:
                    if Path(summary.get('assetsRoot', '')).resolve() != self.assets:
                        continue
                else:
                    journal = Path(summary.get('journalPath', '')).resolve()
                    if not (journal.is_relative_to(self.assets / 'scenarios') or journal.is_relative_to(self.repository.recordings.resolve())):
                        continue
                rows.append(dict(id=self._register_run(path), name=path.name,
                    status=summary.get('status', summary.get('acceptance', 'not_verified')),
                    createdAt=report.stat().st_mtime, diagnostic=is_diagnostic(summary if is_batch else None),
                    plannedCases=summary.get('plannedCases', []),
                    completedCaseCount=summary.get('completedCaseCount', 0),
                    plannedCaseCount=summary.get('plannedCaseCount', 1)))
            except (OSError, ValueError, TypeError):
                continue
        return sorted(rows, key=lambda r: r['createdAt'], reverse=True)

    def _records(self):
        rows, registry = [], {}
        for item in JournalSessionRepository(recordings=self.repository.recordings).list_sessions():
            if not item['journal_file']:
                continue
            identifier = self.identity(item['path'])
            registry[identifier] = item
            count = 0
            error = item.get('error')
            try:
                document = load_journal(item['journal_file'])
                count = sum(entry['kind'].startswith('verify.') for entry in document['entries'])
            except Exception as exc:
                error = str(exc)
            rows.append(dict(id=identifier, name=item['name'], mtime=item['mtime'],
                checkpointCount=count, error=error))
        with self.lock:
            self.record_ids = registry
        return rows

    def _task_rows(self, task):
        planned = task.get('plannedCases', [])
        by_id = {}
        if task.get('resultId'):
            directory = self.run_ids.get(task['resultId'])
            try:
                summary = json.loads((directory / 'summary.json').read_text(encoding='utf8'))
                by_id = {c['id']: c for c in summary['cases']}
                task['summary'] = summary
            except (OSError, ValueError, TypeError):
                pass
        task['rows'] = []
        for name in planned:
            details = task.get('caseProgress', {}).get(name, {})
            active = task['state'] in ('running', 'cancelling') and (
                details.get('phase') == 'begin' or task.get('kind') == 'replay' and name == task.get('case'))
            status = by_id.get(name, {}).get('status')
            if status is None:
                status = (details['status'] if details.get('phase') == 'end' else
                    'running' if active else
                    'not_run' if task['state'] in ('completed', 'cancelled', 'failed') else 'waiting')
            row = dict(by_id.get(name, {}), id=name, status=status, active=active)
            if details:
                row.update(step=details.get('step', 0), totalSteps=details.get('totalSteps', 0),
                           stage=details.get('stage', 'initial'))
            task['rows'].append(row)

    def state(self):
        history, records = self._history(), self._records()
        with self.lock:
            task = copy.deepcopy(self.task)
            self._task_rows(task)
            cases = copy.deepcopy(self.cases)
            # Project the latest full regression verdict for these exact inputs.
            for batch in history:
                if batch['diagnostic']:
                    continue
                try:
                    directory = self.result_directory(batch['id'])
                    batch_summary = json.loads((directory / 'summary.json').read_text(encoding='utf8'))
                    if batch_summary.get('cancelled'):
                        continue
                    entries = {entry['id']: entry for entry in batch_summary['cases']}
                except (OSError, ValueError, KeyError):
                    continue
                for case in cases:
                    entry = entries.get(case['id'])
                    if case['latestStatus'] is not None or entry is None:
                        continue
                    try:
                        result_path = (directory / entry.get('result', case['id'] + '/case_result.json')).resolve()
                        if not result_path.is_relative_to(directory):
                            continue
                        result = json.loads(result_path.read_text(encoding='utf8'))
                        provenance = result['provenance']
                        if (provenance.get('applicationSha256') == self.application_hash and
                                provenance.get('inputs') == self.case_hashes.get(case['id'])):
                            case['latestStatus'] = entry['status']
                            case['latestOutcome'] = entry.get('outcome', entry['status'])
                    except (OSError, ValueError, KeyError):
                        continue
            return dict(config=dict(application=self.application, exports=self.exports,
                freshReplayConfig=self.fresh_replay_config,
                defaultExports=tempfile.gettempdir(), parallelism=self.parallelism,
                assetsRoot=str(self.assets), machine=socket.gethostname()),
                cases=cases, task=task, records=records, history=history[:100],
                recording=dict(connected=bool(self.client and self.client.client),
                    active=bool(self.runner and self.runner.recording),
                    pendingSave=bool(self.runner and self.runner.has_pending_save),
                    name=self.record_name, startedAt=self.record_started,
                    sessionId=self.identity(self.runner.session_path) if self.runner and self.runner.session_path else None,
                    checkpoints=copy.deepcopy(self.record_points), connectionError=self.connection_error))

    def _session(self, case=None):
        def progress(index, total, entry):
            with self.lock:
                self.task.update(step=index, totalSteps=total, stepKind=entry['kind'])
                name = case or self.task.get('case')
                if name is not None:
                    self.task.setdefault('caseProgress', {}).setdefault(name, {}).update(
                        step=index, totalSteps=total, stepKind=entry['kind'])
        return JournalExecutionSession(cancel_event=self.cancel_event, progress=progress, log=self.log)

    def _allocate_result(self):
        output = self.repository.playbacks / ('session_' + time.strftime('%Y%m%d_%H%M%S') + '_' + uuid.uuid4().hex[:8])
        return self._register_run(output), output

    def run(self, data, *, full_regression=False):
        known = {c['id']: c for c in self.cases}
        ids = list(known) if full_regression else data.get('cases')
        compact_evidence = data.get('compactEvidence', False)
        if not isinstance(compact_evidence, bool):
            raise WorkbenchError('精简证据选项必须为布尔值')
        if not isinstance(ids, list) or not ids or any(not isinstance(c, str) or c not in known for c in ids):
            raise WorkbenchError('请选择要回放的场景')
        run_acceptance.select_cases(list(known), ','.join(ids))
        if sys.platform == 'win32' and not full_regression and len(known) > 1 and set(ids) == set(known):
            raise WorkbenchError('全量回归请运行 cmake --workflow --preset regression')
        if not self.application or not Path(self.application).is_file():
            raise WorkbenchError('请先配置 A 电脑的 GeoPlatform 可执行文件')
        exports = self.exports
        needs_exports = any(known[c]['needsExports'] for c in ids)
        pause_each = data.get('pauseAfterEach', False)
        if not isinstance(pause_each, bool):
            raise WorkbenchError('pauseAfterEach 必须为布尔值')
        try:
            jobs = run_acceptance.validate_parallelism(data.get('parallelism', self.parallelism))
        except ValueError as exc:
            raise WorkbenchError(str(exc)) from exc
        if jobs > 1 and pause_each:
            raise WorkbenchError('逐项暂停查看请使用串行回放')
        identifier, output = self._allocate_result()
        args = ['--assets', str(self.assets), '--application', self.application,
            '--cases', 'all' if ids == list(known) else ','.join(ids),
            '--output', str(output), '--jobs', str(jobs), '--recheck-failed-serial']
        def progress(event):
            with self.lock:
                self.task.update(case=event['case'], caseIndex=event['index'], total=event['total'],
                                 stage=event.get('stage', 'initial'))
                if event['phase'] == 'begin':
                    self.task.update(step=0, totalSteps=0)
                    self.task.setdefault('caseProgress', {})[event['case']] = dict(step=0, totalSteps=0)
                self.task.setdefault('caseProgress', {}).setdefault(event['case'], {}).update(event)
            self.log(event['phase'] + ' ' + event['case'] + ' ' + event.get('status', ''))
        def boundary(refresh):
            with self.condition:
                if not (pause_each or self.pause_requested) or self.cancel_event.is_set():
                    return
                self.pause_requested = False
                self.task['state'] = 'paused'
            # App cleanup has completed. Pixel workers continue while the user inspects.
            while True:
                refresh()
                with self.condition:
                    if self.task['state'] != 'paused' or self.cancel_event.is_set():
                        return
                    self.condition.wait(timeout=.25)
        def operation():
            export_directory = exports
            if needs_exports and not export_directory and not compact_evidence:
                export_directory = tempfile.mkdtemp(prefix='geoplatform-journal-exports-')
            run_args = args + ['--exports', export_directory] if export_directory else args
            if export_directory:
                self.log('本次导出目录：' + export_directory)
            options = {}
            if jobs > 1:
                options.update(session_factory=self._session, pause_requested=lambda: self.pause_requested)
            if compact_evidence:
                options['compact_evidence'] = True
            code = run_acceptance.main(run_args, session=self._session(), progress=progress,
                                       between_cases=boundary, prepared_cases=self.prepared_cases, **options)
            summary = json.loads((output / 'summary.json').read_text(encoding='utf8'))
            with self.lock:
                self.task['summary'] = summary
                self.task['state'] = ('cancelled' if self.cancel_event.is_set() else 'completed' if code == 0 else 'failed')
                self.task['error'] = summary.get('cleanupError') or summary.get('error')
        self._submit('regression', operation, plannedCases=ids, total=len(ids), diagnostic=ids != list(known),
            resultId=identifier, output=str(output), pauseAfterEach=pause_each,
            parallelism=jobs, caseProgress={})

    def pause(self):
        with self.lock:
            if self.task['kind'] != 'regression' or self.task['state'] != 'running':
                raise WorkbenchError('当前没有可暂停的场景回放')
            self.pause_requested = True
            self.task['pauseRequested'] = True

    def resume(self):
        with self.condition:
            if self.task['state'] != 'paused':
                raise WorkbenchError('当前任务没有暂停')
            self.task.update(state='running', pauseRequested=False)
            self.condition.notify_all()

    def cancel(self):
        with self.condition:
            if self.task['kind'] not in ('regression', 'replay') or not self._busy():
                raise WorkbenchError('当前没有可停止的回放')
            self.cancel_event.set()
            self.task['state'] = 'cancelling'
            self.condition.notify_all()

    def reconnect_recording(self):
        def operation():
            if (not self.record_process or self.record_process.poll() is not None or
                    not self.runner or not self.runner.recording):
                raise WorkbenchError('没有可重新连接的录制实例')
            client = JournalSystem(request_timeout=10)
            try:
                client.connect('127.0.0.1', self.record_port)
                if client.process_id() != self.record_process.pid:
                    raise WorkbenchError('录制实例 PID 不匹配')
                with self.lock:
                    self.runner.reconnect(client)
                    previous = self.client
                    self.client = client
                    self.connection_error = ''
                if previous:
                    previous.disconnect()
            except Exception as exc:
                client.disconnect()
                with self.lock:
                    self.connection_error = str(exc)
                raise
        self._submit('connect', operation, allow_record=True)

    def _require_connection(self):
        if not self.client or not self.client.client or not self.runner:
            raise WorkbenchError('录制实例未连接')

    def _release_recording_process(self):
        if self.client:
            self.client.disconnect()
            self.client = None
        if self.record_process is not None:
            if self.record_process.poll() is None:
                _terminate_owned_application(self.record_process, {})
            self.record_process = None
        if self.record_scope is not None:
            if self.record_scope.read()['phase'] == 'executing':
                self.record_scope.transfer('executing', 'finished', released=True)
            receipt = self.record_scope.reclaim()
            if receipt['phase'] != 'reclaimed':
                reason = receipt.get('cleanup_blocked', {}).get('reason', '未能回收录制配置目录')
                raise WorkbenchError(reason)
            self.record_scope = None

    def record_start(self, data):
        name = data.get('name', '')
        if not isinstance(name, str) or len(name) > 200:
            raise WorkbenchError('录制名称不能超过200个字符')
        def operation():
            if not self.application or not Path(self.application).is_file():
                raise WorkbenchError('请先配置 A 电脑的 GeoPlatform 可执行文件')
            self._release_recording_process()
            executable = Path(self.application)
            scope = WorkScope(managed_output_root(project_root(self.app_root)), 'recording-' + uuid.uuid4().hex)
            scratch = scope.begin(owner='local Journal recording')
            self.record_scope = scope
            try:
                config = scratch / 'config'
                config.mkdir()
                # Replay skips automatic onboarding. Use the App's existing
                # preference to give the isolated recorder the same start state.
                (config / 'GeoPlatform.ini').write_text('[printGuide]\nhandled=true\n', encoding='utf-8')
                environment = _child_environment(os.environ, {}, environment_overrides=configuration_environment(config, None))
                environment.pop('QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM', None)
                environment.pop('GEOPLATFORM_JOURNAL_PRINTER_FIXTURE', None)
                environment['GEOPLATFORM_JOURNAL_SESSION'] = '1'
                with socket.socket() as reservation:
                    reservation.bind(('127.0.0.1', 0))
                    self.record_port = reservation.getsockname()[1]
                with (scratch / 'application.log').open('wb') as stream:
                    self.record_process = subprocess.Popen([str(executable), '--ghost-port', str(self.record_port)],
                        stdout=stream, stderr=subprocess.STDOUT, env=environment)
                client = JournalSystem(request_timeout=10)
                self.client = client
                deadline = time.monotonic() + 120
                connect_owned_application(client, self.record_process, self.record_port, deadline, self.cancel_event)
                if client.process_id() != self.record_process.pid:
                    raise WorkbenchError('录制实例 PID 不匹配')
                _identify_owned_macos_application(self.record_process, executable, deadline, activate=True)
                if self.cancel_event.is_set():
                    raise InterruptedError('录制启动已取消')
                runner = JournalRunner(client)
                path = runner.start_recording(recordings=self.repository.recordings)
                with self.lock:
                    self.runner = runner
                    self.record_name = name.strip() or path.name
                    self.record_started = time.time()
                    self.record_points = []
                    self.connection_error = ''
                self.log(f'开始录制，PID {self.record_process.pid}，{path}')
            except Exception as exc:
                with self.lock:
                    self.connection_error = str(exc)
                self._release_recording_process()
                raise
        self._submit('record-start', operation)

    def record_checkpoint(self, data):
        kind, label = data.get('kind'), data.get('label', '')
        if kind not in ('screenshot', 'db') or not isinstance(label, str) or len(label) > 1000:
            raise WorkbenchError('检查点类型或备注无效')
        identifier = JournalSystem.normalize_db_id(data.get('dbInstanceId', '')) if kind == 'db' else None
        with self.lock:
            self._require_connection()
            if not self.runner.recording:
                raise WorkbenchError('请先开始录制')
        def operation():
            entry = self.runner.record_db(identifier, label) if kind == 'db' else self.runner.record_screenshot(label or 'checkpoint')
            with self.lock:
                self.record_points.append(dict(kind=kind, label=label, atMs=entry['atMs']))
            self.log('采集候选检查点：' + kind)
        self._submit('record-checkpoint', operation, allow_record=True)

    def record_stop(self, data):
        with self.lock:
            if not (self.runner and self.runner.has_pending_save):
                self._require_connection()
            if not self._active_recording():
                raise WorkbenchError('当前没有待保存录制')
            name = data.get('name', self.record_name)
            if not isinstance(name, str) or len(name) > 200:
                raise WorkbenchError('录制名称无效')
        def operation():
            try:
                journal = self.runner.stop_recording({'name': name})
            finally:
                if not self.runner.recording:
                    self._release_recording_process()
            self.log('录制已保存，候选尚未批准为标准：' + str(journal))
        self._submit('record-stop', operation, allow_record=True)

    def record_export(self, identifier):
        self._records()
        record = self.record_ids.get(identifier)
        if not record or record.get('error'):
            raise WorkbenchError('录制不存在或不可读取')
        journal = record['journal_file'].resolve(strict=True)
        if not journal.is_relative_to(self.repository.recordings.resolve()):
            raise WorkbenchError('录制文件不在录制目录内')
        name = ''.join(ch if ch.isalnum() or ch in ' -_' else '_' for ch in str(record['name']))
        return (name[:100].strip() or 'Journal') + '.gpjournal', journal.read_bytes()

    def record_replay(self, data):
        self._records()
        record = self.record_ids.get(data.get('id'))
        if not record or record.get('error'):
            raise WorkbenchError('录制不存在或不可读取')
        if not self.application or not Path(self.application).is_file():
            raise WorkbenchError('请先配置 A 电脑的 GeoPlatform 可执行文件')
        identifier, output = self._allocate_result()
        def operation():
            scope = None
            released = True
            result = None
            overrides = None
            try:
                if self.fresh_replay_config:
                    root = managed_output_root(project_root(self.app_root))
                    recover_output(root)
                    replay_scope = WorkScope(root, output.name)
                    temporary = replay_scope.begin(owner='local Journal replay')
                    scope = replay_scope
                    config = temporary / 'config'
                    config.mkdir()
                    overrides = configuration_environment(config, None)
                    self.log('本次回放配置目录：' + str(config))
                released = False
                result = self._session().run(record['journal_file'], application=self.application,
                    output_dir=output, startup_timeout=120,
                    environment_overrides=overrides)
                released = configuration_released(result)
            finally:
                if scope is not None:
                    try:
                        if not released:
                            raise RuntimeError('无法确认本次回放的应用进程已退出')
                        scope.transfer('executing', 'finished', released=True, result=str(output))
                        receipt = scope.reclaim()
                        if receipt['phase'] != 'reclaimed':
                            raise RuntimeError(receipt['cleanup_blocked']['reason'])
                    except (OSError, RuntimeError, ValueError) as exc:
                        message = f'回放配置清理失败（{scope.directory}）：{exc}'
                        self.log(message)
                        if result is not None:
                            result.setdefault('cleanupErrors', []).append(message)
                            result.setdefault('error', message)
                            finish_result(result)
            self.repository.remember_result(output)
            with self.lock:
                self.task.update(state='cancelled' if self.cancel_event.is_set() else
                    'failed' if result.get('acceptance') == 'failed' else 'completed',
                    error=result.get('error'), diagnostic=True)
        name = record['journal_file'].parent.parent.name
        self._submit('replay', operation, resultId=identifier, output=str(output),
            recordId=data['id'], recordName=record['name'], diagnostic=True,
            plannedCases=[name], total=1, case=name, caseIndex=1)

    def result_directory(self, identifier):
        with self.lock:
            path = self.run_ids.get(identifier)
        if path is None:
            self._history()
            with self.lock:
                path = self.run_ids.get(identifier)
        if path is None:
            raise FileNotFoundError('结果不存在')
        return path

    def open_result(self, data):
        value = data.get('path')
        if not isinstance(value, str) or not value.strip():
            raise WorkbenchError('请输入 A 电脑上的结果目录')
        directory = Path(value).expanduser().resolve()
        if not directory.is_dir():
            raise WorkbenchError('结果目录不存在')
        # Validate the same maintained evidence model used by automatic history.
        # This is an explicit view operation and does not grant acceptance.
        ReviewBatch(directory)
        identifier = self._register_run(directory)
        self.repository.remember_result(directory)
        return dict(id=identifier)

    def artifact(self, identifier, relative):
        root = self.result_directory(identifier)
        if not isinstance(relative, str) or '\\' in relative or Path(relative).is_absolute():
            raise WorkbenchError('证据路径无效')
        path = (root / relative).resolve()
        if not path.is_relative_to(root) or not path.is_file():
            raise FileNotFoundError('证据不存在')
        return path

    def _url(self, identifier, root, path):
        path = Path(path).resolve()
        if not path.is_relative_to(root) or not path.is_file():
            return None
        return '/api/artifact?' + urlencode(dict(run=identifier, path=path.relative_to(root).as_posix()))

    def result(self, identifier):
        root = self.result_directory(identifier)
        with self.lock:
            task = copy.deepcopy(self.task)
        is_current = task.get('resultId') == identifier
        summary_file = root / 'summary.json'
        summary = None
        try:
            if summary_file.is_file():
                summary = json.loads(summary_file.read_text(encoding='utf8'))
            model = ReviewBatch(root)
        except (OSError, ValueError, KeyError):
            if not is_current or task['state'] not in ('running', 'paused', 'cancelling'):
                raise WorkbenchError('结果报告不完整或尚未生成')
            model = None
        rows, cases = [], []
        if model:
            cases = model.document.get('cases', [])
            for row in model.rows:
                item = copy.deepcopy(row)
                for key in ('expected', 'actual', 'diff', 'rawDiff'):
                    path = model.path(row, key)
                    item[key + 'URL'] = self._url(identifier, root, path) if path else None
                item.update(canReview=model.can_review(row), decision=model.decision(row))
                rows.append(item)
        directories = [(c['id'], (root / a['result']).resolve().parent, a.get('stage'))
            for c in cases for a in (c.get('attempts') or [dict(result=c.get('result') or c['id'] + '/case_result.json')])] if summary is not None else [(cases[0]['id'] if cases else root.name, root, None)]
        for case_name, directory, stage in directories:
            if not directory.is_relative_to(root):
                continue
            identity = case_name + (':' + stage if stage else '')
            label_prefix = attempt_stage_label(stage) + ' · ' if stage else ''
            try:
                execution = json.loads((directory / 'execution_result.json').read_text(encoding='utf8'))
                for index, issue in enumerate(execution.get('reviewIssues', [])):
                    if issue.get('kind') == 'unexpected_tail_signals':
                        rows.append(dict(id=identity + ':signals:' + str(index), case=case_name,
                            label=label_prefix + '尾信号待复查', kind='signals', automaticStatus='needs_review',
                            comparisonStatus='needs_review', details=issue, canReview=False,
                            message=json.dumps(issue.get('counts', {}), ensure_ascii=False)))
                if execution.get('nonWaivableFailure'):
                    rows.append(dict(id=identity + ':control', case=case_name,
                        label=label_prefix + '不可豁免的回放失败', kind='replay-control', automaticStatus='failed',
                        comparisonStatus='failed', canReview=False,
                        details=execution.get('reviewIssues', []), message=execution['nonWaivableFailure']))
                for step in execution['results']:
                    if step.get('kind') != 'verify.db':
                        continue
                    evidence = []
                    details = {}
                    for value in step.get('evidence', []):
                        path = (directory / value).resolve()
                        url = self._url(identifier, root, path)
                        if url:
                            evidence.append(dict(name=path.name, url=url))
                            if path.suffix == '.json':
                                details[path.name] = json.loads(path.read_text(encoding='utf8'))
                    rows.append(dict(id=identity + ':db:' + str(step['index']), case=case_name,
                        index=step['index'], label=label_prefix + 'DB · ' + str(step['index']), kind='verify.db',
                        automaticStatus=step['status'], comparisonStatus=step['status'],
                        message=step.get('message', ''), details=details, evidence=evidence, canReview=False))
                checks_file = directory / 'checks.json'
                if checks_file.is_file():
                    for check in json.loads(checks_file.read_text(encoding='utf8')):
                        if not check.get('supplemental'):
                            continue
                        rows.append(dict(id=identity + ':check:' + check['id'], case=case_name,
                            label=label_prefix + check['id'], kind='artifact', automaticStatus=check['status'],
                            message=check.get('message', ''), details=check, canReview=False,
                            evidence=[dict(name=Path(p).name, url=url) for p in check.get('evidence', [])
                                      if (url := self._url(identifier, root, directory / p))]))
            except (OSError, ValueError, KeyError):
                continue
        status = summary.get('status') if summary else model.document['status'] if model else 'pending'
        if not cases and is_current:
            self._task_rows(task)
            cases = task['rows']
        if summary:
            prior = {c['id']: c for c in cases}
            cases = [prior.get(name, dict(id=name, status='not_run')) for name in summary['plannedCases']]
        if is_current and task['state'] in ('running', 'paused', 'cancelling'):
            self._task_rows(task)
            live = {c['id']: c for c in task['rows']}
            cases = [dict(c, **live[c['id']]) if c['id'] in live else c for c in cases]
        error = (summary or {}).get('cleanupError') or (summary or {}).get('error')
        if is_current:
            error = error or task.get('error')
        return dict(id=identifier, status=status, cases=cases, checkpoints=rows,
            summary=summary, diagnostic=is_diagnostic(summary) if model or summary else task.get('diagnostic', False),
            error=error,
            logs=task.get('logs', []) if is_current else [], outputPath=str(root))

    def review(self, data):
        identifier = data.get('run')
        model = ReviewBatch(self.result_directory(identifier))
        row = next((r for r in model.rows if r['id'] == data.get('id')), None)
        if row is None:
            raise WorkbenchError('检查点不存在')
        model.save(row, data.get('decision'), data.get('note', ''))

    def close(self):
        with self.lock:
            if self._active_recording():
                raise WorkbenchError('录制尚未保存，请先在网页停止并保存后关闭服务')
            self.closing = True
            if self._busy():
                self.cancel_event.set()
                with self.condition:
                    self.task['state'] = 'cancelling'
                    self.condition.notify_all()
            worker = self.worker
        if worker:
            worker.join()
        with self.lock:
            if self._active_recording():
                self.closing = False
                raise WorkbenchError('录制尚未保存，请先在网页停止并保存后关闭服务')
        self._release_recording_process()
