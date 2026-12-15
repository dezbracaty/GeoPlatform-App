#!/usr/bin/env python3
"""Read a published Orca baseline and audit actual extrusion feature coverage.

This does not slice, approve changed output, or modify baseline artifacts.
"""
import argparse
from collections import Counter, defaultdict
import gzip
import hashlib
import json
import math
from pathlib import Path
import re
import sys

TOKEN = re.compile(r"([A-Z])([-+]?(?:\d+(?:\.\d*)?|\.\d+))")
MODEL_ROLES = {
    "Inner wall", "Outer wall", "Overhang wall", "Sparse infill",
    "Internal solid infill", "Top surface", "Bottom surface", "Ironing",
    "Bridge", "Internal Bridge", "Gap infill",
}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def json_bytes(value):
    return (json.dumps(value, ensure_ascii=False, sort_keys=True, indent=2) + "\n").encode()


def parse_gcode(text):
    """Count printing moves; exclude retraction, unretraction and travel."""
    pos = dict(X=0.0, Y=0.0, Z=0.0, E=0.0)
    absolute_xyz, absolute_e = True, True
    role, width, layer = "Undefined", None, -1
    markers = 0
    segments, length, extrusion = Counter(), Counter(), Counter()
    role_z, role_widths = defaultdict(set), defaultdict(set)
    heights, layers = Counter(), defaultdict(Counter)
    traces = defaultdict(hashlib.sha256)
    for line in text.splitlines():
        comment = line.partition(";")[2].strip()
        if comment in {"LAYER_CHANGE", "CHANGE_LAYER"}:
            markers += 1
            layer += 1
        if comment.startswith(("TYPE:", "FEATURE:")):
            role = comment.partition(":")[2].strip()
        if comment.startswith(("WIDTH:", "LINE_WIDTH:")):
            width = float(comment.partition(":")[2].strip())
        if comment.startswith(("HEIGHT:", "LAYER_HEIGHT:")):
            heights[float(comment.partition(":")[2].strip())] += 1
        tokens = TOKEN.findall(line.partition(";")[0].strip())
        if not tokens:
            continue
        command = tokens[0][0] + tokens[0][1]
        args = {key: float(value) for key, value in tokens[1:]}
        if command == "M82":
            absolute_e = True
        elif command == "M83":
            absolute_e = False
        elif command == "G90":
            absolute_xyz = True
        elif command == "G91":
            absolute_xyz = False
        elif command == "G92":
            pos.update({key: value for key, value in args.items() if key in pos})
        elif command in {"G0", "G1"}:
            following = dict(pos)
            for key in ("X", "Y", "Z"):
                if key in args:
                    following[key] = args[key] if absolute_xyz else pos[key] + args[key]
            if "E" in args:
                following["E"] = args["E"] if absolute_e else pos["E"] + args["E"]
            delta_e = following["E"] - pos["E"]
            distance = math.dist([pos["X"], pos["Y"]], [following["X"], following["Y"]])
            if delta_e > 1e-9 and distance > 1e-9:
                segments[role] += 1
                length[role] += distance
                extrusion[role] += delta_e
                role_z[role].add(round(following["Z"], 5))
                layers[layer][role] += 1
                if width is not None:
                    role_widths[role].add(round(width, 6))
                # Include actual endpoints, width and extrusion, not header/config comments.
                traces[role].update(json_bytes([pos["X"], pos["Y"], pos["Z"], following["X"], following["Y"], following["Z"], round(delta_e, 8), width]))
            pos = following
        elif command in {"G2", "G3"}:
            raise ValueError("arc moves require an arc-aware audit; this suite must disable arc fitting")
    model_z = sorted(set().union(*(role_z[name] for name in MODEL_ROLES)))
    support_z = sorted(set().union(*(values for name, values in role_z.items() if name.startswith("Support"))))
    widths = {
        name: {"count": len(values), "min": min(values), "max": max(values), "sample": sorted(values)[:12]}
        for name, values in sorted(role_widths.items()) if values
    }
    return {
        "layerMarkers": markers,
        "positiveExtrusionSegments": sum(segments.values()),
        "modelExtrusionSegments": sum(segments[name] for name in MODEL_ROLES),
        "roleSegments": dict(sorted(segments.items())),
        "roleLengthMm": {name: round(value, 6) for name, value in sorted(length.items())},
        "roleExtrusionMm": {name: round(value, 6) for name, value in sorted(extrusion.items())},
        "roleMotionSha256": {name: value.hexdigest() for name, value in sorted(traces.items())},
        "modelExtrusionZCount": len(model_z),
        "modelExtrusionZRangeMm": [model_z[0], model_z[-1]] if model_z else None,
        "modelExtrusionZStepValuesMm": sorted({round(b - a, 5) for a, b in zip(model_z, model_z[1:])}),
        "supportExtrusionZRangeMm": [support_z[0], support_z[-1]] if support_z else None,
        "lineWidthsMm": widths,
        "heightMarkerValuesMm": {str(key): value for key, value in sorted(heights.items())},
        "supportOnlyInitialLayers": sum(
            1 for index, values in layers.items()
            if model_z and any(name.startswith("Support") for name in values)
            and not sum(values[name] for name in MODEL_ROLES)
            and not any(sum(layers[prior][name] for name in MODEL_ROLES) for prior in layers if prior < index)
        ),
    }


