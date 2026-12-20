# Portable mode

üxzView can keep its settings and application data beside the executable instead of in your user profile. The normal user-profile mode remains the default.

## Enable it

Open **Options → Settings → Save**, enable **Use portable mode (after restart)** and confirm with OK. On first activation, üxzView copies the current settings and application data into `IxView-data` beside the application. Copying runs in the background and can be cancelled. The old user profile is retained. Restart üxzView to use the portable copy.

The copy includes settings and screenshot shortcuts, resize/color presets, batch profiles saved in the default profile folder, ratings and metadata catalog, installed extensions and their preferences. Image and watermark files outside the application data folder are referenced, not copied. Profiles explicitly saved elsewhere also remain external.

An existing portable profile is resumed rather than overwritten. Disabling portable mode switches back to the original user profile after restart; it does not merge changes back or delete either profile.

For a new, separate portable profile, start üxzView once with `--portable`, or create an empty file named `portable.mode` beside the executable. This activation route starts a fresh profile and does not import normal-mode settings. The marker keeps portable mode enabled on later launches.

## Files and moving the app

```text
uxzView.exe                 # Windows launcher; uxzView on Linux
bin/                        # Portable Windows viewer, DLLs and Qt plugins
portable.mode
tools/                      # Included QR/OCR tools and language models
IxView-data/
  settings/IxView/IxView.ini
  profiles/
  catalog.json
  extensions/
  cache/                    # Temporary batch-preview files
  location.json
```

If another instance holds the settings lock when the viewer exits, a
`IxView.ini.pending-*.ini` file beside the main INI file preserves the pending
export options, window placement and recent paths. The viewer merges these
on the next launch with an unlocked profile. A newer format preference in
the main profile takes precedence. Keep these files with the profile and
treat them as private because they can contain file names.

On Windows, start `uxzView.exe` in the package root. The viewer and its DLLs are in `bin`, while `tools`, `portable.mode` and `IxView-data` live in the package root. On macOS, those three entries live beside `uxzView.app`. On Linux, they live beside the actual executable. Existing profile identifiers carry across these layouts.

Close üxzView, then move or copy the application **together with** `portable.mode` and the complete `IxView-data` and `tools` folders. Keep `location.json`: it lets üxzView update references to files inside the old application folder, including recent images carried with the folder. External image paths stay external.

The destination must be writable. If a requested portable profile cannot be used, startup reports an error and does not silently switch to the user profile. A protected installation such as Program Files may therefore need to be copied to a writable folder before enabling portable mode.

For storage diagnostics, `uxzView.exe --storage-info` prints the active mode, settings filename, data folder, cache folder and tool folder as JSON. On Linux/macOS, use the corresponding executable path.

Windows default-app registration belongs to Windows and must be repeated after moving the executable. Native file dialogs and the operating system may retain their own recent-file information; portable mode controls üxzView-managed data, not operating-system records.

## Updating and packaging

Replace program files while retaining `portable.mode`, `IxView-data` and your installed `tools` folder. The project's Windows deployment script preserves these entries when rebuilding `dist/uxzView`. Generated binary and source archives exclude portable profiles, their marker and preparation files. Personal profiles are never included as release defaults.

The default tools folder lives beside the app in both profile modes. Enabling portable mode does not duplicate it into `IxView-data`. External custom tool folders are copied during first-time profile import. Release archives contain verified factory tool defaults from a separate build snapshot, without personal activation state or additional installed packs.

Deleted images go to the operating system trash in both storage modes. They are restored through the operating system and are not carried with the portable folder.

Since 0.5.0 there is no file journal or file-operation Undo. New portable imports exclude retired file-journal data. Existing backup originals in older profiles are not read, rewritten or deleted by the application. Successful replacements cannot be restored through üxzView; image-edit Undo remains available.
