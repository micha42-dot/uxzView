# Development workflow

Build from [PLATFORMS.md](PLATFORMS.md) and read [ARCHITECTURE.md](ARCHITECTURE.md) before changing ownership or persistence. The supported scripts use Ninja single-configuration builds: `build` on Windows, normally `build/native` elsewhere.

## Choose the component

| Change | Start here | Regression evidence |
| --- | --- | --- |
| PDF | `modules/pdf_reader.cpp`, `cmake/PdfPluginIsolation.cmake` | Lazy loading, bounded pages/thumbnails, multiple page sizes, invalid input and source-preserving image export. |
| Decode/metadata/color | `core/image_loading.*`, `codec_registry.*`, `metadata.*`, `processing.*` | Small fixtures, precision/ICC/alpha comparisons, quality suite. |
| View/selection/fullscreen | `ui/image_view.*`, `platform_support.*` | Pixel/fit checks and native DPI/window tests. |
| Appearance/dialogs | `ui/appearance.*`, `dialog_layout.h`, [UI_STYLE.md](UI_STYLE.md) | Live theme changes retain pixels/selection/zoom; multilingual/DPI dialog reachability. |
| Live language | `core/localization.*`, `ui/interface_language.*` | Concurrent readers; window/fullscreen state, edits/Undo, stable actions/search rows and explicit numeric locales. |
| Loading/navigation | `ui/main_window.*`, `document_activity.h`, `directory_index.*` | Queued navigation, stale results, failed reads, unsaved-edit policy. |
| Pixel history/memory | `core/document_history.*`, `image_memory.*` | Undo/Redo transitions, source reconciliation, selection/precision, shared-buffer costs and combined budgets. |
| Save/files/batch | `main_window_files.cpp`, `file_operations.*`, `batch_plan.cpp`, `batch_pipeline.*` | Conflicts, cancellation, rollback, source preservation. |
| Recognition | `recognition_input.*`, `tool_store.*`, `tool_dialog.cpp` | Selection/alpha export, real process, cancellation, removal/leases. |
| Packages/storage | `app_storage.*`, `extension_storage.*`, `scripts` | Corrupt/legacy state, relocation, privacy, archive integrity. |

Qt suites are in `tests/test_ixview.cpp`, `quality_ixview.cpp`, `storage_ixview.cpp`, `file_operations_ixview.cpp`, `extensions_ixview.cpp`, `workflow_ixview.cpp`, `maintenance_ixview.cpp` and `ui_quality_ixview.cpp`. The workflow suite covers navigation, modal file operations and related preview/export regressions; maintenance isolates history budgets, resource lifetimes and JPEG/archive guards. The UI quality suite covers palette contrast, compact histogram/extension layouts, literal information values, accessible field names and stable image status. Add tests to the suite that owns the behavior. For a substantial new component, prefer a dedicated test source/target over growing the main test translation unit indefinitely. Test observable results and failures rather than mirroring implementation branches.

## Build and verify

File operations carry applied state independently of catalog warnings. Keep
file work on workers and invalidate only affected cache paths. There is no file
journal or file-operation Undo. Preserve pixel Undo/Redo. Batch output uses the
same atomic encoder as Save; cancellation/source checks run before commit.
Do not recreate a second staged-file installation/backup subsystem.

Wait for builds to finish before running tests. UI suites run sequentially and may move/focus windows; avoid competing desktop tests.

```powershell
$env:PATH="$PWD/.deps/sdk/ucrt64/bin;$env:PATH"
cmake --build build --parallel 4
python scripts/validate.py --suite core --require-assets
```

`--require-assets` makes missing real RAW fixtures/tool packs fail instead of skip. Prepare these explicitly with `scripts/fetch_quality_fixtures.py` and `scripts/build_tool_packs.py`. The validator never downloads, builds or installs. Core validation runs Python checks and CTest; logs and `validation-summary.json` record commands, platform, return codes, timings and success. Without required assets, inspect skips in individual Qt reports.

On an interactive Windows desktop:

```powershell
python scripts/validate.py --suite native --require-assets
# Or run core and native checks in order:
python scripts/validate.py --suite all --require-assets
```

This covers recognition, document/file transactions, toolbar/selection behavior, fullscreen navigation and DPI at 100/125/150/200%. It replaces the local-only `build/run-native-*.py` helpers. The Windows 10 workflow uses the same runner after verifying the actual OS version. Windows Server CI does not establish Windows 10 desktop compatibility.

On Linux/macOS, with the configured native toolchain:

```sh
python3 scripts/validate.py --build-dir build/native --suite core
```

The Windows native suite is unavailable there. Perform the platform checks in the build guide and record the desktop, Qt version and gaps. Native Linux/macOS runs have not yet been established locally.

