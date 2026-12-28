"""Asset contracts and business acceptance around the maintained Journal session.

No App RPCs, input scheduling or Journal acceptance rules are implemented here.
"""
import base64
import hashlib
import html
from functools import lru_cache
import inspect
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path, PurePosixPath, PureWindowsPath
from urllib.parse import quote

from acceptance_checks import validate_expectations, verify_job, validate_project_gcode_expectations, verify_project_gcode
import acceptance_calibration
from acceptance_artifacts import owned_file, settle_exports
from verification_methods import SUPPLEMENTAL_VALIDATORS, journal_checks, method_results, verification_plan
from screenshot_review import (attempt_stage_label, checkpoint_declarations, snapshot_checkpoints,
                               collect_screenshots, write_batch_report)


JOURNAL_PATH = 'events/Journal.gpjournal'


class ContractError(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise ContractError(message)


def digest(path):
    value = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            value.update(block)
    return value.hexdigest()


def file_version(path):
    info = path.stat()
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns


@lru_cache(maxsize=128)
def _deployment_digest(path, _version):
    return digest(path)


def deployment_digest(path):
    path = Path(path).resolve()
    return _deployment_digest(path, file_version(path))


def case_inputs_current(case):
    try:
        return all(file_version(path) == version for path, version in case['inputVersions'].items())
    except OSError:
        return False


def write_json(path, value):
    Path(path).write_text(json.dumps(value, ensure_ascii=False, indent=2, default=str) + '\n', encoding='utf8')


def read_json(path):
    return json.loads(Path(path).read_text(encoding='utf8'))


def inside(root, relative):
    require(isinstance(relative, str) and relative and '\\' not in relative and ':' not in relative,
            f'Expected portable relative path: {relative!r}')
    require(not Path(relative).is_absolute(), f'Absolute asset path: {relative}')
    result = (Path(root) / relative).resolve()
    require(result.is_relative_to(Path(root).resolve()), f'Asset path escapes its repository: {relative}')
    return result


def load_catalog(root):
    root = Path(root).resolve()
    catalog = read_json(root / 'catalog.json')
    require(type(catalog['schemaVersion']) is int and catalog['schemaVersion'] == 1, 'Unsupported asset catalog version')
    require(catalog['scenarioRoot'] == 'scenarios', 'Unsupported scenario layout')
    models, manifests, versions = {}, {}, {}
    for source in catalog['modelCatalogs']:
        path = inside(root, source['path'])
        versions[path] = file_version(path)
        raw = path.read_bytes()
        manifests[source['path']] = hashlib.sha256(raw).hexdigest()
        manifest = json.loads(raw)
        for item in manifest['fixtures']:
            identifier = source['namespace'] + '/' + item['id']
            require(identifier not in models, f'Duplicate model ID: {identifier}')
            require(type(item['byteCount']) is int and item['byteCount'] >= 0, f'Invalid byte count: {identifier}')
            model = (path.parent / item['path']).resolve()
            require(model.is_relative_to(root), f'Model escapes asset repository: {identifier}')
            models[identifier] = dict(item, absolutePath=model)
    return models, manifests, versions


def baseline_candidate(root, relative):
    """Distinguish a missing component from an invalid existing path."""
    candidate = root
    for part in relative.parts:
        candidate /= part
        try:
            candidate.lstat()
        except FileNotFoundError:
            return None
        candidate = candidate.resolve(strict=True)
        require(candidate.is_relative_to(root), 'Baseline path escapes its repository')
    require(candidate.is_file(), 'Baseline is not a regular file')
    return root / relative


def validate_baseline_bytes(raw, kind):
    require(not raw.startswith(b'version https://git-lfs.github.com/spec/'),
            'Unmaterialized Git LFS baseline; run git lfs pull')
    if kind == 'screenshots':
        from PIL import Image

        with Image.open(io.BytesIO(raw), formats=['PNG']) as image:
            image.verify()
        with Image.open(io.BytesIO(raw), formats=['PNG']) as image:
            image.load()
    else:
        # Validate the portable archive envelope. Values remain opaque to Python.
        require(len(raw) >= 17 and raw[0] in (0, 1), 'Invalid TransDB archive header')
        magic, version, properties = struct.unpack_from('<IIQ' if raw[0] else '>IIQ', raw, 1)
        require(magic == 0x54444253 and version == 1 and properties <= min(1_000_000, (len(raw) - 17) // 16)
                and bool(properties) == (len(raw) > 17), 'Invalid TransDB archive header or property count')


def resolve_shared_baselines(root, name, document):
    root = root.resolve()
    platform = {'darwin': 'macos', 'win32': 'windows', 'linux': 'linux'}.get(sys.platform)
    require(platform is not None, f'Unsupported baseline platform: {sys.platform}')
    manifest = read_json(root / 'baselines/manifest.json')
    require(manifest.get('schemaVersion') == 1, 'Unsupported baseline manifest version')
    standards = {}
    for scenario in manifest['cases']:
        if scenario['case'] == name:
            for standard in scenario['files']:
                path = standard['path']
                require(path not in standards, f'Duplicate baseline declaration: {path}')
                standards[path] = standard

    selected = []
    operations = (entry for entry in document['entries'] if not isinstance(entry, str))
    for index, entry in enumerate(operations, 1):
        payload = entry['payload']
        if entry['kind'] == 'verify.db':
            kind, extension, runtime_field = 'db', '.bin', 'expectedSerialized'
        elif entry['kind'] == 'verify.screenshot' or (entry['kind'] == 'action' and
                payload.get('code') == 'screenshot.capture' and ('baselineId' in payload or 'baseline' in payload)):
            kind, extension, runtime_field = 'screenshots', '.png', 'baseline'
        else:
            require('baselineId' not in payload, f'{name} checkpoint {index}: Unexpected baselineId')
            continue
        identifier = payload.pop('baselineId', None)
        label = f'{name} checkpoint {index} ({identifier!r})'
        require(isinstance(identifier, str) and identifier.endswith(extension) and
                re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]*(/[A-Za-z0-9][A-Za-z0-9_.-]*)*', identifier),
                f'{label}: Expected a portable {extension} baselineId')
        require(runtime_field not in payload, f'{label}: Shared checkpoint includes {runtime_field}')
        directory = Path('baselines') / kind / name
        candidates = [directory / scope / identifier for scope in (platform, 'common')]
        for relative in candidates:
            key = relative.as_posix()
            try:
                candidate = baseline_candidate(root, relative)
                if candidate is None:
                    continue
                raw = candidate.read_bytes()
                validate_baseline_bytes(raw, kind)
                sha = hashlib.sha256(raw).hexdigest()
                standard = standards.get(key)
                require(standard is not None, 'Missing baseline manifest declaration')
                require(standard.get('sha256') == sha and standard.get('byteCount') == len(raw),
                        f'Baseline SHA-256 or byte count differs from manifest (actual SHA-256: {sha})')
            except (ValueError, OSError, RuntimeError, SyntaxError) as exc:
                raise ContractError(f'{label}: {key}: {exc}') from exc
            payload[runtime_field] = (base64.b64encode(raw).decode('ascii') if kind == 'db' else str(candidate))
            selected.append(dict(entryIndex=index, baselineId=identifier, path=key, sha256=sha))
            break
        else:
            searched = ', '.join(path.as_posix() for path in candidates)
            raise ContractError(f'{label}: Missing baseline; searched {searched}')
    return selected


def bind_shared_baselines(root, name, authored):
    needs_baselines = any(
        entry['kind'] in ('verify.db', 'verify.screenshot') or 'baselineId' in entry['payload'] or
        (entry['kind'] == 'action' and entry['payload'].get('code') == 'screenshot.capture' and
         'baseline' in entry['payload'])
        for entry in authored['entries'] if isinstance(entry, dict))
    if not needs_baselines:
        return None, []
    selected = resolve_shared_baselines(root, name, authored)
    return json.dumps(authored, ensure_ascii=False).encode('utf-8'), selected


def verify_frozen_screenshot_baselines(output, selected):
    for baseline in selected:
        if baseline['path'].startswith('baselines/screenshots/'):
            expected = output / 'screenshots' / f"screenshot_{baseline['entryIndex']:03d}_expected.png"
            if expected.is_file():
                require(digest(expected) == baseline['sha256'],
                        f"Frozen screenshot standard changed after preflight: {baseline['path']}")


def load_case(root, name, journal_loader, *, verify=True, model_catalog=None):
    root = Path(root).resolve()
    require(re.fullmatch('[a-z0-9][a-z0-9_-]*', name) is not None, f'Invalid scenario ID: {name}')
    directory = inside(root, 'scenarios/' + name)
    metadata_path = directory / 'metadata.json'
    metadata_version = file_version(metadata_path)
    metadata_source = metadata_path.read_bytes()
    metadata = json.loads(metadata_source)
    require(type(metadata.get('schemaVersion')) is int and metadata['schemaVersion'] == 3 and metadata.get('id') == name, 'Expected scenario metadata v3 with DB or screenshot acceptance')
    for key in ['name', 'testPurpose', 'scope', 'acceptanceTarget']:
        require(isinstance(metadata.get(key), str) and metadata[key].strip(), f'Missing {key}')
    require(isinstance(metadata.get('inputs'), list), 'inputs must be an array')
    require(isinstance(metadata.get('unverifiedScopes'), list) and all(isinstance(s, str) for s in metadata['unverifiedScopes']),
            'unverifiedScopes must be a string array')
    preconditions = metadata.get('preconditions', {})
    require(isinstance(preconditions, dict) and preconditions.get('configuration', 'batch') in ('batch', 'empty'),
            'preconditions.configuration must be batch or empty')
    require(preconditions.get('configuration') != 'empty' or preconditions.get('theme') is None,
            'An empty configuration cannot set a theme before launch')
    journal = directory / JOURNAL_PATH
    versions = {metadata_path: metadata_version, journal: file_version(journal)}
    source = journal.read_bytes()
    authored = json.loads(source)
    checkpoints = checkpoint_declarations(authored) if verify else []
    runtime_source, selected_baselines = bind_shared_baselines(root, name, authored) if verify else (None, [])
    document = journal_loader(journal, source=runtime_source or source) if verify else journal_loader(journal)
    inputs, declared_paths = metadata['inputs'], set()
    models, manifests = {}, {}
    if any('modelId' in item for item in inputs):
        models, manifests, model_versions = model_catalog() if model_catalog is not None else load_catalog(root)
        versions.update(model_versions)
    for item in inputs:
        if 'modelId' in item:
            require(set(item) == {'modelId'} and isinstance(item['modelId'], str), 'Invalid model input')
            require(item['modelId'] in models, f'Unknown model ID: {item["modelId"]}')
            model = models[item['modelId']]
            path = model['absolutePath']
            require(path.is_file(), f'Missing model: {path}')
            with path.open('rb') as stream:
                require(not stream.read(100).startswith(b'version https://git-lfs.github.com/spec/'), f'Unmaterialized LFS model: {path}')
            version = file_version(path)
            require(version[2] == model['byteCount'], f'Model size differs from manifest: {item["modelId"]}')
            versions[path] = version
            declared_paths.add(path)
        else:
            require(set(item) == {'action', 'params'}, 'Invalid generated input fields')
            require(isinstance(item.get('action'), str) and isinstance(item.get('params'), dict), 'Invalid generated input')
            require(any(e['kind'] == 'action' and e['payload'].get('code') == item['action'] and
                        e['payload'].get('params', {}) == item['params'] for e in document['entries']),
                    f'Generated input does not match Journal: {item["action"]}')
    model_paths = {item['modelId']: models[item['modelId']]['absolutePath'] for item in inputs if 'modelId' in item}
    imports = set()
    for entry in document['entries']:
        payload = entry['payload']
        if entry['kind'] == 'action' and payload['code'] == 'file.import':
            relative = payload.get('params', {}).get('filePath')
            require(isinstance(relative, str) and '\\' not in relative and ':' not in relative and not Path(relative).is_absolute(), 'Nonportable Journal import')
            path = (journal.parent / relative).resolve()
            require(path.is_relative_to(root), f'Journal import escapes asset repository: {relative}')
            imports.add(path)
        elif entry['kind'] == 'input.key' and isinstance(payload.get('text'), str):
            binding = re.fullmatch(r'\$\{inputDirectory:([^}]+)\}', payload['text'])
            if binding:
                require(payload.get('target') == 'fileBrowserLocation' and binding[1] in model_paths, 'Undeclared picker input binding')
                imports.add(model_paths[binding[1]])
        elif entry['kind'] == 'input.dragDrop' and 'text/uri-list' in payload.get('mime', {}):
            value = base64.b64decode(payload['mime']['text/uri-list'], validate=True).decode('utf8')
            binding = re.fullmatch(r'\$\{inputUri:([^}]+)\}\r\n', value)
            require(binding is not None and binding[1] in model_paths, 'Undeclared drop input binding')
            imports.add(model_paths[binding[1]])
    require(imports == declared_paths, 'Journal imports and declared model inputs differ')
    artifacts = metadata.get('artifacts', {})
    filenames = set()
    for identifier, artifact in artifacts.items():
        require(set(artifact) == {'location', 'fileName'}, 'Invalid artifact fields')
        require(artifact.get('location') == 'exports', f'Unknown artifact location: {identifier}')
        filename = artifact.get('fileName')
        require(isinstance(filename, str) and filename not in {'', '.', '..'} and Path(filename).name == filename and
                '\\' not in filename and ':' not in filename, f'Invalid artifact filename: {identifier}')
        require(filename not in filenames, 'Artifact filenames must be distinct')
        filenames.add(filename)
    if not verify:
        return dict(metadata=metadata, journal=journal, modelPaths=model_paths)
    identifiers = set()
    for check in metadata.get('checks', []):
        require(set(check) == {'id', 'validator', 'required', 'artifacts'}, 'Invalid check fields')
        require(isinstance(check.get('id'), str) and check['id'] and check['id'] not in identifiers, 'Missing/duplicate check ID')
        identifiers.add(check['id'])
        require(type(check.get('required')) is bool, 'Check required must be boolean')
        validate_check(check, artifacts, metadata.get('expected'))
    plan = verification_plan(metadata, document)
    baselines = {baseline['path']: baseline['sha256'] for baseline in selected_baselines}
    catalog_path = root / 'catalog.json'
    versions[catalog_path] = file_version(catalog_path)
    if baselines:
        paths = [root / 'baselines/manifest.json', *(root / path for path in baselines)]
        versions.update((path, file_version(path)) for path in paths)
    return dict(id=name, metadata=metadata, journal=journal, document=document, verificationPlan=plan, modelPaths=model_paths,
                source=source, runtimeSource=runtime_source, selectedBaselines=selected_baselines,
                inputVersions=versions, screenshotCheckpoints=checkpoints,
                hashes=dict(catalog=digest(catalog_path), metadata=hashlib.sha256(metadata_source).hexdigest(),
                            journal=hashlib.sha256(source).hexdigest(), baselines=baselines,
                            models={identifier: models[identifier].get('sha256') for identifier in model_paths},
                            modelCatalogs=manifests))


def validate_check(check, artifacts, expected):
    validator = check.get('validator')
    require(validator in SUPPLEMENTAL_VALIDATORS, f'Unknown validator: {validator}')
    require(isinstance(expected, dict), f'{validator} requires independent expectations')
    if validator == 'gcode-job':
        require(check.get('artifacts') == ['gcode', 'package'] and all(k in artifacts for k in check['artifacts']), 'gcode-job requires gcode/package artifacts')
        validate_expectations(expected)
    elif validator == 'project-gcode':
        require(isinstance(check.get('artifacts'), list) and len(check['artifacts']) == 2 and all(k in artifacts for k in check['artifacts']), 'project-gcode requires G-code and package artifacts')
        require(check['id'] in expected.get('gcodeJobs', {}), 'project-gcode requires its independent per-job expectations')
        validate_project_gcode_expectations(expected['gcodeJobs'][check['id']])
    elif validator == 'calibration-observation':
        require(check.get('artifacts') == [], 'Calibration records are written to the App data directory')
        acceptance_calibration.validate_expectations(expected.get('calibrationObservations'))


def git_identity(directory):
    try:
        top = subprocess.check_output(['git', '-C', str(directory), 'rev-parse', '--show-toplevel'],
                                      stderr=subprocess.DEVNULL, text=True, encoding='utf-8').strip()
        if Path(top).resolve() != Path(directory).resolve():
            return dict(commit=None, dirty=None)
        revision = subprocess.check_output(['git', '-C', str(directory), 'rev-parse', 'HEAD'], stderr=subprocess.DEVNULL, text=True, encoding='utf-8').strip()
        status = subprocess.check_output(['git', '-C', str(directory), 'status', '--porcelain'], stderr=subprocess.DEVNULL, text=True, encoding='utf-8')
        return dict(commit=revision, dirty=bool(status.strip()))
    except (OSError, subprocess.CalledProcessError):
        return dict(commit=None, dirty=None)


def application_dependencies(application):
    """Record the deployed code and manifests actually accompanying this binary."""
    application = Path(application)
    directories = [application.parent]
    bundle = next((p for p in application.parents if p.suffix == '.app'), None)
    if bundle:
        directories += [bundle / 'Contents/Frameworks', bundle / 'Contents/Resources']
    records = []
    for directory in directories:
        if not directory.is_dir():
            continue
        for path in directory.rglob('*'):
            if not path.is_file():
                continue
            name = path.name.lower()
            # Runtime libraries and delivery manifests carry the App/SDK/resource identity.
            relevant = ('slicer' in name and path.suffix.lower() in {'.dll', '.dylib', '.so', '.json'}) or name in {'manifest.json', 'source-manifest.json', 'sdk-manifest.json', 'runtime-manifest.json'}
            if relevant:
                records.append(dict(path=str(path.resolve()), sha256=deployment_digest(path), bytes=path.stat().st_size))
    return records


def final_status(execution, checks, methods):
    if not execution.get('success') or execution.get('acceptance') == 'failed':
        return 'failed'
    required = [check for check in checks if check['required']]
    if any(check['status'] == 'failed' and not check.get('reviewRequired') for check in required):
        return 'failed'
    if execution.get('acceptance') == 'pending' or any(check['status'] == 'pending' for check in required):
        return 'pending'
    if any(check['status'] != 'passed' and not check.get('reviewRequired') for check in required):
        return 'not_verified'
    if execution.get('acceptance') == 'needs_review' or any(check.get('reviewRequired') for check in required):
        return 'needs_review'
    if any(method['status'] == 'failed' for method in methods):
        return 'failed'
    return 'passed' if methods and all(method['status'] == 'passed' for method in methods) else 'not_verified'


def refresh_case_comparisons(output):
    """Fold completed executor comparisons into the existing case result."""
    output = Path(output)
    result = read_json(output / 'case_result.json')
    if result.get('executionResultPath') is None:
        return result
    execution = read_json(output / result['executionResultPath'])
    checks = read_json(output / 'checks.json')
    formal = journal_checks(result['verificationPlan'], execution)
    replacements = {check['id']: check for check in formal}
    checks = [replacements.get(check['id'], check) for check in checks]
    result['journalAcceptance'] = execution['acceptance']
    if execution.get('nonWaivableFailure'):
        result['nonWaivableFailure'] = execution['nonWaivableFailure']
    result['methodResults'] = method_results(result['verificationPlan'], checks)
    # Collection/preflight/export failures are independent of pixel comparisons.
    if not result.get('error'):
        result['status'] = final_status(execution, checks, result['methodResults'])
    failed_step = next((step for step in execution.get('results', []) if step.get('status') == 'failed'), None)
    if failed_step:
        result['failedStep'] = {key: failed_step.get(key) for key in ['index', 'kind', 'message']}
    else:
        result.pop('failedStep', None)
    write_case_result(output, result, checks)
    return result


def write_case_result(output, result, checks):
    write_json(output / 'checks.json', checks)
    result['checksPath'] = 'checks.json'
    result['requiredCheckCount'] = sum(check['required'] for check in checks)
    result['passedCheckCount'] = sum(check['status'] == 'passed' for check in checks)
    result['supplementalResults'] = [check for check in checks if check.get('supplemental')]
    write_json(output / 'case_result.json', result)
    rows = ''.join('<tr><td>{}</td><td>{}</td><td>{}</td></tr>'.format(
        html.escape(('Supplemental: ' if check.get('supplemental') else '') + check['id']),
        html.escape(check['status']), html.escape(check.get('message', ''))) for check in checks)
    rows += ''.join('<tr><td>Method: {}</td><td>{}</td><td>{}</td></tr>'.format(
        html.escape(method['method']), html.escape(method['status']), html.escape(', '.join(method['checkIds'])))
        for method in result.get('methodResults', []))
    review_links = []
    if result.get('batchReportPath'):
        review_links.append('<a href="{}">批次结果索引</a>'.format(quote(result['batchReportPath'])))
    if result.get('screenshotReview'):
        review_links.append('<a href="review/screenshots.json">截图证据清单</a>')
    review_link = '<p>' + ' | '.join(review_links) + '</p>' if review_links else ''
    body = ('<!doctype html><meta charset="utf-8"><title>Application acceptance</title>'
            '<h1>{}</h1><p>Status: {} | Scope: {}</p><p>{}</p>'
            '<p><a href="case_result.json">Case result</a> | <a href="checks.json">Business checks</a></p>'
            '{}<table><tr><th>Check</th><th>Status</th><th>Details</th></tr>{}</table>').format(
        html.escape(result['id']), html.escape(result['status']), html.escape(result.get('scope', '')),
        html.escape(result.get('error') or result.get('screenshotReviewError', '')), '<p><a href="verification_report.html">Original Journal report</a></p>'
        if result.get('executionResultPath') else '', rows)
    (output / 'case_report.html').write_text(body + review_link, encoding='utf8')


def write_summary(output, summary):
    try:
        write_batch_report(output, summary)
    except Exception as exc:
        summary['screenshotReviewError'] = str(exc)
        # Auxiliary image processing must not remove the original batch report.
        rows = ''.join('<tr><td>{}</td><td>{}</td><td>{}</td></tr>'.format(
            html.escape(case['id']),
            '复测通过' if case.get('outcome') == 'passed_after_recheck' else html.escape(case['status']),
            ' · '.join('<a href="{}">{}</a>'.format(
                quote(Path(attempt['result']).with_name('case_report.html').as_posix()),
                attempt_stage_label(attempt.get('stage')))
                for attempt in case.get('attempts', [dict(result=case.get('result', case['id'] + '/case_result.json'))])))
            for case in summary['cases'])
        (output / 'report.html').write_text(
            '<!doctype html><meta charset="utf-8"><title>Acceptance summary</title>'
            '<h1>{}</h1><p>{}</p><p>截图辅助对照不可用：{}</p>'
            '<a href="summary.json">Machine-readable summary</a><table>{}</table>'.format(
                html.escape(summary['status']), html.escape(summary.get('error') or summary.get('cleanupError') or ''),
                html.escape(str(exc)), rows), encoding='utf8')
    write_json(output / 'summary.json', summary)


def bind_deployment_resources(document, metadata, application):
    """Relocate declared, hash-pinned resource strings in expected DB bytes only."""
    resources = metadata.get('deploymentResources')
    if resources is None:
        return False
    require(isinstance(resources, dict) and resources, 'deploymentResources must be a nonempty mapping')
    captured = metadata.get('preconditions', {}).get('applicationDirectory')
    missing_directory = 'Deployment resources require an application and captured applicationDirectory'
    require(application is not None and isinstance(captured, str), missing_directory)
    captured_directory = PureWindowsPath(captured)
    if not captured_directory.is_absolute():
        captured_directory = PurePosixPath(captured)
    require(captured_directory.is_absolute(), missing_directory)

    def deployment_resource_root(directory):
        if directory.name == 'MacOS' and directory.parent.name == 'Contents':
            return directory.parent / 'Resources'
        return directory / 'resources'

    captured_root = deployment_resource_root(captured_directory)
    resource_root = deployment_resource_root(Path(application).resolve().parent)
    replacements = []
    for relative, expected_hash in resources.items():
        require(isinstance(relative, str) and relative.startswith('resources/')
                and not any(part in ('', '.', '..') for part in relative.split('/'))
                and not any(char in relative for char in '\\:'), 'Invalid deployment resource path')
        require(isinstance(expected_hash, str) and re.fullmatch(r'[0-9a-f]{64}', expected_hash),
                'Invalid deployment resource SHA256')
        suffix = PurePosixPath(relative).relative_to('resources').parts
        runtime_path = resource_root.joinpath(*suffix)
        resource = runtime_path.resolve()
        require(resource.is_relative_to(resource_root.resolve()) and resource.is_file(),
                f'Missing deployment resource: {relative}')
        require(digest(resource) == expected_hash, f'Deployment resource hash differs: {relative}')

        def token(value):
            encoded = str(value).encode('utf-8')
            return struct.pack('<Q', 11) + b'string.utf8' + struct.pack('<Q', len(encoded)) + encoded

        replacements.append((relative, token(captured_root.joinpath(*suffix)), token(runtime_path)))
    seen, changed = set(), False
    for entry in document['entries']:
        if isinstance(entry, str) or entry['kind'] != 'verify.db':
            continue
        payload = entry['payload']
        raw = base64.b64decode(payload['expectedSerialized'], validate=True)
        require(payload['serializationFormat'] == 'transdb.cereal-portable-binary.v1'
                and raw[:5] == b'\x01SBDT', 'Deployment binding requires portable little-endian DB standards')
        original = raw
        for relative, before, after in replacements:
            count = raw.count(before)
            require(count <= 1, f'Ambiguous deployment resource in DB standard: {relative}')
            if count:
                seen.add(relative)
                raw = raw.replace(before, after, 1)
        if raw != original:
            payload['expectedSerialized'] = base64.b64encode(raw).decode('ascii')
            changed = True
    require(seen == set(resources), f'Deployment resources missing from DB standards: {set(resources) - seen}')
    return changed


def materialize_journal(case, output, export_root, *, capture_candidates=False, application=None,
                        declarations=None, bind_baselines=True):
    """Bind declared portable output names; playback remains the formal Session.

    Preserve the authored document and separately hash the exact runtime JSON.
    Resolve declared input/output bindings through the shared Journal entries.
    """
    # Use the replay document before the loader adds wire sequence and flattens signals.
    runtime_source = case.get('runtimeSource')
    source = runtime_source or case.get('source')
    document = json.loads(source) if source is not None else read_json(case['journal'])
    resources_bound = bind_baselines and bind_deployment_resources(document, case['metadata'], application)
    changed = runtime_source is not None or resources_bound
    declared = {a['fileName'] for a in case['metadata'].get('artifacts', {}).values()}
    operations = [entry for entry in document['entries'] if not isinstance(entry, str)]
    for index, entry in enumerate(operations, 1):
        if capture_candidates and entry['kind'] == 'verify.db':
            entry.update(kind='capture.db', payload=dict(dbInstanceId=entry['payload']['dbInstanceId']))
            changed = True
        elif capture_candidates and entry['kind'] == 'verify.screenshot':
            require(entry['payload'].get('window') in (None, {'objectName': 'geoplatform.main'}),
                    'Candidate screenshot capture supports the main application window only')
            entry.update(kind='action', payload=dict(code='screenshot.capture', params=dict(
                filepath=f'candidates/screenshot_{index:03d}.png', notify=False)))
            changed = True
        if capture_candidates and entry['kind'] == 'action' and entry['payload'].get('code') == 'screenshot.capture':
            if 'baseline' in entry['payload']:
                entry['payload'].pop('baseline')
                changed = True
        if entry['kind'] != 'action':
            if entry['kind'] == 'input.key':
                value = entry['payload'].get('text')
                binding = re.fullmatch(r'\$\{inputDirectory:([^}]+)\}', value or '')
                if binding:
                    require(entry['payload'].get('target') == 'fileBrowserLocation' and binding[1] in case.get('modelPaths', {}), 'Undeclared picker input binding')
                    entry['payload']['text'] = str(case['modelPaths'][binding[1]].parent)
                    changed = True
                elif value == '${exports}':
                    require(export_root is not None and entry['payload'].get('target') == 'fileBrowserLocation',
                            'Export-directory binding requires a real file-browser location input')
                    entry['payload']['text'] = str(export_root)
                    changed = True
                elif value in declared and entry['payload'].get('target') != 'fileBrowserFileName':
                    require(export_root is not None, 'Declared output input needs --exports')
                    entry['payload']['text'] = str(export_root / value)
                    changed = True
            elif entry['kind'] == 'input.dragDrop' and 'text/uri-list' in entry['payload'].get('mime', {}):
                value = base64.b64decode(entry['payload']['mime']['text/uri-list'], validate=True).decode('utf8')
                binding = re.fullmatch(r'\$\{inputUri:([^}]+)\}\r\n', value)
                require(binding is not None and binding[1] in case.get('modelPaths', {}), 'Undeclared drop input binding')
                entry['payload']['mime']['text/uri-list'] = base64.b64encode((case['modelPaths'][binding[1]].as_uri() + '\r\n').encode()).decode()
                changed = True
            continue
    if not changed:
        return case['journal'], hashlib.sha256(source).hexdigest() if source is not None else digest(case['journal'])
    # Relative imports refer to the authored source, not the materialized location.
    for entry in operations:
        if entry['kind'] == 'action' and entry['payload'].get('code') == 'file.import':
            params = entry['payload'].get('params', {})
            path = params.get('filePath')
            if isinstance(path, str) and path and '://' not in path and not Path(path).is_absolute():
                params['filePath'] = str((case['journal'].parent / path).resolve())
    path = (declarations or output.parent / '.declarations' / output.name) / JOURNAL_PATH
    path.parent.mkdir(parents=True, exist_ok=False)
    write_json(path, document)
    # The shared Session reads process/display setup beside the runtime Journal.
    # Materializing picker/export bindings must retain that same setup.
    write_json(path.parent.parent / 'metadata.json', case['metadata'])
    return path, digest(path)


def run_case(root, name, application, output, exports, session, journal_loader, *, review_screenshots=False,
             environment_overrides=None, capture_candidates=False, review_submit=None, comparisons=None, batch_report=None,
             compact_evidence=False, owned_exports=None, declarations=None, failure_dir=None, prepared_case=None):
    """Run one fresh session; preserve its report and evaluate declared business checks."""
    root, output, application = Path(root).resolve(), Path(output).resolve(), Path(application).resolve()
    if output.exists():
        raise FileExistsError(output)
    result = dict(schemaVersion=3, id=name, status='blocked', scope='', executionResultPath=None,
                  provenance=dict(assets=git_identity(root), applicationPath=str(application)), unverifiedScopes=[],
                  verificationPlan=None, methodResults=[])
    if batch_report is not None:
        result['batchReportPath'] = Path(os.path.relpath(Path(batch_report).resolve(), output)).as_posix()
    if capture_candidates:
        result['candidateCollection'] = True
    checks = []
    checkpoints = []
    execution = {}
    try:
        if isinstance(prepared_case, str):
            raise ContractError(prepared_case)
        case = prepared_case if prepared_case is not None else load_case(root, name, journal_loader)
        require(case_inputs_current(case), 'Scenario inputs changed after preflight')
        metadata = case['metadata']
        result['provenance']['sourceJournal'] = dict(path=str(case['journal']), sha256=case['hashes']['journal'])
        if case['selectedBaselines']:
            result['provenance']['assetsRoot'] = str(root)
            result['provenance']['selectedBaselines'] = case['selectedBaselines']
        if review_screenshots:
            checkpoints = snapshot_checkpoints(case, root)
            require(not any(row.get('baselineError') for row in checkpoints), 'Screenshot standards changed after preflight')
        result.update(scope=metadata['scope'], unverifiedScopes=metadata.get('unverifiedScopes', []),
                      verificationPlan=case['verificationPlan'])
        result['methodResults'] = method_results(case['verificationPlan'], [])
        result['provenance'].update(inputs=case['hashes'], runnerSha256=digest(__file__),
                                    verifierSha256=digest(Path(__file__).with_name('acceptance_checks.py')),
                                    methodsSha256=digest(Path(__file__).with_name('verification_methods.py')),
                                    entrySha256=digest(Path(__file__).with_name('run_acceptance.py')),
                                    journalSessionSha256=digest(inspect.getfile(type(session))),
                                    journalLoaderSha256=digest(inspect.getfile(journal_loader)),
                                    appSource=git_identity(Path(__file__).resolve().parents[1]))
        if environment_overrides is not None:
            result['provenance']['environmentOverrides'] = dict(environment_overrides)
        app_root = Path(__file__).resolve().parents[1]
        result['provenance']['slicerSource'] = git_identity(app_root / 'ThirdParty/OrcaSlicer')
        result['provenance']['sdkSource'] = git_identity(app_root / 'ThirdParty/libs/GeoPlatformSDK')
        if (app_root.parent / 'Core').is_dir():
            result['provenance']['hostSource'] = git_identity(app_root.parent)
        require(application.is_file(), f'Missing application: {application}')
        result['provenance']['applicationSha256'] = deployment_digest(application)
        result['provenance']['deployedDependencies'] = application_dependencies(application)
        library = application.parent / 'libslicer.dll'
        if library.is_file():
            result['provenance']['deployedLibrary'] = dict(path=str(library), sha256=deployment_digest(library))
        if metadata.get('artifacts') and owned_exports is not None:
            owned_exports.mkdir(parents=True, exist_ok=False)
            exports = owned_exports
        require(not metadata.get('artifacts') or exports is not None, 'Declared exports require --exports pointing to the App save directory')
        export_root = Path(exports).resolve() if exports is not None else None
        # A new case must never adopt a valid artifact left by a previous run.
        existing = [export_root / a['fileName'] for a in metadata.get('artifacts', {}).values()
                    if (export_root / a['fileName']).exists()]
        require(not existing, f'Export destination already exists: {existing}')
        runtime_journal, runtime_hash = materialize_journal(case, output, export_root,
                                                         capture_candidates=capture_candidates,
                                                         application=application, declarations=declarations)
        result['provenance']['runtimeJournal'] = dict(path=str(runtime_journal), sha256=runtime_hash)
    except Exception as exc:
        output.mkdir(parents=True)
        result['error'] = str(exc)
        if review_screenshots:
            if not checkpoints:
                try:
                    journal = inside(root, f'scenarios/{name}/{JOURNAL_PATH}')
                    checkpoints = checkpoint_declarations(read_json(journal))
                except Exception:
                    pass  # Invalid/unreadable declarations remain explicit preflight failures.
            try:
                result['screenshotReview'] = collect_screenshots(checkpoints, dict(error=str(exc)), output,
                                                                 compact=compact_evidence)
            except Exception as review_error:
                result['screenshotReviewError'] = str(review_error)
        result['executionStatus'] = 'not_started'
        write_case_result(output, result, checks)
        return result
    started = time.time_ns()
    execution_completed = False
    try:
        setup = dict(environment_overrides=environment_overrides) if environment_overrides is not None else {}
        if comparisons is not None:
            setup['comparisons'] = comparisons
        replay_timeout = 120 + case['document']['entries'][-1]['atMs'] / 1000
        execution = session.run(runtime_journal, application=application, output_dir=output,
                                startup_timeout=120, replay_timeout=replay_timeout,
                                scenario_directory=runtime_journal.parent.parent, **setup)
        result['executionResultPath'] = 'execution_result.json'
        result['journalAcceptance'] = execution.get('acceptance')
        if execution.get('nonWaivableFailure'):
            result['nonWaivableFailure'] = execution['nonWaivableFailure']
        result['completedEntries'] = execution.get('completedEntries', 0)
        checks.extend(journal_checks(case['verificationPlan'], execution))
        require(execution.get('outputPath') and Path(execution['outputPath']).resolve() == output, 'Journal output directory differs from requested run')
        verify_frozen_screenshot_baselines(output, case['selectedBaselines'])
        failed_step = next((step for step in execution.get('results', []) if step.get('status') == 'failed'), None)
        reason = (execution.get('error') or execution.get('nonWaivableFailure') or (failed_step or {}).get('message') or
                  '; '.join(execution.get('cleanupErrors', [])) or 'Journal execution or cleanup failed')
        if failed_step:
            result['failedStep'] = {key: failed_step.get(key) for key in ['index', 'kind', 'message']}
        # Finished pixel comparisons can fail before replay returns. They are
        # acceptance results, so still collect independently produced files.
        steps = execution.get('results', [])
        execution_completed = bool(execution.get('success')) or (
            not execution.get('error') and not execution.get('cleanupErrors') and
            len(steps) == len(case['document']['entries']) and
            all(step.get('status') in ('passed', 'pending') or
                (step.get('status') == 'failed' and step.get('comparison', {}).get('status') == 'failed')
                for step in steps))
        require(execution_completed, reason)
        require(execution.get('completedEntries') == len(case['document']['entries']), 'Journal did not complete every step')
        require(execution.get('journalSha256') == runtime_hash and digest(runtime_journal) == runtime_hash, 'Journal changed after preflight')
        require(case_inputs_current(case), 'Assets or expectations changed during execution')
        if not compact_evidence:
            inputs = output / 'inputs'
            inputs.mkdir()
            for source, filename, expected_hash in [
                    (case['journal'], 'authored-Journal.gpjournal', case['hashes']['journal']),
                    (runtime_journal, 'executed-Journal.gpjournal', runtime_hash),
                    (case['journal'].parent.parent / 'metadata.json', 'metadata.json', case['hashes']['metadata'])]:
                target = inputs / filename
                shutil.copy2(source, target)
                require(digest(target) == expected_hash == digest(source), 'Scenario declaration changed during evidence collection')
        archived = {}
        for identifier, artifact in metadata.get('artifacts', {}).items():
            source = export_root / artifact['fileName']
            require(source.is_file(), f'Missing exported artifact: {source}')
            require(source.stat().st_mtime_ns >= started, f'Stale artifact from an earlier run: {source}')
            if owned_exports is not None:
                source = owned_file(owned_exports, artifact['fileName'])
            before = digest(source)
            if owned_exports is None:
                target = output / 'artifacts' / artifact['fileName']
                target.parent.mkdir(exist_ok=True)
                shutil.copy2(source, target)
                relative = target.relative_to(output).as_posix()
                require(digest(target) == before == digest(source), f'Artifact changed during collection: {source}')
            else:
                relative = artifact['fileName']
                target = source
            archived[identifier] = target
            result.setdefault('artifacts', {})[identifier] = dict(path=relative, sha256=before, bytes=target.stat().st_size)
        for check in metadata.get('checks', []):
            item = dict(id=check['id'], required=check['required'], status='failed', validator=check['validator'],
                        methods=[], supplemental=True)
            try:
                # A fixed registry of maintained validators; no code/commands from metadata.
                if check['validator'] == 'gcode-job':
                    report = verify_job(archived['gcode'], archived['package'], metadata['expected'])
                elif check['validator'] == 'project-gcode':
                    identifiers = check['artifacts']
                    report = verify_project_gcode(archived[identifiers[0]], archived[identifiers[1]], metadata['expected']['gcodeJobs'][check['id']])
                elif check['validator'] == 'calibration-observation':
                    report = acceptance_calibration.verify_records(
                        acceptance_calibration.record_directory(execution), started,
                        metadata['expected']['calibrationObservations'], output,
                        application_pid=execution.get('applicationPid'))
                evidence = output / 'reports' / (str(len(checks) + 1) + '-' + check['validator'] + '.json')
                evidence.parent.mkdir(exist_ok=True)
                write_json(evidence, report)
                item.update(status='passed', message='Exported artifacts match independent expectations',
                            evidence=[evidence.relative_to(output).as_posix()])
            except Exception as exc:
                item['message'] = str(exc)
            checks.append(item)
        result['methodResults'] = method_results(case['verificationPlan'], checks)
        result['status'] = final_status(execution, checks, result['methodResults'])
    except Exception as exc:
        output.mkdir(parents=True, exist_ok=True)
        result.update(status='failed', error=str(exc))
        done = {check['id'] for check in checks}
        checks += [dict(c, status='not_run', message='Execution or artifact collection failed')
                   for c in case['verificationPlan']['checks'] if c['id'] not in done]
        result['methodResults'] = method_results(case['verificationPlan'], checks)
    result['elapsedSeconds'] = round((time.time_ns() - started) / 1e9, 2)
    result['executionStatus'] = ('completed' if execution_completed and
        execution.get('completedEntries') == len(case['document']['entries']) else 'failed')
    if compact_evidence and not execution.get('applicationKeptOpen') and not execution.get('cleanupErrors'):
        artifacts = result.get('artifacts', {})
        try:
            # An aborted Journal may have produced some registered exports
            # before reaching the normal validation and inventory loop.
            if owned_exports is not None:
                for identifier, artifact in metadata.get('artifacts', {}).items():
                    if identifier not in artifacts and (owned_exports / artifact['fileName']).exists():
                        source = owned_file(owned_exports, artifact['fileName'])
                        artifacts[identifier] = dict(path=source.name, sha256=digest(source), bytes=source.stat().st_size)
                if artifacts:
                    result['artifacts'] = artifacts
            # Record the checks before releasing the final validator lease.
            write_json(output / 'checks.json', checks)
            for record in artifacts.values():
                source = owned_file(owned_exports or output, record['path'])
                require(digest(source) == record['sha256'], f'Export changed during validation: {source}')
            settle_exports(output, artifacts, metadata.get('checks', []), checks,
                           owned_exports=owned_exports, failure_dir=failure_dir)
        except (OSError, ValueError, RuntimeError) as exc:
            result['evidenceCleanupErrors'] = [str(exc)]
            if owned_exports is not None:
                for record in artifacts.values():
                    if record.get('path') and not (output / record['path']).is_file():
                        record['stagingName'] = record.pop('path')
    if review_screenshots and review_submit is not None:
        result['reviewStatus'] = 'processing'
        write_case_result(output, result, checks)
        review_submit(checkpoints, execution, output)
        return result
    if review_screenshots:
        try:
            result['screenshotReview'] = collect_screenshots(checkpoints, execution, output)
            result['reviewStatus'] = 'pending' if result['screenshotReview']['pendingCount'] else 'not_applicable'
        except Exception as review_error:
            result['screenshotReviewError'] = str(review_error)

    write_case_result(output, result, checks)
    return result
