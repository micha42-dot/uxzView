<p align="center"><img src="ügz.jpg" width="400"></p>

# üxzView

üxzView is an image viewer for Windows 10/11, Linux and macOS, built with C++20 and Qt 6. Inspired by IrfanView and nomacs.

**Currently in development.** Prebuilt packages currently target Windows x64 only. You can also build üxzView from source for Linux and macOS; native builds on those platforms still need validation.

<p align="center"><img src="example.jpg"></p>

## Features

- Fast folder browsing, keyboard navigation and image caching.
- Fullscreen viewing with mouse navigation, slideshows and zoom into a selected area.
- Optional fullscreen information in any corner: resolution, DPI, file size and selected metadata.
- Optional, centered thumbnail strip with 1–5 previous and next images.
- Search for editing commands directly from the toolbar.
- Resize, adjust crop selections freely or with preset/custom aspect ratios, rotate, flip, adjust colors and automatic correction.
- Text overlays with live preview and a single-pixel color picker.
- Visual batch processing with reusable profiles, watermarks and conversion reports.
- Ratings, color labels, metadata search and duplicate detection.
- System trash and undo/redo for image edits.
- Configurable screenshots and keyboard shortcuts.
- JPEG, PNG, WebP, TIFF, GIF, APNG, PSD composite images, SVG, RAW and additional plugin-provided formats.
- Multi-page PDF reading with page navigation and image export.
- [Optional 3D viewer](#optional-3d-viewer) for GLB and glTF 2.0 models, with folder navigation and PNG export.
- Built-in jpegli JPEG export and a configurable default save format.
- Configurable handling of unreadable files: skip, show a named error or continue with a black display.
- Multi-page images, animation playback, 16-bit image data and ICC/EXIF/IPTC/XMP support where supported by the format.
- ZIP/CBZ image collections through the optional archive format plugin.
- Offline QR/barcode reading and text recognition from the image or a right-clicked selection, with removable tools and OCR languages.
- Separate image-format and function extensions, with configurable storage folders.
- Optional portable mode for settings, profiles, ratings and extensions beside the app.
- German, English, Korean, Japanese and French interface options.

Format support, test coverage and remaining limitations: [project status](PROJECT_STATUS.md), [format compatibility](docs/FORMAT_COMPATIBILITY.md) and [quality checks](docs/QUALITY.md).

Program files and downloads use the ASCII name `uxzView`. Existing settings and portable profiles retain their `IxView` storage identifiers for compatibility.

## Optional 3D viewer

Starting with **v0.6.4 on Windows x64**, you can open static `.glb` and `.gltf` scenes in a separate window while keeping your current image and edits open. The 3D viewer is a separate download and requires OpenGL 3.3.

1. Drop a model onto üxzView or go to **Options → Manage extensions → Function extensions → üxzView 3D (GLB / glTF)**.
2. Choose **Download and install**. üxzView fetches the matching module from GitHub Releases and verifies its size and SHA-256 checksum. If you dropped a model, it opens automatically without a restart.
3. Drag with the left mouse button to rotate, right-drag to pan and scroll to zoom. Press **W** for wireframe, **← / →** to browse nearby models or **Ctrl+S** to save the view as a PNG.

**Offline installation** — Download `uxzView-3D.ixtool` from the [same release](https://github.com/micha42-dot/uxzView/releases) as your Windows ZIP. Place it beside the top-level `uxzView.exe` without unpacking it, then choose **Install / update** in the extension manager.

Keep external textures and buffers with the model. Animation playback and Draco-compressed meshes are unsupported. See the [3D viewer guide](docs/MODELS.md) for lighting, transparent PNGs, file limits and removal.

## Portable mode

Portable mode is available under **Options → Settings → Save** and takes effect after restarting. Existing user data is copied on first activation and retained in its original location. Move `portable.mode`, `IxView-data` and `tools` together with the app. [Details](docs/PORTABLE.md).

## Build from source

Requirements: C/C++ compilers with C++20 support, CMake 3.24+, Qt 6.8+ (including Qt PDF for PDF reading) and libjpeg-turbo. The Windows SDK bootstrap installs the project's pinned dependencies locally. CMake fetches the pinned jpegli/Highway source archives automatically and verifies their SHA-256 hashes; these are built into the app. No additional runtime installation is needed.

### Windows

With Python 3.14+ installed, run from the project folder:

```powershell
python scripts/bootstrap_sdk.py
python scripts/build_tool_packs.py
./scripts/build.ps1 -Test
python scripts/deploy.py
```

Deployment also builds smaller HEIF/AVIF libraries and a local-file metadata library from pinned sources. Their source archives are downloaded once and cached locally.

To prepare the optional 3D download, use `./scripts/build.ps1 -Test -WithModelPack` at the build step, then run `python scripts/deploy.py` and `python scripts/package.py --model-pack`. Keep the Windows ZIP and the separate `uxzView-3D.ixtool` from the same build together when publishing.

### Linux and macOS

Install Qt and the dependencies listed in the [platform build guide](docs/PLATFORMS.md), then run:

```sh
bash scripts/build.sh -DCMAKE_PREFIX_PATH=/path/to/Qt
```

The guide includes commands for Ubuntu and macOS, optional dependencies and native installation. The shared source code and build workflows are prepared for all three systems; successful native Linux/macOS runs are still outstanding.

## Recognition tools

The Windows package includes QR/barcode reading (ZXing-C++) and text recognition (Tesseract), with English, German, French, Japanese and Korean OCR. Tools live in `tools` beside the application and run only when invoked. You can remove individual tools/languages or change their folder under **Options → Manage extensions → Function extensions**. They work on the whole image or a selection and leave image pixels unchanged. Reinstallation and source builds: [function extensions](docs/TOOL_EXTENSIONS.md).

## Use üxzView as your default image viewer

### Windows 10/11

Run **`register-windows.bat`** in the portable application folder. It finds `uxzView.exe` beside it automatically. If you keep the script elsewhere, edit the `IXVIEW_EXE` path inside it.

üxzView will be registered for your user in **Open with** and **Settings → Apps → Default apps**. Choose üxzView there for the image types you want. Windows requires you to make that final choice yourself.

For a registry file you can inspect or import manually:

```powershell
./register-windows.ps1 -ExecutablePath 'C:\Apps\üxzView\uxzView.exe' -GenerateOnly -RegFilePath './uxzView.reg'
```

Run `unregister-windows.bat` to remove üxzView's registration. If you move the application folder, register its new location again. No administrator rights are needed. [Registration details](docs/FILE_ASSOCIATIONS.md).

### Linux

Install üxzView and its desktop entry using the [build guide](docs/PLATFORMS.md). Your file manager's **Open with** menu can then select üxzView. To set common defaults from a terminal:

```sh
xdg-mime default org.ixview.IxView.desktop image/jpeg image/png image/webp image/gif image/tiff image/bmp
```

### macOS

Place the built `uxzView.app` in Applications and open it once. In Finder, select an image → **Get Info → Open with → üxzView → Change All**. Repeat for each image type you want to associate.

Development: [contributing](CONTRIBUTING.md), [architecture](docs/ARCHITECTURE.md), [tests and maintenance](docs/DEVELOPMENT.md), [stabilization review and remaining work](docs/STABILIZATION_2026-11-02.md).

## License

GPL-3.0-or-later. See [LICENSE](LICENSE). Third-party libraries keep their own licenses; Windows packages include license texts and [corresponding source information](docs/THIRD_PARTY.md).
