#!/usr/bin/env python3
"""Failure controls for the candidate comparator; these do not test slicing."""
import gzip
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parents[2] / "tools" / "orca"
sys.path.insert(0, str(SCRIPTS))
import compare_orca_candidate as candidate
import run_orca_gcode_regression as core
import build_orca_candidate_probe as build_candidate
import build_orca_original_probe as build_original


class CandidateComparisonCheck(unittest.TestCase):
    def test_original_import_chain_is_available_from_app_tools(self):
        evidence = json.loads((SCRIPTS / "first_orca_import.json").read_text(encoding="utf-8"))
        self.assertEqual(build_original.first_root_gitlink(evidence),
                         "160000 commit efeffd6ac14e288ff9514637745c65389aff9844\tThirdParty/OrcaSlicer")
        for key, message in (("commit", "commit hash"), ("rootTree", "root tree hash"),
                             ("thirdPartyTree", "ThirdParty tree hash")):
            with self.subTest(object=key), self.assertRaisesRegex(RuntimeError, message):
                build_original.first_root_gitlink({**evidence, key: "YmFkIG9iamVjdA=="})

    def test_producer_probe_and_shared_library_must_link_the_same_core(self):
        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary).resolve()
            probe, core_path, dll = (build / name for name in ('probe.exe', 'libslicer_core.lib', 'libslicer.dll'))
            old_archive = build / 'ci-orca-native/build/candidate/libslicer_core.lib'
            old_archive.parent.mkdir(parents=True)
            old_archive.write_bytes(b'unused legacy archive')
            for artifact in (core_path, probe, dll):
                artifact.write_bytes(artifact.name.encode())
            (build / 'orca-native-targets.txt').write_text(
                '\n'.join(str(path) for path in (probe, core_path, dll)), encoding='utf-8')
            cache = {'CMAKE_MAKE_PROGRAM': 'ninja', 'CMAKE_INSTALL_PREFIX': str(build / 'installed')}
            link = "output:\n  input: CXX_LINKER\n    | libslicer_core.lib\n  outputs:\n"
            with patch.object(build_candidate, 'capture', side_effect=[link, link]) as query:
                core_archive, linked, evidence = build_candidate.producer_evidence(build, cache, probe)
            self.assertEqual(core_archive, core_path)
            self.assertEqual(linked, {str(core_path): build_candidate.sha(core_path)})
            self.assertEqual(evidence['producerLibrarySha256'], build_candidate.sha(dll))
            self.assertEqual([call.args[0][-1] for call in query.call_args_list], [probe.name, dll.name])
            with patch.object(build_candidate, 'capture',
                              side_effect=[link, link.replace(core_path.name, old_archive.relative_to(build).as_posix())]):
                with self.assertRaisesRegex(RuntimeError, 'same producer core archive'):
                    build_candidate.producer_evidence(build, cache, probe)

    def test_explicit_nonserialized_extension_requires_absence_and_preserves_other_bytes(self):
        original = b'G1 X1 E2\n; CONFIG_BLOCK_START\n; old = 1\n; CONFIG_BLOCK_END\n'
        actual = original.replace(b'; CONFIG_BLOCK_END', b'; added = auto\n; CONFIG_BLOCK_END')
        disabled = 'filament_exclude_from_wipe_tower'
        extensions = {'added': 'auto', disabled: '0'}
        self.assertEqual(candidate.without_extension_metadata(actual, extensions, [disabled]), original)
        # Default behavior still requires every reviewed extension on the wire.
        with self.assertRaises(candidate.CandidateError):
            candidate.without_extension_metadata(actual, extensions)
        for invalid in (['unknown'], [disabled, disabled], disabled, [None], ['added']):
            with self.subTest(invalid=invalid), self.assertRaises(candidate.CandidateError):
                candidate.without_extension_metadata(actual, extensions, invalid)
        invalid_outputs = [actual.replace(b'; added = auto', b'; added = manual'),
            actual.replace(b'; added = auto\n', b''),
            actual.replace(b'; added = auto', b'; added = auto\n; added = auto'),
            actual.replace(b'; added = auto', b'; added = auto\n; filament_exclude_from_wipe_tower = 0'),
            actual.replace(b'; CONFIG_BLOCK_END\n', b'')]
        for value in invalid_outputs:
            with self.subTest(value=value), self.assertRaises(candidate.CandidateError):
                candidate.without_extension_metadata(value, extensions, [disabled])
        # Every original command and unrelated footer byte remains significant.
        for before, after in ((b'X1', b'X2'), (b'; old = 1', b'; old = 2')):
            self.assertNotEqual(candidate.without_extension_metadata(actual.replace(before, after), extensions, [disabled]), original)
        with self.assertRaises(candidate.CandidateError):
            candidate.without_extension_metadata(actual, {'added': 'auto', disabled: '1'}, [disabled])

    def test_explicit_wire_contract_cannot_be_bypassed_by_identical_bytes_or_live_reference(self):
        disabled = 'filament_exclude_from_wipe_tower'
        self.defaults[disabled] = '0'
        profile = core.read_json(self.profile)
        profile.update(expectedDefaultsSha256=core.digest(core.json_bytes(self.defaults)),
            candidateKeyCount=4, extensionKeyCount=2, nonSerializedExtensions=[disabled])
        profile['extensions'][disabled] = '0'
        core.save_json(self.profile, profile)
        result, report, _ = self.run_comparison('explicit-wire-contract')
        self.assertEqual(result.returncode, 0, result.stderr)
        for mode, extra in [('missing-reviewed-metadata', ()),
                            ('live-missing-reviewed-metadata', self.original_reference())]:
            result, report, _ = self.run_comparison(mode, extra_args=extra)
            self.assertEqual(result.returncode, 1)
            self.assertIn('metadata is missing', report['cases'][0]['error'])
        unexpected = self.original.replace(b'; CONFIG_BLOCK_END',
            b'; filament_exclude_from_wipe_tower = 0\n; CONFIG_BLOCK_END')
        result, report, _ = self.run_comparison('unexpected-second-run', second_output=unexpected)
        self.assertEqual(result.returncode, 1)
        self.assertIn('unexpectedly appears', report['cases'][0]['error'])

    def test_executable_diagnostic_preserves_values_order_and_quoted_text(self):
        data = b'; comment\nG1 X1.000 Y2 (note) E3 ; trailing\nM117 "a; (b)"\n'
        expected = b'G1 X1.000 Y2  E3\nM117 "a; (b)"\n'
        self.assertEqual(candidate.executable_commands(data), expected)
        self.assertNotEqual(candidate.executable_commands(data.replace(b'X1.000', b'X1.001')), expected)
        self.assertNotEqual(candidate.executable_commands(data.replace(b'X1.000 Y2', b'Y2 X1.000')), expected)
        with self.assertRaises(candidate.CandidateError):
            candidate.executable_commands(b'G1 X1 (unterminated\n')

    def test_original_keys_cannot_be_overridden_by_extensions(self):
        profile = {'extensions': {'new': '0'}, 'originalKeyCount': 1, 'extensionKeyCount': 1, 'candidateKeyCount': 2, 'requiredValues': {'new': '0'}}
        self.assertEqual(candidate.merge_config({'old': 'baseline'}, {'old': 'new-default', 'new': '0'}, profile), {'old': 'baseline', 'new': '0'})
        profile['nonSerializedExtensions'] = ['old']
        with self.assertRaises(candidate.CandidateError):
            candidate.merge_config({'old': 'baseline'}, {'old': 'new-default', 'new': '0'}, profile)
        profile.pop('nonSerializedExtensions')
        profile['extensions']['old'] = 'new-default'
        with self.assertRaises(candidate.CandidateError):
            candidate.merge_config({'old': 'baseline'}, {'old': 'new-default', 'new': '0'}, profile)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='orca-candidate-check-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.model = self.root / 'model.obj'
        self.model.write_bytes(b'protocol-control-only')
        self.defaults = {'layer_height': '0.2', 'printer_structure': 'undefine', 'new_feature': '0'}
        self.old_config = {'layer_height': '0.2', 'printer_structure': 'undefine'}
        self.cases = self.root / 'cases.json'
        core.save_json(self.cases, {'formatVersion': 1, 'source': {'initialSourceCommit': '1' * 40}, 'executionContract': {'tbbMaxAllowedParallelism': 1}, 'models': [{'id': 'model', 'path': 'model.obj', 'sha256': core.digest(self.model.read_bytes())}], 'cases': [{'id': 'case', 'model': 'model'}]})
        _, prepared = core.prepare_cases(self.cases, [])
        self.baseline = self.root / 'baseline'
        folder = self.baseline / 'case'
        folder.mkdir(parents=True)
        self.original = b'; HEADER_BLOCK_START\n; generated by Test 1 on 2026-10-24 at 01:02:03\n; HEADER_BLOCK_END\nG1 X1 E2\n; CONFIG_BLOCK_START\n; layer_height = 0.2\n; CONFIG_BLOCK_END\n'
        normalized = core.normalize_gcode(self.original)[0]
        core.save_json(folder / 'effective-config.json', self.old_config)
        core.save_json(folder / 'input.json', prepared[0]['identity'])
        (folder / 'raw.gcode.gz').write_bytes(gzip.compress(self.original, mtime=0))
        (folder / 'normalized.gcode.gz').write_bytes(gzip.compress(normalized, mtime=0))
        core.save_json(self.baseline / 'manifest.json', {'formatVersion': 1, 'status': 'stable', 'normalization': core.NORMALIZATION, 'provenance': {'sourceCommit': '1' * 40}, 'cases': {'case': {'inputSha256': prepared[0]['inputSha256'], 'effectiveConfigSha256': core.digest(core.json_bytes(self.old_config)), 'rawSha256': core.digest(self.original), 'normalizedSha256': core.digest(normalized)}}})
        self.profile = self.root / 'profile.json'
        core.save_json(self.profile, {'formatVersion': 1, 'candidateSourceCommit': '2' * 40, 'baselineSourceCommit': '1' * 40, 'expectedDefaultsSha256': core.digest(core.json_bytes(self.defaults)), 'extensions': {'new_feature': '0'}, 'originalKeyCount': 2, 'extensionKeyCount': 1, 'candidateKeyCount': 3, 'requiredValues': {'new_feature': '0'}})
        self.metadata = self.root / 'source.json'
        baseline = core.read_json(self.baseline / 'manifest.json')
        baseline['provenance'].update(platform='darwin', machine='arm64')
        core.save_json(self.baseline / 'manifest.json', baseline)
        core.save_json(self.metadata, {'sourceCommit': '2' * 40, 'platform': {'system': 'Darwin', 'machine': 'arm64'}})
        self.probe = self.root / 'probe.py'

    def run_comparison(self, mode, raw_output=None, second_output=None, extra_args=()):
        self.probe.write_text(
            'import json,pathlib,sys\n'
            f'defaults={self.defaults!r}\n'
            f'raw={self.original!r}\n'
            f'custom={raw_output!r}\n'
            f'second={second_output!r}\n'
            f'mode={mode!r}\n'
            'output=pathlib.Path(sys.argv[sys.argv.index("--output")+1])\n'
            'result={"success":True,"libraryVersion":"2"*40,"loadedLibrary":str(pathlib.Path(__file__).resolve()),"executionContract":{"tbbMaxAllowedParallelism":1},"effectiveConfig":defaults,"summary":{"layerCount":1,"filamentUsedMm":2.0}}\n'
            'if "--describe" not in sys.argv:\n'
            ' request=json.loads(pathlib.Path(sys.argv[sys.argv.index("--request")+1]).read_text())\n'
            ' result["effectiveConfig"]=request["effectiveConfig"]\n'
            ' if custom is not None: raw=custom\n'
            ' if second is not None and output.parent.name=="run-2": raw=second\n'
            ' if "missing-reviewed-metadata" not in mode: raw=raw.replace(b"; CONFIG_BLOCK_END",b"; new_feature = 0\\n; CONFIG_BLOCK_END")\n'
            ' if mode=="command" or (mode=="unstable" and output.parent.name=="run-2"): raw=raw.replace(b"X1 E2",b"X1.001 E2")\n'
            ' pathlib.Path(request["outputGcode"]).write_bytes(raw)\n'
            'output.write_text(json.dumps(result))\n', encoding='utf-8')
        output = self.root / ('report-' + mode)
        result = subprocess.run([sys.executable, str(SCRIPTS / 'compare_orca_candidate.py'), '--cases', str(self.cases), '--baseline-dir', str(self.baseline), '--extensions', str(self.profile), '--probe', str(self.probe), '--source-metadata', str(self.metadata), '--resource-dir', str(self.root), '--output', str(output), *extra_args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        return result, core.read_json(output / 'report.json'), output

    def original_reference(self, raw=None, unstable=False):
        probe = self.root / 'original.py'
        probe.write_text('import json,pathlib,sys\n'
            f'raw={self.original if raw is None else raw!r}\n'
            'request=json.loads(pathlib.Path(sys.argv[sys.argv.index("--request")+1]).read_text())\n'
            'output=pathlib.Path(sys.argv[sys.argv.index("--output")+1])\n'
            f'if {unstable!r} and output.parent.name=="original-run-2": raw=raw.replace(b"X1 E2",b"X1.001 E2")\n'
            'pathlib.Path(request["outputGcode"]).write_bytes(raw)\n'
            'output.write_text(json.dumps({"success":True,"effectiveConfig":request["effectiveConfig"],'
            '"loadedLibrary":str(pathlib.Path(__file__).resolve()),"executionContract":{"tbbMaxAllowedParallelism":1}}))\n', encoding='utf-8')
        metadata = self.root / 'original-build.json'
        core.save_json(metadata, {'sourceCommit': '1' * 40, 'sourceTreeUnmodified': True,
                                 'protectedSourceTreesUnmodified': True, 'probeSha256': core.digest(probe.read_bytes()),
                                 'resourceDirectory': str(self.root)})
        return ['--original-probe', str(probe), '--original-source-metadata', str(metadata)]

    def test_live_original_accepts_same_behavior_with_metadata_diffs_retained(self):
        extra = self.original_reference()
        result, report, output = self.run_comparison('live-comments', extra_args=extra)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(report['cases'][0]['acceptanceMode'], 'original-executable-commands')
        self.assertEqual(report['cases'][0]['strictStatus'], 'failed')
        self.assertEqual(report['cases'][0]['diagnosticStatus'], 'metadata-only')
        self.assertTrue((output / 'case/strict.diff').exists())
        self.assertEqual(core.read_json(output / 'case/original-run-1/request.json')['effectiveConfig'], self.old_config)

    def test_live_original_platform_variation_does_not_waive_candidate_changes(self):
        platform_output = self.original.replace(b'X1 E2', b'X1.003 E2')
        extra = self.original_reference(platform_output)
        for mode, output_bytes, code in [('platform-same', platform_output, 0), ('platform-different', self.original, 1)]:
            with self.subTest(mode=mode):
                result, report, output = self.run_comparison(mode, output_bytes, extra_args=extra)
                self.assertEqual(result.returncode, code, result.stderr)
                self.assertFalse(report['cases'][0]['originalPlatformCommandsEqual'])
                if code: self.assertTrue((output / 'case/original-reference.diff').exists())

    def test_live_original_or_candidate_instability_cannot_pass(self):
        extra = self.original_reference(unstable=True)
        result, report, _ = self.run_comparison('live-original-unstable', extra_args=extra)
        self.assertEqual(result.returncode, 1)
        self.assertFalse(report['cases'][0]['originalStable'])
        extra = self.original_reference()
        result, report, _ = self.run_comparison('unstable', extra_args=extra)
        self.assertEqual(result.returncode, 1)
        self.assertFalse(report['cases'][0]['candidateStable'])

    def test_live_original_requires_unmodified_pinned_source_and_matching_executable(self):
        for field, value in [('sourceCommit', '3' * 40), ('sourceTreeUnmodified', False), ('probeSha256', '0' * 64)]:
            with self.subTest(field=field):
                extra = self.original_reference()
                path = Path(extra[-1])
                metadata = core.read_json(path)
                metadata[field] = value
                core.save_json(path, metadata)
                result, report, _ = self.run_comparison('live-invalid-' + field, extra_args=extra)
                self.assertEqual(result.returncode, 1)
                self.assertIn('setupError', report)
                self.assertEqual(report['cases'], [])

    def test_candidate_executable_or_working_tree_patch_cannot_be_mislabeled(self):
        base = core.read_json(self.metadata)
        for name, updates in [
                ('wrong-executable', {'probeSha256': '0' * 64}),
                ('missing-patch', {'sourceTreeUnmodified': False}),
                ('wrong-patch', {'sourceTreeUnmodified': False, 'workingTreeBuild': True,
                                 'sourcePatch': 'reviewed patch', 'sourcePatchSha256': '0' * 64})]:
            with self.subTest(name=name):
                core.save_json(self.metadata, dict(base, **updates))
                result, report, _ = self.run_comparison('candidate-provenance-' + name)
                self.assertEqual(result.returncode, 1)
                self.assertIn('setupError', report)
                self.assertEqual(report['cases'], [])

    def test_reviewed_footer_difference_passes_with_byte_diagnostic_retained(self):
        before = {str(path): path.read_bytes() for path in self.baseline.rglob('*') if path.is_file()}
        result, report, output = self.run_comparison('comment')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(report['cases'][0]['diagnosticStatus'], 'metadata-only')
        self.assertEqual(report['summary']['strictPassed'], 0)
        self.assertEqual(report['summary']['approvedMetadataDifferences'], 1)
        self.assertTrue((output / 'case/strict.diff').exists())
        self.assertEqual(before, {str(path): path.read_bytes() for path in self.baseline.rglob('*') if path.is_file()})

    def test_unreviewed_metadata_and_real_machine_controls_cannot_be_waived(self):
        for number, raw in enumerate([
                self.original.replace(b'; layer_height = 0.2', b'; layer_height = 0.3'),
                self.original.replace(b'G1 X1 E2', b';TYPE:Outer wall\nG1 X1 E2'),
                self.original.replace(b'G1 X1 E2', b'M106 S206\nG1 X1 E2'),
                self.original.replace(b'G1 X1 E2', b'G1 X1 E2 F60'),
                self.original.replace(b'; CONFIG_BLOCK_END', b'; new_feature = 1\n; CONFIG_BLOCK_END'),
                self.original.replace(b'; CONFIG_BLOCK_END', b'; unknown = 0\n; CONFIG_BLOCK_END')]):
            with self.subTest(number=number):
                result, report, _ = self.run_comparison('unreviewed-' + str(number), raw)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(report['cases'][0]['status'], 'failed')

    def test_platform_baseline_uses_compiled_architecture_and_rejects_wrong_target(self):
        target = self.root / 'platforms/macos-x86_64'
        target.parent.mkdir()
        self.baseline.rename(target)
        self.baseline = target.parent
        metadata = core.read_json(self.metadata)
        metadata['cmakeBuildOptions'] = {'CMAKE_OSX_ARCHITECTURES': 'x86_64'}
        core.save_json(self.metadata, metadata)
        index = core.read_json(target / 'manifest.json')
        index['baselinePlatform'] = 'macos-x86_64'
        core.save_json(target / 'manifest.json', index)
        result, report, _ = self.run_comparison('cross-target')
        self.assertEqual(result.returncode, 0, result.stderr)
        index['baselinePlatform'] = 'macos-arm64'
        core.save_json(target / 'manifest.json', index)
        result, report, _ = self.run_comparison('wrong-target')
        self.assertEqual(result.returncode, 1)
        self.assertIn('baseline platform', report['setupError'])

    def test_real_command_change_is_reported(self):
        result, report, output = self.run_comparison('command')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(report['cases'][0]['diagnosticStatus'], 'executable-changed')
        self.assertTrue((output / 'case/commands.diff').exists())

    def test_candidate_instability_cannot_be_classified_as_metadata_only(self):
        result, report, output = self.run_comparison('unstable')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(report['cases'][0]['diagnosticStatus'], 'unstable')
        self.assertFalse(report['cases'][0]['candidateStable'])
        self.assertTrue((output / 'case/stability-run-2.diff').exists())

    def test_corrupt_original_checksum_cannot_pass(self):
        (self.baseline / 'case/raw.gcode.gz').write_bytes(gzip.compress(b'changed original', mtime=0))
        result, report, _ = self.run_comparison('comment')
        self.assertEqual(result.returncode, 1)
        self.assertIn('checksum mismatch', report['cases'][0]['error'])

    def test_cross_platform_difference_is_still_compared_and_fails(self):
        metadata = core.read_json(self.metadata)
        metadata['platform'] = {'system': 'Windows', 'machine': 'AMD64'}
        core.save_json(self.metadata, metadata)
        result, report, output = self.run_comparison('command')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(report['status'], 'failed')
        self.assertEqual(report['cases'][0]['diagnosticStatus'], 'executable-changed')
        self.assertTrue((output / 'case/commands.diff').exists())

    def surface_gcode(self, reverse=False, missing=None, duplicate=False, extra_gap=False):
        lines = ['G90', 'M83', 'G1 Z0.2 F600', ';LAYER_CHANGE', ';Z:0.2', ';HEIGHT:0.2',
                 ';WIDTH:1', ';TYPE:Outer wall', 'M204 S300', 'G1 X10 Y0 E.5',
                 ';TYPE:Internal solid infill']
        for y in (reversed(range(11)) if reverse else range(11)):
            if y == missing: continue
            a, b = (10, 0) if reverse else (0, 10)
            lines += [f'G1 X{a} Y{y}', f'G1 X{b} Y{y} E.5']
            if duplicate and y == 5: lines += [f'G1 X{a} Y{y}', f'G1 X{b} Y{y} E.5']
        if extra_gap:
            lines += ['G1 X5 Y5', 'G1 X5.1 Y5 E.01', 'G1 X5.1 Y5.1 E.01',
                      'G1 X5 Y5.1 E.01', 'G1 X5 Y5 E.01']
        lines += ['M84', '; CONFIG_BLOCK_START', '; layer_height = 0.2', '; CONFIG_BLOCK_END']
        return ('\n'.join(lines) + '\n').encode()

    def use_surface_contract(self):
        self.original = self.surface_gcode()
        normalized = core.normalize_gcode(self.original)[0]
        folder = self.baseline / 'case'
        (folder / 'raw.gcode.gz').write_bytes(gzip.compress(self.original, mtime=0))
        (folder / 'normalized.gcode.gz').write_bytes(gzip.compress(normalized, mtime=0))
        index = core.read_json(self.baseline / 'manifest.json')
        index['cases']['case'].update(rawSha256=core.digest(self.original), normalizedSha256=core.digest(normalized))
        core.save_json(self.baseline / 'manifest.json', index)
        profile = core.read_json(self.profile)
        profile['acceptanceContracts'] = {'case': {
            'mode': 'monotonic-surface-v1', 'inputSha256': index['cases']['case']['inputSha256'],
            'layerCount': 1, 'fullSolidLayers': [0], 'bedMinMm': [0, 0, 0], 'bedMaxMm': [200, 200, 200],
            'modelMinMm': [0, 0], 'modelMaxMm': [10, 10],
            'solidInteriorMinMm': [.25, .25], 'solidInteriorMaxMm': [9.75, 9.75],
            'coverageStepMm': .5, 'coordinateToleranceMm': .003,
            'extrusionDecimalPlaces': 5, 'maxRetractionMm': 1.}}
        core.save_json(self.profile, profile)

    def test_equivalent_monotonic_direction_and_order_pass_with_diffs_retained(self):
        self.use_surface_contract()
        before = {str(p): p.read_bytes() for p in self.baseline.rglob('*') if p.is_file()}
        result, report, output = self.run_comparison('surface-reversed', self.surface_gcode(reverse=True))
        self.assertEqual(result.returncode, 0, result.stderr)
        entry = report['cases'][0]
        self.assertEqual(entry['status'], 'passed')
        self.assertEqual(entry['strictStatus'], 'failed')
        self.assertTrue((output / 'case/commands.diff').exists())
        self.assertEqual(before, {str(p): p.read_bytes() for p in self.baseline.rglob('*') if p.is_file()})

    def test_only_allowed_random_variation_between_processes_passes(self):
        self.use_surface_contract()
        result, report, _ = self.run_comparison('surface-random', self.original, self.surface_gcode(reverse=True))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(report['cases'][0]['candidateStable'])
        self.assertTrue(report['cases'][0]['businessStable'])

    def test_missing_fill_line_and_duplicate_extrusion_cannot_pass(self):
        self.use_surface_contract()
        for name, data in [('missing', self.surface_gcode(missing=5)), ('duplicate', self.surface_gcode(duplicate=True)),
                           ('extra-gap', self.surface_gcode(extra_gap=True))]:
            with self.subTest(name=name):
                result, report, _ = self.run_comparison('surface-' + name, data)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(report['cases'][0]['status'], 'failed')
                self.assertTrue(report['cases'][0]['semanticErrors'])

    def test_wrong_speed_wall_extrusion_and_travel_cannot_pass(self):
        self.use_surface_contract()
        controls = [('speed', self.original.replace(b'F600', b'F601')),
                    ('wall', self.original.replace(b'G1 X10 Y0 E.5', b'G1 X9 Y0 E.5', 1)),
                    ('extrusion', self.original.replace(b'E.5', b'E.25')),
                    ('travel', self.original.replace(b'G1 X0 Y5', b'G1 X201 Y5')),
                    ('unknown-command', self.original + b'M200 S1\n')]
        for name, data in controls:
            with self.subTest(name=name):
                result, report, _ = self.run_comparison('surface-' + name, data)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(report['cases'][0]['status'], 'failed')

    def test_geometry_contract_cannot_silently_apply_to_another_input(self):
        self.use_surface_contract()
        profile = core.read_json(self.profile)
        profile['acceptanceContracts']['case']['inputSha256'] = '0' * 64
        core.save_json(self.profile, profile)
        result, report, _ = self.run_comparison('surface-wrong-input', self.original)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn('does not match', report['cases'][0]['error'])

    def test_wrong_spacing_and_travel_speed_are_detected_separately(self):
        self.use_surface_contract()
        shifted = self.original.replace(b'G1 X0 Y5\n', b'G1 X0 Y5.1\n').replace(
            b'G1 X10 Y5 E.5\n', b'G1 X10 Y5.1 E.5\n')
        result, report, _ = self.run_comparison('surface-spacing', shifted)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertTrue(any('positions/spacing' in error for error in report['cases'][0]['semanticErrors']))
        travel_speed = self.original.replace(b'G1 X0 Y5\nG1 X10 Y5 E.5\n',
            b'G1 X0 Y5 F601\nG1 X10 Y5 E.5 F600\n')
        result, report, _ = self.run_comparison('surface-travel-speed', travel_speed)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn('travel feedrate values changed', report['cases'][0]['semanticErrors'])

    def test_local_extrusion_cannot_cancel_elsewhere_in_the_layer(self):
        self.use_surface_contract()
        changed = self.original.replace(b'G1 X10 Y4 E.5', b'G1 X10 Y4 E.6').replace(
            b'G1 X10 Y5 E.5', b'G1 X10 Y5 E.4')
        result, report, _ = self.run_comparison('surface-local-extrusion', changed)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertTrue(any('local extrusion per length' in error for error in report['cases'][0]['semanticErrors']))

    def test_process_parameter_swaps_preserving_value_sets_cannot_pass(self):
        self.use_surface_contract()
        contract = core.read_json(self.profile)['acceptanceContracts']['case']
        def decorated(field, swap):
            lines = []
            for raw in self.original.decode().splitlines():
                if raw.startswith('G1') and ' F' not in raw:
                    raw += ' F600'  # Keep travel speed independent of deposition.
                if raw.startswith('G1 X10 Y') and ' E.5' in raw:
                    y = int(raw.split(' Y')[1].split()[0])
                    alternate = y == (5 if swap else 4)
                    values = {'feed': 900 if alternate else 600,
                              'acceleration': 400 if alternate else 300,
                              'width': 1.1 if alternate else 1.,
                              'height': .25 if alternate else .2}
                    lines += [f'M204 S{values[field] if field == "acceleration" else 300}',
                              f';WIDTH:{values[field] if field == "width" else 1}',
                              f';HEIGHT:{values[field] if field == "height" else .2}']
                    if field == 'feed': raw = raw.replace('F600', f'F{values[field]}')
                lines.append(raw)
            return ('\n'.join(lines) + '\n').encode()
        for field in ('feed', 'acceleration', 'width', 'height'):
            with self.subTest(field=field):
                reference, changed = decorated(field, False), decorated(field, True)
                decoded = [candidate.orca_monotonic_contract.decode(raw, contract) for raw in (reference, changed)]
                self.assertEqual({move[field] for move in decoded[0]['moves']},
                                 {move[field] for move in decoded[1]['moves']})
                check = candidate.orca_monotonic_contract.compare(reference, changed, contract)
                self.assertFalse(check['passed'])
                self.assertTrue(any('spatial feed/acceleration/width/height' in error for error in check['errors']))

    def test_equivalent_short_collinear_segments_pass_in_both_directions(self):
        self.use_surface_contract()
        contract = core.read_json(self.profile)['acceptanceContracts']['case']
        for reverse in (False, True):
            with self.subTest(reverse=reverse):
                lines = []
                in_surface = False
                for raw in self.surface_gcode(reverse=reverse).decode().splitlines():
                    if raw == ';TYPE:Internal solid infill': in_surface = True
                    if in_surface and raw.startswith('G1') and ' E.5' in raw:
                        y = int(raw.split(' Y')[1].split()[0])
                        for x in (range(8, -1, -2) if reverse else range(2, 11, 2)):
                            lines.append(f'G1 X{x} Y{y} E.1')
                    else:
                        lines.append(raw)
                segmented = ('\n'.join(lines) + '\n').encode()
                check = candidate.orca_monotonic_contract.compare(self.original, segmented, contract)
                self.assertTrue(check['passed'], check['errors'])

    def test_equal_total_extrusion_within_one_line_still_checks_local_flow(self):
        self.use_surface_contract()
        contract = core.read_json(self.profile)['acceptanceContracts']['case']
        changed = self.original.replace(b'G1 X10 Y5 E.5', b'G1 X5 Y5 E.3\nG1 X10 Y5 E.2')
        check = candidate.orca_monotonic_contract.compare(self.original, changed, contract)
        self.assertFalse(check['passed'])
        self.assertTrue(any('local extrusion per length' in error for error in check['errors']))

    def test_very_short_deposition_is_not_discarded(self):
        self.use_surface_contract()
        contract = core.read_json(self.profile)['acceptanceContracts']['case']
        segmented = self.original.replace(b'G1 X10 Y5 E.5', b'G1 X.001 Y5 E.00005\nG1 X10 Y5 E.49995')
        check = candidate.orca_monotonic_contract.compare(self.original, segmented, contract)
        self.assertTrue(check['passed'], check['errors'])
        changed = segmented.replace(b'E.00005', b'E.00015').replace(b'E.49995', b'E.49985')
        check = candidate.orca_monotonic_contract.compare(self.original, changed, contract)
        self.assertFalse(check['passed'])
        self.assertTrue(any('local extrusion per length' in error for error in check['errors']))

    def test_endpoint_tolerance_does_not_hide_shifted_fill(self):
        self.use_surface_contract()
        contract = core.read_json(self.profile)['acceptanceContracts']['case']
        for amount, accepted in (('.001', True), ('.01', False)):
            changed = self.original.replace(b'G1 X0 Y5\n', f'G1 X{amount} Y5\n'.encode())
            changed = changed.replace(b'G1 X10 Y5 E.5',
                f'G1 X10 Y5 E{(10 - float(amount)) * .05:.5f}'.encode())
            check = candidate.orca_monotonic_contract.compare(self.original, changed, contract)
            self.assertEqual(check['passed'], accepted, check['errors'])


class CandidateBuildProvenanceCheck(unittest.TestCase):
    def test_host_ctest_junit_requires_one_passing_result_for_the_selected_check(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'ctest.xml'
            passed = ('<testcase name="OrcaMicroFillCoverageCheck" status="run">'
                      '<system-out>OrcaMicroFillCoverageCheck: 24 cases, 0 failures</system-out></testcase>')
            unrelated = '<testcase name="OtherCheck"><failure message="Timeout"/></testcase>'
            for result in (passed, '', passed * 2, passed.replace('<system-out>', '<failure/><system-out>')):
                with self.subTest(result=result):
                    path.write_text(f'<testsuite tests="2" failures="1">{unrelated}{result}</testsuite>')
                    if result == passed:
                        build_candidate.validate_check_junit(
                            path, build_candidate.MICRO_CHECK, build_candidate.MICRO_CHECK_CASES, full_suite=True)
                    else:
                        with self.assertRaises(RuntimeError):
                            build_candidate.validate_check_junit(
                                path, build_candidate.MICRO_CHECK, build_candidate.MICRO_CHECK_CASES, full_suite=True)

    def test_micro_fill_junit_requires_the_real_geometry_case_count(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)/'micro.xml'
            for count in [0, 23, 24, 39]:
                path.write_text('<testsuite tests="1"><testcase name="OrcaMicroFillCoverageCheck" status="run">'
                    f'<system-out>OrcaMicroFillCoverageCheck: {count} cases, 0 failures</system-out></testcase></testsuite>')
                if count==24:
                    build_candidate.validate_check_junit(path,build_candidate.MICRO_CHECK,build_candidate.MICRO_CHECK_CASES)
                else:
                    with self.assertRaises(RuntimeError):
                        build_candidate.validate_check_junit(path,build_candidate.MICRO_CHECK,build_candidate.MICRO_CHECK_CASES)

    def test_native_boundary_junit_rejects_absent_extra_skipped_and_failed_tests(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'boundary.xml'
            case = '<testcase name="OrcaSupportOverlapCheck" status="run"><system-out>OrcaSupportOverlapCheck: 39 cases, 0 failures</system-out></testcase>'
            path.write_text('<testsuite tests="1">' + case + '</testsuite>')
            build_candidate.validate_check_junit(path)
            for xml in ['<testsuite tests="0"/>',
                        '<testsuite tests="2">' + case + case + '</testsuite>',
                        '<testsuite tests="1"><testcase name="Wrong"/></testsuite>',
                        '<testsuite tests="1">' + case.replace('</testcase>', '<skipped/></testcase>') + '</testsuite>',
                        '<testsuite tests="1">' + case.replace('</testcase>', '<failure/></testcase>') + '</testsuite>',
                        '<testsuite tests="1" errors="1">' + case + '</testsuite>',
                        '<testsuite tests="1">' + case.replace('status="run"', 'status="notrun"') + '</testsuite>']:
                with self.subTest(xml=xml):
                    path.write_text(xml)
                    with self.assertRaises(RuntimeError):
                        build_candidate.validate_check_junit(path)

    def test_native_boundary_junit_rejects_missing_or_incorrect_summary(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'boundary.xml'
            for output in ['', 'OrcaSupportOverlapCheck: 38 cases, 0 failures',
                           'OrcaSupportOverlapCheck: 39 cases, 1 failures',
                           ' OrcaSupportOverlapCheck: 39 cases, 0 failures',
                           'OrcaSupportOverlapCheck: 39 cases, 0 failures ',
                           'OrcaSupportOverlapCheck: 39 cases, 0 failures trailing',
                           'OrcaSupportOverlapCheck: 39 cases, 0 failures\nOrcaSupportOverlapCheck: 38 cases, 0 failures',
                           'OrcaSupportOverlapCheck: 39 cases, 0 failures\nOrcaSupportOverlapCheck: 39 cases, 0 failures']:
                with self.subTest(output=output):
                    path.write_text('<testsuite tests="1"><testcase name="OrcaSupportOverlapCheck" status="run">'
                                    '<system-out>' + output + '</system-out></testcase></testsuite>')
                    with self.assertRaisesRegex(RuntimeError, 'exact executed case summary'):
                        build_candidate.validate_check_junit(path)

    def test_native_boundary_junit_accepts_normalized_summary_line_endings(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'boundary.xml'
            for newline in ['\n', '\r\n']:
                with self.subTest(newline=repr(newline)):
                    output = 'other diagnostic' + newline + 'OrcaSupportOverlapCheck: 39 cases, 0 failures' + newline
                    path.write_text('<testsuite tests="1"><testcase name="OrcaSupportOverlapCheck" status="run">'
                                    '<system-out>' + output + '</system-out></testcase></testsuite>')
                    build_candidate.validate_check_junit(path)

    def test_native_boundary_receipt_rejects_changed_source_binary_and_evidence(self):
        import os
        from types import SimpleNamespace
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build, logs, source = root / 'build', root / 'logs', root / 'source'
            build.mkdir(); logs.mkdir()
            header = source / 'src/libslic3r/Support/SupportLayerOverlap.hpp'
            header.parent.mkdir(parents=True); header.write_text('real helper input')
            test = root / 'check.cpp'; test.write_text('boundary cases')
            (build / 'CMakeCache.txt').write_text('same compiler and options')
            binary = build / (build_candidate.CHECK + ('.exe' if os.name == 'nt' else ''))
            binary.write_bytes(b'built check')
            # Fixtures intentionally bind all source inputs before the binary.
            stamp = binary.stat().st_mtime_ns + 1_000_000_000
            os.utime(binary, ns=(stamp, stamp))
            args = SimpleNamespace(source_commit='2' * 40, expected_source_patch_sha256='3' * 64)
            junit = logs / 'support-overlap.xml'
            junit.write_text('<testsuite tests="1"><testcase name="OrcaSupportOverlapCheck" status="run"><system-out>OrcaSupportOverlapCheck: 39 cases, 0 failures</system-out></testcase></testsuite>')
            (logs / 'support-overlap.log').write_text('actual CTest success')
            (logs / 'support-overlap-inventory.json').write_text('{"tests": ["registered check"]}')
            receipt = {**build_candidate.check_bindings(args, source, build, test), 'status': 'passed',
                'junitSha256': build_candidate.sha(junit),
                'logSha256': build_candidate.sha(logs / 'support-overlap.log'),
                'inventorySha256': build_candidate.sha(logs / 'support-overlap-inventory.json')}
            (logs / 'support-overlap-check.json').write_text(json.dumps(receipt))
            build_candidate.validate_check_receipt(args, source, build, test)
            for changed in [header, test, binary, build / 'CMakeCache.txt', junit, logs / 'support-overlap.log']:
                with self.subTest(changed=changed.name):
                    original = changed.read_bytes(); changed.write_bytes(original + b'changed')
                    with self.assertRaises(RuntimeError):
                        build_candidate.validate_check_receipt(args, source, build, test)
                    changed.write_bytes(original)
                    if changed == binary: os.utime(binary, ns=(stamp, stamp))

    def test_uncommitted_fixes_require_explicit_working_tree_build(self):
        status = ' M src/libslic3r/Fill/FillConcentricInternal.cpp'
        with patch.object(build_candidate, 'capture', side_effect=['2' * 40, status]):
            with self.assertRaisesRegex(RuntimeError, 'tracked modifications'):
                build_candidate.audit_source(Path('.'), '2' * 40)
        with patch.object(build_candidate, 'capture', side_effect=['2' * 40, status]):
            self.assertEqual(build_candidate.audit_source(Path('.'), '2' * 40, True), status)

    @unittest.skipUnless(sys.platform == 'win32', 'Windows DLL search isolation')
    def test_each_probe_uses_its_own_occt_runtime(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / 'install-Release'
            runtime = root / 'bin/occt'
            runtime.mkdir(parents=True)
            (runtime / 'TKernel.dll').write_bytes(b'fixture')
            metadata = {'dependencyCacheValues': {'OpenCASCADE_DIR': str(root / 'lib/cmake/occt')}}
            environment = candidate.probe_environment(metadata)
            self.assertEqual(environment['PATH'].split(';')[0], str(runtime.resolve()))
            (root / 'other').mkdir()
            (root / 'other/TKernel.dll').write_bytes(b'ambiguous fixture')
            with self.assertRaises(candidate.CandidateError):
                candidate.probe_environment(metadata)

    def test_windows_library_paths_keep_spaces_and_backslashes(self):
        command = r'cmd /c "link.exe "C:\Program Files\SDK\one.lib" C:\cache\two.lib /out:probe.exe"'
        self.assertEqual(build_candidate.library_tokens(command),
                         [r'C:\Program Files\SDK\one.lib', r'C:\cache\two.lib'])

    def test_actual_link_response_contents_are_hashed(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            library = root / 'library with spaces.lib'
            library.write_bytes(b'actual linker input')
            (root / 'link.rsp').write_text('"' + str(library) + '"', encoding='utf-8')
            self.assertEqual(build_candidate.linked_libraries(root, 'link @link.rsp'),
                             {str(library.resolve()): build_candidate.sha(library)})
            with self.assertRaises(RuntimeError):
                build_candidate.linked_libraries(root, 'link @missing.rsp')

    def test_compiler_identification_uses_cmake_metadata(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            compiler = root / 'cl.exe'
            compiler.write_bytes(b'compiler identity fixture')
            metadata = root / 'CMakeFiles/4.1.0/CMakeCXXCompiler.cmake'
            metadata.parent.mkdir(parents=True)
            metadata.write_text('set(CMAKE_CXX_COMPILER_ID "MSVC")\nset(CMAKE_CXX_COMPILER_VERSION "19.44.35224.0")\n')
            identity = build_candidate.compiler_details(root, str(compiler))
            self.assertEqual(identity['id'], 'MSVC')
            self.assertEqual(identity['version'], '19.44.35224.0')
            self.assertEqual(identity['executableSha256'], build_candidate.sha(compiler))


if __name__ == '__main__':
    unittest.main()
