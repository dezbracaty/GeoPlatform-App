#!/usr/bin/env python3
"""Build the exact Orca library first imported by GPlatform, outside the worktree.

The normal build uses an external CMake wrapper; no original source is edited.
--existing-build-dir audits an already-built external wrapper and its actual
adapter/header copies. Legacy layouts without that evidence require a rebuild.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import platform
import queue
import re
import shlex
import signal
import subprocess
import sys
import threading
import time

INITIAL_COMMIT = "efeffd6ac14e288ff9514637745c65389aff9844"
FIRST_IMPORT_COMMIT = "9e7f622adb07d01826e3875fbd25516815bedbb8"
GITLINK_PATH = "ThirdParty/OrcaSlicer"
REMOTE = "https://github.com/dezbracaty/OrcaSlicer.git"


def sha(path):
    result = hashlib.sha256()
    with Path(path).open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            result.update(chunk)
    return result.hexdigest()


def git_object_id(kind, payload):
    header = f"{kind} {len(payload)}\0".encode("ascii")
    return hashlib.sha1(header + payload).hexdigest()


def git_tree_entry(tree, name):
    while tree:
        entry, separator, remainder = tree.partition(b"\0")
        if not separator or len(remainder) < 20:
            break
        mode, _, entry_name = entry.partition(b" ")
        object_id, tree = remainder[:20].hex(), remainder[20:]
        if entry_name == name:
            return mode, object_id
    raise RuntimeError(f"historical Orca import tree lacks {name.decode()}")


def first_root_gitlink(evidence):
    # App does not carry the historical host commit in its Git object database.
    # Verify the original commit and both trees before using its gitlink.
    commit, root, third_party = (base64.b64decode(evidence[name], validate=True)
                                 for name in ("commit", "rootTree", "thirdPartyTree"))
    if git_object_id("commit", commit) != FIRST_IMPORT_COMMIT:
        raise RuntimeError("historical Orca import commit hash mismatch")
    if commit.splitlines()[0] != b"tree " + git_object_id("tree", root).encode("ascii"):
        raise RuntimeError("historical Orca import root tree hash mismatch")
    if git_tree_entry(root, b"ThirdParty") != (b"40000", git_object_id("tree", third_party)):
        raise RuntimeError("historical Orca import ThirdParty tree hash mismatch")
    if git_tree_entry(third_party, b"OrcaSlicer") != (b"160000", INITIAL_COMMIT):
        raise RuntimeError("root project's initial Orca gitlink does not match approved baseline")
    return f"160000 commit {INITIAL_COMMIT}\t{GITLINK_PATH}"


def capture(command, cwd=None, timeout=120):
    result = subprocess.run(command, cwd=cwd, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=timeout, check=False)
    if result.returncode:
        raise RuntimeError(f"command failed ({result.returncode}): {shlex.join(map(str, command))}\n{result.stderr[-8000:]}")
    return result.stdout.strip()


def run(command, log, timeout, env=None):
    """Stream child output, issue heartbeats and kill the process group on timeout."""
    print("RUN " + shlex.join(map(str, command)), flush=True)
    started = time.monotonic()
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               text=True, errors="replace", bufsize=1, env=env,
                               start_new_session=(os.name != "nt"))
    messages = queue.Queue()

    def read_output():
        try:
            for line in process.stdout:
                messages.put(line)
        finally:
            messages.put(None)

    threading.Thread(target=read_output, daemon=True).start()
    with log.open("w", encoding="utf-8") as output:
        while True:
            remaining = timeout - (time.monotonic() - started)
            if remaining <= 0:
                if os.name != "nt":
                    os.killpg(process.pid, signal.SIGTERM)
                else:
                    process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    if os.name != "nt":
                        os.killpg(process.pid, signal.SIGKILL)
                    else:
                        process.kill()
                    process.wait(timeout=10)
                raise RuntimeError(f"command timed out after {timeout}s; log: {log}")
            try:
                message = messages.get(timeout=min(30, remaining))
            except queue.Empty:
                print(f"... still running ({int(time.monotonic() - started)}s), log: {log}", flush=True)
                continue
            if message is None:
                break
            output.write(message)
            output.flush()
            print(message, end="", flush=True)
    code = process.wait(timeout=max(1, timeout - (time.monotonic() - started)))
    if code:
        raise RuntimeError(f"command exited {code}; log: {log}")


def cache_values(path):
    result = {}
    for line in path.read_text(errors="replace").splitlines():
        match = re.match(r"([^/#][^:=]*):[^=]*=(.*)$", line)
        if match:
            result[match[1]] = match[2]
    return result


def compiler_details(build, compiler):
    identity = {}
    for metadata in (build / "CMakeFiles").glob("*/CMakeCXXCompiler.cmake"):
        value = metadata.read_text(encoding="utf-8", errors="replace")
        for field, key in (("ID", "id"), ("VERSION", "version")):
            match = re.search(r'set\(CMAKE_CXX_COMPILER_' + field + r' "([^"]+)"\)', value)
            if match:
                identity[key] = match[1]
    if not identity.get("id") or not identity.get("version"):
        raise RuntimeError("CMake compiler identification is missing")
    identity.update(path=compiler, executableSha256=sha(Path(compiler)))
    identity["banner"] = identity["id"] + " " + identity["version"] + " (CMake identification)"
    return identity


def record(args, source, build, probe, adapter, mode, logs):
    commit = capture(["git", "rev-parse", "HEAD"], cwd=source)
    if commit != INITIAL_COMMIT:
        raise RuntimeError(f"checkout has {commit}, expected {INITIAL_COMMIT}")
    protected_diff = capture(["git", "diff", "HEAD", "--", "src", "include", "deps", "deps_src", "cmake", "version.inc"], cwd=source)
    if protected_diff:
        raise RuntimeError("original slicing/dependency sources differ from the initial commit")
    status = capture(["git", "status", "--porcelain", "--untracked-files=no"], cwd=source)
    if mode == "external-cmake-wrapper" and status:
        raise RuntimeError("isolated original checkout has tracked changes")
    cache = cache_values(build / "CMakeCache.txt")
    libraries = list(build.rglob("liblibslicer.a")) + list(build.rglob("libslicer.lib"))
    if len(libraries) != 1:
        raise RuntimeError(f"expected one original static slicing library, found {libraries}")
    compiler = cache.get("CMAKE_CXX_COMPILER")
    dependencies = []
    for script in sorted((source / "deps").rglob("*.cmake")):
        text = script.read_text(errors="replace")
        pins = []
        for line in text.splitlines():
            if re.search(r"set\([^\s)]*(?:VERSION|_VER|_TAG|_REV)\b|GIT_TAG|URL_HASH", line, re.I):
                pins.append(line.strip())
        if pins:
            dependencies.append({"script": str(script.relative_to(source)), "sha256": sha(script), "versionPins": pins})
    dependency_locations = {key: value for key, value in cache.items()
                            if re.search(r"VERSION|_DIR$|_ROOT$|_LIBRARY(?:_RELEASE)?$|_INCLUDE_DIR$", key)
                            and not key.startswith(("CMAKE_", "libslicer_", "libslic3r_"))
                            and "NOTFOUND" not in value}
    evidence = Path(__file__).with_name("first_orca_import.json")
    first_link = first_root_gitlink(json.loads(evidence.read_text(encoding="utf-8")))
    manifest = {
        "formatVersion": 1, "sourceCommit": INITIAL_COMMIT,
        "sourceRepository": REMOTE, "firstRootImportCommit": FIRST_IMPORT_COMMIT,
        "firstRootGitlink": {"path": GITLINK_PATH, "commit": INITIAL_COMMIT, "gitLsTree": first_link},
        "buildMode": mode, "sourceDirectory": str(source), "buildDirectory": str(build),
        "probe": str(probe), "resourceDirectory": str(source / "resources"),
        "probeSha256": sha(probe), "originalStaticLibrary": str(libraries[0]),
        "originalStaticLibrarySha256": sha(libraries[0]),
        "adapterSource": str(adapter), "adapterSourceSha256": sha(adapter),
        "adapterHeaderSha256": {name: sha(adapter.parent / name) for name in ["OrcaNativeScene.hpp"]},
        "externalWrapperCMakeSha256": sha(adapter.parent / "CMakeLists.txt"),
        "buildSupportSources": {path.name: sha(path) for path in adapter.parent.glob("*.cmake")},
        "buildScriptSha256": sha(Path(__file__)),
        "runnerScriptSha256": sha(Path(__file__).with_name("run_orca_gcode_regression.py")),
        "sourceTreeUnmodified": not bool(status), "protectedSourceTreesUnmodified": True,
        "protectedPaths": ["src", "include", "deps", "deps_src", "cmake", "version.inc"],
        "trackedSourceStatus": status,
        "topLevelCMakeDiff": capture(["git", "diff", "HEAD", "--", "CMakeLists.txt"], cwd=source),
        "compiler": compiler_details(build, compiler),
        "platform": {"system": platform.system(), "machine": platform.machine()},
        "cmakeVersion": capture(["cmake", "--version"]).splitlines()[0],
        "buildType": cache.get("CMAKE_BUILD_TYPE"),
        "architecture": cache.get("CMAKE_OSX_ARCHITECTURES", platform.machine()),
        "dependencyVersionPins": dependencies, "dependencyCacheValues": dependency_locations,
        "logs": [str(path) for path in logs],
    }
    output = args.work_dir / "provenance.json"
    output.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"probe": str(probe), "library": str(probe), "resourceDirectory": str(source / "resources"), "source": INITIAL_COMMIT, "provenance": str(output)}, indent=2), flush=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, required=True, help="isolated checkout, wrapper, build and provenance directory")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--fetch-cache", type=Path, default=Path(os.environ.get("CMAKE_FETCH_CACHE", str(Path.home() / ".cmake_fetch_cache"))))
    parser.add_argument("--existing-build-dir", type=Path, help="read-only audit of a previously built original probe; no recompilation")
    parser.add_argument("--command-timeout", type=int, default=3600)
    parser.add_argument("--cmake-arg", action="append", default=[], help="additional standard CMake cache argument")
    args = parser.parse_args(argv)
    if args.jobs < 1 or args.command_timeout < 1:
        parser.error("jobs and timeout must be positive")
    args.work_dir = args.work_dir.resolve()
    args.work_dir.mkdir(parents=True, exist_ok=True)
    logs_dir = args.work_dir / "logs"
    logs_dir.mkdir(exist_ok=True)
    repository = Path(__file__).resolve().parents[2]
    adapter = repository / "tests/orca/OrcaOriginalGCodeProbe.cpp"
    try:
        if args.existing_build_dir:
            build = args.existing_build_dir.resolve()
            cache = cache_values(build / "CMakeCache.txt")
            wrapper = build.parent / "wrapper"
            rebuild_required = "existing original build cannot prove its adapter sources; rebuild with this script's external CMake wrapper"
            if not cache.get("ORCA_ORIGINAL_SOURCE") or not wrapper.is_dir():
                raise RuntimeError(rebuild_required)
            source = Path(cache["ORCA_ORIGINAL_SOURCE"]).resolve()
            if Path(cache.get("CMAKE_HOME_DIRECTORY", "")).resolve() != wrapper.resolve():
                raise RuntimeError(rebuild_required + " (CMake home is not the recorded wrapper)")
            if cache.get("libslicer_SOURCE_DIR") and Path(cache["libslicer_SOURCE_DIR"]).resolve() != source:
                raise RuntimeError(rebuild_required + " (original source directory mismatch)")
            built_adapter = wrapper / adapter.name
            built_sources = [built_adapter, wrapper / "OrcaNativeScene.hpp"]
            expected_sources = [adapter, adapter.parent / "OrcaNativeScene.hpp"]
            if any(not actual.is_file() or sha(actual) != sha(expected)
                   for actual, expected in zip(built_sources, expected_sources)):
                raise RuntimeError(rebuild_required + " (wrapper source/header differs from the repository)")
            probe = build / ("OrcaOriginalGCodeProbe.exe" if os.name == "nt" else "OrcaOriginalGCodeProbe")
            if not probe.is_file() or any(path.stat().st_mtime_ns > probe.stat().st_mtime_ns for path in built_sources):
                raise RuntimeError(rebuild_required + " (probe predates its adapter source/header)")
            record(args, source, build, probe, built_adapter, "inspected-existing-external-wrapper", [])
            return 0
        source = args.work_dir / "source"
        if not source.exists():
            source.mkdir()
            run(["git", "init", str(source)], logs_dir / "git-init.log", args.command_timeout)
            run(["git", "-C", str(source), "remote", "add", "origin", REMOTE], logs_dir / "git-remote.log", args.command_timeout)
        if not (source / ".git").exists():
            raise RuntimeError("work-dir/source exists but is not an isolated Git checkout")
        try:
            capture(["git", "cat-file", "-e", INITIAL_COMMIT + "^{commit}"], cwd=source)
        except RuntimeError:
            run(["git", "-C", str(source), "fetch", "--depth", "1", "origin", INITIAL_COMMIT], logs_dir / "git-fetch.log", args.command_timeout)
        status = capture(["git", "status", "--porcelain", "--untracked-files=no"], cwd=source)
        if status:
            raise RuntimeError("isolated checkout has local tracked changes; refusing to reset them")
        run(["git", "-C", str(source), "checkout", "--detach", INITIAL_COMMIT], logs_dir / "git-checkout.log", args.command_timeout)
        wrapper = args.work_dir / "wrapper"
        wrapper.mkdir(exist_ok=True)
        adapter_copy = wrapper / adapter.name
        adapter_copy.write_bytes(adapter.read_bytes())
        for header in ["OrcaNativeScene.hpp"]:
            (wrapper / header).write_bytes((adapter.parent / header).read_bytes())
        if os.name == "nt":
            dependency_probe = repository / "ThirdParty/OrcaSlicer/cmake/MSVCNinjaDependencies.cmake"
            (wrapper / dependency_probe.name).write_bytes(dependency_probe.read_bytes())
        (wrapper / "CMakeLists.txt").write_text(r'''cmake_minimum_required(VERSION 3.19)
project(OrcaOriginalRegression LANGUAGES C CXX)
if(MSVC)
  include("${CMAKE_CURRENT_SOURCE_DIR}/MSVCNinjaDependencies.cmake")
endif()
# The original subdirectory overwrites OpenCASCADE_DIR with a semicolon-list
# path. Resolve its own freshly installed dependency at the package boundary;
# leave every original source and dependency recipe unchanged.
if(WIN32)
macro(find_package package_name)
  if(WIN32 AND "${package_name}" STREQUAL "OpenCASCADE" AND OCCT_INSTALL_DIR)
    file(GLOB _occt_configs "${OCCT_INSTALL_DIR}/cmake/OpenCASCADEConfig.cmake"
      "${OCCT_INSTALL_DIR}/lib/cmake/*/OpenCASCADEConfig.cmake")
    if(NOT _occt_configs)
      message(FATAL_ERROR "Original OCCT installation has no package configuration")
    endif()
    list(GET _occt_configs 0 _occt_config)
    get_filename_component(OpenCASCADE_DIR "${_occt_config}" DIRECTORY)
  endif()
  _find_package(${package_name} ${ARGN})
endmacro()
endif()
set(LIBSLICER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${ORCA_ORIGINAL_SOURCE}" original)
add_executable(OrcaOriginalGCodeProbe "${CMAKE_CURRENT_SOURCE_DIR}/OrcaOriginalGCodeProbe.cpp")
target_compile_features(OrcaOriginalGCodeProbe PRIVATE cxx_std_17)
target_link_libraries(OrcaOriginalGCodeProbe PRIVATE libslicer::worker_runtime)
if(MSVC)
  target_compile_definitions(OrcaOriginalGCodeProbe PRIVATE _USE_MATH_DEFINES)
endif()
target_compile_definitions(OrcaOriginalGCodeProbe PRIVATE ORCA_ORIGINAL_COMMIT="efeffd6ac14e288ff9514637745c65389aff9844")
''', encoding="utf-8")
        build = args.work_dir / "build"
        command = ["cmake", "-S", str(wrapper), "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DLIBSLICER_BUILD_TESTS=OFF", "-DBUILD_TESTING=OFF", "-DORCA_ORIGINAL_SOURCE=" + str(source), "-DCMAKE_FETCH_CACHE=" + str(args.fetch_cache.resolve())]
        if platform.system() == "Darwin":
            architecture = "arm64" if platform.machine() == "arm64" else "x86_64"
            command.extend(["-DCMAKE_OSX_ARCHITECTURES=" + architecture, "-DCMAKE_OSX_DEPLOYMENT_TARGET=11.3", "-DCMAKE_IGNORE_PREFIX_PATH=/opt/local;/usr/local;/opt/homebrew"])
        environment = dict(os.environ, git_commit_hash=INITIAL_COMMIT)
        command += args.cmake_arg
        run(command, logs_dir / "configure.log", args.command_timeout, environment)
        run(["cmake", "--build", str(build), "--target", "OrcaOriginalGCodeProbe", "--parallel", str(args.jobs)], logs_dir / "build.log", args.command_timeout, environment)
        probe = build / ("OrcaOriginalGCodeProbe.exe" if os.name == "nt" else "OrcaOriginalGCodeProbe")
        record(args, source, build, probe, adapter_copy, "external-cmake-wrapper", [logs_dir / "configure.log", logs_dir / "build.log"])
        return 0
    except (RuntimeError, OSError, subprocess.SubprocessError, KeyError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
