"""Build the single Windows/source package pair directly in dist; --release validates source origins."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil
import zipfile
from prepare_github import audit
from source_archive import ROOT, create_source_archive, staged_packages
from runtime_files import release_files, runtime_bin
from dependency_sources import OWN_DLLS
from native_dependencies import validate_notices


def validate_own_runtime(runtime, build=None):
    binary = runtime_bin(runtime)
    build = build if build is not None else ROOT / 'build'
    names = ('uxzView.exe', 'ixrawpreview.dll', 'ixextensions.dll', 'ixpdf.dll', 'imageformats/ixarchive.dll')
    pairs = [(build / name, binary / name) for name in names]
    if binary != runtime:
        pairs.append((build / 'uxzView-launcher.exe', runtime / 'uxzView.exe'))
        if not (build / 'uxzView-launcher.exe').is_file():
            raise RuntimeError('Build the Windows launcher before packaging')
        if any(path.is_file() and path.suffix.lower() == '.dll' for path in runtime.iterdir()):
            raise RuntimeError('Runtime root contains DLLs; run deploy.py again')
    elif (build / 'uxzView-launcher.exe').is_file():
        raise RuntimeError('Deploy the current Windows runtime layout before packaging')
    if not (build / 'uxzView.exe').is_file():
        raise RuntimeError('Build IxView before packaging')
    for built, deployed in pairs:
        name = built.name
        if built.is_file() != deployed.is_file():
            raise RuntimeError(f'Runtime/build artifact set differs: {name}; run deploy.py again')
        if built.is_file():
            with built.open('rb') as source, deployed.open('rb') as target:
                if hashlib.file_digest(source, 'sha256').digest() != hashlib.file_digest(target, 'sha256').digest():
                    raise RuntimeError(f'Runtime differs from current build: {name}; run deploy.py again')


def validate_runtime_inventory(runtime, build=None):
    validate_own_runtime(runtime, build)
    validate_notices(ROOT, runtime)
    dependencies = json.loads((runtime / "dependency-sources.json").read_text(encoding="utf-8"))
    if json.loads((runtime / "runtime-manifest.json").read_text())["unresolved"]:
        raise RuntimeError("Unresolved runtime dependencies")
    files = dict(release_files(runtime))
    actual = {relative for relative, p in files.items()
              if p.suffix.lower() == '.dll' and p.name.lower() not in OWN_DLLS}
    if actual != set(dependencies["runtime_files"]):
        raise RuntimeError("DLL set changed after source inventory")
    with (ROOT / "scripts/sdk-lock.json").open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != dependencies["sdk_lock_sha256"]:
            raise RuntimeError("SDK lock changed after source inventory")
    for relative, entry in dependencies["runtime_files"].items():
        with files[relative].open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() != entry["sha256"]:
                raise RuntimeError(f"Runtime changed after source inventory: {relative}")
    for package in dependencies['packages']:
        custom = package.get('custom_build')
        if custom:
            recipe = ROOT / custom['recipe']
            with recipe.open('rb') as stream:
                if hashlib.file_digest(stream,'sha256').hexdigest() != custom['recipe_sha256']:
                    raise RuntimeError('Custom dependency build recipe changed after deployment')
            with (ROOT/custom['builder']).open('rb') as stream:
                if hashlib.file_digest(stream,'sha256').hexdigest() != custom['builder_sha256']:
                    raise RuntimeError('Custom dependency builder changed after deployment')
    return dependencies


def validate_release(runtime, build=None):
    dependencies = validate_runtime_inventory(runtime, build)
    checked = dependencies.get("source_urls_checked_at")
    if not checked or not 0 <= (datetime.now(timezone.utc) - datetime.fromisoformat(checked)).total_seconds() < 86400:
        raise RuntimeError("Run dependency_sources.py --refresh-urls (unchanged runtime) or --check-urls; source availability check older than 24 hours")


def package(release=False, build=None, runtime=None, model_pack=False):
    audit()
    version = re.search(r"project\(IxView VERSION ([0-9.]+)", (ROOT / "CMakeLists.txt").read_text())[1]
    runtime = runtime if runtime is not None else ROOT / "dist/uxzView"
    if not (runtime / "uxzView.exe").is_file():
        raise RuntimeError("Run deploy.py before packaging")
    files = list(release_files(runtime))
    for relative, _ in files:
        if Path(relative).name.lower() in {'uxzview3d.exe', 'qt6opengl.dll', 'qt6openglwidgets.dll', 'uxzview-3d.ixtool'}:
            raise RuntimeError('3D belongs in the separate download: ' + relative)
    runtime_bytes = sum(path.stat().st_size for _, path in files)
    viewer_bytes = sum(path.stat().st_size for relative, path in files if not relative.startswith("tools/"))
    tool_bytes = runtime_bytes - viewer_bytes
    if viewer_bytes > 160_000_000 or tool_bytes > 25_000_000:
        raise RuntimeError(f'Windows size budget exceeded (viewer/PDF 160 MB, tools 25 MB): {viewer_bytes}, {tool_bytes} bytes')
    if release:
        validate_release(runtime, build)
    else:
        validate_own_runtime(runtime, build)
    with staged_packages(runtime.parent) as destination:
        write_packages(destination, runtime, files, version, runtime_bytes, tool_bytes, release,
                       (build or ROOT / 'build') / 'model-pack' if model_pack else None)
    print(f"Windows packages: {runtime.parent}; version {version}; runtime {runtime_bytes/1e6:.2f} MB")


def write_packages(destination, runtime, files, version, runtime_bytes, tool_bytes, release, model_dir=None):
    source = create_source_archive(destination / "uxzView-source.zip")
    binary = destination / "uxzView-win64.zip"
    with zipfile.ZipFile(binary, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for relative, path in sorted(files):
            archive.write(path, "uxzView/" + relative)
        archive.write(source, source.name)
    assets = [binary, source]
    if model_dir:
        entry = json.loads((model_dir / 'entry.json').read_text(encoding='ascii'))
        model = destination / 'uxzView-3D.ixtool'
        shutil.copyfile(model_dir / model.name, model)
        digest = hashlib.sha256(model.read_bytes()).hexdigest()
        if (entry['version'] != version or entry['bytes'] != model.stat().st_size or entry['sha256'] != digest
                or entry['packageUrl'] != f'https://github.com/micha42-dot/uxzView/releases/download/v{version}/{model.name}'
                or digest.encode('ascii') not in (runtime_bin(runtime) / 'ixextensions.dll').read_bytes()):
            raise RuntimeError('The 3D download does not match the deployed extension manager')
        assets.append(model)
    if release:
        for name in ["SOURCES.md", "dependency-sources.json"]:
            target = destination / name
            shutil.copy2(runtime / name, target)
            assets.append(target)
    sums = []
    manifest = {}
    for path in assets:
        with path.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        sums.append(f"{digest}  {path.name}")
        manifest[path.name] = {"bytes": path.stat().st_size, "sha256": digest}
    (destination / "SHA256.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    (destination / "SHA256SUMS.txt").write_text("\n".join(sums) + "\n", encoding="utf-8")
    if not release:
        return
    optional_model = ('- **Optional 3D viewer** for GLB/glTF. Choose Options → Manage extensions → Function extensions '
                      '→ üxzView 3D → Download and install, or install `uxzView-3D.ixtool` offline.\n') if model_dir else ''
    notes = f"""# üxzView {version}