Desktop CI configures with `IX_REQUIRE_FULL_FEATURES=ON`; Windows build scripts
expose this as `-RequireFullFeatures`. This rejects a missing Exiv2, LibRaw or Qt
Network dependency at configure time. Keep this check in release preparation.
Deliberately reduced builds leave it off and can use `IX_ENABLE_METADATA=OFF`,
`CMAKE_DISABLE_FIND_PACKAGE_Qt6Network=TRUE` and `BUILD_TESTING=OFF`.
Native Qt deployment receives prefix-relative installed module paths on Windows
and macOS. On Linux it scans build modules whose SDK RUNPATH can still resolve
optional dependencies; the installed modules retain their relocatable RUNPATH.
Run `scripts/verify_native_modules.py` after deployment (on Unix, pass
`--stage dist/native` and remove SDK library environment variables first).
It resolves both modules and their exports without invoking UI/tool functions.
On macOS it uses the app's `--probe-modules` diagnostic so dyld resolves
`@executable_path` from the actual bundle executable, not Python. This command
is also available directly on Windows/Linux and exits before profile setup.
CTest declares all suites serial and limits each to 300 seconds; parallel
CTest invocation must not overlap their profile/GUI state. Native install,
package and module-loader logs are retained and included in failure diagnostics.

Targeted regressions can run directly:

```powershell
./build/ixview_tests.exe previewCancellationDropsQueuedWork -platform offscreen
./build/ixview_extension_tests.exe recognitionPreparationPreservesPixelsAndFiles -platform offscreen
python -m unittest discover -s tests -p "test_release_validation.py" -v
```

CTest keeps complete QtTest text and JUnit reports in the build directory. The
QtTest file loggers do not also write their contents to CTest's captured stdout.
After a failure, run `python scripts/report_test_logs.py --build-dir build/native`
(or `--build-dir build` on Windows). This prints every retained suite report and CTest's
`Testing/Temporary/LastTest.log`, including partial reports after a crash.
Desktop CI prints these on failure and uploads all `*test-results.*` plus CTest
logs even when compilation or testing fails. Inspect `workflow-test-results.txt`
before diagnosing a workflow-suite failure from its exit code alone.

Python release fixtures use self-cleaning platform temporary directories. Qt
test images and capability data go into `test-output` in the selected build directory. UI save-dialog tests must use
isolated destinations, select the Qt file-name editor explicitly, and submit
only once; do not silence application overwrite warnings to automate a test.
On macOS, Qt's About box can be modeless, so observe and close its visible window
asynchronously rather than expecting `activeModalWidget()` or a blocking call.
QMessageBox titles are ignored on macOS, including widget dialogs. Match the
expected content, icon and buttons instead; retain titleless regression cases.
Native CI also uploads `configure.log` and `build.log` so compiler failures
remain diagnosable before CTest creates reports.
Installed macOS smoke checks use the bundle's Cocoa platform; the SDK's
offscreen plugin is not shipped in a normal macOS bundle. Keep the package
check independent of SDK plugin/library paths and retain both startup logs.
The installed Linux package similarly uses its shipped XCB backend under
`xvfb-run -a`, with `xvfb` and `xauth` installed on the CI host. Build-tree CTest
continues to use the SDK's offscreen plugin. `test_native_smoke.py` executes
the actual workflow block with isolated display/app stand-ins and checks both
platform branches, failure statuses and diagnostic files. These shell checks
are simulations, not native desktop validation. Temporary paths in assertions
must account for canonical aliases such as macOS `/var` and Windows 8.3 names.
For filesystem fixtures, flush writes before assigning timestamps and verify
the stored timestamp after closing. A compressed image's changed dimensions
do not guarantee changed byte length or a distinct native file revision.

## Diagnose and measure

Set `IX_PROFILE_SAVE=1` to log separate timings for save dialog preparation and
encoder discovery and warmup. Compare cold processes on the same Qt platform.

For intermittent first-image delays, use
`python scripts/measure_first_open.py --platform windows --samples 3` on Windows
or omit `--platform` for offscreen diagnostics. It preserves per-process logs,
partial reports and the last checkpoint on failure, kills a timed-out process
after 40 seconds and stops further samples. Images and output location can be
selected with `--image` (repeatable) and `--output`. It enables stage tracing in
child processes, not in the calling shell. These traced, nonactivating-window
runs are diagnostics rather than a direct comparison to earlier untraced
benchmarks. Keep the raw evidence for failures as well as successes.

The default benchmark starts timing in an already-running empty window.
Add `--startup` to open once per process without the 200 ms settling delay.
The report includes application construction, setup, window construction,
show time and elapsed time from entry into the benchmark to first image paint.
The following second is monitored with a 5 ms GUI timer. The largest observed
gap includes normal timer jitter. This benchmark uses an isolated profile
and skips production storage migration and extension initialization.

For delays before the actual viewer window appears, enable `IX_PROFILE_IMAGE_LOAD=1` and
`QT_FORCE_STDERR_LOGGING=1` on the actual application and retain stderr.
`ix-startup` now separates initialization/window setup from image-worker stages;
the clock starts at `main()`, excluding earlier DLL loading. See the
[startup/clipboard review](STARTUP_CLIPBOARD_2026-11-03.md) for the native
regression command, controlled contention test and remaining cold-start limits.

