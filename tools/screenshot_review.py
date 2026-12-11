"""Batch-owned screenshot evidence, display-only differences and human review."""
import hashlib
import html
import json
import os
import shutil
from pathlib import Path
from urllib.parse import quote

from acceptance_artifacts import owned_file
from screenshot_comparison import comparison_images, raw_comparison_images
import uuid


WINDOW_SIZE = (1382, 954)
ATTEMPT_STAGE_LABELS = {'serial-recheck': '串行复测第 1 轮', 'serial-recheck-2': '串行复测第 2 轮'}


def attempt_stage_label(stage):
    return ATTEMPT_STAGE_LABELS.get(stage, '首轮')


def checkpoint_declarations(document):
    rows = []
    operations = (entry for entry in document['entries'] if not isinstance(entry, str))
    for index, entry in enumerate(operations, 1):
        payload = entry['payload']
        if entry['kind'] != 'verify.screenshot' and not (
                entry['kind'] == 'action' and payload.get('code') == 'screenshot.capture'):
            continue
        rows.append(dict(index=index, atMs=entry['atMs'], kind=entry['kind'],
                         label=payload.get('label') or payload.get('baselineId') or
                         payload.get('params', {}).get('filepath') or f'截图 {index}',
                         regions=payload.get('regions') or ([payload['region']] if 'region' in payload else None)))
    return rows


def snapshot_checkpoints(case, asset_root, verify_hashes=True):
    """Freeze standards before playback, including checkpoints never reached."""
    rows = checkpoint_declarations(case['document'])
    selected = {baseline['entryIndex']: baseline for baseline in case.get('selectedBaselines', [])}
    for row in rows:
        payload = case['document']['entries'][row['index'] - 1]['payload']
        if row['kind'] == 'action':
            row['actualPath'] = payload.get('params', {}).get('filepath')
        if row['kind'] != 'verify.screenshot' and not payload.get('baseline'):
            continue
        try:
            baseline = (case['journal'].parent / payload['baseline']).resolve()
            physical = baseline.relative_to(asset_root).as_posix()
            chosen = selected.get(row['index'])
            relative = chosen['path'] if chosen else physical
            frozen = baseline.read_bytes()
            digest = hashlib.sha256(frozen).hexdigest()
            if verify_hashes and case['hashes']['baselines'].get(relative) != digest:
                raise ValueError('Screenshot standard changed after preflight')
            row.update(baselineBytes=frozen, baselineSha256=digest)
            if chosen:
                row['baselinePath'] = relative
        except Exception as exc:
            row['baselineError'] = str(exc)
    return rows


