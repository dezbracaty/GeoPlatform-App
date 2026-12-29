# Installer and Regression workflows on macOS

Build Installer and Run Regression default to `platform=windows` and
`runner=auto`. With `auto`, Windows uses `gplatform-cmake-app-115` and
macOS uses `gplatform-app-macos-shared-source`. Select `windows-115` or
`macos-shared` to choose the machine explicitly. The workflow rejects a
platform/runner mismatch before scheduling any self-hosted job.
Mac Installer uses `cmake --workflow --preset installer`.
Windows uses the protected launcher and Release preset.
Both platforms accept only the workflow control ref configured by
`GPLATFORM_CONTROL_REF` (`refs/heads/3dprinter`); other refs do not run the jobs.

Both Mac Runner services configure the same absolute `GEOPLATFORM_CI_SOURCE_ROOT=S`
and `GEOPLATFORM_MACHINE_BUILD_LOCK`. The host product checkout is `S`, the clean
App checkout is `S/App`, and the SDK Git/LFS checkout is `S/SDK`. Keep `S` outside
the Actions control checkout and add only `/SDK/` to the host's local
`.git/info/exclude`. No separate Installer or SDK source-root variable is used. Pass frozen full
App and SDK commit SHAs for reproducible acceptance; the selected App must
include the Mac CI receipt and cleanup targets. Only the two Mac Release LFS
slots are downloaded. Existing compatible CMake build trees and download
caches are reused by the normal presets.

The Mac control checkout and its pinned guard live only below
`GITHUB_WORKSPACE/.mac-installer-control` (Installer) or
`GITHUB_WORKSPACE/.mac-regression-control` (Regression). The Action's
`GEOPLATFORM_CI_CONTROL_ROOT` points at that checkout for its Python scripts.
Actions may clean this owned child directory; historical sibling checkouts,
build caches and uncommitted files in the Runner root are outside that cleanup.
The Windows control layout is unchanged.

The Runner supplies `Qt6_DIR`, `GEOPLATFORM_MACHINE_BUILD_LOCK` and its normal
Python/CMake/Ninja PATH. The workflow reads the existing `mac_lease` and
`owned_popen` implementation from the pinned App guard revision used by SDK
Update. The physical lease covers source selection, CMake, artifact upload and
cleanup. Cancellation addresses only the owned task process; no desktop idle
check or unrelated process cleanup is performed.

The current [Installer](../.github/workflows/build-installer.yml) and
[Regression](../.github/workflows/run-regression.yml) Actions require `app_ref`
and `sdk_ref` with no defaults. Regression defaults `test_assets_ref` to `main`
and accepts a branch or full commit SHA as an override.
`--ref` selects the workflow control revision, not the product App.
[run_task.py](../scripts/ci/run_task.py) forwards these fields to the shared
CMake initializer as `APP_REF`, `SDK_REF` and, only for Regression,
`TEST_ASSETS_REF`. Both workflows accept optional `libslicer_ref`, forwarded as
`LIBSLICER_REF`; empty uses the selected App gitlink. CMake starts in the fixed
control checkout and configures/builds the selected product in `S/App`.

Python calls CMake configure/build, validates
the current task receipt and Universal audit, then returns the existing Action
artifact contract. CMake invalidates the previous DMG/audit before packaging.
`ci-installer.json` records the task identity and new DMG SHA-256. The cleanup
target removes only that task's deployed Universal App and interrupted
assembly directories, while retaining its DMG, receipts and local build logs.
Thin build trees remain available for reuse. A mismatched owner or redirected
output cannot be claimed or removed.

The Action uploads only `ci-summary.json` unless the existing repository
variable `GEOPLATFORM_PUBLIC_INSTALLER_ARTIFACTS` is exactly `true`. The Mac path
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
Run Regression runs the full Journal plan on either platform. For targeted
replay, select scenes in the Journal workbench or use `tools/run_acceptance.py`.

## Optional CMake source selection (Windows and Mac)

The standalone App [CMake entry](../CMakeLists.txt) and
[GeoPlatformBuildInputs.cmake](../cmake/GeoPlatformBuildInputs.cmake) support the
same environment inputs on both platforms. At top-level configure, any nonempty
ref below enables selection; with all four unset or empty, the existing local
App configure path is unchanged. These are environment variables, not `-D` cache
options, and do not select the host's SDK producer sources.

