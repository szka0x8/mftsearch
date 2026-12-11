# mftsearch

File search for Windows written in C. Reads the NTFS MFT directly, so indexing is fast and search is instant

## Features

- Indexes all fixed NTFS drives
- Live updates via the USN journal
- Files structured
- Browse into folders and filter inside them
- Skips junk folders
- Runs in the tray, optional autostart

## Usage

| Key | Action |
| --- | --- |
| `Alt+Shift+Space` | Open / close |
| `Enter` | Open file or enter folder |
| `Ctrl+Enter` | Show in Explorer |
| `Ctrl+Shift+C` | Copy path |
| `Backspace` | Go up a folder |
| `Esc` | Close |

Needs admin rights to read the MFT

## Building

Requires Visual Studio 2022 with the "Desktop development with C++" workload

1. Clone the repo
2. Open the folder in Visual Studio (File > Open > Folder)
3. Select `x64-Release` and build

Or from a Developer Command Prompt:

```
cmake -B build
cmake --build build --config Release
```

## How it works

On startup it opens each NTFS volume and enumerates every file record with `FSCTL_ENUM_USN_DATA`. Paths are rebuilt from parent references using a hash table. After that it polls the USN journal (`FSCTL_READ_USN_JOURNAL`) once a second to pick up created, renamed and deleted files

The UI is plain Win32 and GDI
