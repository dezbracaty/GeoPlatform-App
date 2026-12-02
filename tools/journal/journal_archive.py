"""Resolve stable Journal links through the Mac results owner."""
from __future__ import annotations

from contextlib import contextmanager
from pathlib import Path
import re
import shutil
import sys
import uuid


# The optional runner archive is available in an App source checkout.
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts/ci'))
from run_ownership import boot_identity, listener_identity, mac_lease, owned_popen, process_identity, reap_groups
from run_results import ATTEMPT, ORIGIN, Results, owned, read, write_json


class JournalArchive:
    def __init__(self, root, lock):
        self.root = owned(root)
        self.lock = Path(lock)

    def allocate(self):
        item = Results(self.root, 'regression', 'local-' + uuid.uuid4().hex, '1')
        name = 'session_' + item.identity['origin'].removeprefix('local-')
        return item, self.identifier(item), item.stage / 'journals' / 'run' / name

    @staticmethod
    def identifier(item):
        return item.identity['origin'] + '--' + item.identity['attempt']

    def item(self, identifier):
        origin, sep, attempt = str(identifier).rpartition('--')
        if not sep or not ORIGIN.fullmatch(origin) or not ATTEMPT.fullmatch(attempt):
            return None
        return Results(self.root, 'regression', origin, attempt)

    def directory(self, identifier):
        item = self.item(identifier)
        if item is None:
            return None
        parent = item.archive if item.archive.is_dir() else item.stage
        if not parent.is_dir():
            raise FileNotFoundError('此归档已过期或不可用')
        receipt = item.receipt(parent)
        relative = receipt.get('journal_result')
        if relative:
            return owned(parent, *Path(relative).parts)
        if receipt.get('versions', {}).get('workbench') and parent == item.stage:
            return owned(parent, 'journals', 'run', 'session_' + item.identity['origin'].removeprefix('local-'))
        raise FileNotFoundError('此回放没有可读的证据')

    def history(self):
        family = owned(self.root, 'regression', 'macos')
        if not family.is_dir():
            return
        for entry in family.iterdir():
            if not ORIGIN.fullmatch(entry.name):
                continue
            index = owned(family, entry.name, 'index.json')
            if not index.is_file():
                continue
            value = read(index)
            for attempt in value.get('attempts', {}):
                identifier = entry.name + '--' + attempt
                try:
                    path = self.directory(identifier)
                except FileNotFoundError:
                    continue
                yield identifier, path

    def exports(self, identifier):
        directory = self.directory(identifier)
        if directory is None:
            return None
        return owned(directory.parents[1], 'exports', directory.name)

    def reviewable(self, item):
        return (item is not None and item.stage.is_dir() and not item.archive.exists()
                and item.receipt(item.stage)['execution'] == 'running')

    @contextmanager
    def recording(self, port, directory, known_idle):
        with mac_lease(self.lock, timeout=0) as env:
            marker = owned(env['GPLATFORM_OWNERSHIP_DIRECTORY'], 'recording.json')
            application = listener_identity(port)
            write_json(marker, dict(owner=process_identity(), application=application,
                                    port=port, recordings=str(directory)))
            try:
                yield
            except BaseException:
                # A failed start can be released only when the same App
                # verifies it has no active recording or pending local save.
                try:
                    if listener_identity(port) == application and known_idle():
                        marker.unlink()
                except (OSError, RuntimeError, ValueError):
                    pass
                raise
            else:
                marker.unlink()

    @staticmethod
    def launch(env):
        def start(args, *, env=None, **kwargs):
            environment = dict(env or {}, **registration)
            return owned_popen(args, env=environment, **kwargs)
        registration = {key: value for key, value in env.items() if key.startswith('GPLATFORM_OWNERSHIP_')}
        return start

    @contextmanager
    def replay(self, item, output, versions, cancelled):
        with mac_lease(self.lock, timeout=0) as env:
            with item.lock():
                item.recover_finished()
            item.begin(dict(versions, workbench=True))
            status, error = 'failed', None
            try:
                outcome = {}
                yield env, outcome
                status = outcome['status']
            except Exception as exc:
                error = f'{type(exc).__name__}: {exc}'
                raise
            finally:
                if cancelled.is_set():
                    status = 'cancelled'
                reap_groups(Path(env['GPLATFORM_OWNERSHIP_DIRECTORY']), boot_identity())
                files = [(output / name).relative_to(item.stage).as_posix()
                         for name in ('summary.json', 'execution_result.json') if (output / name).is_file()]
                item.seal(status, files, error)
                item.record_upload('local')
                item.finalize()

    def publish_exports(self, output, external):
        source = owned(output.parents[1], 'exports', output.name)
        if source.is_dir():
            destination = owned(external, output.name)
            if source == destination:
                return
            if any(path.is_symlink() or path.is_junction() for path in source.rglob('*')):
                raise RuntimeError('导出目录含重定向路径，原文件已保留')
            shutil.copytree(source, destination)
