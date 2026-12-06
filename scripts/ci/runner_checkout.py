"""Fetch frozen products into fixed, verified runner checkouts."""
from __future__ import annotations

import json
import os
from pathlib import Path

from common import (SDK_DECLARATION, TEST_ASSETS_PATH, asset_path, check_runner_test_assets, git, git_env,
                    init_host_submodules, init_source_submodules, materialize_sdk, owned_path as owned,
                    parse_sdk_repository, prepare_cached_source, repository_url, run,
                    test_assets_checkout, text_git)
from update_sdk import pinned


WINDOWS_HOST_GIT = (
    'App', 'App/ThirdParty/OrcaSlicer', 'ThirdParty/QmlDock', 'ThirdParty/SmoothUI',
    'ThirdParty/SmoothUI/SmoothUIDock', 'ThirdParty/SmoothUI/SmoothUIDock/KDDockWidgets',
    'ThirdParty/SmoothUI/SmoothUIDock/KDDockWidgets/tests/reference-images', 'ThirdParty/SmoothUIDock',
    'ThirdParty/SmoothUIDock/KDDockWidgets', 'ThirdParty/SmoothUIDock/KDDockWidgets/tests/reference-images',
)


def runner_workspace(path, platform, app_repository, control):
    workspace = owned(path)
    if (not workspace.is_dir() or control.is_relative_to(workspace / 'source')
            or control.is_relative_to(workspace / 'host-source')):
        raise RuntimeError('Expected a runner-owned workspace separate from the control checkout')
    if platform == 'macos':
        repo_name = app_repository.split('/')[-1]
        if (workspace.stat().st_uid != os.getuid() or workspace.name != repo_name
                or workspace.parent.name != repo_name or workspace.parents[1].name != '_work'):
            raise RuntimeError('Mac workspace is outside the registered repository runner')
        runner = owned(workspace.parents[2], '.runner')
        config = json.loads(runner.read_text(encoding='utf-8-sig'))
        if (runner.stat().st_uid != os.getuid() or config.get('workFolder') != '_work'
                or config.get('gitHubUrl', '').rstrip('/') != f'https://github.com/{app_repository}'):
            raise RuntimeError('Mac workspace does not match the registered runner identity')
    return workspace


def git_settings(workspace, platform, kind, *, base=None):
    env = dict(os.environ if base is None else base)
    config = [('core.autocrlf', 'false'), ('core.eol', 'lf')]
    if platform == 'windows':
        config += [('http.sslBackend', 'openssl')]
        paths = []
        if kind != 'installer':
            paths += ['host-source', *(f'host-source/{path}' for path in WINDOWS_HOST_GIT)]
        if kind != 'sdk':
            paths += ['source', 'source/ThirdParty/OrcaSlicer', 'sdk']
        if kind == 'regression':
            paths += ['host-source/App/tests/TestAssets']
        config += [('safe.directory', (workspace / path).as_posix()) for path in paths]
    offset = int(env.get('GIT_CONFIG_COUNT', '0'))
    for index, (key, value) in enumerate(config, offset):
        env[f'GIT_CONFIG_KEY_{index}'] = key
        env[f'GIT_CONFIG_VALUE_{index}'] = value
    env.update(GIT_CONFIG_COUNT=str(offset + len(config)), GIT_HTTP_LOW_SPEED_LIMIT='1024',
               GIT_HTTP_LOW_SPEED_TIME='60')
    return env


