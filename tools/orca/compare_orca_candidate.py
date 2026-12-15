#!/usr/bin/env python3
"""Compare slicing output against the currently accepted platform baseline.

With an unmodified original probe, compare executable behavior directly against
that original while freezing all original inputs. Otherwise use the frozen
byte/per-case contract. Frozen byte and command differences remain diagnostic.
"""
from __future__ import annotations

import argparse
import collections
import copy
import gzip
import html
import json
import os
from pathlib import Path
import subprocess
import sys
import time

import run_orca_gcode_regression as core
import orca_monotonic_contract


class CandidateError(RuntimeError):
    pass


def probe_environment(metadata):
    """Keep each Windows probe on the OCCT version it actually linked."""
    if os.name != 'nt':
        return None
    config = metadata.get('dependencyCacheValues', {}).get('OpenCASCADE_DIR')
    if not config:
        return None
    prefix = next((parent for parent in Path(config).resolve().parents
                   if parent.name.lower().startswith('install-')), None)
    if prefix is None:
        raise CandidateError('cannot locate the OCCT installation from build provenance')
    runtimes = list(prefix.rglob('TKernel.dll'))
    if len(runtimes) != 1:
        raise CandidateError(f'expected one OCCT runtime in {prefix}, found {len(runtimes)}')
    environment = dict(os.environ)
    environment['PATH'] = str(runtimes[0].parent) + os.pathsep + environment.get('PATH', '')
    return environment


def original_arguments(args, report):
    if not args.original_probe:
        return None
    metadata = core.read_json(args.original_source_metadata)
    if metadata.get('sourceCommit') != args.profile['baselineSourceCommit']:
        raise CandidateError('original probe source differs from the frozen original commit')
    if metadata.get('sourceTreeUnmodified') is not True or metadata.get('protectedSourceTreesUnmodified') is not True:
        raise CandidateError('original reference must be built from unmodified original source')
    if metadata.get('probeSha256') != core.digest(args.original_probe.read_bytes()):
        raise CandidateError('original reference executable does not match build provenance')
    original = copy.copy(args)
    original.probe = args.original_probe
    original.library = args.original_library or original.probe
    original.resource_dir = args.original_resource_dir or Path(metadata['resourceDirectory']).resolve()
    original.probe_env = probe_environment(metadata)
    report['provenance'].update({
        'originalProbePath': str(original.probe), 'originalProbeSha256': core.digest(original.probe.read_bytes()),
        'originalLibraryPath': str(original.library), 'originalLibrarySha256': core.digest(original.library.read_bytes()),
        'originalBuildMetadata': metadata,
        'originalSourceMetadataSha256': core.digest(args.original_source_metadata.read_bytes()),
    })
    report['originalReferenceIsAcceptance'] = True
    return original


def executable_commands(data: bytes) -> bytes:
    """Remove G-code comments, preserving command order and exact numeric text.

    Keep internal whitespace, quoted text, line numbers and checksums. Do not
    parse/reserialize coordinates, reorder parameters, or apply tolerances.
    Unterminated parenthetical comments or quotes make the diagnostic fail.
    """
    commands = []
    for number, line in enumerate(data.splitlines(), 1):
        output = bytearray()
        depth, quoted, escaped = 0, False, False
        for char in line:
            if depth:
                if char == ord('('):
                    depth += 1
                elif char == ord(')'):
                    depth -= 1
                continue
            if quoted:
                output.append(char)
                if escaped:
                    escaped = False
                elif char == ord('\\'):
                    escaped = True
                elif char == ord('"'):
                    quoted = False
                continue
            if char == ord(';'):
                break
            if char == ord('('):
                depth = 1
            elif char == ord(')'):
                raise CandidateError(f"unmatched comment terminator on G-code line {number}")
            else:
                output.append(char)
                if char == ord('"'):
                    quoted = True
        if depth or quoted:
            raise CandidateError(f"unterminated comment or quote on G-code line {number}")
        command = bytes(output).strip(b" \t\r")
        if command:
            commands.append(command)
    return b"\n".join(commands) + (b"\n" if commands else b"")


