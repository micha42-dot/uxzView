# Optional 3D viewer

## Install on Windows x64

Open **Options → Manage extensions → Function extensions**, select **üxzView 3D (GLB / glTF)** and choose **Download and install**. You can also drop a model onto üxzView, pass its path to the launcher or select the **3D extension** filter in **Ctrl+O**. This opens the manager with the module selected. Installation or activation from this prompt continues opening the original model automatically. Closing the prompt cancels the request. No restart is required.

The download starts only after a click. The Windows release pins the matching GitHub release asset, size and SHA-256 digest. The link becomes available when the release is public. For offline installation, put the matching `uxzView-3D.ixtool` next to the top-level `uxzView.exe` and choose **Install / update**. The same size and digest checks apply. The generic **Install local package** option also supports manually selected packages from trusted sources.

The extension uses the configured tool folder and shares the host's Qt runtime. Its own executable and two OpenGL libraries live together in the tool folder. Disable or remove the extension in the same tab. Close 3D windows before removing it. Once enabled, the default open filter also includes 3D files. The viewer opens in a separate process and leaves the current image and edits in place. Models stay out of image browsing, slideshows and batch conversion.

## Controls

| Action | Control |
| --- | --- |
| Rotate, pan, zoom | Left drag, right or middle drag, wheel |
| Fit and reset | Double-click or Home |
| Previous or next model in this folder | Left or right arrow |
| Toggle up to five thumbnails | V |
| Toggle wireframe | W |
| Enter or leave fullscreen | F11, Esc to leave |
| Save the current view as PNG | Ctrl+S |

Choose Studio, Daylight or Neutral lighting. Select Transparent for PNGs with an alpha channel. A command-line snapshot uses a transparent background at 960 × 640 pixels and replaces the specified output PNG.

```powershell
# From the default Windows installation folder with the extension enabled
$env:PATH = "$PWD\bin;$env:PATH"
$env:QT_PLUGIN_PATH = "$PWD\bin"
$version = (Get-Content .\tools\tools.json -Raw | ConvertFrom-Json).packages.'uxzview-3d'.version
& ".\tools\uxzview-3d\$version\bin\uxzView3D.exe" --snapshot "model.glb" "preview.png"
```

## Scope

The helper needs a desktop OpenGL 3.3 driver. Its controls are available in German and English. It displays the default static scene, triangle meshes, strips and fans, node transforms, normals, vertex colors, base colors and PNG/JPEG base-color textures using the first UV set. Materials use approximate lighting. Overlapping translucent surfaces may appear in the wrong order. Models without color information use neutral shading.

Embedded data and relative files inside the model folder or its subfolders are supported. Keep external buffers and textures with the model. Network URLs, absolute resource paths and parent directory references are rejected. Each load has a 256 MiB input budget including external files and decoded base64 data, a 32 MiB JSON limit, and a geometry budget of 256 MiB or 8 million triangles, whichever is reached first. Indexed meshes with normals share their vertices. Base-color images used by the active scene share up to 33,554,432 pixels with a maximum side of 8192. The viewer scales images down to fit and marks reduced or unreadable textures in the status bar. Thumbnails have a separate limit of 1,048,576 pixels and 512 per side. Unreadable image data or PNGs requiring more than 256 MiB of temporary pixel storage fall back to the material color. Decoded scene and graphics memory use can exceed the input budget.

Animation playback, skinning, morph targets, sparse accessors, Draco, meshopt compression, KTX textures, advanced material maps and 3D editing are outside the current scope.

## Build and deployment

The CMake option `IX_MODEL_VIEWER` defaults to `OFF`. Enable it with Qt OpenGLWidgets installed. After preparing the Windows SDK and tool packs as described in the [README](../README.md), run in PowerShell from the project root.

```powershell
$sdk = "$PWD\.deps\sdk\ucrt64"
$env:PATH = "$sdk\bin;$env:PATH"
cmake -S . -B build/glb -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$sdk" -DIX_MODEL_VIEWER=ON -DBUILD_TESTING=ON
cmake --build build/glb
python scripts/deploy.py --build-dir build/glb --stage build/glb/package/uxzView
python scripts/package.py --build-dir build/glb --stage build/glb/package/uxzView --model-pack
```

The Windows packaging command produces `uxzView-3D.ixtool` alongside the Windows and source archives. The ZIP excludes the helper and both OpenGL DLLs. The extension manager contains only the generated catalog entry. Use the same build for the manager and its asset. Publish both in the GitHub release tagged `v<project version>`. A rebuild can change the pinned digest. The Windows release workflow prepares both assets automatically. Source builds on other platforms still use the standalone helper beside the viewer.

## Verification

Run `ctest --test-dir build/glb -R ix_model_tests --output-on-failure` for parser tests. For the native rendering check, build the additional target `ix_model_ui_tests`, set `$env:QT_PLUGIN_PATH = "$sdk\share\qt6\plugins"` and run the test executable from the build directory with three model paths from the same folder. It tests a generated textured scene, PNG alpha, wireframe, navigation, thumbnails and fullscreen and writes `window.png` in the working directory.
