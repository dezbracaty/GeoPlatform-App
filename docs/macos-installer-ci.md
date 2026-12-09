# macOS Installer in Build Installer

The existing manual `build-installer.yml` defaults to Windows. Select `macos`
to use `self-hosted/macOS/ARM64/gplatform-app-macos-shared-source`, `universal_release` and
`GPlatform_installer`. Windows keeps its existing control ref, launcher and
Release preset. The Mac job accepts the control ref or the isolated
`test/macos-shared-source` workflow ref; other refs do not run it.

Both Mac Runner services configure the same absolute `GPLATFORM_CI_SOURCE_ROOT=S`
and `GPLATFORM_MACHINE_BUILD_LOCK`. The host product checkout is `S`, the clean
App checkout is `S/App`, and the SDK Git/LFS checkout is `S/SDK`. Keep `S` outside
the Actions control checkout and add only `/SDK/` to the host's local
`.git/info/exclude`. No separate Installer or SDK source-root variable is used. Pass frozen full
App and SDK commit SHAs for reproducible acceptance; the selected App must
include the Mac CI receipt and cleanup targets. Only the two Mac Release LFS
slots are downloaded. Existing compatible CMake build trees and download
caches are reused by the normal presets.

The Mac control checkout and its pinned guard live only below
`GITHUB_WORKSPACE/.mac-installer-control`. The Action's
`GPLATFORM_CI_CONTROL_ROOT` points at that checkout for its Python scripts.
Actions may clean this owned child directory; historical sibling checkouts,
build caches and uncommitted files in the Runner root are outside that cleanup.
The Windows control layout is unchanged.

The Runner supplies `Qt6_DIR`, `GPLATFORM_MACHINE_BUILD_LOCK` and its normal
Python/CMake/Ninja PATH. The workflow reads the existing `mac_lease` and
`owned_popen` implementation from the pinned App guard revision used by SDK
Update. The physical lease covers source selection, CMake, artifact upload and
cleanup. Cancellation addresses only the owned task process; no desktop idle
check or unrelated process cleanup is performed.

Python selects the two source commits, calls CMake configure/build, validates
the current task receipt and Universal audit, then returns the existing Action
artifact contract. CMake invalidates the previous DMG/audit before packaging.
`ci-installer.json` records the task identity and new DMG SHA-256. The cleanup
target removes only that task's deployed Universal App and interrupted
assembly directories, while retaining its DMG, receipts and local build logs.
Thin build trees remain available for reuse. A mismatched owner or redirected
output cannot be claimed or removed.

The Action uploads only `ci-summary.json` unless the existing repository
variable `GPLATFORM_PUBLIC_INSTALLER_ARTIFACTS` is exactly `true`. The Mac path
does not set that variable. The public summary contains status, App/SDK SHAs,
DMG SHA-256, architectures and binary count, without local paths or logs.
The retained DMG can be verified and mounted read-only on the same Mac after
the run. Signing is the existing local ad-hoc signing; this job does not add
Developer ID signing or notarization.

Mac Installer and Regression share the same upload retry loop. A failed upload
is retried at most three more times, after 5, 10 and 20 seconds, using the same
produced files; CMake is not repeated for an upload retry. Each attempt records
its outcome and a redacted failure reason. Four failed calls leave delivery
failed and still run the existing finish/cleanup path. Windows keeps one call.
Run Regression accepts optional `macos_cases` IDs through the existing Journal
workbench selection; an empty selection retains the default full regression.

Run receipt/cleanup tests locally with:

```sh
python3 -B -m unittest discover -s tests -p test_mac_installer_ci.py -v
python3 -B -m unittest discover -s tests -p test_mac_artifact_retry.py -v
```
