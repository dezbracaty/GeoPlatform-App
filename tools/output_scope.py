"""Owned temporary configuration and cleanup for local Journal runs."""
from contextlib import contextmanager
import errno
import json
import os
from pathlib import Path
import re
import stat
import time

from acceptance_artifacts import write_receipt


LOCAL_OWNERS = ('local Journal acceptance', 'local Journal replay', 'local Journal recording')
SESSION_SEGMENT = re.compile(r'[a-zA-Z0-9][a-zA-Z0-9_-]{0,95}\Z')


def absolute_directory(path):
    path = Path(path)
    if not path.is_absolute() or '..' in path.parts or path.resolve() != path:
        raise ValueError(f'Unregistered or redirected output directory: {path}')
    for parent in (*path.parents, path):
        if parent.is_symlink() or parent.is_junction():
            raise ValueError(f'Redirected output component: {parent}')
    return path


def output_root(project):
    return absolute_directory(os.environ.get('GEOPLATFORM_OUTPUT_ROOT') or
                              Path(project) / 'output')


def project_root(app):
    app = Path(app).resolve()
    parent = app.parent
    if app.name == 'App' and (parent / 'Core').is_dir() and (parent / 'cmake/sdk').is_dir():
        return parent
    return app


def identity(path):
    info = path.lstat()
    if (not stat.S_ISDIR(info.st_mode) or
            getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise ValueError(f'Output identity requires a real directory: {path}')
    return [info.st_dev, info.st_ino]


@contextmanager
def lock_file(path, *, wait=False):
    if path.is_symlink() or path.is_junction():
        raise ValueError(f'Redirected output lock: {path}')
    with path.open('a+b') as stream:
        info = os.fstat(stream.fileno())
        if info.st_nlink != 1 or not stat.S_ISREG(info.st_mode):
            raise ValueError(f'Invalid output lock: {path}')
        if os.name == 'nt':
            import msvcrt
            stream.seek(0)
            msvcrt.locking(stream.fileno(), msvcrt.LK_LOCK if wait else msvcrt.LK_NBLCK, 1)
            try:
                yield
            finally:
                stream.seek(0)
                msvcrt.locking(stream.fileno(), msvcrt.LK_UNLCK, 1)
        else:
            import fcntl
            fcntl.flock(stream, fcntl.LOCK_EX | (0 if wait else fcntl.LOCK_NB))
            yield


def check_tree(top, device):
    """Reject link, mount and shared-file entries before reclaiming anything."""
    for directory, folders, files in os.walk(top, followlinks=False):
        for name in (*folders, *files):
            path = Path(directory) / name
            info = path.lstat()
            directory_entry = stat.S_ISDIR(info.st_mode)
            if (info.st_dev != device or stat.S_ISLNK(info.st_mode) or
                    getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT or
                    not (directory_entry or stat.S_ISREG(info.st_mode) and info.st_nlink == 1)):
                raise ValueError(f'Unowned output entry: {path}')


class WorkScope:
    def __init__(self, root, run, attempt='1'):
        if not all(SESSION_SEGMENT.fullmatch(part) for part in (run, attempt)):
            raise ValueError('Invalid output run or attempt')
        self.root = absolute_directory(root)
        self.run = run
        self.attempt = attempt
        self.directory = self.root / '.work' / run / attempt
        self.registry = self.root / '.work' / '.registry' / run
        self.receipt = self.registry / (attempt + '.json')
        self.lock = self.registry / (attempt + '.lock')

    def read(self):
        if self.receipt.is_symlink() or self.receipt.is_junction() or self.receipt.stat().st_nlink != 1:
            raise ValueError(f'Invalid output receipt: {self.receipt}')
        receipt = json.loads(self.receipt.read_text(encoding='utf-8'))
        if (receipt.get('schema') != 1 or receipt.get('run') != self.run or
                receipt.get('attempt') != self.attempt or receipt.get('root') != self.root.as_posix()):
            raise ValueError(f'Mismatched output receipt: {self.receipt}')
        return receipt

    def begin(self, *, owner):
        absolute_directory(self.registry)
        absolute_directory(self.directory.parent)
        self.registry.mkdir(parents=True, exist_ok=True)
        with lock_file(self.lock, wait=True):
            if self.receipt.exists() or self.directory.exists():
                raise FileExistsError('Output attempt already exists')
            receipt = dict(schema=1, run=self.run, attempt=self.attempt, root=self.root.as_posix(),
                           rootIdentity=identity(self.root), identity=None, owner=owner,
                           phase='reserving', created=time.time())
            write_receipt(self.receipt, receipt)
            self.directory.mkdir(parents=True, mode=0o700)
            receipt.update(identity=identity(self.directory), phase='executing')
            write_receipt(self.receipt, receipt)
        return self.directory

    def transfer(self, expected, phase, **fields):
        absolute_directory(self.registry)
        with lock_file(self.lock, wait=True):
            value = self.read()
            if value['phase'] != expected:
                raise RuntimeError(f'Expected output phase {expected}, got {value["phase"]}')
            value.update(fields, phase=phase, updated=time.time())
            write_receipt(self.receipt, value)

    def reclaim(self):
        absolute_directory(self.registry)
        with lock_file(self.lock):
            receipt = self.read()
            if receipt.get('owner') not in LOCAL_OWNERS:
                return receipt
            if receipt['phase'] == 'reclaimed':
                return receipt
            try:
                if receipt['phase'] != 'finished' or receipt.get('released') is not True:
                    raise RuntimeError('Cannot establish that the Journal run released its temporary files')
                absolute_directory(self.directory)
                if identity(self.root) != receipt['rootIdentity']:
                    raise ValueError('Registered output root was replaced')
                if not self.directory.exists():
                    raise FileNotFoundError('Registered work directory is missing')
                if identity(self.directory) != receipt['identity']:
                    raise ValueError('Registered work directory was replaced')
                if receipt['identity'][0] != receipt['rootIdentity'][0]:
                    raise ValueError('Registered work directory is on another volume')
                check_tree(self.directory, receipt['identity'][0])
                if os.name == 'nt':
                    from windows_output_files import reclaim_tree
                    reclaim_tree(self.directory, receipt['identity'])
                else:
                    import shutil
                    if not shutil.rmtree.avoids_symlink_attacks:
                        raise RuntimeError('Directory removal does not guard against swaps')
                    shutil.rmtree(self.directory)
                receipt.update(phase='reclaimed', reclaimed=time.time())
                receipt.pop('cleanup_blocked', None)
            except (OSError, ValueError, RuntimeError) as failure:
                receipt['cleanup_blocked'] = dict(reason=str(failure), owner=receipt['owner'],
                                                  checked=time.time())
            write_receipt(self.receipt, receipt)
            return receipt


def recover_output(root):
    root = absolute_directory(root)
    registry = absolute_directory(root / '.work' / '.registry')
    if not registry.is_dir():
        return []
    results = []
    for path in sorted(registry.glob('*/*.json')):
        if not path.parent.name.startswith(('journal-', 'session_', 'recording-')):
            continue
        if not all(SESSION_SEGMENT.fullmatch(part) for part in (path.parent.name, path.stem)):
            continue
        scope = WorkScope(root, path.parent.name, path.stem)
        absolute_directory(scope.registry)
        try:
            receipt = scope.read()
            if receipt.get('owner') in LOCAL_OWNERS and receipt['phase'] == 'finished':
                results.append(scope.reclaim())
        except OSError as failure:
            if failure.errno not in (errno.EACCES, errno.EAGAIN):
                raise
            # A concurrent execution still owns the same stage lock.
    return results