| Environment input | Selection when this mode is enabled |
| --- | --- |
| `APP_REF` | Branch or full commit SHA for `S/App`; empty uses the configuring control checkout's **HEAD**, not the existing product checkout. |
| `SDK_REF` | Branch or full commit SHA for `S/SDK`; empty uses CMake `GEOPLATFORM_SDK_ROOT`, then the same environment variable, and fails if neither is supplied. There is no platform-branch or same-name-branch fallback. |
| `LIBSLICER_REF` | Branch or full commit SHA for `S/App/ThirdParty/OrcaSlicer`; empty uses the **selected App's** OrcaSlicer gitlink. SDK compatibility checks still apply to an override. |
| `TEST_ASSETS_REF` | Explicit branch or full commit SHA for `S/App/tests/TestAssets`; unset or empty leaves assets untouched, with no download or platform fallback. Regression supplies its workflow input, which defaults to `main`. The runner rejects blank refs. |
| `GEOPLATFORM_CI_SOURCE_ROOT` | Product root `S`; when not supplied, `S` defaults to `<control CMAKE_BINARY_DIR>/S`. This variable alone does not enable selection. |

Run from a fixed App control checkout, separate from `S/App`; CMake never
switches the control checkout. It checks existing App/Orca sources and the SDK
checkout it will select for modifications before switching, then pins selected
refs to detached commits. Explicit TestAssets selection validates the trusted
checkout, refuses local changes, materializes Git LFS and passes the resolved
`GEOPLATFORM_TEST_ASSETS_SHA` to the selected App and regression report. Historical
App TestAssets gitlinks do not override this selection. Without an explicit ref,
`TestAssetsReady` only validates existing assets and fails clearly if missing;
an old SHA environment value never authorizes preparation. The selected
App configures with its original preset, with the four refs removed from child
commands to prevent recursive selection. Products stay in `S/App`'s preset
directories, while the control build tree only relays existing targets.

For example, replace the paths and full SHAs, provide the normal Qt/toolchain
environment, and run from the fixed control App checkout on Mac:

```sh
export GEOPLATFORM_CI_SOURCE_ROOT='/absolute/product/S'
export APP_REF='<full-app-sha>'
export SDK_REF='<full-sdk-sha>'
export LIBSLICER_REF='' # use the selected App gitlink
cmake --workflow --preset installer
# Or, for regression with the same selected inputs:
export TEST_ASSETS_REF='<full-test-assets-sha>'
cmake --workflow --preset regression
```

Windows uses the same variable names (set with `$env:NAME = 'value'` in an MSVC
PowerShell session), explicit `Qt6_DIR`, and the same `installer` workflow. Both platforms retain the `regression` workflow:
configure `regression`, build `regression`, then build `regression-check`
(`GeoPlatform_regression`, native CTest followed by Journal). Installer retains
`GeoPlatform_installer` and `GeoPlatform_installer_cleanup`. On Mac, Universal builds
both `release-arm64` and `release-x86_64` and writes `build-installer/GeoPlatform.dmg`.
Regression enables tests on the native `release-<arch>` tree and writes native results
to `build-<arch>-Release/Testing/`. Windows writes the installer to
`build-Release/installer-stage/package/` and native test results to `build-regression/Testing/`.
Journal results are in `output/regression/` on both platforms, below the selected App.

An empty discovery records a Journal `no_scenarios` skip and fails the workflow.
CI requires a fresh receipt, passing native results, and a nonempty Journal plan
completed in full. Explicit macOS selections produce diagnostic evidence and
cannot pass the full workflow. Installer receipts resolve to the actual selected
App's product tree. Thin DMGs are in its appropriate Release tree's `installer-stage`.

Record `GEOPLATFORM_SELECTED_APP`, `GEOPLATFORM_SELECTED_LIBSLICER` and
`GEOPLATFORM_SELECTED_SDK` from configure output, with their source paths; these
are the actual resolved SHAs, not the requested branch names. An external SDK
file package is reported as `package`, so retain its SDK manifest identity
instead of inventing a Git SHA. Freeze full SHAs for repeatable acceptance.

## Verification boundary

Existing Mac compilation and DMG packaging evidence covers build/deployment
and packaging only. The runtime gap with the old SDK remains unresolved;
successful packaging does not establish App startup, business behavior or a
passing full regression. Installer installation/upgrade/uninstall, Developer ID
signing and notarization remain separate validation scopes.