def audit(cases_path, baseline_dir):
    catalog = json.loads(cases_path.read_text())
    manifest = json.loads((baseline_dir / "manifest.json").read_text())
    models = {model["id"]: model for model in catalog["models"]}
    execution_source = "manifest.executionContract"
    published_execution = manifest.get("executionContract")
    actual_native_execution = manifest.get("provenance", {}).get("sourceMetadata", {}).get("executionContract")
    if published_execution is None:
        execution_source = "manifest.provenance.sourceMetadata.executionContract"
        published_execution = actual_native_execution
    requested_execution = catalog.get("executionContract")
    failures, entries = [], []
    suite_checks = {
        "baselinePublishedStable": manifest.get("status") == "stable",
        "acceptedLibrarySource": manifest.get("provenance", {}).get("sourceCommit") == catalog["source"].get("baselineSourceCommit", catalog["source"]["initialSourceCommit"]),
        "catalogMatchesPublishedBaseline": manifest.get("casesFileSha256") == digest(cases_path.read_bytes()),
        "sameCaseIds": set(manifest.get("cases", {})) == {case["id"] for case in catalog["cases"]},
        "publishedExecutionContractMatchesCatalog": (
            published_execution is None if requested_execution is None else
            isinstance(published_execution, dict) and all(published_execution.get(key) == value for key, value in requested_execution.items())
        ),
        "sourceMetadataProvesNativeExecutionContract": (
            actual_native_execution is None if requested_execution is None else
            isinstance(actual_native_execution, dict)
            and all(actual_native_execution.get(key) == value for key, value in requested_execution.items())
            and (actual_native_execution.get("tbbTaskArenaConcurrency") == requested_execution.get("tbbMaxAllowedParallelism")
                 or manifest.get('provenance', {}).get('sourceMetadata', {}).get('executionImplementation') ==
                    'main holds tbb::global_control(1) and executes the whole native request in tbb::task_arena(1)')
        ),
    }
    for name, passed in suite_checks.items():
        if not passed:
            failures.append({"scope": "suite", "check": name})
    for case in catalog["cases"]:
        case_id = case["id"]
        directory = baseline_dir / case_id
        known = manifest.get("cases", {}).get(case_id, {})
        try:
            identity = json.loads((directory / "input.json").read_text())
            config = json.loads((directory / "effective-config.json").read_text())
            original = gzip.decompress((directory / "raw.gcode.gz").read_bytes())
            normalized = gzip.decompress((directory / "normalized.gcode.gz").read_bytes())
            observed = parse_gcode(original.decode())
            requested = catalog["defaults"]["config"] | case["overrides"]
            mismatches = {name: {"expected": value, "actual": config.get(name)} for name, value in requested.items() if config.get(name) != value}
            checks = {
                "inputHashMatchesManifest": digest(json_bytes(identity)) == known.get("inputSha256"),
                "inputModelMatchesCatalog": len(identity["objects"]) == 1 and identity["objects"][0].get("model") == case["model"] and identity["objects"][0].get("modelSha256") == models[case["model"]]["sha256"],
                "inputParametersMatchCatalog": identity.get("overrides") == requested,
                "rawHashMatchesManifest": digest(original) == known.get("rawSha256"),
                "normalizedHashMatchesManifest": digest(normalized) == known.get("normalizedSha256"),
                "effectiveConfigHashMatchesManifest": digest(json_bytes(config)) == known.get("effectiveConfigSha256"),
                "requestedConfigApplied": not mismatches,
                "nonemptyGcode": bool(original.strip()),
                "modelExtrusionPresent": observed["modelExtrusionSegments"] > 0,
                "layersPresent": observed["layerMarkers"] > 0,
                "arcFittingDisabled": config.get("enable_arc_fitting") == "0",
                "layerSpacingMatchesConfig": bool(observed["modelExtrusionZStepValuesMm"]) and all(abs(value - float(config["layer_height"])) < 1e-5 for value in observed["modelExtrusionZStepValuesMm"]),
            }
            if config.get("disable_m73") == "1":
                checks["disabledM73CommandsAbsent"] = not re.search(rb"(?m)^M73(?:\s|$)", original)
            if config.get("gcode_label_objects") == "0":
                checks["disabledObjectPrintingLabelsAbsent"] = not re.search(rb"(?m)^; (?:printing|stop printing) object\b", original)
            if config.get("thumbnails") == "":
                checks["disabledThumbnailsAbsent"] = not re.search(rb"(?im)^;\s*thumbnail(?:_[a-z0-9]+)?\s+begin\b", original)
            if "executionContract" in catalog:
                checks["inputExecutionContractMatchesCatalog"] = identity.get("executionContract") == catalog["executionContract"]
            if "sparse_infill_pattern" in case["overrides"] or "sparse_infill_density" in case["overrides"]:
                density = float(config["sparse_infill_density"].rstrip("%"))
                fill_role = "Internal solid infill" if density == 100 else "Sparse infill"
                if density > 0:
                    checks["requestedInfillVariantExtrusionPresent"] = observed["roleSegments"].get(fill_role, 0) > 0
            features = []
            if config["enable_support"] == "1":
                checks["supportExtrusionPresent"] = any(value > 0 for name, value in observed["roleSegments"].items() if name.startswith("Support"))
                support_range, model_range = observed["supportExtrusionZRangeMm"], observed["modelExtrusionZRangeMm"]
                raft_only = config["raft_layers"] != "0" and support_range and model_range and support_range[1] < model_range[0] - 1e-6
                observed["supportEvidence"] = "raft_only" if raft_only else "support_alongside_model_layers"
                if not raft_only:
                    features.append("tree_support" if config["support_type"].startswith("tree") else "normal_support")
            for enabled, feature, role in [
                (config["brim_type"] != "no_brim", "brim", "Brim"),
                (config["skirt_loops"] != "0", "skirt", "Skirt"),
                (config.get("ironing_type", "no ironing") != "no ironing", "ironing", "Ironing"),
            ]:
                if enabled:
                    features.append(feature)
                    checks[feature + "ExtrusionPresent"] = observed["roleSegments"].get(role, 0) > 0
            if config["raft_layers"] != "0":
                features.append("raft")
                support_range, model_range = observed["supportExtrusionZRangeMm"], observed["modelExtrusionZRangeMm"]
                checks["supportBeforeModelPresent"] = bool(support_range and model_range and support_range[0] < model_range[0] - 1e-6)
                checks["supportOnlyInitialLayerPresent"] = observed["supportOnlyInitialLayers"] > 0
            entries.append({"id": case_id, "model": case["model"], "effectiveConfigKeyCount": len(config), "requestedConfig": requested, "configMismatches": mismatches, "checks": checks, "intendedSpecialFeatures": features, "gcode": observed})
            failures.extend({"case": case_id, "check": name} for name, passed in checks.items() if not passed)
        except (OSError, ValueError, KeyError, TypeError, EOFError) as error:
            failures.append({"case": case_id, "error": str(error)})
    coverage = Counter(feature for entry in entries if all(entry["checks"].values()) for feature in entry["intendedSpecialFeatures"])
    pattern_cases = defaultdict(list)
    for entry in entries:
        config, observed = entry["requestedConfig"], entry["gcode"]
        if observed["roleSegments"].get("Sparse infill", 0) > 0:
            pattern_cases[config["sparse_infill_pattern"]].append(entry["id"])
    variable_wall_cases = [entry["id"] for entry in entries if entry["requestedConfig"]["wall_generator"] == "arachne" and any(entry["gcode"]["lineWidthsMm"].get(name, {}).get("count", 0) > 1 for name in ("Outer wall", "Inner wall"))]
    return {
        "formatVersion": 1, "suiteId": catalog["suiteId"],
        "initialSourceCommit": catalog["source"]["initialSourceCommit"],
        "catalogSha256": digest(cases_path.read_bytes()),
        "baselineManifestSha256": digest((baseline_dir / "manifest.json").read_bytes()),
        "baselineExecutionProvenance": manifest.get("provenance"),
        "baselineStabilityRuns": manifest.get("stabilityRuns"),
        "requestedExecutionContract": catalog.get("executionContract"),
        "publishedExecutionContract": published_execution,
        "publishedExecutionContractSource": execution_source,
        "actualNativeExecutionContract": actual_native_execution,
        "executionEvidenceSources": {
            "frozenInput": "per-case input.json executionContract, bound by the manifest inputSha256",
            "actualNativeHarness": "manifest.provenance.sourceMetadata.executionContract records held TBB global control and task arena concurrency",
            "optionalTopLevel": "manifest.executionContract is additionally checked when present; it does not replace actual-native provenance",
        },
        "status": "passed" if not failures else "failed", "suiteChecks": suite_checks,
        "method": {
            "motionEvidence": "Parse G0/G1 XY movement with positive extrusion, respecting M82/M83, G90/G91 and G92. Attribute printing moves to TYPE/FEATURE comments; exclude extrusion-only unretraction.",
            "featureEvidence": "Special features require real positive extrusion in corresponding roles. Raft requires frozen raft configuration and support-only layers before model extrusion. Hashes bind this audit to published artifacts.",
            "stabilityScope": {
                "excludedInputFeatures": {"gcode_label_objects": "0", "disable_m73": "1", "thumbnails": ""},
                "reason": "Earlier repeated slicing of the two quad-face mesh cases showed changing object-label IDs and differing M73 progress command insertion positions. These optional features and image thumbnails are explicitly disabled as slicing inputs; the comparison does not filter their output. Feature comments remain enabled.",
                "priorEvidence": "build-Release-mac/Testing/OrcaRegression/supervisor-full-stability",
                "parallelPathInstability": "Even after labels and M73 were disabled, the quad-face gyroid case showed toolpath ordering differences under parallel execution. The baseline therefore fixes TBB maximum parallelism to one and executes slicing inside a one-thread task arena.",
                "singleThreadStabilityEvidence": "build-Release-mac/Testing/OrcaRegression/20261024_initial_singlethread_arena_quads5/report.json",
            },
            "limitations": [
                "Configuration and extrusion-role evidence does not establish algorithm branch coverage or absolute geometric correctness.",
                "G-code does not encode a unique tree-topology tag; tree coverage combines frozen support_type with real support extrusion.",
                "The 2 mm slab and approximately 1.047 mm hollow-square wall do not prove sub-nozzle thin-wall processing. detect_thin_wall currently has configuration coverage only.",
                "Observed sparse infill plus frozen pattern settings does not independently prove mathematical infill topology. At 100 percent density infill is emitted as internal solid infill.",
                "The stand's normal-support-plus-raft case produces raft layers only at its chosen 45-degree threshold; it counts toward raft coverage, not normal overhang-support coverage.",
                "Seam position and thin-wall flags are confirmed in effective configuration; this audit does not isolate their causal effects from other changed parameters.",
                "This is the initial 48-case selection, not exhaustive coverage of Orca slicing modes or all printer/material configurations.",
                "Object cancellation labels and firmware progress reporting through M73 are explicitly outside this baseline's scope; their earlier nondeterministic output is retained as a separate finding.",
                "Image thumbnails are disabled as input and are outside this suite's acceptance scope.",
                "This baseline validates a fixed single-thread execution contract; it does not validate parallel scheduling or declare the current public SDK single-threaded.",
            ],
        },
        "summary": {
            "models": len(catalog["models"]), "cases": len(entries),
            "allRequestedConfigKeysApplied": len(entries) == len(catalog["cases"]) and all(not entry["configMismatches"] for entry in entries),
            "allCasesHaveModelExtrusion": len(entries) == len(catalog["cases"]) and all(entry["gcode"]["modelExtrusionSegments"] > 0 for entry in entries),
            "featureCoveragePassingCases": dict(sorted(coverage.items())),
            "sparseInfillPatternsWithRealExtrusion": dict(sorted(pattern_cases.items())),
            "arachneCasesWithObservedVariableWallWidths": variable_wall_cases,
            "failedChecks": failures,
        },
        "cases": entries,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases", type=Path, required=True)
    parser.add_argument("--baseline-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    output = args.output.resolve()
    baseline = args.baseline_dir.resolve()
    if output == args.cases.resolve() or output == baseline or baseline in output.parents:
        print("coverage audit output must not overwrite the input catalog or any baseline artifact", file=sys.stderr)
        return 1
    try:
        report = audit(args.cases, args.baseline_dir)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(json_bytes(report))
    except (OSError, ValueError, KeyError, TypeError, EOFError) as error:
        print(f"coverage audit failed: {error}", file=sys.stderr)
        return 1
    print(json.dumps(report["summary"], ensure_ascii=False, indent=2))
    return 0 if report["status"] == "passed" else 1


if __name__ == "__main__":
    raise SystemExit(main())
