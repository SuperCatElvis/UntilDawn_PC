# Installation and configuration

[← Back to README](../README.md)

Choose [v0.6.0 Pre-Release 2](#v060-pre-release-2) for the experimental native renderer or [v0.5.1](#v051-stable) for the stable release. Both require your own legally obtained PS4 game files.

## v0.6.0 Pre-Release 2

PR2 requires a **manual download**. The automatic updater will not offer it.

### Fresh installation

1. Download [UntilDawn_PR2_v0.6.0.zip](https://github.com/SuperCatElvis/UntilDawn_PC/releases/download/v0.6.0-pr2/UntilDawn_PR2_v0.6.0.zip) from the [PR2 release](https://github.com/SuperCatElvis/UntilDawn_PC/releases/tag/v0.6.0-pr2). Extract it into a writable folder outside `Program Files`.
2. Use your own extracted copy of CUSA02636 or CUSA00194 with update 1.03 applied. In `UntilDawnLauncher.exe`, select the folder containing `eboot.bin`. You can also place your files in `Game\` beside `UntilDawn.exe`.
3. Choose your display mode, rendering resolution and frame rate limit in the optional launcher, then save and press **Play**. Automatic resolution uses the display size. You can also start `UntilDawn.exe` directly.
4. Allow shader preparation to finish. You can minimise the window or switch to another application. Closing the window quits. Later launches reuse local records, although new scenes can still pause briefly while effects compile.

### Upgrading from PR1 or PR1.1

Close both programs and back up `Config\settings.ini` and `savedata\`. Extract the ZIP separately. Copy the **contents** of `UntilDawn_0.6.0\` into your existing program folder and replace matching files. Check that `shader_seed\` is beside `UntilDawn.exe`. Keep your existing `Game\`, saves and settings.

If you use v0.5.x, install PR2 separately so you can keep playing the stable version. Both installations can point to the same game files.

[PR2 release notes and checksum](releases/v0.6.0-pre.2.md) · [PR2 known issues](KNOWN_ISSUES.md#v060-pre-release-2)

---

## v0.5.1 stable

The remaining instructions apply to v0.5.1.

## 1. What you need

- Windows 10 or 11, 64-bit, and a PC that meets the [system requirements](../README.md#system-requirements).
- A current graphics driver from NVIDIA, AMD or Intel (it provides Vulkan).
- A decrypted dump of **Until Dawn for PS4, CUSA02636 or CUSA00194, with the 01.03 update applied** (CUSA00359, Americas, is experimental; other editions: `COMPATIBILITY.txt`), made from your own
  **legally obtained** copy of the game. Other regions
  (for example the European or Asian releases) and other versions are not supported; the program checks the
  game's executables and tells you if they don't match.
- About 50 GB of free space for the game files, plus up to about 1 GB for the shader cache.

The program does not decrypt anything. It needs the game files in their decrypted, extracted form.

---

## 2. Download and extract the release

1. Download `UntilDawn_v0.5.1.zip` from the
   [Releases page](https://github.com/SuperCatElvis/UntilDawn_PC/releases).
2. Extract it to a folder **you can write to**, for example `D:\Games\UntilDawn_WIP`.
   Don't use `C:\Program Files`: the program keeps its settings, logs, shader cache and saves in its own folder.

After extracting you have:

```
UntilDawn_0.5.1\
  UntilDawn.exe                     the game
  pipelines.udm                     the shader list prepared on the first start (keep it here)
  Config\settings.ini               settings (see section 5)
  Game\                             empty: your game files go here
    PUT_YOUR_GAME_FILES_HERE.txt
  compat\                           hardware compatibility tester
    run_compat.bat
    ud_compat.exe
    README_COMPAT.txt
  README.txt
  INSTALLATION.txt                  this guide
  CHANGELOG_v0.5.1.md               what is new in this version
  COMPATIBILITY.txt                 which PS4 editions work (and which are experimental)
  LANGUAGE_PACKS_README.txt         how to add the languages of a second edition you own
  UDLanguageImporter.exe            the Language Importer (optional)
  ud_langscan.exe                   the same as a command-line tool
  CHANGELOG_v0.4.0.md               what was new in v0.4.0
  Controls.txt
  KNOWN_ISSUES.txt
  LICENSE.txt
  THIRD_PARTY_NOTICES.txt
```

### Updating from an earlier release

**From 0.4.0:** copy the new `UntilDawn.exe`, `compat\ud_compat.exe` and the text files into your old folder
(`pipelines.udm` is unchanged). **Do not overwrite** `Config\settings.ini`, `savedata\` or `Game\`. There are no new
settings. The first start shows the "Preparing shaders" screen once more.

**From 0.3.2:** copy the new `UntilDawn.exe`, `compat\ud_compat.exe` and the text files into your old folder
(`pipelines.udm` is the same as in 0.3.1 and 0.3.2). **Do not overwrite** `Config\settings.ini`, `savedata\` or
`Game\`. Saves, settings and the shader cache (`Cache\`) carry over. On the first start the program adds the new
settings to your `settings.ini` with their defaults (`optimised_rendering = 1`, `gpu_optimisations = 1`,
`monitor = auto`, `render_resolution = auto`) and keeps every value you set. If your file still has the old default
window (`display_mode = windowed` with 1280x720), it is switched to the new default, borderless full screen; any other
display setting you chose is kept. As after every update, the first start shows the "Preparing shaders" screen once
more (about 2-3 minutes on a modern 8-core or larger CPU).

**From 0.3.1:** copy the new `UntilDawn.exe`, `compat\ud_compat.exe` and the text files into your old folder
(`pipelines.udm` is the same as in 0.3.1). **Do not overwrite** `Config\settings.ini`, `savedata\` or `Game\`. Saves,
settings and the shader cache (`Cache\`) carry over; v0.3.2 has no new settings. As after every update, the first
start shows the "Preparing shaders" screen once more.

**From 0.3.0:** copy the new `UntilDawn.exe`, the new `pipelines.udm`, `compat\ud_compat.exe` and the text files
into your old folder. **Do not overwrite** `Config\settings.ini`, `savedata\` or `Game\`. Saves, settings and the
shader cache (`Cache\`) carry over; v0.3.1 and v0.3.2 have no new settings. The first start shows the "Preparing shaders" screen
once for the new list (about 2 minutes on the development PC).

**From 0.2.1:** copy the new `UntilDawn.exe`, the new `pipelines.udm`, `compat\ud_compat.exe` and the text files
into your old folder. **Do not overwrite** `Config\settings.ini`, `savedata\` or `Game\`. Saves, settings and the
shader cache (`Cache\`) carry over. v0.3.0 has two new settings, `gpu_coherence` (on by default when it is not in
your file) and the optional `halloween_hunt` (off unless you add `halloween_hunt = 1`); see section 5. The first start shows the "Preparing shaders" screen for the shaders new in the list
(about 2 minutes on the development PC).

**From 0.2.0:** copy the new `UntilDawn.exe`, the new `pipelines.udm`, `compat\ud_compat.exe` and the text files
into your old folder. **Do not overwrite** `Config\settings.ini`, `savedata\` or `Game\`. Saves, settings and the
shader cache (`Cache\`) carry over. v0.2.1 has one new setting, `shader_preparation` (on by default when it is not in
your file, see section 5). The first start shows a "Preparing shaders" screen while the shaders are compiled; Esc or
Circle skips it (the rest is then compiled during play, as before).

**From 0.1.5 or earlier:**

Copy the new `UntilDawn.exe`, `pipelines.udm`, `compat\ud_compat.exe` and the text files into your old folder. **Do not
overwrite** `Config\settings.ini`, `savedata\` or `Game\` (your settings, saves and game). Or extract 0.4.1 to a
new folder and copy your `settings.ini`, `savedata` and game files over.

- Saves and settings from earlier WIP releases work as they are. WIP 0.2.0 added four settings (`gpu`,
  `present_mode`, `heap_slot_mb`, `heap_slot_reuse`), v0.2.1 one more (`shader_preparation`) and v0.3.0 one more
  (`gpu_coherence`, see section 5); an
  older `settings.ini` doesn't have them and their defaults are used. To see them in the file, delete it (it is recreated with the defaults; set `game_dir`
  again) or copy the lines from the new release's `Config\settings.ini`.
- `compat\ud_compat.exe` is new in 0.2.0 (built with 0.2.0's shader translator).
- Since 0.2.0 every shader is translated anew, so the contents of the shader cache (`Cache\`) from 0.1.5 and
  earlier no longer match. You can delete the old `Cache\` folder; since v0.2.1 the shaders are prepared on the first start.

---

## 3. Add your game files

The game folder must contain the base game **with the 01.03 update applied on top** (the update's files replace
the base game's). These are the parts the program uses:

```
eboot.bin
all_programs.prx
sce_sys\param.sfo
localcachepink\lumps\
localcachepink\streams\
Movies\
audio\
```

Other files and folders from your copy can stay; they are ignored.

Choose **one** of these three ways:

### Option A — copy the game into `Game`

Copy the contents of your game folder into the release's `Game` folder, so that this file exists:

```
UntilDawn_0.5.1\Game\eboot.bin
```

### Option B — point `settings.ini` at your game

Leave the game where it is and open `Config\settings.ini` in a text editor. Set `game_dir` to the folder that
contains `eboot.bin`, for example:

```ini
game_dir = D:\PS4\CUSA02636
```

### Option C — link the folder instead of copying it

This saves disk space. Delete the release's `Game` folder (it only holds a note), open a Command Prompt in the
release folder and run:

```bat
mklink /J Game "D:\PS4\CUSA02636"
```

Replace `D:\PS4\CUSA02636` with your own game folder. This creates a link only; to remove it later, use
`rmdir Game`, which deletes the link and not your game.

### Optional: "The Road Not Taken" DLC

If you own the pre-order bonus chapter, copy its folder **`UDAWNDLC00000001`** from your own copy (it contains
only `sce_sys\`) into the game folder, next to `eboot.bin`:

```
<game folder>\eboot.bin
<game folder>\UDAWNDLC00000001\sce_sys\...
```

It adds an extra section in Chapter 2 and two extra Mystery Man clues. When it is found, the log
(`Logs\UntilDawn.log`) contains a line ending in `-> owned (found in the game folder)`.

---

## 4. Start the game

Double-click **`UntilDawn.exe`**.

- At every start the program checks all 7,634 game files (presence, sizes and the version of the executables).
  If something is wrong, a message says which file is missing or which version was found, and the game does
  not start.
- It also checks your CPU and graphics card. If a requirement is missing, a message explains what it is.
- **Shader preparation (since v0.2.1).** Before the brightness screen, a "Preparing shaders" screen compiles the shaders
  the game will need: on the first start those listed in `pipelines.udm` (read together with your own game files),
  later also those earlier sessions needed. Since v0.4.0 it uses all processor threads and prepares only what your
  current settings need: about 2-3 minutes on a modern 8-core or larger CPU, longer on slower CPUs or while other
  programs (antivirus scans, downloads) are busy. Later starts take a few seconds; a graphics driver update or a new
  version prepares the shaders once more. Esc or Circle skips it, and closing the window during preparation is safe.
  Scenes that are not in the list yet still compile their shaders the first time they appear (a short pause); they
  are prepared from the next start on.
- **Display (since v0.4.0).** The game opens in borderless full screen on your primary monitor, at the monitor's own
  resolution. Alt+Enter switches between full screen and a window; the choice, the window's size and position are
  remembered. The picture keeps its 16:9 shape.

The program creates these folders next to `UntilDawn.exe` when it runs:

| Folder | Contents |
| --- | --- |
| `savedata\` | Your saves (and locally recorded trophy unlocks). Back this folder up if you care about your progress. |
| `Cache\` | Compiled shaders for your graphics card; since v0.2.1 also the list of shaders to prepare at the next start. Rebuilt automatically if deleted (from v0.2.1 the first start after that prepares the shaders in `pipelines.udm` again). |
| `Logs\` | `UntilDawn.log` for the current session, the logs of the last five sessions, and diagnostic files in `Logs\captures\`. |
| `temp0\` | The game's temporary data. |

To quit, close the game window.

---

## 5. Settings (`Config\settings.ini`)

The file is created with these defaults if it is missing. Delete it to restore the defaults.

| Setting | Default | Values |
| --- | --- | --- |
| `game_dir` | *(empty)* | Folder with the game files. Empty = the `Game` folder next to `UntilDawn.exe`. |
| `frame_rate_limit` | `60` | `30`, `60`, `120`, `240` or `uncapped` (also `0`). Uncapped still stops at 240 FPS so that physics and cloth keep real time; a number above 240 counts as 240 (other numbers up to 240, e.g. `144`, also work). Independent of `optimised_rendering`. |
| `optimised_rendering` | `1` | **Optimised Rendering (Fast Mode).** `1` = on: the game starts its next frame while the graphics card finishes the previous one, with safety checks that keep the game's memory consistent - the same picture, clearly faster. `0` = off. It does not change the frame-rate limit. If you see a problem, try `0` and report whether it made a difference. New in v0.4.0. |
| `display_mode` | `borderless` | `borderless` = the game fills the whole monitor at its own resolution; `windowed` = a window. Alt+Enter switches while the game runs (the choice is saved). Settings files from earlier versions with the old default (windowed 1280x720) are switched to borderless once; other choices are kept. |
| `monitor` | `auto` | `auto` = the primary monitor, or a number from the monitor list in `Logs\UntilDawn.log`. New in v0.4.0. |
| `window_width` / `window_height` | `1280` / `720` | Window size in windowed mode. The window can also be resized with the mouse (the size is saved). |
| `render_resolution` | `auto` | `auto` = the resolution of the monitor (or window), never below 1920x1080, lowered automatically if the graphics card has too little memory. Or `1080p`, `1440p`, `2160p` or `WIDTHxHEIGHT` - for example `1080p` if the game runs too slowly at your monitor's resolution. Restart after changing. New in v0.4.0. |
| `renderer_thread` | `1` | `1` = the renderer runs on its own thread, alongside the game (since 0.1.4; faster). `0` = the renderer runs on the game's thread, as in 0.1.3. Try `0` if the game freezes or stutters, and report whether it helped. It does not prevent the crashes caused by overwritten game memory. Not present in settings files from 0.1.3 and older; the default then applies. |
| `gpu` | `auto` | Which graphics card to use: `auto` (normally the dedicated one), a number from the GPU list in `Logs\UntilDawn.log` (`GPU 0: …`, `GPU 1: …`), or part of a card's name, e.g. `gpu = 5050` or `gpu = Radeon`. New in 0.2.0. |
| `present_mode` | `auto` | How frames are shown: `auto`, `fifo` (in step with the display), `mailbox` or `immediate`. `auto` uses `mailbox` and switches to `fifo` by itself if frames take very long to reach the screen (seen on some laptops with two GPUs). New in 0.2.0. |
| `gpu_optimisations` | `1` | `1` = the graphics optimisations of v0.4.0 (cheaper depth and copy work on the graphics card, faster shader handling; same picture). `0` = off, only for troubleshooting (some shaders may be prepared again). New in v0.4.0. |
| `heap_slot_mb` | `512` | Distance between the game's heap address slots in MB. `512` keeps all of the game's memory where the GPU can read it; `2048` is the game's own layout, under which the GPU loses sight of game data loaded after about 30 minutes. Only for testing. New in 0.2.0. |
| `heap_slot_reuse` | `1` | `1` = a heap address slot the game has released is reused at once (the memory committed for the heaps stays at the level of the heaps in use); `0` = the game's own order (it grows during long sessions). Only for testing. New in 0.2.0. |
| `shader_preparation` | `1` | `1` = shaders are compiled before the game starts, behind a progress screen (Esc or Circle skips it): on the first start those listed in `pipelines.udm`, later also those earlier sessions needed. `0` = off (shaders are compiled when they first appear, as in 0.2.0). `2` = test option (v0.3.0): the screen is shown for at most 20 seconds and the rest is compiled during play on low-priority threads (frames are slower while it runs). New in v0.2.1. |
| `gpu_coherence` | `1` | `1` = GPU coherence on: memory the graphics card has written is guarded, so the game's code sees the graphics card's current data and its own writes reach the graphics card in the right order (fixes the vanishing lake water and stretched character geometry of Chapter 10). `0` (or `off`) = off, as in 0.2.1 - for troubleshooting only; please report what made you turn it off. The first lines of `Logs\UntilDawn.log` say whether it is on. New in v0.3.0. |
| `halloween_hunt` | `0` | `1` = Halloween Hunt 2015: the game's original Halloween screen and hidden pumpkins from its 28-31 October 2015 event come back. Only the game's Halloween date checks are told it is 31 October 2015; your Windows date is not changed and the rest of the game sees the real date. `0` = off, the normal game. Restart the game after changing it; `--halloween-hunt` turns it on for one start. Settings files from earlier releases do not have this line: add it to turn the event on. New in v0.3.0. |
| `developer` | `0` | `1` turns on developer capture keys that write multi-gigabyte diagnostic files. Leave it at `0` unless asked. |

The game renders at the resolution chosen by `render_resolution` (by default your monitor's), and the menus, text
and videos are scaled to match.

---

## 6. Troubleshooting

| Problem | What to do |
| --- | --- |
| A file is reported missing although it is there (often a very long `localcachepink/streams/...` name) | With WIP 0.1.2 the folder path was too long (260-character Windows limit); WIP 0.1.3 and later fix this, so update. On 0.1.2, move the release so the path to `Game\` is 62 characters or fewer. See [Known issues](KNOWN_ISSUES.md#false-missing-files-message-with-a-long-folder-path--fixed-in-wip-013). |
| **One** long-named file is reported missing and it really is not in `Game\localcachepink\streams` | The copy skipped it (common when copying from a long path). Copy the game again with `robocopy "<your dump>" "<release>\Game" /E`. See [Known issues](KNOWN_ISSUES.md#one-game-file-reported-missing-although-the-game-was-copied). |
| "The game folder was not found" or "eboot.bin is missing from the game folder" | The `Game` folder (or `game_dir`) does not point at the folder that contains `eboot.bin`. Check section 3. |
| A message says the version or edition does not match | You need CUSA02636, CUSA00194 or (experimental) CUSA00359, with the 01.03 update applied. Base-game files without the update are refused; so is any eboot.bin that is not the original 01.03 program. The message shows what was found; see `COMPATIBILITY.txt`. |
| A message says a file is missing or has the wrong size | Your copy is incomplete, or the update was not applied over the base game. Re-copy the files. |
| A message about the CPU | Your CPU lacks an instruction set the game's code uses (see the [requirements](../README.md#system-requirements)). This cannot be worked around. |
| A message about the graphics card or Vulkan | Update your graphics driver. If it still fails, run the [compatibility tester](COMPATIBILITY_TESTING.md) and report the result. |
| The game freezes for several seconds | Usually shader compilation on the first play-through; wait. If it lasts more than a minute, report it with the log. |
| The game crashes, freezes or stutters where an earlier version did not | [Report it](../README.md#reporting-bugs) with `Logs\UntilDawn.log`. You can also try `renderer_thread = 0` in `Config\settings.ini` (see section 5) and say whether that helps. |
| Laptop with two GPUs: frames take up to a second to appear, the game hangs for several seconds and ends with "device lost", or menus flicker | Windows Settings → System → Display → Graphics: add `UntilDawn.exe` and choose **High performance**. If the laptop has a MUX switch / "discrete GPU only" mode, switch it on. You can also try `present_mode = fifo`, and `gpu` to pick the card. See [Known issues](KNOWN_ISSUES.md#laptops-with-two-gpus). |
| The game runs out of memory or Windows warns about low memory | Keep the page file on ("System managed"); close other large programs. 16 GB of RAM is recommended. |
| The game crashed | Start it again (saves are kept), then [report it](../README.md#reporting-bugs) with `Logs\UntilDawn.previous.log`. |
| The game stops with a message about **GPU coherence** | It could not keep the game's memory consistent safely (for example because other software interfered) and stopped rather than go on with possibly wrong data. Set `gpu_coherence = 0` in `Config\settings.ini` (change the existing line or add it), start again, and [report it](../README.md#reporting-bugs) with `Logs\UntilDawn.previous.log`. |
| The game stops with a graphics "device lost" error, or `Logs\UntilDawn.log` shows **LOW MEMORY** (often PCs with 16 GB of RAM) | Since v0.5.0 the program detects this and uses a little less memory, but demanding scenes can still crash on these PCs. Close other programs (web browser, game launchers, overlays, recording tools) before playing; v0.3.2 may work better there. Please [report it](../README.md#reporting-bugs) with `Logs\UntilDawn.log`. |
| The game runs too slowly at your monitor's resolution | Set `render_resolution = 1080p` (or `1440p`) in `Config\settings.ini`; the picture is scaled to the monitor. A lower `frame_rate_limit` (for example `30`) also helps in heavy scenes. |
| Something looks wrong, flickers or crashes since v0.4.0 | Try `optimised_rendering = 0`, then `gpu_optimisations = 0`, and [report](../README.md#reporting-bugs) which one made a difference, with `Logs\UntilDawn.log`. |
| Something looks or runs worse in 0.3.x than in 0.2.1 | Try `gpu_coherence = 0` once to see whether GPU coherence is involved, and report both results with the logs. |