def nonserialized_extension_keys(extensions, nonserialized):
    if (not isinstance(nonserialized, (list, tuple)) or
            any(not isinstance(name, str) for name in nonserialized) or
            len(set(nonserialized)) != len(nonserialized) or not set(nonserialized) <= set(extensions)):
        raise CandidateError('nonserialized extensions must name unique reviewed extension keys')
    # This opt-in contract covers the existing zero-valued exclusion's
    # absent-on-wire behavior, not arbitrary missing configuration metadata.
    if any(name != 'filament_exclude_from_wipe_tower' or extensions[name] != '0'
           for name in nonserialized):
        raise CandidateError('only the disabled wipe-tower exclusion has a reviewed nonserialized contract')
    return set(nonserialized)


def without_extension_metadata(data, extensions, nonserialized=()):
    """Remove only explicitly reviewed, exact-valued new config footer fields.

    Every command, role/layer comment and other metadata byte stays significant.
    Duplicate keys, wrong values and malformed blocks cannot receive this waiver.
    Explicit nonserialized extensions must remain absent, even at their defaults.
    """
    nonserialized = nonserialized_extension_keys(extensions, nonserialized)
    output, seen = [], set()
    inside = False
    starts = ends = 0
    for line in data.splitlines(keepends=True):
        text = line.rstrip(b'\r\n')
        if text == b'; CONFIG_BLOCK_START':
            starts += 1
            inside = True
        elif text == b'; CONFIG_BLOCK_END':
            ends += 1
            inside = False
        elif inside and text.startswith(b'; ') and b' = ' in text:
            key, value = text[2:].split(b' = ', 1)
            name = key.decode('utf-8')
            if name in extensions:
                if name in nonserialized:
                    raise CandidateError('reviewed nonserialized extension unexpectedly appears: ' + name)
                if name in seen or value != extensions[name].encode('utf-8'):
                    raise CandidateError('duplicate or incorrect reviewed configuration metadata: ' + name)
                seen.add(name)
                continue
        output.append(line)
    if extensions and (starts != 1 or ends != 1 or inside or seen != set(extensions) - nonserialized):
        raise CandidateError('reviewed configuration metadata is missing or its block is malformed')
    return b''.join(output)


def difference(expected, actual, directory, label):
    try:
        core.compare(expected, actual, directory, label)
        return None
    except core.RegressionError as error:
        if error.kind != "gcode-mismatch":
            raise
        return core.read_json(directory / f"{label}.first-difference.json")


def load_gold(directory, case, index):
    known = index.get("cases", {}).get(case["id"])
    if known is None:
        raise CandidateError("missing case in current baseline")
    if known.get("inputSha256") != case["inputSha256"]:
        raise CandidateError("case inputs or execution contract differ from original baseline")
    folder = directory / case["id"]
    core.load_frozen_scene_audit(folder, case, known)
    if core.read_json(folder / "input.json") != case["identity"]:
        raise CandidateError("original input identity file differs from frozen case")
    config = core.strings(core.read_json(folder / "effective-config.json"), "original configuration")
    if core.digest(core.json_bytes(config)) != known.get("effectiveConfigSha256"):
        raise CandidateError("original full configuration checksum mismatch")
    try:
        raw = gzip.decompress((folder / "raw.gcode.gz").read_bytes())
        normalized = gzip.decompress((folder / "normalized.gcode.gz").read_bytes())
    except (OSError, EOFError) as error:
        raise CandidateError(f"cannot restore original G-code: {error}") from error
    if core.digest(raw) != known.get("rawSha256") or core.digest(normalized) != known.get("normalizedSha256"):
        raise CandidateError("original G-code checksum mismatch")
    if core.normalize_gcode(raw)[0] != normalized:
        raise CandidateError("original raw and normalized G-code do not agree")
    return config, raw, normalized


