import json
from contextlib import nullcontext
from datetime import datetime, timedelta, timezone
from io import BytesIO
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
import unittest
from types import SimpleNamespace
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts/ci'))
from common import digest
from sdk_delivery import SDKVersion, package_identity
from update_sdk import download_artifact
import run_task


SHA = 'a' * 40


class SDKDeliveryTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.version = SDKVersion(self.root, 'windows', 'snapshot')

    def create_package(self, package, payload=b'payload'):
        slot_name = 'AMD64/Release'
        slot = package / 'SDK' / slot_name
        slot.mkdir(parents=True)
        (slot / 'library.lib').write_bytes(payload)
        (slot / 'sdk-build.json').write_text(json.dumps(dict(SOURCE_STATE={'HEAD': SHA},
                                                           APP_SOURCE_STATE={'HEAD': SHA})))
        manifests = {file.name: digest(file) for file in slot.iterdir()}
        (slot / 'sdk-manifest.json').write_text(json.dumps(manifests))
        manifests['sdk-manifest.json'] = digest(slot / 'sdk-manifest.json')
        manifest_path = package / 'package-manifest.json'
        manifest_path.write_text(json.dumps({f'SDK/{slot_name}/{path}': sha for path, sha in manifests.items()}))
        (package / 'source-receipt.json').write_text(json.dumps(dict(
            platform='windows', source_sha=SHA, app_sha=SHA, declared_app_sha=SHA,
            selected_slots=[slot_name], package_manifest_sha256=digest(manifest_path),
            slot_manifests={slot_name: manifests['sdk-manifest.json']})))

    def retrieve(self, package, *, unsafe=False):
        zip_path = self.root / 'mirror.zip'
        with ZipFile(zip_path, 'w') as archive:
            for path in self.version.package.rglob('*'):
                if path.is_file():
                    archive.write(path, path.relative_to(self.version.package).as_posix())
            if unsafe:
                archive.writestr('SDK/../../escaped', b'unsafe')
        artifact = dict(id=123, name='controlled-mirror', digest='sha256:' + digest(zip_path),
                        expiresAt=time.time() + 60)

        def transfer(command, *, stdout, **_):
            self.assertIn('--allow-escape-sequences', command)
            with zip_path.open('rb') as mirror:
                shutil.copyfileobj(mirror, stdout)

        with patch('update_sdk.subprocess.run', side_effect=transfer):
            download_artifact('sandbox/repo', artifact, package, {})
        return artifact

    def test_windows_range_retrieval_retries_a_short_part_and_checks_the_archive_digest(self):
        stage = self.root / 'producer'
        self.create_package(stage)
        fixture = BytesIO()
        with ZipFile(fixture, 'w') as archive:
            for path in stage.rglob('*'):
                if path.is_file():
                    archive.write(path, path.relative_to(stage).as_posix())
        archive_bytes = fixture.getvalue()
        zip_path = self.root / 'fixture.zip'
        zip_path.write_bytes(archive_bytes)
        artifact = dict(id=123, name='sdk-windows-23-1',
                        size_in_bytes=len(archive_bytes), digest='sha256:' + digest(zip_path))
        attempts = []

        def transfer(command, **kwargs):
            self.assertIn('--allow-escape-sequences', command)
            first, last = map(int, command[command.index('-H') + 1].split('=')[-1].split('-'))
            block = archive_bytes[first:last + 1]
            if first == 0 and first not in attempts:
                block = block[:-1]
            attempts.append(first)
            fields = f'HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {first}-{last}/{len(archive_bytes)}\r\n\r\n'
            child = SimpleNamespace(stdout=BytesIO(fields.encode('ascii') + block), poll=lambda: 0,
                                    wait=lambda: 0, kill=lambda: None)
            return nullcontext(child)

        with (patch('update_sdk.SDK_ARTIFACT_STREAM_THRESHOLD', 1),
              patch('update_sdk.SDK_ARTIFACT_PART_BYTES', 256),
              patch('update_sdk.subprocess.Popen', side_effect=transfer)):
            destination = self.root / 'retrieved'
            download_artifact('sandbox/repo', artifact, destination, {})
            self.assertEqual(package_identity(destination, 'windows'), package_identity(stage, 'windows'))
            self.assertEqual(attempts.count(0), 2)
            corrupt = self.root / 'corrupt'
            with self.assertRaisesRegex(RuntimeError, 'GitHub artifact digest differs'):
                download_artifact('sandbox/repo', dict(artifact, digest='sha256:' + '0' * 64), corrupt, {})
            self.assertFalse((corrupt / 'SDK').exists())

    def test_same_volume_seal_and_independent_retrieval_check_the_original_payload(self):
        stage = self.root / 'producer'
        self.create_package(stage)
        expect = package_identity(stage, 'windows')
        self.version.seal(stage)
        self.assertFalse(stage.exists())
        self.assertEqual(package_identity(self.version.package, 'windows'), expect)
        self.version.begin_upload(repository='sandbox/repo', run=23, attempt=1, window=30)
        destination = self.root / 'retrieved'
        artifact = self.retrieve(destination)
        self.assertEqual(self.version.settle_upload('verified', artifact=artifact,
                                                    retrieved=destination)['phase'], 'verified')
        self.assertEqual(package_identity(self.version.package, 'windows'), expect)
        replacement = self.root / 'other'
        self.create_package(replacement, b'different contents')
        with self.assertRaisesRegex(RuntimeError, 'different immutable SDK version'):
            self.version.seal(replacement)

    def test_verified_cache_requires_the_same_actions_artifact_and_an_intact_local_package(self):
        stage = self.root / 'producer'
        self.create_package(stage)
        self.version.seal(stage)
        self.version.begin_upload(repository='sandbox/repo', run=23, attempt=1, window=30)
        artifact = dict(id=123, digest='sha256:' + '1' * 64, expiresAt=time.time() + 120)
        self.assertIsNone(self.version.verified_package('sandbox/repo', 23, 1, artifact))
        retrieved = self.root / 'retrieved'
        self.create_package(retrieved)
        self.version.settle_upload('verified', artifact=artifact, retrieved=retrieved)
        self.assertEqual(self.version.verified_package('sandbox/repo', 23, 1, artifact), self.version.package)
        with self.assertRaisesRegex(RuntimeError, 'differs from the selected Actions artifact'):
            self.version.verified_package('sandbox/repo', 23, 2, artifact)
        with self.assertRaisesRegex(RuntimeError, 'differs from the selected Actions artifact'):
            self.version.verified_package('sandbox/repo', 23, 1, dict(artifact, digest='sha256:' + '2' * 64))
        (self.version.package / 'SDK/AMD64/Release/library.lib').write_bytes(b'changed')
        with self.assertRaises(RuntimeError):
            self.version.verified_package('sandbox/repo', 23, 1, artifact)

    def test_retrieval_retention_and_zip_errors_keep_the_only_intact_version(self):
        stage = self.root / 'producer'
        self.create_package(stage)
        expected = package_identity(stage, 'windows')
        self.version.seal(stage)
        self.version.begin_upload(repository='sandbox/repo', run=23, attempt=1, window=120)
        with self.assertRaisesRegex(RuntimeError, 'Unsafe SDK ZIP entry'):
            self.retrieve(self.root / 'unsafe', unsafe=True)
        self.assertFalse((self.root / 'escaped').exists())
        destination = self.root / 'expired'
        artifact = self.retrieve(destination)
        with self.assertRaisesRegex(RuntimeError, 'retention'):
            self.version.settle_upload('verified', artifact=artifact, retrieved=destination)
        self.version.settle_upload('unknown', error='insufficient retention')
        self.assertEqual(self.version.read()['phase'], 'unknown')
        self.assertEqual(package_identity(self.version.package, 'windows'), expected)
        self.version.settle_upload('failed', error='mirrored artifact unavailable')
        self.assertEqual(package_identity(self.version.package, 'windows'), expected)

    def test_interrupted_promotion_keeps_staged_payload_for_the_original_seal(self):
        stage = self.root / 'producer'
        self.create_package(stage)
        expected = package_identity(stage, 'windows')
        with patch.object(Path, 'rename', side_effect=PermissionError('simulated owner loss')):
            with self.assertRaisesRegex(PermissionError, 'owner loss'):
                self.version.seal(stage)
        self.assertEqual(self.version.read()['phase'], 'sealing')
        self.assertEqual(package_identity(stage, 'windows'), expected)
        self.assertFalse(self.version.package.exists())
        self.version.seal(stage)
        self.assertEqual(self.version.read()['phase'], 'sealed')
        self.assertEqual(package_identity(self.version.package, 'windows'), expected)

    @unittest.skipUnless(os.name == 'nt', 'Windows task and runner handoff')
    def test_windows_producer_releases_build_before_uploader_and_reclaims_verification(self):
        producer = self.root / 'fixture'
        self.create_package(producer)
        checkout = self.root / 'workflow'
        checkout.mkdir()
        command = [sys.executable, '-c', "from pathlib import Path; import json,os,shutil,sys; "
                   "assert sys.stdin.buffer.read(1)==b'1'; location=json.loads(os.environ['GPLATFORM_WORK_INPUT'])[3]; "
                   "shutil.copytree(sys.argv[1], Path(location, 'package'))", str(producer)]

        def start(_args, **options):
            if _args[-1] == 'download-sdk-artifact':
                script = ("import json,os,shutil,sys; assert sys.stdin.buffer.read(1)==b'1'; "
                          "shutil.copytree(sys.argv[1], json.loads(os.environ['GPLATFORM_SDK_RETRIEVAL'])[2])")
                return subprocess.Popen([sys.executable, '-c', script, str(producer)], **options)
            return subprocess.Popen(command, **options)

        args = SimpleNamespace(platform='windows', kind='sdk', workspace=checkout, local=False)
        identity = dict(run='gh-1-23', attempt='2')
        with patch.dict(os.environ, GPLATFORM_OUTPUT_ROOT=str(self.root), GITHUB_RUN_ID='23', GITHUB_OUTPUT=''), \
                patch.object(run_task, 'verify', return_value={}), \
                patch.object(run_task, 'runner_workspace', return_value=checkout), \
                patch.object(run_task, 'control_fingerprint', return_value={}), \
                patch.object(run_task, 'machine_lock', return_value=nullcontext()), \
                patch.object(run_task, 'owned_popen', side_effect=start):
            self.assertEqual(run_task.execute(args, identity, {'app_repository': 'sandbox/repo'}), 0)
            scope, output = run_task.windows_managed_scope(identity, 'sdk')
            self.assertEqual(scope.read()['phase'], 'reclaimed')
            self.assertFalse(scope.directory.exists())
            version = SDKVersion(scope.root, 'windows', output.name)
            self.assertEqual(version.read()['phase'], 'uploading')
            artifact = dict(id=123, name='sdk-windows-23-2', digest='sha256:' + 'b' * 64,
                            workflow_run={'id': 23}, expired=False,
                            expires_at=(datetime.now(timezone.utc) + timedelta(days=2)).isoformat())
            with patch('update_sdk.gh_json', return_value=artifact):
                run_task.verify_uploaded_windows_sdk(scope, version, artifact_id=123, artifact_digest='b' * 64)
            self.assertEqual(version.read()['phase'], 'verified')
            self.assertEqual(package_identity(version.package, 'windows'), package_identity(producer, 'windows'))
            self.assertFalse(any(scope.directory.parent.glob('2-sdk-*')))
