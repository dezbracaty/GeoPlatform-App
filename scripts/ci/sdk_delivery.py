"""Seal an SDK version and track delivery without mutating its payload."""
import json
from pathlib import Path
import sys
import time

from common import digest, require_sha, sync_directory

TOOLS = Path(__file__).resolve().parents[2] / 'tools'
sys.path.insert(0, str(TOOLS))
from acceptance_artifacts import write_receipt
from output_scope import SCAN_SECONDS, SESSION_SEGMENT, absolute_directory, check_tree, identity, lock_file


PAYLOAD = {'SDK', 'package-manifest.json', 'source-receipt.json'}
DEFAULT_PUBLICATION_WINDOW = 24 * 60 * 60


def package_identity(package, platform):
    from update_sdk import SLOTS, validate_package_manifest, validate_slot_manifest

    package = absolute_directory(package)
    if {path.name for path in package.iterdir()} != PAYLOAD:
        raise RuntimeError('SDK delivery must contain exactly its three payload entries')
    check_tree(package, identity(package)[0])
    slots = SLOTS[platform]
    for slot in slots:
        validate_slot_manifest(package / 'SDK' / slot)
    manifest_hash = validate_package_manifest(package, slots)
    source = json.loads((package / 'source-receipt.json').read_text(encoding='utf-8'))
    if (source.get('platform') != platform or source.get('selected_slots') != list(slots) or
            source.get('package_manifest_sha256') != manifest_hash or
            source.get('slot_manifests') != {slot: digest(package / 'SDK' / slot / 'sdk-manifest.json') for slot in slots}):
        raise RuntimeError('Sealed SDK source receipt disagrees with its payload')
    for name in ('source_sha', 'app_sha', 'declared_app_sha'):
        require_sha(source[name])
    for slot in slots:
        metadata = json.loads((package / 'SDK' / slot / 'sdk-build.json').read_text(encoding='utf-8'))
        if (metadata.get('SOURCE_STATE', {}).get('HEAD') != source['source_sha'] or
                metadata.get('APP_SOURCE_STATE', {}).get('HEAD') != source['app_sha']):
            raise RuntimeError(f'SDK source receipt disagrees with the embedded provenance: {slot}')
    return dict(manifestSha256=manifest_hash, sourceReceiptSha256=digest(package / 'source-receipt.json'),
                sourceSha=source['source_sha'], appSha=source['app_sha'], slots=list(slots))


class SDKVersion:
    def __init__(self, output, platform, version):
        if platform not in ('windows', 'macos') or not SESSION_SEGMENT.fullmatch(version):
            raise ValueError('Invalid SDK platform or version')
        self.platform = platform
        self.version = version
        self.family = absolute_directory(Path(output) / 'sdk' / platform)
        self.package = self.family / version
        directory = self.family / 'receipts'
        self.receipt = directory / (version + '.json')
        self.lock = directory / (version + '.lock')

    def read(self):
        if self.receipt.is_symlink() or self.receipt.is_junction() or self.receipt.stat().st_nlink != 1:
            raise RuntimeError('Unsafe SDK delivery receipt')
        record = json.loads(self.receipt.read_text(encoding='utf-8'))
        if record.get('platform') != self.platform or record.get('version') != self.version:
            raise RuntimeError('SDK delivery receipt identity differs')
        return record

    def verified_package(self, repository, run, attempt, artifact):
        if not self.receipt.is_file():
            return None
        record = self.read()
        if record.get('phase') != 'verified':
            return None
        identity = record.get('artifact') or {}
        if (record.get('repository') != repository or record.get('run') != run
                or record.get('attempt') != attempt or identity.get('id') != artifact['id']
                or identity.get('digest') != artifact['digest']):
            raise RuntimeError('Verified SDK cache receipt differs from the selected Actions artifact')
        if package_identity(self.package, self.platform) != record.get('payload'):
            raise RuntimeError('Local SDK cache differs from its verified seal receipt')
        return self.package

    def recover_sealed(self):
        with lock_file(self.lock, wait=True):
            record = self.read()
            if package_identity(self.package, self.platform) != record.get('payload'):
                raise RuntimeError('SDK on disk differs from its seal receipt')
            if record['phase'] == 'sealing':
                record.update(phase='sealed', sealedAt=time.time())
                write_receipt(self.receipt, record)

    def seal(self, stage):
        stage = absolute_directory(stage)
        absolute_directory(self.receipt.parent).mkdir(parents=True, exist_ok=True)
        with lock_file(self.lock, wait=True):
            contents = package_identity(stage, self.platform)
            if identity(stage)[0] != identity(self.family)[0]:
                raise RuntimeError('SDK staging and final version are on different volumes')
            if self.package.exists():
                previous = self.read()
                if previous.get('payload') != contents or package_identity(self.package, self.platform) != contents:
                    raise RuntimeError('A different immutable SDK version already exists')
                if previous.get('phase') == 'sealing':
                    previous.update(phase='sealed', sealedAt=time.time())
                    write_receipt(self.receipt, previous)
                return self.package
            record = dict(schema=1, version=self.version, platform=self.platform, payload=contents,
                          phase='sealing', staging=stage.as_posix(), owner='SDK delivery operations')
            if self.receipt.exists() and self.read().get('payload') != contents:
                raise RuntimeError('A different SDK delivery claim already exists')
            write_receipt(self.receipt, record)
            stage.rename(self.package)
            sync_directory(self.family)
            record.update(phase='sealed', sealedAt=time.time())
            write_receipt(self.receipt, record)
            return self.package

    def begin_upload(self, *, repository, run, attempt, window=DEFAULT_PUBLICATION_WINDOW):
        if window <= 0:
            raise ValueError('SDK publication window must be positive')
        with lock_file(self.lock, wait=True):
            record = self.read()
            if record['phase'] != 'sealed' or package_identity(self.package, self.platform) != record['payload']:
                raise RuntimeError('SDK upload requires the original sealed version')
            now = time.time()
            record.update(phase='uploading', repository=repository, run=run, attempt=attempt,
                          uploadedBy=now + window, nextCheck=now + SCAN_SECONDS)
            write_receipt(self.receipt, record)

    def settle_upload(self, status, *, artifact=None, retrieved=None, error=None):
        with lock_file(self.lock, wait=True):
            record = self.read()
            if record['phase'] not in ('uploading', 'unknown') or status not in ('verified', 'failed', 'unknown'):
                raise RuntimeError('SDK upload has no matching stage')
            if status == 'verified':
                if artifact is None or retrieved is None:
                    raise RuntimeError('Verified SDK upload requires a retrieved package and artifact identity')
                if package_identity(retrieved, self.platform) != record['payload']:
                    raise RuntimeError('Retrieved SDK payload differs from the sealed version')
                if artifact['expiresAt'] < record['uploadedBy']:
                    raise RuntimeError('Artifact retention does not cover the publication window')
            now = time.time()
            record.update(phase=status, artifact=artifact, deliveryError=error, checkedAt=now)
            if status in ('failed', 'unknown'):
                record.update(nextCheck=now + SCAN_SECONDS, publicationDeadlineExceeded=now >= record['uploadedBy'])
            else:
                record.pop('nextCheck', None)
            write_receipt(self.receipt, record)
            return record
