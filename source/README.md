# Source code (v0.6.0 Pre-Release 2)

The source is split into two folders, so that the old E6 renderer can be archived and later removed without touching the native build.

| Folder | What it is |
|---|---|
| `NGF/` | **Everything needed to build the release program** (`UntilDawn.exe`): the Windows runtime, the native renderer (NGF, `renderer/`, Vulkan), the shader translator, the updater, the tools and tests. The release build does not need anything from `E6/`. |
| `E6/` | **The E6 renderer, kept only as a development reference** (19 files: `runtime/e6_*.c`, `e7_native.c`, `renderer/udr_prod.c` and their E6-only headers). E6 is not part of any release from v0.6.0 on. |

No game files, game code, shaders or assets are part of this source. Every build needs the player's own game files at run time.

## Building the release program (NGF only)

Windows, official LLVM tools (clang, lld-link, llvm-dlltool, llvm-rc). No Windows SDK or MSVC is needed.

```
powershell -NoProfile -ExecutionPolicy Bypass -File source\NGF\build_windows.ps1 -Tree source\NGF -LlvmBin <LLVM bin folder> -BuildDir <new folder outside source\NGF> -Vma [-EmbedUpdater -Icon <untildawn.ico>]
```

* `-Vma`: the native renderer's Vulkan Memory Allocator; release builds use it.
* `-EmbedUpdater`: builds the updater into `UntilDawn.exe`, as the releases do. Needs `python` on PATH.
* An unclosed `/* ... */` comment stops the build (`-Werror=comment`).

## The experimental launcher

`NGF/launcher/` holds `UntilDawnLauncher.exe`'s source; `sh build.sh` builds it (clang, lld-link, llvm-dlltool).

## Building the E6 development reference (optional)

1. Copy the contents of `E6/` over a copy of `NGF/`, keeping the same relative paths (`E6/runtime/*` into `runtime/`, `E6/renderer/*` into `renderer/`).
2. Build that copy with `-WithE6`. This produces the E6 reference `e6_loader.exe`. It is not a release build.

When E6 is archived, deleting `E6/` changes nothing for the release build.