def merge_config(original, defaults, profile):
    extensions = core.strings(profile.get("extensions"), "candidate extensions")
    nonserialized_extension_keys(extensions, profile.get('nonSerializedExtensions', ()))
    original_keys, candidate_keys = set(original), set(defaults)
    if not original_keys <= candidate_keys:
        raise CandidateError(f"candidate removed original keys: {sorted(original_keys - candidate_keys)}")
    if set(extensions) != candidate_keys - original_keys:
        raise CandidateError("explicit extension keys must be exactly the candidate-only keys; original keys cannot be overridden")
    for key, value in extensions.items():
        if defaults[key] != value:
            raise CandidateError(f"frozen extension value differs from candidate defaults: {key}")
    expected_counts = (profile["originalKeyCount"], profile["extensionKeyCount"], profile["candidateKeyCount"])
    if (len(original), len(extensions), len(defaults)) != expected_counts:
        raise CandidateError("configuration key counts differ from reviewed extension profile")
    merged = {**original, **extensions}
    for key, value in core.strings(profile.get("requiredValues", {}), "required feature state").items():
        if merged.get(key) != value:
            raise CandidateError(f"new-feature disable contract is not satisfied: {key}={merged.get(key)!r}, expected {value!r}")
    if any(merged[key] != value for key, value in original.items()):
        raise CandidateError("original configuration changed while adding extensions")
    return merged


def describe(args, report):
    command = ([sys.executable, str(args.probe)] if args.probe.suffix.lower() == ".py" else [str(args.probe)]) + ["--describe", "--output", str(args.output / "candidate-defaults.result.json")]
    with (args.output / "describe.stdout.log").open("wb") as stdout, (args.output / "describe.stderr.log").open("wb") as stderr:
        process = subprocess.run(command, stdout=stdout, stderr=stderr, timeout=args.timeout, check=False)
    result = core.read_json(args.output / "candidate-defaults.result.json")
    if process.returncode or result.get("success") is not True:
        raise CandidateError(f"candidate --describe failed: {result.get('error')}")
    if Path(result.get("loadedLibrary", "")).resolve() != args.library:
        raise CandidateError("candidate --describe loaded an unexpected library artifact")
    source = result.get("sourceCommit", result.get("source", result.get("libraryVersion")))
    if source != args.candidate_source:
        raise CandidateError(f"candidate describe source {source!r} differs from pinned extension profile")
    defaults = core.strings(result.get("effectiveConfig"), "candidate defaults")
    checksum = core.digest(core.json_bytes(defaults))
    if checksum != args.profile["expectedDefaultsSha256"]:
        raise CandidateError("candidate defaults checksum differs from reviewed extension profile")
    if result.get("executionContract") != args.document.get("executionContract"):
        raise CandidateError("candidate describe did not prove the catalog execution contract")
    core.save_json(args.output / "candidate-defaults.json", defaults)
    report["candidateDefaultsSha256"] = checksum
    report["candidateExecutionContract"] = result.get("executionContract")
    return defaults


def render_html(report, directory):
    rows = []
    for entry in report["cases"]:
        case_id = html.escape(entry["id"])
        links = [f'<a href="{case_id}/candidate-merged-config.json">config</a>']
        for name, label in (("strict.diff", "full G-code diff"), ("commands.diff", "frozen executable diff"), ("original-reference.diff", "original behavioral diff"), ("stability-run-2.diff", "stability diff")):
            if (directory / entry["id"] / name).is_file():
                links.append(f'<a href="{case_id}/{name}">{label}</a>')
        if (directory / entry['id'] / 'semantic-checks.json').is_file():
            links.append(f'<a href="{case_id}/semantic-checks.json">business assertions</a>')
        details = []
        for key, label in [('geometryPassed', 'Coverage/spacing'), ('extrusionPassed', 'Extrusion'), ('processParametersPassed', 'Process parameters')]:
            if key in entry.get('semanticSummary', {}):
                count = entry['semanticSummary'][key]
                details.append(f'{label}: {count["passed"]}/{count["passed"] + count["failed"]} passed')
        acceptance = html.escape(entry.get('status', 'failed')) + ('<br>' + '<br>'.join(details) if details else '')
        rows.append(f'<tr><td>{case_id}</td><td>{html.escape(entry.get("acceptanceMode", "bytes"))}</td><td>{acceptance}</td><td>{html.escape(entry["strictStatus"])}</td><td>{html.escape(entry["diagnosticStatus"])}</td><td>{html.escape(entry.get("error", ""))}</td><td>{" · ".join(links)}</td></tr>')
    counts = html.escape(json.dumps(report.get("summary", {}), ensure_ascii=False))
    error = f'<p>{html.escape(report["setupError"])}</p>' if report.get("setupError") else ""
    page = f'''<!doctype html><html lang="en"><meta charset="utf-8"><title>Orca candidate regression</title>
<style>body{{font:15px system-ui;margin:32px;max-width:1500px}}table{{border-collapse:collapse;width:100%}}th,td{{border:1px solid #ccc;padding:8px;text-align:left;vertical-align:top}}th{{background:#eee}}code{{word-break:break-all}}p{{line-height:1.5}}</style>
<h1>Orca candidate regression</h1><p><strong>Acceptance result: {html.escape(report["status"])}</strong></p>
<p>Normal regression compares with the current compiled-platform baseline. Only explicitly reviewed, exact-valued added configuration footer fields may differ. Commands, numeric text, ordering and every other comment remain significant. Full byte and command differences are retained separately.</p>
<p><code>{counts}</code></p>{error}<p><a href="report.json">Full report JSON</a> · <a href="extension-profile.json">Frozen extension profile</a> · <a href="candidate-defaults.json">Candidate defaults</a></p>
<table><thead><tr><th>Case</th><th>Contract</th><th>Acceptance</th><th>Byte diagnostic</th><th>Command diagnostic</th><th>Error</th><th>Evidence</th></tr></thead><tbody>{''.join(rows)}</tbody></table></html>'''
    (directory / "report.html").write_text(page, encoding="utf-8")