def collect_screenshots(checkpoints, execution, output, *, compact=False, evidence_root=None):
    output = Path(output).resolve()
    evidence_root = Path(evidence_root) if evidence_root is not None else output
    rows = []
    steps = {step['index']: step for step in execution.get('results', [])}
    for checkpoint in checkpoints:
        row = {key: value for key, value in checkpoint.items() if key not in ('baselineBytes', 'actualPath')}
        destination = output / 'review' / f"checkpoint-{row['index']:04d}"
        standard = 'baselineBytes' in checkpoint
        row.update(executionStatus='not_run', comparisonStatus='not_run', reviewStatus='not_applicable')
        step = steps.get(row['index'])
        if step:
            row.update(executionStatus=step['status'], automaticStatus=step['status'])
        comparison = step.get('comparison', {}) if step else {}
        if compact and step:
            count = comparison.get('differentPixels')
            passed = comparison.get('status') == 'passed' and step['status'] == 'passed'
            row.update(comparisonStatus='identical' if passed else 'different' if count is not None else 'unavailable',
                       differencePixelCount=count, message=step.get('message', ''),
                       comparisonMetadata=dict(policyVersion='journal-exact', rawDifferencePixelCount=count,
                                               excludedRegions=comparison.get('excludedRegions', [])))
            if comparison.get('actualSha256'):
                row['actualSha256'] = comparison['actualSha256']
            for key, value in step.get('screenshotEvidence', {}).items():
                path = Path(value)
                try:
                    source = Path(os.path.abspath(output / path))
                    source = owned_file(evidence_root, source.relative_to(evidence_root))
                    relative = Path(os.path.relpath(source, output))
                    if key == 'actual':
                        row['actualSha256'] = hashlib.sha256(source.read_bytes()).hexdigest()
                    if not passed:
                        row[key] = relative.as_posix()
                        if key == 'diff':
                            row['rawDiff'] = row[key]
                except (OSError, ValueError) as exc:
                    row['evidenceError'] = str(exc)
            rows.append(row)
            continue
        if compact:
            row['message'] = execution.get('error') or '未执行到此检查点'
            rows.append(row)
            continue
        try:
            destination.mkdir(parents=True, exist_ok=True)
            if standard:
                (destination / 'expected.png').write_bytes(checkpoint['baselineBytes'])
                row['expected'] = (destination / 'expected.png').relative_to(output).as_posix()
        except OSError as exc:
            row.update(comparisonStatus='capture_error', message=str(exc))
            rows.append(row)
            continue
        if row.get('baselineError'):
            row.update(comparisonStatus='unavailable', message=row['baselineError'])
        if step:
            evidence = step.get('evidence', [])
            compared = len(evidence) >= 2 and (standard or bool(step.get('comparison')))
            actual = evidence[1] if compared and len(evidence) >= 2 else evidence[0] if not compared and evidence else None
            if actual and step['status'] in {'passed', 'failed'}:
                try:
                    source = (output / actual).resolve()
                    if not source.is_relative_to(output):
                        raise ValueError('Screenshot evidence escapes this run')
                    data = source.read_bytes()
                    (destination / 'actual.png').write_bytes(data)
                    row.update(actual=(destination / 'actual.png').relative_to(output).as_posix(),
                               actualSha256=hashlib.sha256(data).hexdigest())
                    if step.get('comparison', {}).get('mode') == 'exact':
                        # Present the executor's result directly. Do not run a
                        # second image/OCR comparison or request manual approval.
                        comparison = step['comparison']
                        count = comparison.get('differentPixels')
                        row.update(comparisonStatus='identical' if comparison['status'] == 'passed' else
                                   'different' if count is not None else 'unavailable',
                                   differencePixelCount=count, message=step.get('message', ''),
                                   comparisonMetadata=dict(policyVersion='journal-exact', rawDifferencePixelCount=count,
                                                           excludedRegions=comparison.get('excludedRegions', [])))
                        if len(evidence) >= 3:
                            diff = (output / evidence[2]).resolve()
                            if not diff.is_relative_to(output):
                                raise ValueError('Screenshot difference escapes this run')
                            shutil.copyfile(diff, destination / 'raw-diff.png')
                            row.update(diff=(destination / 'raw-diff.png').relative_to(output).as_posix(), rawDiff=
                                       (destination / 'raw-diff.png').relative_to(output).as_posix())
                    elif standard and compared:
                        row.update(reviewStatus='pending')
                        try:
                            comparison = comparison_images(destination / 'expected.png', destination / 'actual.png',
                                                           destination, row.get('regions'))
                        except Exception as hint_error:
                            comparison = raw_comparison_images(destination / 'expected.png', destination / 'actual.png',
                                                               destination, row.get('regions'))
                            comparison['visualHintError'] = str(hint_error)
                        for key in ['expectedView', 'actualView', 'diff', 'rawDiff']:
                            if key in comparison:
                                comparison[key] = (destination / comparison[key]).relative_to(output).as_posix()
                        row.update(comparison)
                        if comparison['comparisonStatus'] == 'unavailable':
                            row['reviewStatus'] = 'not_applicable'
                    else:
                        row['comparisonStatus'] = step.get('comparison', {}).get(
                            'status', 'capture_error' if step['status'] == 'failed' else 'diagnostic')
                except Exception as exc:
                    row.update(comparisonStatus='capture_error', reviewStatus='not_applicable', message=str(exc))
            else:
                row['message'] = step.get('message', 'Screenshot unavailable')
                if step['status'] == 'failed':
                    row['comparisonStatus'] = 'capture_error'
        else:
            row['message'] = execution.get('error') or '未执行到此检查点'
        rows.append(row)
    document = dict(schemaVersion=1, scope='Human visual review; not automatic acceptance', checkpoints=rows)
    path = output / 'review' / 'screenshots.json'
    path.parent.mkdir(exist_ok=True)
    path.write_text(json.dumps(document, ensure_ascii=False, indent=2) + '\n', encoding='utf8')
    return dict(path=path.relative_to(output).as_posix(), checkpointCount=len(rows),
                pendingCount=sum(row['reviewStatus'] == 'pending' for row in rows),
                notRunCount=sum(row['executionStatus'] == 'not_run' for row in rows),
                captureErrorCount=sum(row['comparisonStatus'] == 'capture_error' for row in rows))


