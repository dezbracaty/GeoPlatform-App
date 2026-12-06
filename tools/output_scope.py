"""Task-owned staging and recovery shared by the Windows runner and acceptance."""
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import errno
import json
import os
from pathlib import Path
import re
import stat
import time

from acceptance_artifacts import write_receipt


SCAN_SECONDS = 15 * 60
RECOVERY_SECONDS = 60 * 60
SESSION_SEGMENT = re.compile(r'[a-zA-Z0-9][a-zA-Z0-9_-]{0,95}\Z')


def absolute_directory(path):
    path = Path(path)
    if not path.is_absolute() or '..' in path.parts or path.resolve() != path:
        raise ValueError(f'Unregistered or redirected output directory: {path}')
    for parent in (*path.parents, path):
        if parent.is_symlink() or parent.is_junction():
            raise ValueError(f'Redirected output component: {parent}')
    return path


def output_root(project, configured=None):
    return absolute_directory(configured or os.environ.get('GPLATFORM_OUTPUT_ROOT') or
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


def windows_process(pid):
    """Return its creation time and whether it is still running."""
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel.GetProcessTimes.argtypes = (wintypes.HANDLE, *([ctypes.POINTER(wintypes.FILETIME)] * 4))
    kernel.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
    kernel.WaitForSingleObject.restype = wintypes.DWORD
    handle = kernel.OpenProcess(0x00101000, False, pid)  # SYNCHRONIZE | QUERY_LIMITED_INFORMATION
    if not handle:
        error = ctypes.get_last_error()
        if error == 87:  # No process with that PID.
            return None, False
        raise ctypes.WinError(error)
    try:
        times = [wintypes.FILETIME() for _ in range(4)]
        if not kernel.GetProcessTimes(handle, *(ctypes.byref(value) for value in times)):
            raise ctypes.WinError(ctypes.get_last_error())
        state = kernel.WaitForSingleObject(handle, 0)
        if state not in (0, 258):
            raise ctypes.WinError(ctypes.get_last_error())
        started = (times[0].dwHighDateTime << 32) | times[0].dwLowDateTime
        return started, state == 258
    finally:
        kernel.CloseHandle(handle)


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

    def begin(self, *, owner, job=None):
        absolute_directory(self.registry)
        absolute_directory(self.directory.parent)
        self.registry.mkdir(parents=True, exist_ok=True)
        with lock_file(self.lock, wait=True):
            if self.receipt.exists() or self.directory.exists():
                raise FileExistsError('Output attempt already exists')
            process = dict(pid=os.getpid(), started=windows_process(os.getpid())[0]) if os.name == 'nt' else None
            receipt = dict(schema=1, run=self.run, attempt=self.attempt, root=self.root.as_posix(),
                           rootIdentity=identity(self.root), identity=None, process=process, owner=owner,
                           phase='reserving', created=time.time(), job=job)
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
            if fields.get('released') is True:
                value['eligibleSince'] = value['updated']
            write_receipt(self.receipt, value)

    def reclaim(self, *, recover=False, now=None):
        now = time.time() if now is None else now
        absolute_directory(self.registry)
        with lock_file(self.lock):
            receipt = self.read()
            phase = receipt['phase']
            if phase == 'reclaimed':
                return receipt
            try:
                if phase in ('uploading', 'sealed') or receipt.get('released') is not True:
                    if phase in ('uploading', 'sealed'):
                        raise RuntimeError(f'Consumer lease remains {phase}')
                    if not recover or os.name != 'nt' or not receipt.get('job'):
                        raise RuntimeError(f'Cannot establish child and reader exit during {phase}')
                    process = receipt['process']
                    started, active = windows_process(process['pid'])
                    if active and started == process['started']:
                        return receipt
                    from windows_output_job import active_job
                    if active_job(receipt['job']):
                        raise RuntimeError('Owned task descendants have not exited')
                absolute_directory(self.directory)
                if identity(self.root) != receipt['rootIdentity']:
                    raise ValueError('Registered output root was replaced')
                if not self.directory.exists() and phase != 'reserving':
                    raise FileNotFoundError('Registered work directory is missing')
                if self.directory.exists():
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
                eligible = receipt.get('eligibleSince', now)
                receipt.update(phase='reclaimed', reclaimed=now, eligibleSince=eligible,
                               recoveryOverdue=now - eligible > RECOVERY_SECONDS)
                receipt.pop('cleanup_blocked', None)
            except (OSError, ValueError, RuntimeError) as failure:
                receipt['cleanup_blocked'] = dict(reason=str(failure), owner=receipt['owner'],
                                                  checked=now, nextCheck=now + SCAN_SECONDS)
                receipt.pop('eligibleSince', None)
            write_receipt(self.receipt, receipt)
            return receipt


def recover_output(root, *, now=None):
    root = absolute_directory(root)
    registry = absolute_directory(root / '.work' / '.registry')
    if not registry.is_dir():
        return []
    now = time.time() if now is None else now
    results = []
    for path in sorted(registry.glob('*/*.json')):
        if not all(SESSION_SEGMENT.fullmatch(part) for part in (path.parent.name, path.stem)):
            continue
        scope = WorkScope(root, path.parent.name, path.stem)
        absolute_directory(scope.registry)
        try:
            results.append(scope.reclaim(recover=True, now=now))
        except OSError as failure:
            if failure.errno not in (errno.EACCES, errno.EAGAIN):
                raise
            # A concurrent execution still owns the same stage lock.
    return results