def checkout(workspace, role, url, sha):
    path = owned(workspace, role)
    env = git_env()
    marker = owned(path, '.git')
    if not path.exists():
        path.mkdir()
        git(path, 'init', env=env)
        git(path, 'remote', 'add', 'origin', url, env=env)
    if (not marker.is_dir()
            or Path(text_git(path, 'rev-parse', '--show-toplevel', env=env)).resolve() != path
            or Path(text_git(path, 'rev-parse', '--absolute-git-dir', env=env)).resolve() != marker
            or Path(text_git(path, 'rev-parse', '--path-format=absolute', '--git-common-dir', env=env)).resolve() != marker
            or text_git(path, 'config', '--local', '--get-all', 'remote.origin.url', env=env)
                not in {url, url.removesuffix('.git')}):
        raise RuntimeError(f'Unexpected Git ownership or origin for {path}')
    current = git(path, 'rev-parse', '--verify', '--quiet', 'HEAD', env=env).decode().strip() if (
        marker / 'logs/HEAD').exists() else ''
    if current != sha:
        git(path, 'fetch', '--no-tags', '--no-recurse-submodules', '--depth=1', 'origin', sha, env=env, attempts=3)
        if text_git(path, 'rev-parse', 'FETCH_HEAD^{commit}', env=env) != sha:
            raise RuntimeError(f'Fetch did not deliver the frozen {role} commit')
    git(path, 'checkout', '--detach', '--force', sha, env=env)
    if text_git(path, 'rev-parse', 'HEAD', env=env) != sha:
        raise RuntimeError(f'Checkout differs from frozen {role} commit')
    return path


def checkout_inputs(value, row, workspace, platform):
    kind, app_sha = value['kind'], value['app_sha']
    source = app = sdk = assets = None
    if kind != 'installer':
        source = checkout(workspace, 'host-source', repository_url(value['host_repository']), value['source_sha'])
        declared = pinned(source, value['source_sha'], 'App')
        if kind == 'regression' and declared != app_sha:
            raise RuntimeError(f'Host {value["host_ref"]} ({value["source_sha"]}) gitlink is {declared}; selected App is {app_sha}')
        if declared != value['declared_app_sha']:
            raise RuntimeError(f'Host {value["source_sha"]} App gitlink {declared} differs from the prepared {value["declared_app_sha"]}')
        keep = None
        host_app = source / 'App'
        # SDK production can share the host cache with regression without
        # deleting an independently owned and validated TestAssets checkout.
        if (platform == 'macos' and (host_app / '.git').exists()
                and text_git(host_app, 'rev-parse', 'HEAD') == app_sha
                and not git(host_app, 'ls-tree', 'HEAD', '--', TEST_ASSETS_PATH)):
            keep = row.get('assets_sha')
            cached = asset_path(host_app)
            if kind == 'sdk' and cached.exists() and any(cached.iterdir()):
                keep = check_runner_test_assets(host_app, cached, env=git_env())
        prepare_cached_source(source, value['source_sha'], platform, host=True, workspace=workspace, keep_assets=keep)
        init_host_submodules(source, app_sha if kind == 'sdk' else None, value['app_repository'],
                             host_platform=platform, keep_assets=keep)
        if text_git(source / 'App', 'rev-parse', 'HEAD') != app_sha:
            raise RuntimeError(f'Host {value["source_sha"]} App checkout differs from selected App {app_sha}')
    if kind != 'sdk':
        app = checkout(workspace, 'source', repository_url(value['app_repository']), app_sha)
        prepare_cached_source(app, app_sha, platform, consumer=True, workspace=workspace)
        init_source_submodules(app)
        if parse_sdk_repository(text_git(app, 'show', f'{app_sha}:{SDK_DECLARATION}')) != value['sdk_repository']:
            raise RuntimeError('Candidate App SDK declaration differs from the frozen repository')
        sdk = checkout(workspace, 'sdk', repository_url(value['sdk_repository']), row['sdk_sha'])
        materialize_sdk(sdk, row['sdk_sha'], platform)
    if kind == 'regression':
        env = git_env()
        run(['git', '-C', source, 'lfs', 'pull', '--include', 'Core/tests/**', '--exclude', ''], env=env, attempts=3)
        cache = os.environ.get('GPLATFORM_READONLY_TEST_ASSETS_ROOT') if platform == 'windows' else None
        if cache:
            assets = owned(Path(cache), row['assets_sha'])
            actual = check_runner_test_assets(source / 'App', assets, external_sha=row['assets_sha'], env=env)
        else:
            assets, actual = test_assets_checkout(source / 'App', '-DGPLATFORM_TEST_ASSETS_SHA=' + row['assets_sha'], env=env)
        if actual != row['assets_sha'] or (not cache and assets != asset_path(source / 'App')):
            raise RuntimeError('Native TestAssets differ from the frozen checkout')
    return source, app, sdk, assets
