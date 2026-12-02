"""Own sealed attempts and atomically settle Mac run history."""
from __future__ import annotations

from functools import partial
import json
from pathlib import Path
import re
import time

from common import (digest, machine_lock, owned_path as owned, remove_owned_tree, sync_directory,
                    write_json as atomic_json)
from regression_reports import compact_regression_report
from run_ownership import process_alive, process_identity


KINDS = ('sdk', 'installer', 'regression')
ORIGIN = re.compile(r'(?:gh-[1-9][0-9]*-[1-9][0-9]*|local-[a-z0-9][a-z0-9-]{0,79})')
ATTEMPT = re.compile(r'[1-9][0-9]*')
RECEIPT = 'attempt.json'
UPLOAD_TERMINAL = ('succeeded', 'failed', 'local', 'not_requested')
write_json = partial(atomic_json, durable=True)


def read(path):
    if path.is_symlink() or path.is_junction():
        raise RuntimeError(f'Refusing redirected receipt: {path}')
    return json.loads(path.read_text(encoding='utf8'))


def attempt_identity(kind, origin, attempt):
    if kind not in KINDS or not ORIGIN.fullmatch(origin) or not ATTEMPT.fullmatch(str(attempt)):
        raise ValueError('Invalid result attempt identity')
    return dict(schema=1, kind=kind, platform='macos', origin=origin, attempt=str(attempt))


def portable_paths(value, root):
    if isinstance(value, dict):
        return {key: portable_paths(item, root) for key, item in value.items()}
    if isinstance(value, list):
        return [portable_paths(item, root) for item in value]
    if isinstance(value, str):
        prefix = str(root)
        if value == prefix:
            return '.'
        if value.startswith(prefix + '/'):
            return value.removeprefix(prefix + '/')
    return value


