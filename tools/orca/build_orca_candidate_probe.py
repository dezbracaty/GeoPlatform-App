#!/usr/bin/env python3
"""Build a pinned current Orca native probe without touching its production build.

Uses an external CMake wrapper and the same native Print/single-thread adapter
contract as the initial-library baseline. It never installs into the shared SDK
cache, changes the submodule checkout, or substitutes the public SDK wrapper.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import subprocess
import sys
import xml.etree.ElementTree as ET

from build_orca_original_probe import cache_values, capture, compiler_details, run, sha

CANDIDATE_COMMIT = "af9015d8ebfb51ca025a56dae638f378e6d8b9f8"
TARGET = "OrcaCandidateGCodeProbe"
CHECK = "OrcaSupportOverlapCheck"
CHECK_CASES = 39
MICRO_CHECK = 'OrcaMicroFillCoverageCheck'
MICRO_CHECK_CASES = 24


def validate_check_junit(path, name=CHECK, count=CHECK_CASES, *, full_suite=False):
    root = ET.parse(path).getroot()
    cases = list(root.iter('testcase'))
    if full_suite:
        cases = [case for case in cases if case.get('name') == name]
    if len(cases) != 1 or cases[0].get('name') != name:
        raise RuntimeError(f'CTest JUnit must contain exactly one result for {name}')
    case = cases[0]
    if case.get('status', 'run') not in ('run', 'passed') or any(
            case.find(tag) is not None for tag in ('failure', 'error', 'skipped')):
        raise RuntimeError('support boundary check failed or was skipped')
    if not full_suite:
        for suite in root.iter('testsuite'):
            if int(suite.get('tests', '1')) != 1 or any(int(suite.get(k, '0')) != 0
                    for k in ('failures', 'errors', 'skipped', 'disabled')):
                raise RuntimeError('support boundary JUnit totals do not show one executed passing test')

    summaries = [line for line in (case.findtext('system-out') or '').replace('\r\n', '\n').split('\n')
                 if line.lstrip().startswith(name + ':')]
    if summaries != [f'{name}: {count} cases, 0 failures']:
        raise RuntimeError('support boundary JUnit lacks the exact executed case summary')


def check_bindings(args, source, build, check_source):
    binary = build / (CHECK + ('.exe' if os.name == 'nt' else ''))
    helper = source / 'src/libslic3r/Support/SupportLayerOverlap.hpp'
    if not binary.is_file() or any(p.stat().st_mtime_ns > binary.stat().st_mtime_ns
                                   for p in (check_source, helper)):
        raise RuntimeError('support boundary binary is missing or predates its source/helper')
    return {'sourceCommit': args.source_commit, 'sourcePatchSha256': args.expected_source_patch_sha256,
            'testSourceSha256': sha(check_source), 'helperHeaderSha256': sha(helper),
            'binary': str(binary), 'binarySha256': sha(binary),
            'cmakeCacheSha256': sha(build / 'CMakeCache.txt')}


def check_evidence(logs, basename, ctest_results=None):
    if ctest_results is not None:
        return {'junitSha256': ctest_results / 'ctest.xml', 'logSha256': ctest_results / 'ctest.log',
                'inventorySha256': ctest_results / 'ctest-inventory.json'}
    return {'junitSha256': logs / (basename + '.xml'), 'logSha256': logs / (basename + '.log'),
            'inventorySha256': logs / (basename + '-inventory.json')}


def validate_check_receipt(args, source, build, check_source, logs=None, *, ctest_results=None):
    logs = logs or build.parent / 'logs'
    receipt = json.loads((logs / 'support-overlap-check.json').read_text(encoding='utf-8'))
    expected = check_bindings(args, source, build, check_source)
    if receipt.get('status') != 'passed' or any(receipt.get(k) != v for k, v in expected.items()):
        raise RuntimeError('support boundary receipt does not match the current source, binary and build')
    evidence = check_evidence(logs, 'support-overlap', ctest_results)
    for key, path in evidence.items():
        if sha(path) != receipt.get(key):
            raise RuntimeError('support boundary receipt evidence changed: ' + path.name)
    validate_check_junit(evidence['junitSha256'], full_suite=ctest_results is not None)
    return receipt


def run_support_check(args, source, build, check_source, logs):
    receipt_path = logs / 'support-overlap-check.json'
    receipt_path.unlink(missing_ok=True)
    junit = logs / 'support-overlap.xml'
    junit.unlink(missing_ok=True)
    pattern = '^' + CHECK + '$'
    inventory = capture(['ctest', '--test-dir', str(build), '--show-only=json-v1', '-R', pattern])
    tests = json.loads(inventory).get('tests', [])
    binary = build / (CHECK + ('.exe' if os.name == 'nt' else ''))
    if len(tests) != 1 or tests[0].get('name') != CHECK or not tests[0].get('command') or \
            Path(tests[0]['command'][0]).resolve() != binary.resolve():
        raise RuntimeError('native wrapper must register exactly one matching support boundary executable')
    (logs / 'support-overlap-inventory.json').write_text(inventory + '\n', encoding='utf-8')
    run(['ctest', '--test-dir', str(build), '-R', pattern, '--no-tests=error',
         '--output-on-failure', '--output-junit', str(junit)], logs / 'support-overlap.log', args.command_timeout)
    validate_check_junit(junit)
    receipt = {**check_bindings(args, source, build, check_source), 'status': 'passed', 'testsExecuted': 1,
               'junitSha256': sha(junit), 'logSha256': sha(logs / 'support-overlap.log'),
               'inventorySha256': sha(logs / 'support-overlap-inventory.json')}
    receipt_path.write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')


def micro_bindings(args, build, adapter):
    binary = build / (TARGET + ('.exe' if os.name == 'nt' else ''))
    if not binary.is_file() or adapter.stat().st_mtime_ns > binary.stat().st_mtime_ns:
        raise RuntimeError('micro-fill check binary is absent or predates its source')
    return {'sourceCommit': args.source_commit, 'sourcePatchSha256': args.expected_source_patch_sha256,
        'adapterSourceSha256': sha(adapter), 'binarySha256': sha(binary),
        'cmakeCacheSha256': sha(build / 'CMakeCache.txt')}


def validate_micro_receipt(args, build, adapter, logs=None, *, ctest_results=None):
    logs = logs or build.parent / 'logs'
    receipt = json.loads((logs / 'micro-fill-check.json').read_text(encoding='utf-8'))
    if receipt.get('status') != 'passed' or any(receipt.get(k) != v for k,v in micro_bindings(args,build,adapter).items()):
        raise RuntimeError('micro-fill receipt differs from the current source and binary')
    evidence = check_evidence(logs, 'micro-fill', ctest_results)
    for key, path in evidence.items():
        if sha(path) != receipt.get(key):
            raise RuntimeError('micro-fill check evidence changed: ' + path.name)
    validate_check_junit(evidence['junitSha256'], MICRO_CHECK, MICRO_CHECK_CASES,
                         full_suite=ctest_results is not None)
    return receipt


def run_micro_check(args, build, adapter, logs):
    receipt_path = logs/'micro-fill-check.json'
    receipt_path.unlink(missing_ok=True)
    junit = logs/'micro-fill.xml'
    junit.unlink(missing_ok=True)
    pattern = '^' + MICRO_CHECK + '$'
    inventory = capture(['ctest','--test-dir',str(build),'--show-only=json-v1','-R',pattern])
    tests = json.loads(inventory).get('tests',[])
    binary = build/(TARGET + ('.exe' if os.name == 'nt' else ''))
    command = tests[0].get('command', []) if len(tests)==1 else []
    if (len(tests)!=1 or tests[0].get('name')!=MICRO_CHECK or len(command)!=2 or
            Path(command[0]).resolve()!=binary.resolve() or command[1]!='--check-micro-fill-coverage'):
        raise RuntimeError('native wrapper must register the exact micro-fill check command')
    (logs/'micro-fill-inventory.json').write_text(inventory+'\n',encoding='utf-8')
    run(['ctest','--test-dir',str(build),'-R',pattern,'--no-tests=error',
        '--output-on-failure','--output-junit',str(junit)],logs/'micro-fill.log',args.command_timeout)
    validate_check_junit(junit,MICRO_CHECK,MICRO_CHECK_CASES)
    receipt = {**micro_bindings(args,build,adapter),'status':'passed','testsExecuted':1,
        'junitSha256':sha(junit),'logSha256':sha(logs/'micro-fill.log'),
        'inventorySha256':sha(logs/'micro-fill-inventory.json')}
    receipt_path.write_text(json.dumps(receipt,indent=2)+'\n',encoding='utf-8')


def record_host_ctest_checks(args, source, build, adapter, logs, results):
    evidence = check_evidence(logs, '', results)
    inventory = json.loads(evidence['inventorySha256'].read_text(encoding='utf-8'))['tests']
    hashes = {key: sha(path) for key, path in evidence.items()}
    suffix = '.exe' if os.name == 'nt' else ''
    checks = (
        (CHECK, CHECK_CASES, 'support-overlap', build / (CHECK + suffix), [],
         check_bindings(args, source, build, adapter.with_name(CHECK + '.cpp'))),
        (MICRO_CHECK, MICRO_CHECK_CASES, 'micro-fill', build / (TARGET + suffix),
         ['--check-micro-fill-coverage'], micro_bindings(args, build, adapter)),
    )
    for name, count, basename, binary, arguments, bindings in checks:
        commands = [test.get('command', []) for test in inventory if test.get('name') == name]
        if (len(commands) != 1 or not commands[0] or commands[0][1:] != arguments
                or Path(commands[0][0]).resolve() != binary.resolve()):
            raise RuntimeError(f'Host CTest inventory does not bind {name} to its producer executable')
        if evidence['junitSha256'].stat().st_mtime_ns < binary.stat().st_mtime_ns:
            raise RuntimeError(f'Host CTest result predates the producer executable for {name}')
        validate_check_junit(evidence['junitSha256'], name, count, full_suite=True)
        receipt = {**bindings, **hashes, 'status': 'passed', 'testsExecuted': 1}
        (logs / (basename + '-check.json')).write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')


def library_tokens(command):
    # Preserve Windows backslashes and quoted paths. POSIX shlex silently
    # removes backslashes from MSVC/Ninja command lines.
    return [match.group(1) or match.group(2) for match in re.finditer(
        r'"([^"\r\n]+\.(?:a|lib|dylib))"|([^\s"<>|]+\.(?:a|lib|dylib))(?=\s|"|$)', command, re.I)]


def linked_libraries(build, commands):
    # Ninja response files are retained by the build below. Audit their actual
    # contents too; an @response path alone does not describe linker inputs.
    expanded = commands
    for match in re.finditer(r'@(?:"([^"\r\n]+)"|([^\s"<>|]+))', commands):
        response = Path(match.group(1) or match.group(2))
        if not response.is_absolute(): response = build / response
        if not response.is_file():
            raise RuntimeError(f"link/compile response file is missing: {response}")
        expanded += "\n" + response.read_text(encoding="utf-8-sig")
    linked = {}
    for token in library_tokens(expanded):
        path = Path(token)
        if not path.is_absolute(): path = build / path
        if path.is_file(): linked[str(path.resolve())] = sha(path)
    return linked


def audit_source(source, expected, allow_working_tree=False):
    actual = capture(["git", "rev-parse", "HEAD"], cwd=source)
    if actual != expected:
        raise RuntimeError(f"candidate checkout has {actual}, expected {expected}")
    status = capture(["git", "status", "--porcelain", "--untracked-files=no"], cwd=source)
    if status and not allow_working_tree:
        raise RuntimeError("candidate source has tracked modifications; refusing to label it a pinned clean build")
    return status


def producer_link_inputs(build, cache, target):
    # Query the final link edge in the actual Ninja graph. This also handles
    # incremental builds whose linker response files have already been removed.
    name = target.relative_to(build).as_posix()
    graph = capture([cache["CMAKE_MAKE_PROGRAM"], "-C", str(build), "-t", "query", name])
    inputs = graph.partition("  input:")[2].partition("\n  outputs:")[0]
    if not inputs:
        raise RuntimeError(f"Missing producer link rule for {name}")
    libraries = set()
    for line in inputs.splitlines()[1:]:
        path = build / line.lstrip(" |")
        if path.suffix.lower() in {".a", ".lib", ".dylib", ".so"} and path.is_file():
            libraries.add(path.resolve())
    return libraries


def producer_evidence(build, cache, probe):
    artifacts = tuple(Path(line).resolve() for line in
                      (build / "orca-native-targets.txt").read_text(encoding="utf-8").splitlines())
    if len(artifacts) != 3 or artifacts[0] != probe.resolve():
        raise RuntimeError("Producer target manifest does not match the current probe")
    _, core, library = artifacts
    if core.name not in ("liblibslicer_core.a", "libslicer_core.lib") or not core.is_relative_to(build) or not core.is_file():
        raise RuntimeError("Producer target manifest does not name an existing in-tree libslicer core archive")
    if core.stat().st_mtime_ns > probe.stat().st_mtime_ns:
        raise RuntimeError("candidate probe predates its core archive; relink required")
    if not library.is_relative_to(build) or not library.is_file() or library.stat().st_mtime_ns < core.stat().st_mtime_ns:
        raise RuntimeError("Producer shared library is missing or predates its core archive")
    probe_inputs = producer_link_inputs(build, cache, probe.resolve())
    library_inputs = producer_link_inputs(build, cache, library)
    if core.resolve() not in probe_inputs or core.resolve() not in library_inputs:
        raise RuntimeError("Probe and shared library must link the same producer core archive")
    runtime_dir = cache.get("GPLATFORM_LIBSLICER_RUNTIME_DIR") or Path(cache["CMAKE_INSTALL_PREFIX"]) / "bin"
    return core, {str(path): sha(path) for path in sorted(probe_inputs)}, {
        "producerLibrary": str(library),
        "producerLibrarySha256": sha(library),
        "producerRuntimeDirectory": str(runtime_dir),
    }


def write_provenance(args, source, build, adapter, logs, mode, repository, *, check_logs=None, ctest_results=None):
    status = audit_source(source, args.source_commit, args.allow_working_tree)
    source_patch = capture(['git', 'diff', 'HEAD', '--binary'], cwd=source)
    patch_sha = hashlib.sha256(source_patch.encode('utf-8')).hexdigest()
    if patch_sha != args.expected_source_patch_sha256:
        raise RuntimeError('candidate source changed during the build')
    cache = cache_values(build / "CMakeCache.txt")
    check_source = adapter.parent / (CHECK + '.cpp')
    if sha(check_source) != sha(repository / 'tests/orca' / check_source.name):
        raise RuntimeError('existing support boundary source does not match repository source')
    check_logs = check_logs or build.parent / 'logs'
    support_check = validate_check_receipt(args, source, build, check_source, check_logs, ctest_results=ctest_results)
    micro_check = validate_micro_receipt(args, build, adapter, check_logs, ctest_results=ctest_results)
    if mode == 'libslicer-producer':
        built_source = Path(cache.get('GPLATFORM_LIBSLICER_SOURCE_DIR', cache['CMAKE_HOME_DIRECTORY'])).resolve()
    else:
        built_source = Path(cache['ORCA_CANDIDATE_SOURCE']).resolve()
    if built_source != source:
        raise RuntimeError(f"build uses another source directory: {built_source}")
    probe = build / (TARGET + (".exe" if os.name == "nt" else ""))
    if not probe.is_file() or any(path.stat().st_mtime_ns > probe.stat().st_mtime_ns
                                for path in (adapter, adapter.parent / "OrcaNativeScene.hpp")):
        raise RuntimeError("candidate probe is missing or predates its adapter/header; rebuild required")
    compiler = cache["CMAKE_CXX_COMPILER"]
    producer = {}
    if mode == 'libslicer-producer':
        core, linked, producer = producer_evidence(build, cache, probe)
    else:
        libraries = list(build.rglob("liblibslicer_core.a")) + list(build.rglob("libslicer_core.lib"))
        if len(libraries) != 1:
            raise RuntimeError(f"expected one candidate core archive, found {libraries}")
        core = libraries[0]
        if core.stat().st_mtime_ns > probe.stat().st_mtime_ns:
            raise RuntimeError('candidate probe predates its core archive; relink required')
        commands = capture(["ninja", "-C", str(build), "-t", "commands", TARGET])
        linked = linked_libraries(build, commands)
    keys = ("CMAKE_BUILD_TYPE", "CMAKE_OSX_ARCHITECTURES", "CMAKE_OSX_DEPLOYMENT_TARGET", "CMAKE_OSX_SYSROOT", "CMAKE_CXX_FLAGS", "CMAKE_CXX_FLAGS_RELEASE", "CMAKE_FETCH_CACHE", "SLIC3R_PCH", "SLIC3R_STATIC", "LIBSLICER_BUILD_TESTS")
    manifest = {
        "formatVersion": 1, "sourceCommit": args.source_commit,
        "sourceRepository": capture(["git", "remote", "get-url", "origin"], cwd=source),
        "sourceDirectory": str(source), "sourceTreeUnmodified": not bool(status),
        "workingTreeBuild": bool(status), "sourcePatch": source_patch, "sourcePatchSha256": patch_sha,
        "trackedSourceStatus": status,
        "protectedSourceTreesDiff": capture(["git", "diff", "HEAD", "--", "src", "include", "deps", "deps_src", "cmake", "version.inc", "CMakeLists.txt"], cwd=source),
        "buildMode": mode, "buildDirectory": str(build), **producer,
        "probe": str(probe), "probeSha256": sha(probe),
        "candidateStaticLibrary": str(core),
        "candidateStaticLibrarySha256": linked.get(str(core.resolve())) or sha(core),
        "adapterSource": str(adapter), "adapterSourceSha256": sha(adapter),
        "adapterHeaderSha256": {name: sha(adapter.parent / name) for name in ["OrcaNativeScene.hpp"]},
        "buildScriptSha256": sha(Path(__file__)),
        "resourceDirectory": str(source / "resources"),
        "executionContract": {"tbbMaxAllowedParallelism": 1},
        "executionImplementation": "main holds tbb::global_control(1) and executes the whole native request in tbb::task_arena(1)",
        "compiler": compiler_details(build, compiler),
        "platform": {"system": platform.system(), "machine": platform.machine()},
        "cmakeVersion": capture(["cmake", "--version"]).splitlines()[0],
        "cmakeCacheSha256": sha(build / "CMakeCache.txt"),
        "cmakeBuildOptions": {key: cache.get(key) for key in keys},
        "dependencyCacheValues": {key: value for key, value in cache.items() if (re.search(r"_VERSION$|_DIR$|_LIBRARY$", key) and not key.startswith("CMAKE_") and "NOTFOUND" not in value)},
        "linkedStaticAndDynamicLibrarySha256": linked,
        "nativeChecks": {CHECK: support_check, MICRO_CHECK: micro_check},
        "logs": [str(path) for path in logs],
    }
    output = args.work_dir / "provenance.json"
    output.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"probe": str(probe), "library": str(probe), "resourceDirectory": str(source / "resources"), "source": args.source_commit, "provenance": str(output)}, indent=2), flush=True)


def main(argv=None):
    repository = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--source-dir", type=Path, default=repository / "ThirdParty/OrcaSlicer")
    parser.add_argument("--source-commit", default=CANDIDATE_COMMIT)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--fetch-cache", type=Path, default=Path(os.environ.get("CMAKE_FETCH_CACHE", str(Path.home() / ".cmake_fetch_cache"))))
    existing = parser.add_mutually_exclusive_group()
    existing.add_argument("--existing-build-dir", type=Path, help="audit a previously built standalone candidate probe")
    existing.add_argument("--producer-build-dir", type=Path, help="check the probes built by the official libslicer producer")
    parser.add_argument("--ctest-results-dir", type=Path, help="consume the producer's host CTest inventory, log and JUnit")
    parser.add_argument("--command-timeout", type=int, default=3600)
    parser.add_argument("--cmake-arg", action="append", default=[], help="additional standard CMake cache argument")
    parser.add_argument('--allow-working-tree', action='store_true',
                        help='build uncommitted fixes and record their patch/hash; never label them a clean pinned build')
    args = parser.parse_args(argv)
    if args.jobs < 1 or args.command_timeout < 1 or not re.fullmatch(r"[0-9a-f]{40}", args.source_commit):
        parser.error("jobs and timeout must be positive; source-commit must be a full lowercase Git SHA")
    if args.ctest_results_dir is not None and args.producer_build_dir is None:
        parser.error("--ctest-results-dir requires --producer-build-dir")
    args.work_dir = args.work_dir.resolve()
    args.work_dir.mkdir(parents=True, exist_ok=True)
    source = args.source_dir.resolve()
    adapter = repository / "tests/orca/OrcaCandidateGCodeProbe.cpp"
    try:
        audit_source(source, args.source_commit, args.allow_working_tree)
        args.expected_source_patch_sha256 = hashlib.sha256(capture(['git', 'diff', 'HEAD', '--binary'], cwd=source).encode('utf-8')).hexdigest()
        if args.producer_build_dir:
            if args.allow_working_tree:
                raise RuntimeError("Producer audit requires a clean pinned Orca checkout")
            build = args.producer_build_dir.resolve()
            cache = cache_values(build / "CMakeCache.txt")
            cmake_source = Path(cache["CMAKE_HOME_DIRECTORY"]).resolve()
            if "GPLATFORM_LIBSLICER_SOURCE_DIR" in cache:
                app_sources = (cmake_source, (cmake_source / "App").resolve())
                correct_source = (repository in app_sources and
                    Path(cache["GPLATFORM_LIBSLICER_SOURCE_DIR"]).resolve() == source and
                    cache.get("GPLATFORM_BUILD_ORCA_NATIVE_PROBES") == "ON")
            else:
                correct_source = cmake_source == source
            if not correct_source or Path(cache.get("LIBSLICER_NATIVE_REGRESSION_CMAKE", "")).resolve() != (
                    adapter.with_name("OrcaNativeRegressionTargets.cmake")):
                raise RuntimeError("Producer build does not belong to this source and regression adapter")
            logs = args.work_dir / "logs"
            logs.mkdir(exist_ok=True)
            results = args.ctest_results_dir.resolve() if args.ctest_results_dir else None
            if results is None:
                run_support_check(args, source, build, adapter.with_name(CHECK + ".cpp"), logs)
                run_micro_check(args, build, adapter, logs)
                check_output = [logs / "support-overlap.log", logs / "micro-fill.log"]
            else:
                record_host_ctest_checks(args, source, build, adapter, logs, results)
                check_output = [results / "ctest.log"]
            write_provenance(args, source, build, adapter, check_output, "libslicer-producer",
                             repository, check_logs=logs, ctest_results=results)
            return 0
        if args.existing_build_dir:
            if args.allow_working_tree:
                raise RuntimeError('working-tree provenance requires an actual build, not read-only existing-build audit')
            build = args.existing_build_dir.resolve()
            built_adapter = build.parent / "wrapper" / adapter.name
            if not built_adapter.is_file() or sha(built_adapter) != sha(adapter):
                raise RuntimeError("existing build wrapper adapter does not match repository adapter")
            for header in ["OrcaNativeScene.hpp"]:
                if not (built_adapter.parent / header).is_file() or sha(built_adapter.parent / header) != sha(adapter.parent / header):
                    raise RuntimeError("existing build wrapper header does not match repository header: " + header)
            write_provenance(args, source, build, built_adapter, [], "inspected-existing-external-wrapper", repository)
            return 0
        wrapper = args.work_dir / "wrapper"
        wrapper.mkdir(exist_ok=True)
        copied = wrapper / adapter.name
        if not copied.is_file() or copied.read_bytes() != adapter.read_bytes():
            copied.write_bytes(adapter.read_bytes())
        for header in ["OrcaNativeScene.hpp"]:
            destination = wrapper / header
            original = adapter.parent / header
            if not destination.is_file() or destination.read_bytes() != original.read_bytes():
                destination.write_bytes(original.read_bytes())
        check_source = wrapper / (CHECK + '.cpp')
        original_check = adapter.parent / check_source.name
        if not check_source.is_file() or check_source.read_bytes() != original_check.read_bytes():
            check_source.write_bytes(original_check.read_bytes())
        (wrapper / "CMakeLists.txt").write_text('''cmake_minimum_required(VERSION 3.27)
project(OrcaCandidateRegression LANGUAGES C CXX)
# Apply the library's own localized MSVC dependency probe in the wrapper's
# top-level directory. Its nested add_subdirectory intentionally skips this.
if(MSVC)
  include("${ORCA_CANDIDATE_SOURCE}/cmake/MSVCNinjaDependencies.cmake")
endif()
set(LIBSLICER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${ORCA_CANDIDATE_SOURCE}" candidate)
enable_testing()
set(ORCA_CANDIDATE_ADAPTER_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(ORCA_CANDIDATE_COMMIT "''' + args.source_commit + '''")
include("''' + adapter.with_name("OrcaNativeRegressionTargets.cmake").as_posix() + '''")
''', encoding="utf-8")
        build = args.work_dir / "build"
        logs = args.work_dir / "logs"
        logs.mkdir(exist_ok=True)
        command = ["cmake", "-S", str(wrapper), "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DLIBSLICER_BUILD_TESTS=OFF", "-DBUILD_TESTING=OFF", "-DORCA_CANDIDATE_SOURCE=" + str(source), "-DCMAKE_FETCH_CACHE=" + str(args.fetch_cache.resolve())]
        if platform.system() == "Darwin":
            command += ["-DCMAKE_OSX_ARCHITECTURES=" + ("arm64" if platform.machine() == "arm64" else "x86_64"), "-DCMAKE_OSX_DEPLOYMENT_TARGET=11.3", "-DCMAKE_IGNORE_PREFIX_PATH=/opt/local;/usr/local;/opt/homebrew"]
        command += args.cmake_arg
        run(command, logs / "configure.log", args.command_timeout)
        run(["cmake", "--build", str(build), "--target", TARGET, CHECK, "--parallel", str(args.jobs), "--", "-d", "keeprsp"], logs / "build.log", args.command_timeout)
        run_support_check(args, source, build, check_source, logs)
        run_micro_check(args, build, copied, logs)
        write_provenance(args, source, build, copied, [logs / "configure.log", logs / "build.log"], "external-cmake-wrapper", repository)
        return 0
    except (RuntimeError, OSError, subprocess.SubprocessError, KeyError, ValueError, ET.ParseError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