Toolbar artwork lives in `src/ui/icons.cpp`: original 24-unit vectors with rounded 1.25-unit strokes and roughly 18-unit silhouettes. Keep counters open at the smallest 20 px setting; distinguish related commands by shape, not color. Use the desktop palette for active/disabled states and retain the DPI-aware pixmap cache. Bump its artwork revision when changing paths. The existing `outlineIconsAndZoomSemantics` check produces `tests/output/icon-set.png` in light/dark colors and checks 20/24/28/32 px at 100/125/150/200 percent scaling; inspect it alongside the `renderUi` toolbar capture. The image placeholder stays at most 32 logical pixels, centered in larger thumbnail canvases; its raster cache revision is `v5`. Keep icon keys stable so action wiring and accessibility names remain intact. [UI_STYLE.md](UI_STYLE.md) records field, focus and status-bar conventions.

- Preserve a small reproducible fixture and record dimensions, format, profile and the triggering command sequence.
- For stale results/lost edits, inspect the activity phase, worker mode and generation. Fix ownership/transition problems instead of merely hiding a command.
- For fullscreen timing, set `IX_PROFILE_TRANSITIONS=1` for a native test, then unset it. Logs include snapshot, cover-ready, restore and total times. Compositor timing is not a visual guarantee.
- Use `ixview_benchmarks` and [PERFORMANCE.md](PERFORMANCE.md) for speed work. Retain before/after builds, alternate equivalent runs, distinguish cold/warm caches and avoid simultaneous builds/tests. Report regressions too.
- Keep generated logs and test fixtures in the selected build directory. Keep private images and profiles outside commits.

For directory-filter measurements, use:

```powershell
./build/ixview_benchmarks.exe build/directory-filters.json --profile-directory-filters -platform offscreen
```

This creates an isolated 10,000-file mixed-format fixture and measures full
directory snapshots with one/all extensions and optional newest-file lookup.
Fixture setup and image decoding are excluded. See the
[filter review](DIRECTORY_FILTER_REVIEW_2026-10-31.md) for matching-result hashes,
Qt compatibility checks and the before/after limits.

For image-result lifetime measurements, the maintenance executable supports:

```powershell
./build/ixview_maintenance_tests.exe build/memory.json --profile-memory -platform offscreen
$env:IX_AUDIT_MEMORY_CYCLES='30'
./build/ixview_maintenance_tests.exe build/memory-30.json --profile-memory -platform offscreen
Remove-Item Env:IX_AUDIT_MEMORY_CYCLES
```

It generates a controlled 24-MP PNG under `build/audit-fixtures`, disables document
and thumbnail caches in an isolated profile, and replaces each loaded image with
a tiny clipboard image. Windows reports private/working-set counters; all hosts
check buffer sharing. This is a specific ownership workload, not whole-app leak
proof. Keep benchmarks separate from compilation and desktop tests.

## Workspace housekeeping

Keep the configured build, installed SDK, custom HEIF/AVIF builds, tool-pack build inputs and real RAW fixtures for fast incremental work. Disposable outputs include old probe executables/scripts, duplicate test checkouts/install trees, generated benchmark image folders and abandoned test directories. Retain reports/raw measurements that support published findings. SDK binary-package downloads in `.deps/cache` can be discarded after installation; `bootstrap_sdk.py` downloads missing packages again. Keep pinned third-party source archives and the current release assets, including optional packs under `dist/tools`. Personal portable profiles, tools and settings are not build debris. Verify resolved paths before recursive deletion and never follow links out of the workspace.

Initial dependency provenance needs the locked binary archives. For an unchanged, previously mapped runtime, `dependency_sources.py --refresh-urls` revalidates all runtime/SDK/recipe hashes and checks upstream source availability without those downloads. See [RELEASING.md](RELEASING.md) for restoring the preceding inventory after deployment. Source-check freshness is not bypassed.

## Release and dependency changes

`scripts/prepare_release.ps1` builds the seven pinned tool packs before Windows deployment. Ordinary Windows CI also prepares these packs. Canonical outputs are `dist/uxzView`, `dist/uxzView-win64.zip` and `dist/uxzView-source.zip`; no nested release directory is needed.

After runtime changes, redeploy and run `scripts/verify_portable.py`. It checks the bundled libraries without SDK paths and exercises moved portable storage/tools. Refresh source verification using `scripts/dependency_sources.py --check-urls`, then use `scripts/package.py --release`. Do not package while portable verification has temporary test binaries installed.

For new dependencies, update lock/recipe, license/source inventory, deployment closure and size budget together. Recognition engines stay in separate processes and start only on explicit use. Format modules follow existing compatibility rules. Publish binaries as release assets.

## Finish a change

Describe the concrete behavior and actual verification in the PR. Update the focused documentation when a storage key, protocol, command or build step changes; keep README focused on users. Record unfinished structural work in the architecture map/critical review. Do not claim native platforms or image variants passed when only synthetic/offscreen checks ran.
