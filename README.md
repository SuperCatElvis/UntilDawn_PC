# Until Dawn (2015) — Native PC Recompilation

**Play the original Until Dawn (2015) on Windows, with native CPU execution.**

This project brings the original PlayStation 4 version of Until Dawn to PC using the game's original x86-64 code, a custom Windows runtime and a Vulkan renderer. The stable v0.5.1 release uses the E6 graphics backend. **v0.6.0 Pre-Release 2** uses the independent native renderer (NGF).

An earlier build was played from start to finish. A full playthrough of Pre-Release 2 remains unverified.

> [!WARNING]
> **This is still a work-in-progress.** Expect occasional crashes, graphical issues, frame-rate drops and shader compilation stutters. Some demanding scenes still run below 30 FPS. Improvements to stability, performance and compatibility are ongoing.

> [!IMPORTANT]
> **You must provide your own legally obtained copy of Until Dawn (2015) for PlayStation 4 — CUSA02636 or CUSA00194 (Europe) — with update 1.03 applied.** Other editions: see the [compatibility list](docs/COMPATIBILITY.md).
>
> No original game files are included with this project.

This is an unofficial fan project and is not affiliated with Sony Interactive Entertainment or Supermassive Games.

---

## Download

| Version | Released | Renderer |
|---|---|---|
| **[v0.6.0 Pre-Release 2](https://github.com/SuperCatElvis/UntilDawn_PC/releases/tag/v0.6.0-pr2)** · [Download ZIP](https://github.com/SuperCatElvis/UntilDawn_PC/releases/download/v0.6.0-pr2/UntilDawn_PR2_v0.6.0.zip) | 27 December 2026 | Native NGF (experimental) |
| **[v0.5.1](https://github.com/SuperCatElvis/UntilDawn_PC/releases/tag/v0.5.1)** | 26 December 2026 | E6 (latest stable) |

**Pre-Release 2 is a manual download.** If you're upgrading from PR1 or PR1.1, copy the full update including `shader_seed`. See the [installation guide](docs/INSTALLATION.md#v060-pre-release-2).

### What's new in v0.6.0 Pre-Release 2

- Restored missing terrain, cave walls and footprints in snow.
- Fixed the brief flash of light on the lodge wall, disappearing menu entries, corrupted button prompts and flickering tutorial text.
- Replaced the graphics memory mirror with an independent memory system that grows as needed.
- Added a shader preparation screen in the game window. The game remembers additional effects encountered during play and prepares them on later launches.
- Added an optional experimental launcher for choosing the game folder, display mode, rendering resolution and frame rate limit.

[Full PR2 release notes](docs/releases/v0.6.0-pre.2.md) · [Known issues](docs/KNOWN_ISSUES.md#v060-pre-release-2)

### What's new in v0.5.1

- Improved regional game compatibility.
- Fixed incorrect file-size validation for `param.sfo` and other `sce_sys` metadata.
- Improved error messages for unsupported game executables.
- Updated installation and compatibility documentation.
- Introduced automated Windows builds through GitHub Actions.

### v0.6.0 — Development Progress

**Updated 27 December 2026.** These estimates track implementation and release preparation. They do not measure how much of the game has been tested.

![Estimated v0.6.0 development progress — overall 99%, renderer 99%, architecture 99%, release preparation 96%](docs/progress/overview.svg)

<details>
<summary>Show progress since 25 December</summary>

![Overall progress increased by 1 percentage point and release preparation by 3. Renderer and architecture remain at 99%.](docs/progress/overview-changes.svg)

</details>

[Detailed milestones and development history](PROGRESS.md) · [Pre-Release 3 priorities](PROGRESS.md#current-focus)

### Previously in v0.5.0

- **Automatic updater** built into `UntilDawn.exe` (on by default; `update_check = 0` turns it off).
- **CUSA00194 (Europe 1) supported** as well as CUSA02636, with update 1.03. CUSA00359 (Americas) is experimental.
- **More languages:** the new **Language Importer** (`UDLanguageImporter.exe`) adds the languages of a second PS4 edition you own, and `Config\settings.ini` lists all 20 languages with their codes. Changing language is one line: `language = french` (or `fr`).
- **Cleaner sound:** no more crackling and spikes (mostly heard at 4K); a limiter prevents clipping.
- **Fixed:** Dr Hill's book pages, motion-control drift in "Don't Move" moments, thin bright lines above 1080p, the "TlsAlloc" start-up stop (issue #9), a rare cloth crash in Chapter 5.
- **New settings:** `depth_of_field` (turns depth of field, bokeh and motion blur off) and `cpu_compat` (older processors).
- **Less memory** handed to the graphics driver on PCs where it is tight, and fewer texture reloads on graphics cards under 12 GB.

See the [v0.5.0 changelog](docs/releases/v0.5.0.md) (also `CHANGELOG_v0.5.0.md` in the download).

### Previously in v0.4.1

v0.4.1 is a small hotfix for PCs with little memory:

- Automatic low-memory mode when the graphics driver gives the program only a small amount of system memory: a smaller upload buffer, more video memory kept free, and a LOW MEMORY warning in `Logs\UntilDawn.log`.
- It does not yet fix the crash some 16 GB PCs see when loading demanding scenes (see Known Issues).

See the [v0.4.1 changelog](docs/releases/v0.4.1.md).

### Previously in v0.4.0

- Native-resolution rendering with borderless full screen by default (1080p, 1440p, 4K and others; Alt+Enter switches to a window).
- Better performance, especially at 1440p and 4K.
- Optimised Rendering (Fast Mode), on by default; can be turned off in `Config\settings.ini`.
- Frame-rate limit choices: 30, 60 (default), 120, 240 or uncapped (uncapped still stops at 240 FPS).
- Much faster first-run shader preparation: about 2-3 minutes on a modern 8-core or larger CPU (varies).
- Characters' clothing no longer vanishes; Dr Hill's face, falling snow and mist, and skin shading fixed.

See the [v0.4.0 changelog](docs/releases/v0.4.0.md) for details (also `CHANGELOG_v0.4.0.md` in the download).

---

## Features

### Gameplay

- Play the original PS4 version of Until Dawn on Windows.
- Supports the full story, including all chapters and endings.
- Save files are stored locally in `savedata\`.
- Supports the original pre-order bonus chapter, **The Road Not Taken**, if you own the DLC.
- Supports skipping certain intro videos, recaps and tutorials.
- Works with **CUSA02636** and **CUSA00194** (Europe), update 1.03; other editions are checked at start and accepted as experimental when their program is the original 01.03 build.

### Graphics

- Custom Vulkan renderer running the game's original graphics.
- Renders at your monitor's own resolution (1920×1080, 2560×1440, 3840×2160 and others) in borderless full screen by default; Alt+Enter switches to a window. A fixed resolution can be chosen instead.
- Optimised Rendering (Fast Mode), on by default.
- Frame-rate limit of 30, 60 (default), 120, 240 or uncapped.
- Shader preparation before gameplay to reduce stuttering.
- Shader caching so previously compiled shaders don't need to be compiled again.
- GPU memory coherence to prevent certain graphical issues, enabled by default.
- Options for selecting your graphics card and presentation mode.

### Controllers and input

- DualShock 4, DualSense and DualSense Edge support over USB or Bluetooth.
- Touch pad and motion-control support, including Don't Move sequences.
- Xbox controllers and other XInput-compatible controllers.
- Keyboard and mouse support, including mouse aiming.

### Regional Compatibility and Languages

| Game ID | Region | Voice acting and text | Text only | Status |
|---|---|---|---|---|
| CUSA02636 | Europe 2 | English, Spanish, Portuguese, Russian, Polish | Danish, Finnish, Norwegian, Swedish | **Supported** |
| CUSA00194 | Europe 1 | English, French, German, Italian | Dutch, Turkish | **Supported** |
| CUSA00359 | Americas | English, French, Latin American Spanish, Brazilian Portuguese (unverified) | To be confirmed | Experimental |
| CUSA01913 | United Kingdom | English | To be confirmed | Experimental |
| CUSA00902 | Japan | Japanese (unverified) | To be confirmed | Experimental |
| CUSA01423 | Asia | English | Korean, Traditional Chinese, Simplified Chinese (voice acting unverified) | Experimental |

**Compatibility status:**

- **Supported:** Tested and confirmed compatible with update 1.03.
- **Experimental:** Recognised but requires further compatibility and language testing.

All editions require update **1.03**. The included Language Importer is designed to support all regional editions.

See the [Regional Compatibility Guide](docs/COMPATIBILITY.md) and [Language Packs Guide](docs/LANGUAGE_PACKS.md) for more information.

- All 20 of the game's languages can be chosen in `Config\settings.ini`, by name or code (`language = french` or `fr`).
- Languages of your own edition work at once; languages from a second edition you own can be added once with the **Language Importer**. See the [Language Packs guide](docs/LANGUAGE_PACKS.md).

### Extras

- **Halloween Hunt 2015:** Restores the original Halloween screen and hidden pumpkins throughout the game. Disabled by default, but can be enabled anytime by setting `halloween_hunt = 1` in `Config\settings.ini`.
- **Automatic updater:** built into `UntilDawn.exe` and on by default (`update_check = 1`): checks GitHub for a new release at start, asks before installing, verifies the download and keeps your game files, saves, settings and language packs untouched. The only network request is GitHub's "latest release" page; nothing about your PC is sent.

### Other

- Checks your game files and hardware before starting.
- Settings can be changed through `Config\settings.ini`.
- Includes a hardware compatibility tester.
- Saves logs to help identify crashes and other issues.

---

## System requirements

|  | Minimum | Recommended |
|---|---|---|
| OS | Windows 10/11, 64-bit | Windows 10/11, 64-bit |
| Processor | 6-core x86-64 CPU with AVX2 (Intel Core i5-10400F / AMD Ryzen 5 3600 or equivalent) | 8-core / 16-thread CPU or better (Intel Core i7-10700K / AMD Ryzen 7 5700X or better) |
| Memory | 16 GB RAM | 32 GB RAM |
| Graphics | NVIDIA GeForce GTX 1660 Ti / AMD Radeon RX 5600 XT or equivalent (6 GB VRAM) | NVIDIA GeForce RTX 3060 Ti / AMD Radeon RX 6700 XT or equivalent (8 GB+ VRAM) |
| Graphics API | Vulkan 1.3 | Vulkan 1.3 |
| Storage | 56 GB free | 56 GB free |
| Game | CUSA02636 or CUSA00194, update 1.03 | CUSA02636 or CUSA00194, update 1.03 |

**Important information:**

- The CPU must support AVX, POPCNT and SSE4.2. Processors without F16C, BMI1, LZCNT or MOVBE (for example Intel Sandy / Ivy Bridge or AMD FX) can use `cpu_compat = 1`; the program says when it is needed.
- The graphics driver must support `VK_EXT_external_memory_host` and `VK_KHR_push_descriptor`, along with the Vulkan features checked at startup.
- Keep the Windows page file enabled.
- NVIDIA GPUs have received the most testing. AMD support has been tested in earlier builds, while Intel GPUs remain largely untested.
- Meeting these requirements does not guarantee smooth performance or compatibility.


### Tested hardware

The project has been tested on several different PCs. Results include both gameplay testing and hardware compatibility checks.

A successful compatibility test does not guarantee that the game will run without issues. The hardware reports below cover earlier builds. PR2 has only been tested on one NVIDIA PC.

| CPU | GPU | Driver | OS | RAM | Results |
|---|---|---|---|---|---|
| Intel Core i9-12900KF | NVIDIA RTX 3090 Ti | 617.42, 621.01 | Windows 11 | 64 GB | Full playthrough completed. 66/66 compatibility checks passed. |
| Intel Core Ultra 9 275HX | NVIDIA RTX 5070 Laptop | 617.42 | Windows 11 | 32 GB | 66/66 compatibility checks passed. |
| AMD Ryzen 7 5700G | NVIDIA RTX 3060 Ti | 610.88 | Windows 11 | 24 GB | 67/67 compatibility checks passed. |
| AMD Ryzen 5 7500F | NVIDIA RTX 3080 | 617.42 | Windows 11 | 32 GB | 67/67 compatibility checks passed. |
| AMD Ryzen 7 5700X | NVIDIA RTX 5070 | 596.49 | Windows 11 | 16 GB | 63/63 compatibility checks passed. |
| AMD Ryzen 5 9600X | AMD Radeon RX 9070 XT | 26.8.1 | Windows 11 | 32 GB | All compatibility checks passed with WIP 0.1.3. |
| AMD Ryzen 7 5800X | NVIDIA RTX 3090 | 617.14 | Windows 11 | 32 GB | 67/67 compatibility checks passed. |
| AMD Ryzen (model not reported) | NVIDIA RTX 5080 | 617.42 | Windows 11 | 56 GB | 67/67 compatibility checks passed. |
| Intel Core i5-9400F | NVIDIA GTX 1660 Ti | 616.92 | Windows 11 | 16 GB | 66/66 compatibility checks passed with WIP 0.1.4. |

### Additional gameplay reports

- **GTX 1660 Ti:** Gameplay confirmed with WIP 0.1.4, although occasional crashes and shader compilation pauses were reported.
- **RTX 5050 Laptop:** Gameplay tested with WIP 0.1.4. Performance and display issues were reported when the integrated GPU handled the display.
- **AMD Radeon RX 9070 XT:** Graphical issues reported in WIP 0.1.2 were fixed and verified in WIP 0.1.3.
- **AMD Radeon RX 7800 XT:** Most of the screen black and flickering in v0.3.1 ([issue #5](https://github.com/SuperCatElvis/UntilDawn_PC/issues/5)); fixed in v0.3.2 with the fix contributed by Pedro-Castro31, who tested it on that card.

**Important:** the GPU coherence system (new in v0.3.0) has primarily been tested on the development NVIDIA RTX 3090 Ti. AMD and Intel testing is still needed.

If you have different hardware, please consider submitting a [compatibility report](https://github.com/SuperCatElvis/UntilDawn_PC/issues/new/choose).

## Installation

### 1. Download the program

Choose [Pre-Release 2](https://github.com/SuperCatElvis/UntilDawn_PC/releases/tag/v0.6.0-pr2) to test NGF or [v0.5.1](https://github.com/SuperCatElvis/UntilDawn_PC/releases/tag/v0.5.1) for the stable version.

Extract the ZIP into a folder of your choice, such as:

`D:\Games\UntilDawn`

Avoid installing it inside `Program Files`, as the game stores its settings, saves, logs and shader cache in its own folder.

### 2. Add your game files

You need a decrypted dump of the original Until Dawn PS4 game, **CUSA02636** or **CUSA00194**, with update **1.03** applied, from your own legally obtained copy. CUSA00359 (Americas) is experimental; see the [compatibility list](docs/COMPATIBILITY.md) for every edition.

Copy the game files into the `Game` folder beside `UntilDawn.exe`.

The required files and folders include:

```
Game\
├── eboot.bin
├── all_programs.prx
├── sce_sys\
├── localcachepink\
├── Movies\
└── audio\
```

Alternatively, you can use your existing game folder by setting its location in `Config\settings.ini`:

```ini
game_dir = D:\PS4\CUSA02636
```

Replace the example path with your own game folder.

If you own the **The Road Not Taken** DLC, you can also include its `UDAWNDLC00000001` folder.

### 3. Start the game

Double-click `UntilDawn.exe`. In PR2 you can also open `UntilDawnLauncher.exe`, select the folder containing `eboot.bin`, save your settings and press **Play**.

PR2 prepares shaders in the game window. You can minimise it while it works. Closing the window quits the game. First visits to some scenes may still pause for several seconds while additional effects compile.

### Updating from an earlier version

**PR1 or PR1.1 to PR2** — Close the game and launcher. Back up `Config\settings.ini` and `savedata\`. Extract the ZIP and copy everything inside `UntilDawn_0.6.0\` into the existing program folder, including `shader_seed\`. Replace matching program files and keep your existing game files, saves and settings.

**Stable releases** — The built-in updater checks for stable updates and asks before installing. It won't offer PR2. To try PR2 alongside v0.5.1, extract it to a separate folder and point the launcher at your existing game files.

[Full installation and configuration guide](docs/INSTALLATION.md)

---

## Settings

Most settings can be changed in `Config\settings.ini`. The table below covers v0.5.x. For PR2, use the optional launcher for basic settings or refer to the configuration file included with your installation.

Some useful options include:

| Setting | Description |
|---|---|
| `optimised_rendering` | Optimised Rendering (Fast Mode). Enabled by default; set to `0` to turn it off. |
| `frame_rate_limit` | `30`, `60` (default), `120`, `240` or `uncapped` (stops at 240 FPS). Independent of Optimised Rendering. |
| `display_mode` | `borderless` (default, full screen at the monitor's resolution) or `windowed`. Alt+Enter switches while playing. |
| `render_resolution` | `auto` (default, the monitor's resolution) or `1080p`, `1440p`, `2160p`. |
| `shader_preparation` | Controls shader preparation before gameplay. Enabled by default. |
| `gpu_coherence` | Keeps CPU and GPU memory synchronised. Enabled by default; set to `0` to disable. |
| `halloween_hunt` | Enables the original Halloween Hunt 2015 event when set to `1`. |
| `depth_of_field` | `1` (default) as on the PS4; `0` turns depth of field, bokeh and motion blur off. |
| `language` | `auto` (English) or any of the 20 languages by name or code, e.g. `french` or `fr`. The file lists them all, with the editions they come from. |
| `rs_depth_max` | `auto` (default) fixes thin lines above 1080p. |
| `low_driver_memory` | `auto` (default) hands less memory to the graphics driver on PCs where it is tight. |
| `cpu_compat` | `1` = support for older processors (Intel Sandy / Ivy Bridge, AMD FX). Only needed if the program says so. |
| `update_check` | `1` (default) = check GitHub for a new release at start and ask before installing; `0` = off. |
| `renderer_thread` | Controls whether the renderer runs on a separate thread. |
| `gpu` | Selects which graphics card the game uses. |
| `present_mode` | Changes how rendered frames are presented. |

The program also supports choosing the monitor, the window size and the graphics optimisations (`gpu_optimisations`, for troubleshooting).

See the [Installation Guide](docs/INSTALLATION.md) for the full list of settings.

---

## Controls

The game supports PlayStation controllers, Xbox controllers, keyboard and mouse.

| Action | Keyboard / mouse | Xbox controller |
|---|---|---|
| Movement | W, A, S, D | Left stick |
| Camera | I, J, K, L or mouse aiming | Right stick |
| Cross / Confirm | Enter or Space | A |
| Circle / Back | Esc or Backspace | B |
| Square | Q | X |
| Triangle | E | Y |
| L1 / R1 | 1 / 3 | LB / RB |
| L2 / R2 | Z / C | LT / RT |
| D-pad | Arrow keys | D-pad |
| Options | Tab | Menu |
| Touch pad click | T | View |

Mouse aiming can be toggled using **M**.

DualShock 4 and DualSense controllers also support the original touch pad and motion controls.

See the [Full Controls Guide](docs/CONTROLS.md) for more information.

---

## Known Issues

### v0.6.0 Pre-Release 2

- First visits to some scenes may freeze for several seconds. Demanding scenes can run below 30 FPS.
- Hair and eyelashes can briefly detach during movement or appear before a camera cut. Beth’s beanie may show speckles.
- Skipping the opening shot can interrupt music and ambience.
- Settings can occasionally reset on startup. Keep a backup of `Config\settings.ini`.
- Testing so far covers one NVIDIA PC. AMD, Intel and physical low-VRAM cards still need testing.

[All PR2 known issues](docs/KNOWN_ISSUES.md#v060-pre-release-2)

### v0.5.x

- Intermittent memory corruption can still cause crashes.
- Some PCs with 16 GB of RAM can crash when loading demanding scenes (for example the Chapter 6 chair scene or a menu showing it). v0.5.0 uses less memory on such PCs automatically, but this is not yet confirmed to fix it.
- The main-menu character's look-around moves too fast at high frame rates.
- Brief dark lighting at the start of some scenes.
- First-run shader preparation time depends on your CPU and on background programs.
- Occasional brief stutters when entering new areas.
- Optimised Rendering (Fast Mode) has mostly been tested on NVIDIA graphics cards; on problems, try `optimised_rendering = 0`.
- Some demanding scenes run below 30 FPS.
- Some graphical issues remain, including lighting problems, flickering UI elements and occasional character distortions.
- Certain Chapter 10 graphical problems have not yet been fully re-tested.
- Some laptops with integrated and dedicated GPUs may experience performance or display issues.
- Brief graphical issues after a camera cut in the Chapter 5 stranger scene.
- Compatibility issues on some AMD graphics cards are under investigation ([issue #15](https://github.com/SuperCatElvis/UntilDawn_PC/issues/15)).
- Editions other than CUSA02636 and CUSA00194, and the languages that only they contain, are experimental.
- PlayStation controller vibration and light-bar support are not yet available.
- Keyboard controls cannot currently be remapped.
- Online and PlayStation Network features are not supported.

GPU coherence fixes several major graphical problems in v0.3.0, but does not resolve the remaining memory corruption.

If you experience new issues, try setting `gpu_coherence = 0` in `Config\settings.ini` and report whether it makes a difference.

See the [Known Issues page](docs/KNOWN_ISSUES.md) for a more detailed list.

---

## Compatibility testing

The release includes a compatibility tester to check whether your PC supports the program.

### How to run it

1. Open the `compat` folder.
2. Run `run_compat.bat`.
3. Wait for the tests to finish.
4. The results will be saved as `compat_report.zip`.

If possible, please share your results through a [GitHub compatibility report](https://github.com/SuperCatElvis/UntilDawn_PC/issues/new/choose).

**AMD and Intel GPU reports are especially helpful**, even if everything passes.

More information is available in the [Compatibility Testing Guide](docs/COMPATIBILITY_TESTING.md).

---

## Reporting bugs

If you encounter a crash, graphical issue or other problem, please report it through [GitHub Issues](https://github.com/SuperCatElvis/UntilDawn_PC/issues).

Try to include:

- Your game version, what happened and where it happened.
- Whether the issue happens again.
- A screenshot or video, if possible.
- Your CPU and graphics card.
- `Logs\UntilDawn.log`.
- For v0.5.x, `compat\compat_report.zip` if available.

**For PR2, share only `Logs\UntilDawn.log` from the diagnostic files.** Never upload the captures folder or shader caches. They can contain translated game shaders.

Please check logs for personal information, such as your Windows username or folder paths, before uploading them.

**Do not share or request copyrighted game files.**

---

## How it works

The original PS4 uses an x86-64 processor, which is also used by modern Windows PCs.

This allows the game's original CPU code to run directly on Windows without CPU emulation. v0.5.1 uses E6 for graphics. PR2 runs NGF with its own graphics memory system by default.

The project provides:

- **A custom loader** that loads the original game files and starts the game.
- **A Windows compatibility layer** that replaces the PS4 system functions needed by the game.
- **A custom Vulkan renderer** that translates the original graphics commands and shaders for modern PC graphics cards in the current release.
- **Shader caching** to reduce compilation stutters on future launches.

The original game code, graphics, audio and other assets come from your own game files.

For more details, see the [Technical Overview](docs/TECHNICAL_OVERVIEW.md).

---

## Modding

The project includes technical documentation for anyone interested in understanding or modifying the original Until Dawn on PC.

This covers the game's file formats, memory, graphics, shaders and other systems.

Modding support is still early in development, and there is currently no dedicated mod loader.

See the [Technical Overview](docs/TECHNICAL_OVERVIEW.md).

---

## Source code

The project is open-source, including the Windows runtime, Vulkan renderer, shader translator, compatibility tester and supporting tools.

You can find the code and build instructions in the [source folder](source/README.md).

The repository does not include the original game's code or assets.

See [Third-party Notices](THIRD_PARTY_NOTICES.md) for additional information.

---

## Future development

Development is ongoing, with the main priorities being:

- **Stability:** Fix remaining crashes and memory corruption.
- **Graphics:** Improve rendering accuracy and fix graphical issues.
- **Performance:** Improve frame rates and reduce stuttering.
- **Compatibility:** Expand support for different graphics cards and hardware.

For **v0.6.0 Pre-Release 3**, the priorities are a consistent 30 FPS, fewer first-playthrough stalls, more efficient graphics memory use, further launcher improvements and fixes for the remaining hair and UI glitches.

Other features I'd like to explore in the future include:

- More consistent 60 FPS performance and possibly higher frame rates.
- DLSS and FSR support.
- A proper in-game settings menu.
- More language options and accessibility improvements.
- Additional features such as freecam and first-person mode.
- Better modding support and documentation.

These are future goals and are not guaranteed features or confirmed release plans.

---

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

This applies to releases marked as signed in their release notes. Earlier releases, test builds and builds you make yourself are not signed.

- **Authors, reviewers and approvers:** [SuperCatElvis](https://github.com/SuperCatElvis)
- **What is signed:** only programs built from this repository's source by GitHub Actions. Every release signing request is approved by hand.
- **Privacy:** see the [privacy policy](PRIVACY.md). By default, the updater contacts GitHub when you start the program; set `update_check = 0` in `Config\settings.ini` to turn this off. The program does not send your game files, saves, settings or logs anywhere.
- **Removing the program:** back up `savedata\` if you want to keep your progress, then delete the program folder.

---

## License

See [LICENSE](LICENSE) for the project's license.

The license applies only to this project's own code and does not grant rights to the original Until Dawn game or its assets.

Additional information can be found in [Third-party Notices](THIRD_PARTY_NOTICES.md).

---

## Disclaimer

Until Dawn PC Recompilation is an unofficial, non-commercial fan project.

It is not affiliated with, endorsed by or supported by Sony Interactive Entertainment or Supermassive Games.

All original game files, characters, music, artwork and other intellectual property belong to their respective owners.

The game is not included. Players must provide their own legally obtained copy of the original PlayStation 4 version.

This software is provided as-is, without warranty.