class Results:
    def __init__(self, root, kind, origin, attempt):
        self.identity = attempt_identity(kind, origin, attempt)
        self.root = owned(root)
        self.family = owned(self.root, kind, 'macos')
        self.pending = owned(self.root, 'staging', kind, 'macos')
        self.stage = owned(self.pending, origin, str(attempt))
        self.history = owned(self.family, origin)
        self.archive = owned(self.history, 'attempts', str(attempt))

    def lock(self):
        return machine_lock(timeout=30, path=owned(self.root, '.results.lock'))

    def begin(self, versions):
        with self.lock():
            if self.archive.exists():
                raise RuntimeError('This attempt has already been committed')
            self.stage.mkdir(parents=True)
            write_json(self.stage / RECEIPT, dict(self.identity, versions=versions, started=time.time(),
                                                owner=process_identity(), execution='running', upload='pending'))

    def receipt(self, directory):
        value = read(directory / RECEIPT)
        if any(value.get(key) != item for key, item in self.identity.items()):
            raise RuntimeError('Result receipt identity mismatch')
        return value

    def seal(self, execution, files, error=None):
        if execution not in ('passed', 'failed', 'cancelled', 'interrupted'):
            raise ValueError('Invalid execution result')
        with self.lock():
            value = self.receipt(self.stage)
            if value['execution'] != 'running':
                raise RuntimeError('Attempt has already been sealed')
            value['execution'] = 'sealing'
            write_json(self.stage / RECEIPT, value)
        if self.identity['kind'] == 'regression' and execution in ('passed', 'failed'):
            compact_regression_report(self.stage, workbench=value['versions'].get('workbench', False))
        journal = self.stage / 'journals' / 'run'
        sessions = sorted(path for path in journal.glob('session_*')
                          if (path / 'summary.json').is_file() or (path / 'execution_result.json').is_file())
        if len(sessions) == 1:
            value['journal_result'] = sessions[0].relative_to(self.stage).as_posix()
        reports = ['summary.json', 'source-regression.json', 'consumer-receipt.json', 'journal-receipt.json',
                   'build-result.json', 'installer-checks.json', 'journals/server-state.json']
        for name in reports:
            path = owned(self.stage, *Path(name).parts)
            if path.is_file():
                write_json(path, portable_paths(read(path), self.stage))
        manifests = {}
        for entry in files:
            entry = Path(entry)
            path = self.stage / entry
            if entry.is_absolute() or '..' in entry.parts or not path.resolve().is_relative_to(self.stage):
                raise RuntimeError('Sealed file is outside the owned attempt')
            paths = [path] if path.is_file() else sorted(path.rglob('*'))
            for item in paths:
                if (not item.resolve().is_relative_to(self.stage)
                        or (item.is_symlink() and item.readlink().is_absolute())):
                    raise RuntimeError('Sealed delivery contains a link outside the owned attempt')
                if item.is_file():
                    manifests[item.relative_to(self.stage).as_posix()] = digest(item)
            if not paths:
                raise RuntimeError(f'Sealed delivery entry is missing or empty: {entry}')
        value.update(execution=execution, error=error, files=manifests, ended=time.time())
        write_json(self.stage / RECEIPT, value)

    def start_upload(self):
        with self.lock():
            value = self.receipt(self.stage)
            if 'files' not in value or value['upload'] != 'pending' or not value['files']:
                raise RuntimeError('Upload requires a sealed attempt with selected files')
            self.check_files(value)
            value['upload'] = 'uploading'
            write_json(self.stage / RECEIPT, value)

    def record_upload(self, status, *, artifact_id='', artifact_digest='', error=''):
        with self.lock():
            value = self.receipt(self.stage)
            previous = value['upload']
            if value['execution'] in ('running', 'sealing') or status not in UPLOAD_TERMINAL:
                raise RuntimeError('Upload result requires sealed execution')
            if status == 'succeeded' and (not ATTEMPT.fullmatch(artifact_id)
                    or not re.fullmatch(r'(?:sha256:)?[0-9a-f]{64}', artifact_digest)):
                raise RuntimeError('Successful upload requires GitHub artifact ID and SHA256')
            if status in ('succeeded', 'failed') and previous not in ('uploading', status):
                raise RuntimeError('Upload result has no matching upload start')
            delivery = dict(artifact_id=artifact_id, artifact_digest=artifact_digest, upload_error=error)
            if previous == status and all(value.get(key) == item for key, item in delivery.items()):
                return
            if previous in UPLOAD_TERMINAL or (previous == 'uploading' and status not in ('succeeded', 'failed')):
                raise RuntimeError('Attempt already has a different upload state')
            value.update(upload=status, **delivery)
            write_json(self.stage / RECEIPT, value)

    def check_files(self, value):
        for name, expected in value.get('files', {}).items():
            path = self.stage / name
            if (Path(name).is_absolute() or '..' in Path(name).parts
                    or not path.resolve().is_relative_to(self.stage) or digest(path) != expected):
                raise RuntimeError(f'Sealed file differs: {name}')

    def finalize(self):
        with self.lock():
            if self.archive.exists():
                value = self.receipt(self.archive)
                self.index()
                self.prune()
                return value
            value = self.commit()
            if value is not None:
                self.index()
                self.prune()
            return value

    def recover_finished(self):
        """Called with the machine lease after every old group has drained."""
        if self.family.is_dir():
            for run in self.family.iterdir():
                if not ORIGIN.fullmatch(run.name):
                    continue
                history = owned(self.family, run.name, 'attempts')
                if not history.is_dir():
                    continue
                attempts = {entry.name for entry in history.iterdir() if ATTEMPT.fullmatch(entry.name)}
                index = owned(self.family, run.name, 'index.json')
                if attempts and (not index.is_file() or set(read(index).get('attempts', {})) != attempts):
                    Results(self.root, self.identity['kind'], run.name, next(iter(attempts))).index()
        if not self.pending.is_dir():
            return
        for run in self.pending.iterdir():
            if not ORIGIN.fullmatch(run.name):
                continue
            for entry in owned(self.pending, run.name).iterdir():
                if not ATTEMPT.fullmatch(entry.name) or entry == self.stage:
                    continue
                other = Results(self.root, self.identity['kind'], run.name, entry.name)
                if other.commit(recover=True):
                    other.index()

    def commit(self, *, recover=False):
        if not self.stage.exists() or not (self.stage / RECEIPT).is_file():
            return None
        value = self.receipt(self.stage)
        if value['execution'] in ('running', 'sealing'):
            if process_alive(value['owner']) or not recover:
                return None
            value.update(execution='interrupted', ended=time.time(), upload='not_requested',
                         error='Original execution owner exited before sealing', files={})
        elif recover and value['upload'] == 'pending' and not process_alive(value['owner']):
            # Upload actions are enabled only after the durable uploading write.
            value['upload'] = 'not_requested'
        if value['upload'] not in UPLOAD_TERMINAL:
            return None
        self.check_files(value)
        # A confirmed delivery may discard its local package. Keep the receipt
        # and original file hashes; the archive lists why the copy is absent.
        if value['upload'] == 'succeeded' and value['kind'] in ('sdk', 'installer'):
            value['retained_files'] = [name for name in value['files'] if not name.startswith('package/')]
        else:
            value['retained_files'] = list(value['files'])
        value.setdefault('settled', time.time())
        write_json(self.stage / RECEIPT, value)
        self.archive.parent.mkdir(parents=True, exist_ok=True)
        self.stage.rename(self.archive)
        sync_directory(self.archive.parent)
        if not any(self.stage.parent.iterdir()):
            self.stage.parent.rmdir()
            sync_directory(self.pending)
            return value
        sync_directory(self.stage.parent)
        return value

    def index(self):
        attempts = {}
        for entry in self.archive.parent.iterdir():
            if ATTEMPT.fullmatch(entry.name):
                peer = Results(self.root, self.identity['kind'], self.identity['origin'], entry.name)
                receipt = peer.receipt(peer.archive)
                attempts[entry.name] = {key: receipt[key] for key in ('settled', 'execution', 'upload')}
                if receipt['upload'] == 'succeeded' and receipt['kind'] in ('sdk', 'installer'):
                    package = owned(entry, 'package')
                    if package.exists():
                        remove_owned_tree(package, entry)
        write_json(self.history / 'index.json', dict(schema=1, kind=self.identity['kind'],
                    origin=self.identity['origin'], attempts=attempts,
                    settled=max(item['settled'] for item in attempts.values())))

    def prune(self):
        ended = []
        for entry in self.family.iterdir():
            if not ORIGIN.fullmatch(entry.name):
                continue
            index = owned(self.family, entry.name, 'index.json')
            if not index.is_file():
                continue
            value = read(index)
            if value.get('schema') != 1 or value.get('kind') != self.identity['kind'] or value.get('origin') != entry.name:
                raise RuntimeError('Refusing history with an unrelated ownership index')
            active = owned(self.pending, entry.name)
            if not active.exists() or not any(active.iterdir()):
                ended.append((value['settled'], entry.name))
        for _, origin in sorted(ended, reverse=True)[2:]:
            remove_owned_tree(owned(self.family, origin), self.family)
