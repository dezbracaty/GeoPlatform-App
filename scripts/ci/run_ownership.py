"""Keep the shared Mac workspace fenced until all registered process groups exit."""
from __future__ import annotations

import contextlib
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time
import uuid

from common import machine_lock, sync_directory, write_json


COMPLETED_GROUP_DRAIN_TIMEOUT = 3


def boot_identity():
    if sys.platform == 'darwin':
        return subprocess.check_output(['/usr/sbin/sysctl', '-n', 'kern.bootsessionuuid'], text=True).strip()
    return Path('/proc/sys/kernel/random/boot_id').read_text().strip()


def processes():
    command = ['/bin/ps', '-axo', 'pid=,pgid=,state=,lstart=']
    rows = subprocess.check_output(command, env=dict(os.environ, LC_ALL='C'), text=True)
    result = {}
    for row in rows.splitlines():
        pid, group, state, started = row.strip().split(maxsplit=3)
        if not state.startswith('Z'):
            result[int(pid)] = (int(group), started)
    return result


def process_identity(pid=None):
    pid = os.getpid() if pid is None else pid
    group, started = processes()[pid]
    return dict(boot=boot_identity(), pid=pid, group=group, started=started)


def process_alive(identity):
    return (identity['boot'] == boot_identity()
            and processes().get(identity['pid']) == (identity['group'], identity['started']))


def listener_identity(port):
    if type(port) is not int or not 1 <= port <= 65535:
        raise ValueError('Invalid Journal listener port')
    info = subprocess.run(['/usr/sbin/lsof', '-nP', '-t', f'-iTCP:{port}', '-sTCP:LISTEN'],
                          text=True, capture_output=True, check=False)
    pids = {int(pid) for pid in info.stdout.split()}
    if info.returncode or len(pids) != 1:
        raise RuntimeError(f'Cannot identify the App that owns Journal port {port}')
    return process_identity(next(iter(pids)))


def recover_recording(directory, boot):
    marker = directory / 'recording.json'
    if not marker.exists() and not marker.is_symlink():
        return
    if marker.is_symlink() or not marker.is_file():
        raise RuntimeError('Invalid Journal recording ownership record')
    value = json.loads(marker.read_text())
    owner, app = value['owner'], value.get('application')
    if owner['boot'] == boot:
        if process_alive(owner) or app is None or process_alive(app):
            raise RuntimeError('An unfinished Journal recording reserves this desktop')
        if app['boot'] != boot:
            raise RuntimeError('Cannot establish the original Journal App identity')
    # An old boot or exit of both exact processes makes further desktop use
    # safe. Keep the ownership receipt and leave all recording files in place.
    marker.rename(directory / f'recording-interrupted-{uuid.uuid4().hex}.json')
    sync_directory(directory)


def group_members(group):
    return {pid: start for pid, (pgid, start) in processes().items() if pgid == group}


def reap_groups(directory, boot, *, completed_group=None):
    for entry in sorted(directory.glob('group-*.json'), reverse=True):
        if entry.is_symlink() or not entry.is_file():
            raise RuntimeError('Invalid process ownership record')
        owner = json.loads(entry.read_text())
        group = owner['pid']
        if owner['group'] != group or entry.name != f'group-{group}.json':
            raise RuntimeError('Invalid owned process group')
        if owner['boot'] != boot:
            entry.unlink()
            continue
        members = group_members(group)
        if members and members.get(group) != owner['started']:
            if group == completed_group:
                # The caller just waited for this worker. Its App helpers can
                # still close naturally, but a missing leader cannot authorize signals.
                deadline = time.monotonic() + COMPLETED_GROUP_DRAIN_TIMEOUT
                while members and (remaining := deadline - time.monotonic()) > 0:
                    time.sleep(min(.05, remaining))
                    members = group_members(group)
            if members:
                raise RuntimeError(f'Cannot confirm ownership of surviving process group {group}: {members}')
        elif members:
            for sig in (signal.SIGTERM, signal.SIGKILL):
                # Keep checking recorded identities after the group leader exits.
                current = processes()
                remaining = {pid: start for pid, (pgid, start) in current.items() if pgid == group}
                if not remaining:
                    break
                if remaining.get(group) != owner['started'] and any(
                        members.get(pid) != start for pid, start in remaining.items()):
                    raise RuntimeError(f'Process group {group} changed during cleanup')
                try:
                    os.killpg(group, sig)
                except ProcessLookupError:
                    break
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    if all(pgid != group for pgid, _ in processes().values()):
                        break
                    time.sleep(.1)
            if any(pgid == group for pgid, _ in processes().values()):
                raise RuntimeError(f'Owned process group {group} did not exit')
        entry.unlink()


@contextlib.contextmanager
def mac_lease(lock_path, *, timeout=1800):
    lock_path = Path(lock_path)
    with machine_lock(timeout, path=lock_path, require_existing=True) as lock:
        directory = lock_path.with_name(lock_path.name + '.owners')
        directory.mkdir(mode=0o700, exist_ok=True)
        if directory.is_symlink() or directory.resolve() != directory or directory.stat().st_uid != os.getuid():
            raise RuntimeError('Process ownership directory is not owned by the runner')
        before = os.fstat(lock.fileno())
        identity_path = directory / 'machine.json'
        boot = boot_identity()
        if identity_path.is_symlink():
            raise RuntimeError('Invalid physical machine lock receipt')
        if identity_path.exists():
            prior = json.loads(identity_path.read_text())
            if (prior['device'], prior['inode']) != (before.st_dev, before.st_ino):
                raise RuntimeError('Registered physical machine lock has changed')
        elif any(directory.iterdir()):
            raise RuntimeError('Machine ownership records have no lock identity')
        reap_groups(directory, boot)
        recover_recording(directory, boot)
        write_json(identity_path, dict(device=before.st_dev, inode=before.st_ino, boot=boot), durable=True)
        env = dict(os.environ, GPLATFORM_OWNERSHIP_DIRECTORY=str(directory),
                   GPLATFORM_OWNERSHIP_LOCK_FD=str(lock.fileno()))
        try:
            yield env
        finally:
            reap_groups(directory, boot)


def owned_popen(args, *, env, **kwargs):
    directory = (env if env is not None else os.environ).get('GPLATFORM_OWNERSHIP_DIRECTORY')
    if not directory or os.name == 'nt':
        return subprocess.Popen(list(map(str, args)), env=env, start_new_session=os.name != 'nt', **kwargs)
    fd = int(env['GPLATFORM_OWNERSHIP_LOCK_FD'])
    # The child inherits the locked descriptor before creating its process
    # group. A killed parent cannot expose the workspace before registration.
    os.fstat(fd)
    command = [sys.executable, str(Path(__file__).resolve()), *map(str, args)]
    return subprocess.Popen(command, env=env, pass_fds=(fd,), start_new_session=True, **kwargs)


if __name__ == '__main__':
    owner = process_identity()
    directory = Path(os.environ['GPLATFORM_OWNERSHIP_DIRECTORY'])
    write_json(directory / f'group-{owner["pid"]}.json', owner, durable=True)
    # Only the trusted orchestrator needs to launch nested registered groups.
    if sys.argv[2:4] != [str(Path(__file__).with_name('run_task.py')), 'work']:
        os.close(int(os.environ.pop('GPLATFORM_OWNERSHIP_LOCK_FD')))
        del os.environ['GPLATFORM_OWNERSHIP_DIRECTORY']
    os.execvpe(sys.argv[1], sys.argv[1:], os.environ)
