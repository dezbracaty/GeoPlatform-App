"""Retire only verified, attempt-owned regression evidence."""

import hashlib
from io import BytesIO
import json
import os
from pathlib import Path
import stat
from tempfile import NamedTemporaryFile


def write_receipt(path, value):
    with NamedTemporaryFile(mode='w', dir=path.parent, prefix='.evidence-', suffix='.tmp',
                            encoding='utf-8', delete=False) as target:
        temporary = Path(target.name)
        try:
            json.dump(value, target, ensure_ascii=False, indent=2)
            target.write('\n')
            target.flush()
            os.fsync(target.fileno())
        except BaseException:
            target.close()
            temporary.unlink(missing_ok=True)
            raise
    try:
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def owned_file(root, relative):
    """Check the lexical path before touching any of its components."""
    path = Path(relative)
    if (path.anchor or not path.parts or '..' in path.parts or
            any(':' in part for part in path.parts)):
        raise ValueError('Evidence path is outside its attempt')
    root = Path(root)
    if not root.is_absolute():
        raise ValueError('Evidence root must be absolute')
    # Start at the drive/root to reject redirected ancestors as well.
    current = Path(root.anchor)
    components = (*root.parts[1:], *path.parts)
    for index, part in enumerate(components):
        current /= part
        info = current.lstat()
        if (stat.S_ISLNK(info.st_mode) or
                getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError('Evidence path contains a redirected component')
        if index < len(components) - 1 and not stat.S_ISDIR(info.st_mode):
            raise ValueError('Evidence parent is not a directory')
    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
        raise ValueError('Evidence is not a private regular file')
    return current


def discard(root, relative, errors):
    try:
        owned_file(root, relative).unlink()
    except FileNotFoundError:
        pass
    except (OSError, ValueError) as exc:
        errors.append(dict(path=str(relative), error=str(exc)))
        return False
    return True


def relative_evidence(path, output):
    return Path(os.path.relpath(path, output)).as_posix()


def settle_log(output, execution, status, *, failure_dir=None):
    if execution.get('applicationLogPath') != 'application.log':
        return
    source = owned_file(output, 'application.log')
    if status == 'passed':
        source.unlink()
        execution.pop('applicationLogPath')
    else:
        destination = (failure_dir or output / 'failures') / 'execution/application.log'
        destination.parent.mkdir(parents=True, exist_ok=True)
        source.rename(destination)
        execution['applicationLogPath'] = relative_evidence(destination, output)


def capture_size(capture):
    from PIL import Image

    with Image.open(BytesIO(capture), formats=['PNG']) as image:
        image.verify()
    with Image.open(BytesIO(capture), formats=['PNG']) as image:
        image.load()
        return list(image.size)


def settle_journal(output, execution, checkpoints, *, failure_dir=None):
    """Use only names assigned to these checks by the regression executor."""
    screenshot_paths = {}
    for row in checkpoints:
        index = row['index']
        prefix = f'screenshots/screenshot_{index:03d}'
        screenshot_paths[index] = {prefix + '_expected.png', prefix + '_diff.png'}
        if row.get('actualPath'):
            actual = Path(row['actualPath'])
            if not actual.anchor and '..' not in actual.parts and actual.suffix.lower() == '.png':
                screenshot_paths[index].add(actual.as_posix())
        else:
            screenshot_paths[index].add(prefix + '_actual.png')
    steps = {step['index']: step for step in execution['results']}
    receipt = dict(settled=False, captures=[])
    for index in screenshot_paths:
        step = steps.get(index, {})
        comparison = step.get('comparison', {})
        evidence = step.get('evidence', [])
        roles = ['expected', 'actual', 'diff'] if len(evidence) >= 2 else ['actual']
        if evidence:
            step['screenshotEvidence'] = dict(zip(roles, evidence))
        actual = evidence[1 if len(evidence) >= 2 else 0] if evidence else None
        status = step.get('status', 'not_run')
        sha = None
        if actual is not None:
            try:
                capture = owned_file(output, actual).read_bytes()
                sha = hashlib.sha256(capture).hexdigest()
            except FileNotFoundError:
                if status == 'passed':
                    raise
        size = comparison.get('actualSize')
        if status == 'passed' and (comparison.get('mode') != 'exact' or not sha or not size or
                                   comparison.get('actualSha256') != sha or comparison.get('status') != 'passed' or
                                   comparison.get('differentPixels') != 0):
            raise ValueError(f'Screenshot {index} does not identify the fully decoded capture')
        if status == 'passed' and os.name == 'nt':
            window = execution.get('actualWindow', {})
            if capture_size(capture) != size:
                raise ValueError(f'Screenshot {index} does not match the decoded Windows capture')
            if size != [1382, 954] or window.get('logicalSize') != size or window.get('devicePixelRatio') != 1:
                raise ValueError(f'Screenshot {index} differs from the Windows display profile')
        receipt['captures'].append(dict(step=index, sha256=sha, decodedSize=size, status=status,
                                        differentPixels=comparison.get('differentPixels')))
    write_receipt(output / 'evidence-receipt.json', receipt)

    removable, failures = {}, {}
    kept = set()
    for index, step in steps.items():
        evidence = set(step.get('evidence', []))
        assigned = set()
        if step['kind'] == 'verify.db':
            prefix = f'reports/db_{index:03d}'
            assigned = evidence & {prefix + '_expected.bin', prefix + '_actual.bin'}
        elif index in screenshot_paths:
            assigned = evidence & screenshot_paths[index]
        if assigned and step['status'] == 'passed':
            removable[index] = assigned
        elif assigned and step['status'] == 'failed':
            failures[index] = assigned
        kept.update(evidence - removable.get(index, set()))

    # The executor prepares these standards before replay. An unreached check
    # with no evidence has no comparison pair to diagnose.
    unused_standards = {f'screenshots/screenshot_{index:03d}_expected.png'
                        for index in screenshot_paths if index not in steps or
                        (steps[index]['status'] == 'not_run' and not steps[index].get('evidence'))}
    paths = unused_standards.union(*removable.values()) - kept
    errors = []
    removed = {path for path in sorted(paths) if discard(output, path, errors)}
    if errors:
        raise RuntimeError(f'Could not retire replay evidence: {errors}')
    for index, values in removable.items():
        cleared = values & removed
        if cleared:
            step = steps[index]
            step['evidence'] = [path for path in step['evidence'] if path not in cleared]
            step.pop('screenshotEvidence', None)
            step['evidenceRetired'] = True

    references = {}
    for step in steps.values():
        for value in set(step.get('evidence', [])):
            references.setdefault(value, []).append(step)
    for index, values in failures.items():
        destination = (failure_dir or output / 'failures') / f'step-{index:04d}'
        for relative in sorted(values):
            try:
                source = owned_file(output, relative)
            except FileNotFoundError:
                for step in references[relative]:
                    step['evidence'].remove(relative)
                    step['screenshotEvidence'] = {role: path for role, path in step.get('screenshotEvidence', {}).items()
                                                  if path != relative}
                continue
            destination.mkdir(parents=True, exist_ok=True)
            target = destination / source.name
            if target.exists():
                raise ValueError(f'A different attachment already occupies {target}')
            source.rename(target)
            for step in references[relative]:
                retained = relative_evidence(target, output)
                step['evidence'] = [retained if p == relative else p for p in step['evidence']]
                if 'screenshotEvidence' in step:
                    step['screenshotEvidence'] = {role: retained if path == relative else path
                                                  for role, path in step['screenshotEvidence'].items()}
    return receipt


def settle_exports(output, artifacts, declarations, checks, *, owned_exports, failure_dir=None):
    """Retire an export only after every registered validator has released it."""
    statuses = {check['id']: check for check in checks}
    consumers = {}
    for check in declarations:
        for artifact in check['artifacts']:
            consumers.setdefault(artifact, []).append(check['id'])
    errors = []
    for identifier, record in artifacts.items():
        root = owned_exports or output
        relative = record['path']
        owners = consumers.get(identifier, [])
        unresolved = [name for name in owners if statuses.get(name, {}).get('status') != 'passed']
        if owners and not unresolved:
            if not discard(root, relative, errors):
                raise RuntimeError(f'Could not retire export evidence: {errors}')
            record.pop('path')
            record['evidenceRetired'] = True
            continue
        source = owned_file(root, relative)
        # Check IDs are report text and may contain path delimiters.
        check = ('export-' + hashlib.sha256(unresolved[0].encode('utf-8')).hexdigest()[:16]
                 if unresolved else 'exports')
        target = (failure_dir or output / 'failures') / check / source.name
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.exists():
            raise ValueError(f'A different export attachment already occupies {target}')
        source.rename(target)
        record['path'] = relative_evidence(target, output)
        for name in unresolved:
            if name in statuses:
                statuses[name].setdefault('evidence', []).append(record['path'])
    if owned_exports is not None and owned_exports.is_dir():
        owned_exports.rmdir()
