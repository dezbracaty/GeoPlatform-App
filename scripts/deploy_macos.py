#!/usr/bin/env python3
"""Deploy, sign and audit one built macOS App; optionally create its disk image."""
import argparse
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile

from macos_bundle import (ARCHITECTURES, BuildError, audit_bundle,
                          clean_bundle_rpaths, create_disk_image, deploy_bundle, run,
                          sdk_provenance, thin_bundle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-bundle', type=Path, required=True)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--qt-dir', type=Path, required=True)
    parser.add_argument('--qml-dir', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--architectures', choices=ARCHITECTURES, nargs='+', required=True)
    parser.add_argument('--dmg', action='store_true')
    args = parser.parse_args()
    source, build, qt, qml, output = (path.resolve() for path in
        (args.source_bundle, args.build_dir, args.qt_dir, args.qml_dir, args.output_dir))
    if (args.output_dir.is_symlink() or output.is_relative_to(source)
            or any(path.is_relative_to(output) for path in (source, build, qt, qml))):
        parser.error('Deployment output must be separate from build and source inputs')
    if not source.is_dir() or source.suffix != '.app':
        parser.error(f'Missing built application: {source}')
    if not (qt / 'Qt6Config.cmake').is_file() or not qml.is_dir():
        parser.error('Provide the selected Qt package directory and application QML directory')
    output.parent.mkdir(parents=True, exist_ok=True)
    values = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    config = re.search(r"^CMAKE_BUILD_TYPE:[^=]*=(.*)$", values, re.MULTILINE)
    source_dir = re.search(r"^CMAKE_HOME_DIRECTORY:[^=]*=(.*)$", values, re.MULTILINE)
    sdk = re.search(r"^GEOPLATFORM_SDK_ROOT:[^=]*=(.*)$", values, re.MULTILINE)
    if not config or not source_dir:
        raise BuildError(f"Missing configured source or build type: {build}")
    provenance = sdk_provenance(Path(sdk[1]).resolve(), config[1], args.architectures) if sdk and sdk[1] else {}
    git_head = subprocess.run(["git", "-C", source_dir[1], "rev-parse", "HEAD"],
                              capture_output=True, text=True, check=False)
    task_key = os.environ.get("GEOPLATFORM_CI_TASK_KEY", "")
    prefix = f"deploy-{task_key}-" if task_key else "deploy-"
    with tempfile.TemporaryDirectory(prefix=prefix, dir=output.parent) as temporary:
        stage = Path(temporary) / 'dist'
        stage.mkdir()
        bundle = stage / source.name
        excluded = deploy_bundle(source, bundle, build, qt.parents[2] / 'bin/macdeployqt',
                                 build / 'dist-deploy.log', os.environ.copy(), qml)
        if len(args.architectures) == 1:
            thin_bundle(bundle, args.architectures[0])
        removed = clean_bundle_rpaths(bundle)
        run(['codesign', '--force', '--deep', '--sign', '-', bundle], build / 'dist-codesign.log')
        run(['codesign', '--verify', '--deep', '--strict', bundle], build / 'dist-codesign-verify.log')
        binaries = audit_bundle(bundle, args.architectures)
        if args.dmg:
            # Package the already audited bundle without running Qt deployment again.
            create_disk_image(bundle, stage / (source.stem + '.dmg'), build / 'dist-dmg.log')
        (stage / 'report.json').write_text(json.dumps({
            'status': 'passed', 'architectures': args.architectures, 'binaries': binaries, **provenance,
            'configuration': config[1], 'sourceDirectory': str(Path(source_dir[1]).resolve()),
            'sourceCommit': git_head.stdout.strip() if git_head.returncode == 0 else None,
            'app': str(output / source.name), 'excludedUnusedSqlDrivers': excluded,
            'removedExternalLoaderRpaths': removed,
            'signing': 'local ad-hoc; not notarized', 'runtimeTested': False,
        }, indent=2) + '\n')
        if output.exists():
            shutil.rmtree(output)
        stage.rename(output)
    print(f'Deployed application: {output / source.name}')


if __name__ == '__main__':
    try:
        main()
    except (BuildError, OSError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error))