An image viewer inspired by IrfanView and nomacs. Previously named IxView; existing profiles remain compatible.

## Downloads

- **Windows x64:** `uxzView-win64.zip`. Ready-to-use runtime: {runtime_bytes/1e6:.2f} MB, including {tool_bytes/1e6:.2f} MB of offline recognition tools and five OCR languages. Targets Windows 10 version 1809 and newer; tested locally on Windows 11. This development build is unsigned.
{optional_model}- **Source:** `uxzView-source.zip`, with Windows/Linux/macOS build instructions in `docs/PLATFORMS.md`. Prebuilt releases currently target Windows only.
- **Third-party sources:** `SOURCES.md` links the corresponding source packages; `dependency-sources.json` records DLL hashes, package versions and custom codec builds.
- **Included tools:** QR/barcode reading and Tesseract OCR are ready to use from `uxzView/tools`, with English, German, French, Japanese and Korean. All tools/languages remain removable. Separate `.ixtool` assets support reinstallation.
- **Integrity:** `SHA256SUMS.txt` covers the release downloads. `uxzView-tools-SHA256SUMS.txt` covers the recognition tools.

## Changes and validation

See `CHANGELOG.md` for the included changes. `docs/PERFORMANCE.md` records measured performance changes and their scope; `docs/QUALITY.md` and the review reports record test evidence and remaining gaps. Packaging validates runtime/source integrity; it does not itself establish successful tests on every supported platform.

Native Windows 10, Linux and macOS validation remains outstanding. Complete camera metadata preservation, calibrated monitor profiles and broad desktop/DPI testing are not established. Format availability does not guarantee every variant. GPL-3.0-or-later; third-party libraries retain their licenses.
"""
    (destination / "release-notes.md").write_text(notes, encoding="utf-8")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--release", action="store_true", help="Validate runtime/source origins and generate release notes")
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build')
    parser.add_argument('--stage', type=Path, default=ROOT / 'dist/uxzView')
    parser.add_argument("--model-pack", action="store_true", help="Publish the 3D viewer as a separate .ixtool")
    args = parser.parse_args()
    package(args.release, args.build_dir.resolve(), args.stage.resolve(), args.model_pack)