def write_batch_report(output, summary):
    """Write the portable batch manifest consumed by the native Python viewer."""
    output = Path(output).resolve()
    summary.setdefault('reviewRunId', uuid.uuid4().hex)
    results = {item['id']: item for item in summary['cases']}
    rows, cases = [], []
    for name in summary['plannedCases']:
        case = results.get(name, {})
        relative = case.get('result', f'{name}/case_result.json')
        result_path = (output / relative).resolve()
        if not result_path.is_relative_to(output):
            raise ValueError('Case result escapes the batch directory')
        result = json.loads(result_path.read_text(encoding='utf8')) if result_path.is_file() else {}
        cases.append(dict(id=name, status=case.get('status', 'not_run'), outcome=case.get('outcome'),
                          attempts=case.get('attempts', []),
                          executionStatus=result.get('executionStatus', 'not_started'),
                          result=relative if result else None,
                          message=result.get('error') or result.get('screenshotReviewError', ''), methodResults=result.get('methodResults', [])))
        attempts = case.get('attempts') or [dict(result=relative)]
        for attempt in attempts:
            attempt_path = (output / attempt['result']).resolve()
            if not attempt_path.is_relative_to(output):
                raise ValueError('Attempt result escapes the batch directory')
            directory = attempt_path.parent
            result = json.loads(attempt_path.read_text(encoding='utf8')) if attempt_path.is_file() else {}
            review = result.get('screenshotReview')
            if review:
                path = (directory / review['path']).resolve()
                if not path.is_relative_to(output):
                    raise ValueError('Screenshot review manifest escapes the batch directory')
                checkpoints = json.loads(path.read_text(encoding='utf8'))['checkpoints']
            else:
                processing = result.get('reviewStatus') == 'processing'
                execution = {}
                if processing:
                    execution = {step['index']: step for step in json.loads(
                        (directory / 'execution_result.json').read_text(encoding='utf8')).get('results', [])}
                checkpoints = [dict(item, executionStatus='not_run', comparisonStatus='not_run',
                                    reviewStatus='not_applicable', message=result.get('error') or result.get('screenshotReviewError') or '场景未执行')
                               for item in summary.get('screenshotCheckpoints', {}).get(name, [])]
                if processing:
                    for checkpoint in checkpoints:
                        checkpoint.update(executionStatus=execution.get(checkpoint['index'], {}).get('status', 'not_run'),
                                          comparisonStatus='processing', message='截图辅助报告后台生成中')
            for checkpoint in checkpoints:
                row = dict(checkpoint, case=name)
                identity = [name, row['index'], row.get('baselineSha256'), row.get('actualSha256')]
                if attempt.get('stage'):
                    identity.append(attempt['result'])
                    row['attemptStage'] = attempt['stage']
                    row['label'] = attempt_stage_label(attempt['stage']) + ' · ' + row['label']
                row['id'] = hashlib.sha256(json.dumps(identity, separators=(',', ':')).encode()).hexdigest()
                for key in ('expected', 'actual', 'expectedView', 'actualView', 'diff', 'rawDiff'):
                    if row.get(key):
                        path = (directory / row[key]).resolve()
                        if not path.is_relative_to(output):
                            raise ValueError('Screenshot image escapes the batch directory')
                        row[key] = path.relative_to(output).as_posix()
                rows.append(row)
    pending = sum(row['reviewStatus'] == 'pending' for row in rows)
    summary['screenshotReviewPendingCount'] = pending
    summary['screenshotReviewManifest'] = 'screenshot_review.json'
    manifest = dict(schemaVersion=1, scope='batch-screenshot-review', runId=summary['reviewRunId'],
                    status=summary['status'], error=summary.get('error') or summary.get('cleanupError'),
                    cases=cases, checkpoints=rows, pendingCount=pending)
    manifest['summary'] = {key: value for key, value in summary.items()
                           if key.endswith('Count') or key == 'recheckRounds'}
    (output / 'screenshot_review.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2)+'\n', encoding='utf8')
    # Keep the existing portable HTML summary as an evidence index, not another reviewer UI.
    escape = html.escape
    links = ''.join('<tr><td>{}</td><td>{}</td><td>{}</td></tr>'.format(escape(case['id']),
        '复测通过' if case.get('outcome') == 'passed_after_recheck' else escape(case['status']),
        ' · '.join('<a href="{}">{}</a>'.format(quote(Path(a['result']).with_name('case_report.html').as_posix()),
            attempt_stage_label(a.get('stage')))
            for a in case.get('attempts', [])) or ('<a href="{}">场景报告</a>'.format(
                quote(Path(case['result']).with_name('case_report.html').as_posix())) if case['result'] else '未执行')) for case in cases)
    images = ''.join('<tr class="checkpoint"><td>{} / #{} / {}</td><td>{}</td><td>{}</td></tr>'.format(
        escape(row['case']), row['index'], escape(row['label']), escape(row['executionStatus']),
        escape(row.get('message', ''))) for row in rows)
    body = ('<!doctype html><meta charset="utf-8"><title>批量回归结果</title>'
            '<style>body{{font:14px system-ui;margin:24px}}td,th{{padding:8px;text-align:left}}'
            'table{{border-collapse:collapse}}tr{{border-bottom:1px solid #ddd}}</style>'
            '<h1>批量回归：{}</h1><p>截图待审核：{}。使用 Python 回归结果窗口查看逐图对照与审核记录。</p>'
            '<p><a href="summary.json">执行汇总</a> · <a href="screenshot_review.json">截图对照清单</a></p>'
            '<h2>场景执行结果</h2><table>{}</table><h2>截图检查点</h2><table>{}</table>').format(
                escape(summary['status']), pending, links, images)
    counts = ('<p>首轮实际执行通过：{}（完全通过 {} + 待复查 {}）；硬失败 {}；未运行 {}。'
              '最终完全通过 {}；待复查未清 {}；最终执行失败 {}；最终未完全通过 {}。</p>').format(
        *(summary.get(key, 0) for key in ('initialExecutionPassedCount', 'initialFullyPassedCount',
          'initialNeedsReviewCount', 'initialHardFailedCount', 'initialNotRunCount', 'finalFullyPassedCount',
          'finalNeedsReviewCount', 'finalExecutionFailedCount', 'finalNotFullyPassedCount')))
    (output / 'report.html').write_text(body + counts, encoding='utf8')