def execute(args):
    if args.output.exists():
        raise CandidateError("output directory already exists; refusing to overwrite evidence")
    if args.output == args.baseline_dir or args.baseline_dir in args.output.parents:
        raise CandidateError("output must be outside the immutable baseline directory")
    args.output.mkdir(parents=True)
    report = {"formatVersion": 1, "purpose": "current_platform_GCode_regression", "status": "failed", "cases": [], "strictNormalization": core.NORMALIZATION, "executableDiagnosticIsAcceptance": False}
    started = time.monotonic()
    try:
        args.profile = core.read_json(args.extensions)
        if args.profile.get("formatVersion") != 1:
            raise CandidateError("unsupported extension profile version")
        args.document, cases = core.prepare_cases(args.cases, args.case)
        if not args.document.get("executionContract"):
            raise CandidateError("candidate comparison requires an explicit catalog execution contract")
        if not cases:
            raise CandidateError("no selected cases")
        metadata = core.read_json(args.source_metadata)
        args.baseline_dir = core.resolve_baseline(args.baseline_dir, metadata)
        index = core.read_json(args.baseline_dir / "manifest.json")
        if index.get("formatVersion") != core.FORMAT_VERSION or index.get("normalization") != core.NORMALIZATION or index.get("status") != "stable":
            raise CandidateError("original baseline is not an accepted stable standard")
        if index.get("provenance", {}).get("sourceCommit") != args.profile["baselineSourceCommit"]:
            raise CandidateError("baseline source commit differs from the configuration profile")
        source = args.document.get('source', {})
        if source.get('baselineSourceCommit', source.get('initialSourceCommit')) != args.profile["baselineSourceCommit"]:
            raise CandidateError("catalog and configuration profile disagree about the accepted baseline source")
        if index.get('baselinePlatform') is not None and index['baselinePlatform'] != core.baseline_platform(metadata):
            raise CandidateError('baseline platform differs from the compiled candidate target')
        args.candidate_source = args.profile.get('candidateSourceCommit', metadata.get('sourceCommit'))
        if not isinstance(args.candidate_source, str) or not core.SHA.fullmatch(args.candidate_source):
            raise CandidateError('candidate build provenance has no valid source commit')
        if metadata.get("sourceCommit") != args.candidate_source:
            raise CandidateError("candidate build provenance source differs from pinned profile")
        if metadata.get('probeSha256') is not None and metadata['probeSha256'] != core.digest(args.probe.read_bytes()):
            raise CandidateError('candidate executable does not match build provenance')
        if metadata.get('sourceTreeUnmodified') is False:
            patch_data = metadata.get('sourcePatch', '').encode('utf-8')
            if metadata.get('workingTreeBuild') is not True or not patch_data or core.digest(patch_data) != metadata.get('sourcePatchSha256'):
                raise CandidateError('uncommitted candidate build has no valid patch provenance')
        report["provenance"] = {
            "candidateSourceCommit": args.candidate_source,
            "baselineSourceCommit": args.profile["baselineSourceCommit"],
            "probePath": str(args.probe), "probeSha256": core.digest(args.probe.read_bytes()),
            "libraryPath": str(args.library), "librarySha256": core.digest(args.library.read_bytes()),
            "comparisonScriptSha256": core.digest(Path(__file__).read_bytes()),
            "semanticOracleSha256": core.digest(Path(orca_monotonic_contract.__file__).read_bytes()),
            "strictRunnerSha256": core.digest(Path(core.__file__).read_bytes()),
            "extensionProfileSha256": core.digest(args.extensions.read_bytes()),
            "casesFileSha256": core.digest(args.cases.read_bytes()),
            "baselineManifestSha256": core.digest((args.baseline_dir / "manifest.json").read_bytes()),
            "candidateBuildMetadata": metadata,
            "candidateSourceMetadataSha256": core.digest(args.source_metadata.read_bytes()),
        }
        args.probe_env = probe_environment(metadata)
        original_args = original_arguments(args, report)
        core.save_json(args.output / "extension-profile.json", args.profile)
        defaults = describe(args, report)
        core.save_json(args.output / "report.json", report)
        for case in cases:
            directory = args.output / case["id"]
            directory.mkdir()
            entry = {"id": case["id"], "status": "failed", "acceptanceMode": "bytes", "strictStatus": "failed", "diagnosticStatus": "invalid-baseline", "inputSha256": case["inputSha256"]}
            report["cases"].append(entry)
            try:
                original, raw_gold, normalized_gold = load_gold(args.baseline_dir, case, index)
                contract = args.profile.get('acceptanceContracts', {}).get(case['id'])
                if contract:
                    if contract.get('inputSha256') != case['inputSha256']:
                        raise CandidateError('business contract does not match the frozen case input')
                    if contract.get('mode') != 'monotonic-surface-v1':
                        raise CandidateError('unknown business acceptance contract')
                    for key, expected in contract.get('requiredConfig', {}).items():
                        if original.get(key) != expected:
                            raise CandidateError(f'business contract configuration mismatch: {key}')
                    entry['acceptanceMode'] = contract['mode']
                entry["diagnosticStatus"] = "configuration-error"
                merged = merge_config(original, defaults, args.profile)
                core.save_json(directory / "original-config.json", original)
                core.save_json(directory / "candidate-merged-config.json", merged)
                (directory / "baseline.raw.gcode").write_bytes(raw_gold)
                (directory / "baseline.normalized.gcode").write_bytes(normalized_gold)
                reference_runs = []
                if original_args:
                    for number in range(1, args.repeats + 1):
                        _, reference_raw, reference_normalized, reference_metadata = core.run_probe(
                            original_args, case, directory / f'original-run-{number}', original)
                        reference_runs.append((reference_raw, reference_normalized, executable_commands(reference_raw), reference_metadata))
                    entry['originalStable'] = all(run[1] == reference_runs[0][1] for run in reference_runs)
                    entry['originalFreshProcesses'] = args.repeats
                    entry['originalPlatformCommandsEqual'] = executable_commands(raw_gold) == reference_runs[0][2]
                entry["originalKeysPreserved"] = len(original)
                entry["extensionKeys"] = len(merged) - len(original)
                entry["mergedConfigSha256"] = core.digest(core.json_bytes(merged))
                entry["diagnosticStatus"] = "slicing-failed"
                runs = []
                for number in range(1, args.repeats + 1):
                    _, raw, normalized, run_metadata = core.run_probe(args, case, directory / f"run-{number}", merged)
                    if 'nonSerializedExtensions' in args.profile:
                        # Validate every candidate run before strict-byte, live
                        # reference or semantic acceptance can select a branch.
                        without_extension_metadata(normalized, args.profile['extensions'],
                            args.profile['nonSerializedExtensions'])
                    commands = executable_commands(raw)
                    (directory / f"run-{number}" / "executable.gcode").write_bytes(commands)
                    runs.append((raw, normalized, commands, run_metadata))
                stable = True
                for number, (_, normalized, commands, _) in enumerate(runs[1:], 2):
                    if difference(runs[0][1], normalized, directory, f"stability-run-{number}") is not None:
                        stable = False
                        difference(runs[0][2], commands, directory, f"command-stability-run-{number}")
                if any(core.has_scene_edits(obj) for obj in case["objects"]):
                    scene = core.read_json(directory / "run-1" / "result.json")["sceneAudit"]
                    core.save_json(directory / "scene-audit.json", scene)
                    entry["sceneAuditSha256"] = core.digest((directory / "scene-audit.json").read_bytes())
                    entry["sceneAuditVerified"] = all(run[3].get("sceneAuditValidation", {}).get("verified") is True for run in runs)
                expected_commands = executable_commands(raw_gold)
                (directory / "baseline.executable.gcode").write_bytes(expected_commands)
                strict_diff = difference(normalized_gold, runs[0][1], directory, "strict")
                command_diff = difference(expected_commands, runs[0][2], directory, "commands")
                entry.update({
                    "candidateStable": stable, "freshProcesses": args.repeats,
                    "strictStatus": "passed" if stable and strict_diff is None else "failed",
                    "diagnosticStatus": "unstable" if not stable else "identical" if strict_diff is None else "metadata-only" if command_diff is None else "executable-changed",
                    "strictFirstDifference": strict_diff, "executableFirstDifference": command_diff,
                    "candidateNormalizedSha256": core.digest(runs[0][1]),
                    "candidateExecutableSha256": core.digest(runs[0][2]),
                    "baselineExecutableSha256": core.digest(expected_commands),
                    "candidateSummary": runs[0][3].get("summary"),
                    "baselineSummary": index["cases"][case["id"]].get("summary"),
                    "executionContractVerified": True,
                })
                metadata_accepted = (stable and strict_diff is not None and command_diff is None and
                    bool(args.profile['extensions']) and
                    without_extension_metadata(runs[0][1], args.profile['extensions'],
                        args.profile.get('nonSerializedExtensions', ())) == normalized_gold)
                entry['approvedMetadataDifference'] = metadata_accepted
                if original_args:
                    entry['acceptanceMode'] = 'original-executable-commands'
                    reference_diff = difference(reference_runs[0][2], runs[0][2], directory, 'original-reference')
                    entry['originalReferenceFirstDifference'] = reference_diff
                    entry['status'] = ('passed' if stable and entry['originalStable'] and reference_diff is None
                                       and all(run[2] == reference_runs[0][2] for run in runs) else 'failed')
                    if entry['status'] != 'passed':
                        entry['error'] = ('original reference is unstable' if not entry['originalStable'] else
                                          'candidate is unstable' if not stable else 'candidate commands differ from original reference')
                    entry['originalReferenceSummary'] = reference_runs[0][3].get('summary')
                elif contract:
                    semantic = [orca_monotonic_contract.compare(raw_gold, run[0], contract) for run in runs]
                    core.save_json(directory / 'semantic-checks.json', {'contract': contract, 'runs': semantic})
                    entry['status'] = 'passed' if all(check['passed'] for check in semantic) else 'failed'
                    entry['businessStable'] = entry['status'] == 'passed'
                    entry['semanticErrors'] = list(dict.fromkeys(error for check in semantic for error in check['errors']))
                    entry['semanticSummary'] = {
                        name: {'passed': sum(surface[name] for check in semantic for surface in check['surfaces']),
                               'failed': sum(not surface[name] for check in semantic for surface in check['surfaces'])}
                        for name in ('geometryPassed', 'extrusionPassed', 'processParametersPassed')}
                    if entry['semanticErrors']:
                        entry['error'] = '; '.join(entry['semanticErrors'])
                else:
                    entry['status'] = 'passed' if metadata_accepted else entry['strictStatus']
            except (CandidateError, core.RegressionError, OSError, ValueError, TypeError, KeyError) as error:
                entry["error"] = str(error)
                entry["failureKind"] = getattr(error, "kind", "comparison-error")
            print(f"{entry['id']}: acceptance={entry['status']} contract={entry['acceptanceMode']} bytes={entry['strictStatus']} diagnostic={entry['diagnosticStatus']}", flush=True)
            core.save_json(args.output / "report.json", report)
        report["summary"] = {
            "cases": len(cases),
            "passed": sum(entry['status'] == 'passed' for entry in report['cases']),
            "failed": sum(entry['status'] != 'passed' for entry in report['cases']),
            "strictPassed": sum(entry["strictStatus"] == "passed" for entry in report["cases"]),
            "strictFailed": sum(entry["strictStatus"] != "passed" for entry in report["cases"]),
            "approvedMetadataDifferences": sum(entry.get('approvedMetadataDifference', False) for entry in report['cases']),
            "diagnosticCounts": dict(collections.Counter(entry["diagnosticStatus"] for entry in report["cases"])),
        }
        for artifact, key in ((args.probe, "probeSha256"), (args.library, "librarySha256"), (args.source_metadata, 'candidateSourceMetadataSha256'), (args.extensions, "extensionProfileSha256"), (args.cases, "casesFileSha256"), (args.baseline_dir / "manifest.json", "baselineManifestSha256"), (Path(__file__), "comparisonScriptSha256"), (Path(orca_monotonic_contract.__file__), "semanticOracleSha256")):
            if core.digest(artifact.read_bytes()) != report["provenance"][key]:
                raise CandidateError(f"artifact changed during comparison: {artifact}")
        if original_args:
            for artifact, key in ((original_args.probe, 'originalProbeSha256'), (original_args.library, 'originalLibrarySha256'),
                                  (args.original_source_metadata, 'originalSourceMetadataSha256')):
                if core.digest(artifact.read_bytes()) != report['provenance'][key]:
                    raise CandidateError(f'original reference artifact changed during comparison: {artifact}')
        report["status"] = "passed" if report["summary"]["failed"] == 0 else "failed"
    except (CandidateError, core.RegressionError, OSError, ValueError, TypeError, KeyError, subprocess.SubprocessError) as error:
        report["setupError"] = str(error)
        report["status"] = "failed"
        print(f"ERROR: {error}", file=sys.stderr, flush=True)
    report["elapsedSeconds"] = round(time.monotonic() - started, 3)
    core.save_json(args.output / "report.json", report)
    render_html(report, args.output)
    print(f"Report: {args.output / 'report.html'}", flush=True)
    return 0 if report["status"] == "passed" else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--baseline-dir", type=Path, required=True)
    parser.add_argument("--extensions", type=Path, required=True)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--library", type=Path, help="actual loaded library; defaults to the statically linked probe executable")
    parser.add_argument("--source-metadata", type=Path, required=True)
    parser.add_argument("--original-probe", type=Path, help="unmodified original probe used as a live behavioral reference")
    parser.add_argument("--original-library", type=Path, help="loaded original library, defaults to the original static probe")
    parser.add_argument("--original-source-metadata", type=Path, help="pinned original build provenance")
    parser.add_argument("--original-resource-dir", type=Path, help="original resources, defaults to its build provenance")
    parser.add_argument("--resource-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--case", action="append", default=[])
    parser.add_argument("--repeats", type=int, default=2)
    parser.add_argument("--timeout", type=float, default=600)
    args = parser.parse_args(argv)
    if bool(args.original_probe) != bool(args.original_source_metadata):
        parser.error('--original-probe and --original-source-metadata must be supplied together')
    if not args.original_probe and (args.original_library or args.original_resource_dir):
        parser.error('original library/resources require an original probe')
    if args.repeats < 2 or args.timeout <= 0:
        parser.error("at least two fresh processes and a positive timeout are required")
    args.library = args.library or args.probe
    for name in ("cases", "baseline_dir", "extensions", "probe", "library", "source_metadata", "resource_dir", "output"):
        setattr(args, name, getattr(args, name).resolve())
    for name in ('original_probe', 'original_library', 'original_source_metadata', 'original_resource_dir'):
        value = getattr(args, name)
        if value is not None:
            setattr(args, name, value.resolve())
    if not args.probe.is_file() or not args.library.is_file():
        parser.error("candidate probe and library artifacts must exist")
    if args.probe.suffix.lower() != ".py" and not os.access(args.probe, os.X_OK):
        parser.error("native candidate probe must be executable")
    try:
        return execute(args)
    except (CandidateError, OSError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
