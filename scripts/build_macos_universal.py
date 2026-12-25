#!/usr/bin/env python3
"""Build two isolated macOS applications, deploy their dependencies, then merge.

The dependency cache intentionally stays single-architecture. Every executable
and library in the resulting app must contain both slices; resources must agree.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile

from macos_bundle import (ARCHITECTURES, BuildError, audit_bundle, capture,
                          create_disk_image, deploy_bundle, merge_bundles, run, sdk_provenance)

ROOT = Path(__file__).resolve().parents[1]


def preset_build_path(source, preset):
    declaration = source / "CMakePresets.json"
    presets = json.loads(declaration.read_text(encoding="utf-8-sig"))["configurePresets"]
    row = next((row for row in presets if row["name"] == preset), {})
    binary_dir = row.get("binaryDir", "")
    if row.get("cacheVariables", {}).get("GEOPLATFORM_PRESET") != preset:
        raise BuildError(f"Selected App has no compatible configure preset {preset}: {source}")
    prefix = "${sourceDir}/"
    if not binary_dir.startswith(prefix) or "$" in binary_dir[len(prefix):]:
        raise BuildError(f"Preset must declare a source-relative build tree: {preset}")
    build = source / binary_dir[len(prefix):]
    if not build.is_relative_to(source) or build.resolve() != build or any(
            entry.is_junction() for entry in (build, *build.parents)):
        raise BuildError(f"Refusing redirected build directory: {build}")
    return build


def cache(build):
    values = {}
    path = build / "CMakeCache.txt"
    if path.exists():
        for line in path.read_text().splitlines():
            if line and not line.startswith(("#", "//")) and "=" in line:
                key, value = line.split("=", 1)
                values[key.split(":", 1)[0]] = value
    return values


def main(argv=None, default_source=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, default=default_source or ROOT)
    parser.add_argument("--cmake", default=shutil.which("cmake") or "cmake")
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--arm64-build-dir", type=Path)
    parser.add_argument("--x86_64-build-dir", type=Path)
    parser.add_argument("--qt-dir", type=Path, help="Directory containing Qt6Config.cmake")
    parser.add_argument("--sdk-root", help="Explicit SDK checkout or package/SDK for standalone App")
    parser.add_argument("--config", choices=("Release", "Debug"), default="Release")
    parser.add_argument("--jobs", type=int, default=os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL", "4"))
    parser.add_argument("--target", action="append", dest="targets", help="Override thin build targets; defaults to the selected project build target")
    parser.add_argument("--merge-only", action="store_true", help="Deploy and merge already built thin apps")
    parser.add_argument("--dmg", action="store_true", help="Package the audited Universal App as a DMG")
    args = parser.parse_args(argv)
    if platform.system() != "Darwin" or args.jobs < 1:
        parser.error("Run on macOS with a positive job count")
    import fcntl

    source_root = args.source_dir.resolve()
    if not (source_root / "CMakeLists.txt").is_file():
        parser.error(f"Missing project: {source_root}")
    producer = (source_root / "App/CMakeLists.txt").is_file()
    sdk_root = Path(args.sdk_root).resolve() if args.sdk_root else None
    if not producer and (sdk_root is None or not sdk_root.is_dir()):
        parser.error("Standalone App requires --sdk-root pointing to the selected SDK directory")
    app_source = source_root / "App" if producer else source_root
    targets = args.targets or (["geoplatform_build"] if producer else ["GeoPlatform"])
    if not args.merge_only and (producer or args.config != "Release"):
        parser.error("The Universal installer builds standalone Release; use both thin directories for merge-only.")
    arm64 = subprocess.run(["/usr/sbin/sysctl", "-n", "hw.optional.arm64"],
                           capture_output=True, text=True, check=False)
    native_arch = "arm64" if arm64.stdout.strip() == "1" else platform.machine()
    if native_arch not in ARCHITECTURES:
        parser.error(f"Unsupported native macOS architecture: {native_arch}")
    work = (args.build_dir or source_root / "build-installer").resolve()
    if work == source_root or source_root.is_relative_to(work):
        parser.error("Build directory must not contain the source repository")
    work.mkdir(parents=True, exist_ok=True)
    with (work / "build.lock").open("w") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise BuildError(f"Another Universal build is using {work}")
        environment = os.environ.copy()
        environment["CMAKE_BUILD_PARALLEL_LEVEL"] = str(args.jobs)
        bundles = []
        builds = {}
        excluded_plugins = {}
        qt = args.qt_dir
        selected_qt = None
        # Deploy a completed architecture while the other one compiles. The
        # thin build trees, staging bundles and logs are all independent.
        task_key = environment.get("GEOPLATFORM_CI_TASK_KEY", "")
        assembly_prefix = f"assemble-{task_key}-" if task_key else "assemble-"
        with tempfile.TemporaryDirectory(prefix=assembly_prefix, dir=work) as temporary, \
                ThreadPoolExecutor(max_workers=2) as deploys:
            stage = Path(temporary)
            deployments = []
            bundle_name = None
            for arch in ARCHITECTURES:
                override = getattr(args, arch + "_build_dir")
                thin_preset = "release" if arch == native_arch else f"release-{arch}"
                if args.merge_only:
                    if not override:
                        raise BuildError("Merge-only requires both actual thin build directories")
                    build = override.resolve()
                else:
                    default_build = preset_build_path(source_root, thin_preset)
                    build = (override or default_build).resolve()
                if build == source_root or source_root.is_relative_to(build):
                    raise BuildError("Thin build directories must not contain the source repository")
                values = cache(build)
                if values.get("CMAKE_HOME_DIRECTORY"):
                    values["CMAKE_HOME_DIRECTORY"] = str(Path(values["CMAKE_HOME_DIRECTORY"]).resolve())
                if not producer and args.merge_only:
                    selected = values.get('GEOPLATFORM_SDK_ROOT')
                    if not selected or Path(selected).resolve() != sdk_root:
                        raise BuildError(f"{build}: cached GEOPLATFORM_SDK_ROOT differs from the selected SDK")
                for key, expected in (("CMAKE_OSX_ARCHITECTURES", arch), ("CMAKE_BUILD_TYPE", args.config),
                                      ("CMAKE_HOME_DIRECTORY", str(source_root))):
                    if values.get(key) and values[key] != expected:
                        raise BuildError(f"{build}: cached {key} differs; use a separate build directory")
                if not args.merge_only:
                    if build != default_build:
                        raise BuildError('Select the thin build directory through its configure/build preset')
                    command = [args.cmake, "--preset", thin_preset, "-S", source_root,
                               f"-DGEOPLATFORM_TARGET_ARCH={arch}"]
                    if qt:
                        command.append(f"-DQt6_DIR={qt.resolve()}")
                    if not producer:
                        command.append(f"-DGEOPLATFORM_SDK_ROOT={sdk_root}")
                    run(command, work / f"{arch}-configure.log", environment)
                    run([args.cmake, "--build", "--preset", thin_preset, "--target", *targets, "-j", args.jobs],
                        work / f"{arch}-build.log", environment, cwd=source_root)
                values = cache(build)
                if values.get("CMAKE_HOME_DIRECTORY"):
                    values["CMAKE_HOME_DIRECTORY"] = str(Path(values["CMAKE_HOME_DIRECTORY"]).resolve())
                for key, expected in (("CMAKE_OSX_ARCHITECTURES", arch), ("CMAKE_BUILD_TYPE", args.config),
                                      ("CMAKE_HOME_DIRECTORY", str(source_root))):
                    if values.get(key) != expected:
                        raise BuildError(f"{build}: configured {key} differs from {expected}")
                if not producer and Path(values["GEOPLATFORM_SDK_ROOT"]).resolve() != sdk_root:
                    raise BuildError(f"{build}: configured SDK differs from the selected SDK")
                qt_directory = Path(values["Qt6_DIR"]).resolve()
                if qt and qt.resolve() != qt_directory:
                    raise BuildError(f"{build}: configured Qt differs from the selected Qt")
                if selected_qt is not None and selected_qt != qt_directory:
                    raise BuildError("Both architectures must use the same Qt installation")
                selected_qt = qt_directory
                manifest = build / "geoplatform-app-bundle.txt"
                if not manifest.is_file():
                    raise BuildError(f"Missing bundle path: configure and build with {thin_preset}")
                source = Path(manifest.read_text(encoding="utf-8").rstrip("\n"))
                if (not source.is_absolute() or not source.is_relative_to(build)
                        or source.resolve() != source or source.suffix != ".app" or not source.is_dir()):
                    raise BuildError(f"Invalid built application: {source}")
                if bundle_name is not None and source.name != bundle_name:
                    raise BuildError("Both architectures must use the same application bundle name")
                bundle_name = source.name
                qt_deploy = qt_directory.parents[2] / "bin/macdeployqt"
                deployed = stage / arch / bundle_name
                deployments.append((arch, deploys.submit(deploy_bundle, source, deployed, build,
                    qt_deploy, work / f"{arch}-deploy.log", environment, app_source / "qml")))
                bundles.append(deployed)
                builds[arch] = str(build)
            for arch, deployment in deployments:
                excluded_plugins[arch] = deployment.result()
            merged = stage / bundle_name
            removed_rpaths = []
            merge_bundles(*bundles, merged, stage, removed_rpaths)
            run(["codesign", "--force", "--deep", "--sign", "-", merged], work / "codesign.log")
            run(["codesign", "--verify", "--deep", "--strict", merged], work / "codesign-verify.log")
            binaries = audit_bundle(merged)
            disk_image = merged.with_suffix(".dmg")
            if args.dmg:
                create_disk_image(merged, disk_image, work / 'dmg.log')
            output = work / bundle_name
            if output.exists():
                shutil.rmtree(output)
            merged.rename(output)
            if args.dmg:
                disk_image.replace(work / disk_image.name)
            git_head = subprocess.run(["git", "-C", str(source_root), "rev-parse", "HEAD"],
                                      capture_output=True, text=True)
            report = {"formatVersion": 1, "status": "passed", "architectures": list(ARCHITECTURES),
                      "configuration": args.config, "sourceCommit": git_head.stdout.strip() if git_head.returncode == 0 else None,
                      "sourceStatus": capture(["git", "-C", source_root, "status", "--short"]) if git_head.returncode == 0 else None,
                      "sourceDirectory": str(source_root), "cmakeExecutable": str(args.cmake),
                      "jobs": args.jobs, "targets": targets,
                      "thinBuilds": builds, "app": str(output), "binaries": binaries,
                      "qtDirectory": str(selected_qt),
                      "excludedUnusedSqlDrivers": excluded_plugins,
                      "removedExternalLoaderRpaths": removed_rpaths,
                      "qmlStaticArchivesDeployed": False,
                      "runtimeTested": False, "signing": "local ad-hoc; not notarized"}
            if sdk_root:
                report.update(sdk_provenance(sdk_root, args.config, ARCHITECTURES))
            (work / "report.json").write_text(json.dumps(report, indent=2) + "\n")
            print(f"Universal application: {output} ({len(binaries)} checked binaries)")


if __name__ == "__main__":
    try:
        main()
    except (BuildError, OSError, subprocess.SubprocessError, KeyError) as error:
        raise SystemExit(str(error))
