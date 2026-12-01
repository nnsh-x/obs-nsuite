# obs-nsuite

**English** | [한국어](README.ko.md)

A collection of plugins for OBS Studio.

## Features

| Feature     | Description                                                       | Docs                 |
| ----------- | ----------------------------------------------------------------- | -------------------- |
| Redact Blur | Hides information that must stay unreadable, such as UIDs and names. | [Usage](docs/blur.md) |
| Blur        | Blurs a region of the screen.                                     | [Usage](docs/blur.md) |
| Spout Capture | Shows video that another app (TouchDesigner, Resolume, …) sends over Spout. | [Usage](docs/spout.md) |

## Requirements

- Windows 10 / 11 (64-bit)
- OBS Studio 33 or later (OBS 31 and 32 work with a different folder layout; see `INSTALL.txt` in the zip)

## Installation

1. Download `obs-nsuite-<version>-windows-x64.zip` from [Releases](https://github.com/nnshx/obs-nsuite/releases) and close OBS.
2. Extract the zip into `C:\ProgramData\obs-studio\plugins\` (create the folder if it does not exist). You should end up with `C:\ProgramData\obs-studio\plugins\obs-nsuite\obs-nsuite.dll`.
   - Portable OBS (the OBS folder contains `portable_mode.txt`) does not read `C:\ProgramData`; extract into `<OBS folder>\plugins\` instead.
3. Start OBS. The filters appear in the filter list of a source, and Spout Capture in the list of sources you can add.

To update, delete the `obs-nsuite` folder and extract the new zip. To uninstall, delete the folder. `INSTALL.txt` in the zip has the details, including OBS 31 and 32.

## Building

Requires Visual Studio 2022 (Desktop development with C++) and CMake 3.28 or later. To build with Visual Studio 2026, replace the first command as described in the [developer docs](docs/dev/README.md#visual-studio-2026으로-빌드) (Korean).

```powershell
cmake --preset windows-x64
cmake --build build_x64 --config RelWithDebInfo
tools\install-local.bat --obs-dir "C:\Program Files\obs-studio"
```

`install-local.bat` copies the build into the plugin folder above (or the portable one) for the OBS at `--obs-dir`. Restart OBS after installing. Build, test, packaging, and structure details are in the [developer docs](docs/dev/README.md) (Korean).

## License

[GPL-2.0-or-later](LICENSE)
