"""Validate runner availability and bound the queue for the exact run attempt."""
from __future__ import annotations

import json
import os
import time

from common import repository_url


def pages(api, path, key):
    for page in range(1, 101):
        separator = '&' if '?' in path else '?'
        _, response = api.request('GET', f'{path}{separator}per_page=100&page={page}')
        items = response[key]
        yield from items
        if len(items) < 100:
            return
    raise RuntimeError(f'Incomplete GitHub {key} listing')


def preflight(api, repository, platforms):
    repository_url(repository)
    runners = list(pages(api, f'/repos/{repository}/actions/runners', 'runners'))
    rows = []
    for platform in platforms:
        labels = json.loads(os.environ.get(platform.upper() + '_LABELS') or '[]')
        if not isinstance(labels, list) or not labels or not all(isinstance(x, str) and x for x in labels):
            raise RuntimeError(f'{platform} requires configured runner labels')
        expected = {label.casefold() for label in labels}
        matches = [runner for runner in runners if expected <= {x['name'].casefold() for x in runner['labels']}]
        print(json.dumps([{key: runner[key] for key in ('name', 'status', 'busy')} for runner in matches]), flush=True)
        if not any(runner['status'] == 'online' for runner in matches):
            raise RuntimeError(f'No matching online repository runner for {platform}')
        rows.append(dict(platform=platform, labels=labels))
    return dict(include=rows)


def guard(api, repository):
    repository_url(repository)
    run = int(os.environ['GITHUB_RUN_ID'])
    attempt = int(os.environ['GITHUB_RUN_ATTEMPT'])
    expected = json.loads(os.environ['EXPECTED_JOBS'])
    if not expected or len(expected) != len(set(expected)):
        raise RuntimeError('Queue guard needs exact expected platform jobs')
    path = f'/repos/{repository}/actions/runs/{run}'
    deadline = int(os.environ['PREPARED_AT']) + 30 * 60
    try:
        while True:
            jobs = list(pages(api, f'{path}/attempts/{attempt}/jobs', 'jobs'))
            ready = []
            for name in expected:
                matches = [job for job in jobs if job['name'] == name or job['name'].endswith(' / ' + name)]
                if len(matches) > 1:
                    raise RuntimeError(f'Ambiguous platform job: {name}')
                ready.append(bool(matches and matches[0]['status'] in ('in_progress', 'completed')))
            if all(ready):
                return
            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError('Platform jobs did not start within 30 minutes')
            time.sleep(min(15, remaining))
    except Exception:
        # The cancellation endpoint accepts a run ID, never an attempt ID.
        # Verify that this guard still belongs to the current attempt.
        _, current = api.request('GET', path)
        if current.get('run_attempt') == attempt and current.get('status') != 'completed':
            print('Requesting cancellation of the current workflow run after queue observation failure', flush=True)
            api.request('POST', path + '/cancel')
        raise


def observe_upload(api, repository, repo_id, run_id, attempt, job_name, step_name, artifact_name):
    """Recover only a completed job and artifact for the exact recorded attempt."""
    repository_url(repository)
    _, repo = api.request('GET', '/repos/' + repository)
    if str(repo['id']) != repo_id:
        raise RuntimeError('Upload recovery repository differs from the frozen workflow origin')
    path = f'/repos/{repository}/actions/runs/{run_id}'
    jobs = pages(api, f'{path}/attempts/{attempt}/jobs', 'jobs')
    matches = [job for job in jobs if job['name'] == job_name or job['name'].endswith(' / ' + job_name)]
    if len(matches) != 1 or matches[0]['status'] != 'completed':
        return None
    steps = [step for step in matches[0].get('steps', []) if step['name'] == step_name]
    if len(steps) != 1:
        return None
    artifacts = [item for item in pages(api, f'{path}/artifacts', 'artifacts')
                 if item['name'] == artifact_name and not item['expired']]
    if len(artifacts) == 1 and artifacts[0].get('digest'):
        return dict(status='succeeded', artifact_id=str(artifacts[0]['id']), artifact_digest=artifacts[0]['digest'])
    if steps[0].get('conclusion') == 'failure' and not artifacts:
        return dict(status='failed', error='GitHub recorded upload failure for this attempt')
    return None
