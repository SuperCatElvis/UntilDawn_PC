# v0.6.0 — Development Progress

[Back to README](README.md) · [PR2 release notes](docs/releases/v0.6.0-pre.2.md) · [Current priorities](#current-focus)

**Updated 27 December 2026**

[v0.6.0 Pre-Release 2](https://github.com/SuperCatElvis/UntilDawn_PC/releases/tag/v0.6.0-pr2) is available as a manual download. It uses NGF, the independent native renderer. [v0.5.1](https://github.com/SuperCatElvis/UntilDawn_PC/releases/tag/v0.5.1) remains the stable release with E6.

The percentages estimate development milestones. A complete playthrough, sustained 30 FPS and testing across GPU vendors are still outstanding.

![Estimated v0.6.0 development progress — overall 99%, renderer 99%, architecture 99%, release preparation 96%](docs/progress/overview.svg)

<details>
<summary>Show progress since 25 December</summary>

![Overall progress increased by 1 percentage point and release preparation by 3. Renderer and architecture remain at 99%.](docs/progress/overview-changes.svg)

</details>

## Detailed milestones

![Renderer, architecture and release preparation estimates](docs/progress/details.svg)

<details>
<summary>Show milestone changes since 25 December</summary>

![Detailed gains since 25 December 2026](docs/progress/details-changes.svg)

Lighter segments show gains in percentage points (pp). Orange bars mark estimates from 40% to 79% and green bars mark 80% or above.

</details>

[View all estimates as text](#about-these-estimates)

## Latest development progress

### Pre-Release 2 published (27 December)

- **Rendering** — Restored missing terrain, cave walls and snow footprints. Fixed the lodge wall lighting flash, disappearing menu entries, corrupted button prompts and shifting tutorial text. The separate tree flicker has not been confirmed fixed.
- **Graphics memory** — An independent memory system replaces the read mirror (RMIR). It grows on demand and avoids a stall found under memory pressure.
- **Shader preparation** — The game combines the supplied graphics pipeline list with local records. Compute, tessellation and geometry pipelines discovered during play are prepared on subsequent launches. Some first visits still stall for several seconds.
- **Window and launcher** — Preparation and gameplay share one window. Players can minimise it during preparation or close it to quit. The experimental launcher saves the game folder, display mode, rendering resolution and frame rate limit.
- **Package checks** — Fresh launch, relaunch, window controls, the optional launcher and an upgrade from a copy of PR1.1 passed. The upgrade preserved saves and settings. A separate fresh-start test exposed an occasional settings reset.

## Current focus

Pre-Release 3 priorities are subject to testing.

- Work towards a consistent **30 FPS** by reducing CPU time spent preparing draws and checking for repeated graphics uploads.
- Prepare more effects before gameplay using the player's own files. An early prototype rebuilt 38 recorded pipelines on a second installation on the same PC. Coverage is limited to a scripted lodge run.
- Investigate detached hair and eyelashes, the brief appearance of Ashley’s hair before a camera cut, Beth’s beanie and the flickering left-stick prompt.
- Reduce memory use, improve the launcher and continue checking stability across chapters.

## Compatibility and release status

Testing used update 1.03 on one NVIDIA RTX 3090 Ti PC. An earlier PR2 candidate completed a walk at 1080p windowed, native 1440p and 4K render resolution. The 4K test used a lower-resolution display. The final package did not repeat all three visual checks.

The low-VRAM profile has only been tested in simulation. AMD, Intel and physical low-VRAM cards still need testing. Native rendering with game version 1.00 remains unverified.

PR2 may run slower than PR1.1. Separate 1440p walks suggest a drop of roughly 10% on the development PC. A direct comparison of the final package against PR1.1 is still outstanding. See [known issues](docs/KNOWN_ISSUES.md#v060-pre-release-2).

## About these estimates

The figures are subjective estimates of implementation and release readiness. Each category is assessed separately. The overall figure is not an average, a visual accuracy score or a release date forecast.

The gains since 25 December reflect terrain and decal rendering, lighting and UI fixes, single-window presentation, shader preparation and package testing. The performance estimate credits reduced stalls and redundant work removed during PR2 testing. Hardware coverage stays at 43% pending tests on more PCs. P2, P4 and P6 still need formal verification.

<details>
<summary>Text version of all milestones</summary>

### Overview

| Milestone | Estimated progress | Change since 25 December |
|---|---:|---:|
| Overall Progress | 99% | +1 pp |
| Renderer | 99% | — |
| Architecture | 99% | — |
| Release Preparation | 96% | +3 pp |

### Renderer

| Milestone | Estimated progress | Change since 25 December |
|---|---:|---:|
| Core Renderer | 99% | — |
| Geometry & Environments | 98% | +2 pp |
| Textures & Materials | 97% | +1 pp |
| Lighting & Shadows | 98% | +1 pp |
| Post-Processing | 95% | — |
| UI & Subtitles | 99% | +1 pp |
| Tessellation | 96% | +1 pp |
| Hair & Transparency | 97% | — |
| Fur Rendering | 89% | — |
| Native Geometry Shaders | 95% | +5 pp |

### Architecture

| Milestone | Estimated progress | Change since 25 December |
|---|---:|---:|
| P0 — Native Functionality | 100% | — |
| P1a — Shared GPU Memory | 100% | — |
| P1b — Arbitrary Buffer Offsets | 100% | — |
| P1c — Memory Management | 99% | — |
| P1d — GPU Write-Back (Functional) | 100% | — |
| P1e — CPU-Write Tracking | 100% | — |
| P2 — Native GPU Synchronisation | 99% | — |
| P3 — Native Display & Presentation | 99% | +1 pp |
| P4 — Legacy Renderer Removal | 98% | — |
| P5 — Native CPU Independence | 99% | — |
| P6 — Final Architectural Verification | 83% | — |

### Release Preparation

| Milestone | Estimated progress | Change since 25 December |
|---|---:|---:|
| Performance Optimisation | 72% | +2 pp |
| Gameplay & Stability Testing | 96% | +2 pp |
| Hardware Compatibility | 43% | — |

</details>

## Development history

These entries describe earlier builds and test results as recorded at the time. Experimental results may differ from the published release.

### Graphics and testing (25 December)

- **Terrain and streaming** — Test builds restored missing ground in Chapter 1 and at the Sanatorium. Three Chapter 1 walks completed without the black frames caused by stretched foliage.
- **Hair and lighting** — Sam’s hair stayed lit in three prologue tests. Displaced strands, character outlines and intermittent shadows remain under investigation.
- **Pre-Release 2** — Work continues on graphics, stability and replacing the renderer’s read mirror (RMIR). The new memory system still needs GPU verification and testing across chapters.
- **Regression testing** — The build checker flags changes that touch previous fixes. Movement tests now cover texture streaming during gameplay.
- **Performance** — Individual experimental runs reached 28.5 FPS at the Sanatorium and 29.9 FPS in Beth’s scene. Sustained 30 FPS remains a Pre-Release 3 goal.

These estimates include experimental work. The changes above are still being tested and are not part of Pre-Release 1.1.

### Texture streaming and compatibility (22 December)

- **Textures and lighting** — A 16 MB limit caused two problems during large texture moves. Some copies were skipped entirely, leaving square patches on screen. Others lost data needed for dust in light shafts. After both fixes, all five initial runs finished with zero dropped copies. Dust was visible in both lodge runs. The first close inspection missed the door scene, so the flicker check is still open.
- **Interface and environments** — Development builds correct the corrupted Cross prompt and missing geometry. Hair, icicles and transparency still need comparisons at matching camera angles.
- **Installation checks** — The revised validator accepts valid files of different sizes reported in issue #23. CUSA02636, CUSA00194 and CUSA00359 passed startup and Chapter 1 checks with update 1.03.
- **Performance and hardware** — An earlier experimental build improved Chapter 1 from 19.4 to 24.1 FPS in an idle comparison. The build with both texture fixes still needs its own benchmark. Low-memory allocation changes passed simulated tests. Verification on a physical 4 GB card remains open for issue #30.
- **Architecture and launcher** — The memory review traced dropped operations and measured delays during loading. The CPU runtime and shader translator reviews remain open. The native launcher prototype displays artwork from the installation and reads settings. Editing and installation support are still in development.

### Public native renderer and Pre-Release 1.1 hotfix (20 December)

- **Public milestone:** v0.6.0 Pre-Release 1 introduced the independent native Vulkan renderer (NGF). Pre-Release 1.1 is now published as a small hotfix (build n290hf) and is the current release baseline. The original pre-release and rollback builds are preserved. v0.5.0 remains the stable release; pre-release updates are manual.
- **Issue #30 fixed:** a leftover developer check could close the game at frame 3000 if CEFILL had not engaged, including when the first-launch brightness screen was left idle. The check now logs a note instead of stopping normal gameplay; a second developer-only memory consistency check now warns instead of closing the game. The issue was reproduced on the development PC and is not specific to a particular GPU.
- **Hotfix validation:** the packaged Pre-Release 1 closed after 60 seconds on a fresh brightness screen; Pre-Release 1.1 was still running at 100 seconds. The hotfix also continued from brightness to the menu and prologue, and completed targeted lodge, Beth, Chapter 1 and Episode 6 tests. Chapter 1 paired median frame times were 41.8 vs 41.7 ms. The native renderer, shader seed and shader translator are unchanged, and the existing shader cache is reusable. This is not a complete playthrough or wider hardware validation.
- **Shader preparation and freeze correction:** the first pre-release introduced precompilation from the player's own game files, guided by an audited seed of lists and checksums only. In selected prologue tests, gameplay shader compilations fell from about 1,975 to about 110 and shader waiting from roughly 10 to 1.5 seconds; initial preparation took 7–9 seconds on the development PC. A 10–20 second freeze seen during testing was also corrected.

### Pre-Release 2 development (20 December)

- **Missing geometry:** an index-buffer size restriction was found to discard valid indices. Removing it in experimental build n289 restores the cave walls and some cable-car rock geometry, without a demonstrated performance regression in the targeted tests. The cable-car rocks still have incorrect lighting. Additional scenes and regression checks are required before integration; this change is not in the published hotfix.
- **RMIR flicker:** targeted captures show intermittent lodge lighting and Beth door/wall light dropouts with the native read mirror enabled; the Beth dropout has appeared in three RMIR-on runs and none with RMIR off. An earlier detector bug processed zero frames, so those initial readings were discarded and the captures reanalysed. More controlled runs and separate graphics/compute-binding tests are underway. The remaining flicker is not yet confirmed fixed.
- **UI and particles:** investigation of the incorrect Cross interaction prompt continues using automated routes in Beth's kitchen. The specific Chris/Ashley Chapter 6 test awaits its save. Square dust particles, light-shaft corruption, stretched snow and remaining lighting issues are still open.
- **Performance and lower-memory hardware:** the hotfix introduces no measured performance regression in its targeted comparisons. Sustained 30 FPS in demanding scenes remains outstanding; 45 and 60 FPS are later milestones. A real 4 GB GPU has not been validated; player logs and device-aware memory investigation are needed. AMD and Intel native-renderer validation and full-game regression remain outstanding.
- **Architecture:** keep production fully native, with no emulation, PM4 processing or E6 fallback. E6 remains a separate reference for developer comparisons only. Final architecture auditing, shared-access memory research and further correctness and performance validation continue.

### Native memory architecture and pre-release preparation (19 December)

- **Memory correctness:** a comprehensive audit of NGF identified weaknesses in CPU/GPU ownership, partial overlapping writes, copy ordering, deferred updates and reuse assumptions. Experimental fixes combine CPU-written and GPU-generated data while preserving resource ordering. The accepted development baseline is n241; newer candidates remain experimental pending validation.
- **Lighting and character rendering:** targeted experiments have reduced lodge lighting and shadow flicker. Content-matched comparisons confirm that the memory-merge approach restores Sam's character-card shading relative to n241, whereas earlier draw-time-only copies can produce incorrect shading. Intermittent dark character rendering in the lodge interior remains unresolved. Particle squares, stretched snow, light-shaft corruption and possible geometry defects remain tracked.
- **Testing and diagnostics:** deterministic tests exercise the actual native memory code against a simulated GPU, with randomised reference-model tests for overlapping writes, delayed updates and resource reuse. Graphical comparisons now match scene content rather than fixed frame numbers; earlier invalid face measurements and unequal capture coverage are being rechecked. A submission-ordering flaw was reproduced in the harness, but was not implicated in the sampled game's flicker; its experimental corrections remain optional.
- **Performance:** controlled tests of an earlier merge candidate measured 21.7 ms versus 20.1 ms in the lodge test and 26.3 ms versus 25.0 ms in the prologue test, without screenshot capture. These are selected test averages, not minimum gameplay FPS. A faster merge variant showed reduced GPU overhead, but combined-candidate performance and stability remain under validation.
- **Pre-Release 1:** the first independent NGF pre-release is now planned once a candidate passes graphical regression and stability checks. Sustained 30 FPS is no longer a prerequisite for this experimental pre-release; performance limitations and remaining known issues will be documented. Full-game and wider hardware validation are still outstanding.
- **Next architecture:** a scoped native Vulkan shared-access memory prototype is being investigated in parallel, using existing host-import and in-place access mechanisms, explicit synchronisation and selective VRAM caching. Feasibility and performance are not yet established. The prototype will not hold up Pre-Release 1. No emulation, PM4 processing or E6 fallback is permitted in the intended production renderer.

### Major performance and testing milestone (15 December)

- **Accepted native renderer improvements:** the development baseline now incorporates reduced recording-lock contention, a persistent native VRAM read mirror, an adaptive 512 MB write-back ring on systems with sufficient RAM, batched GPU uploads and earlier frame-label signalling. The accepted baseline is `w50_n189`, with the previous `n161` configuration retained as a rollback. These changes operate within NGF; E6 remains a separate development reference only.
- **Measured performance:** in the lodge exterior, earlier baseline tests reported approximately 98 ms per frame; subsequent accepted improvements reduced this to about 75 ms. The latest n189 validation measured 51–52 ms median in the exterior and 48–50 ms in the kitchen. In the controlled early-label comparison, the previous configuration measured 76–79 ms, so the exterior improved from approximately 13 to 19–20 FPS equivalent. The later switch-off check measured 76 ms. These are selected scene timings on the development PC, not sustained minimum FPS or whole-game performance claims. The 30 FPS development milestone and sustained 60 FPS goal remain outstanding.
- **CPU/GPU overlap:** NGF now signals selected completion labels after the relevant GPU work and required memory write-back have finished, allowing the game CPU to begin subsequent work while the GPU completes the remaining frame. A rare crash exposed a split-point bookkeeping defect; the correction preserves matching positions and serial numbers and safely delays labels on overflow. The eight-entry configuration was faster than the 32-entry experiment. n189 completed its reported stability, menu and graphical validation runs without crashes or the previously observed dark/old-camera frames. Extended full-game validation remains necessary.
- **Memory and upload efficiency:** the native read mirror reuses GPU-resident data instead of repeatedly copying unchanged buffers. A GPU ordering barrier corrected the initial menu dropout regression in targeted tests. The adaptive write-back ring reduced deferred transfers and completion delays on the development machine, while batched uploads lowered measured GPU work. A separate changed-data-only write-back experiment caused incorrect clothing shading and remains disabled. Other multithreading and early GPU batching experiments were parked after failing to improve frame time.
- **Graphical progress and first launch:** isolated empty-profile testing confirmed that brightness calibration responds to input, New Story reaches the prologue, and save/settings files are created without touching existing saves. Beth's fur looks correct in selected footage; broader fur and transparency validation is outstanding. Missing Control Options backgrounds, brightness-screen ghosting and the dark/missing background behind Sam remain unresolved. Sam's intermittent rectangular artefacts have been narrowed to a rendering pass before temporal anti-aliasing in affected captures, but the exact cause is not confirmed. Beth's beanie/window flicker, foliage patches, Dr Hill UI glitches and stretched snow particles are also tracked.
- **Diagnostic tooling:** the development-only first-divergence analyser compares colour, alpha and depth across rendering passes, supports configurable regional comparisons and additional image formats, and generates difference maps. A rolling capture system now detects and groups short graphical defects, including Sam's rectangles and lodge lighting flicker, automatically saving the surrounding frames. Camera-based alignment has been demonstrated for gameplay cuts; reliable cutscene camera tracking is still being refined. False positives from cached UI draws and intended title animation are being filtered. These diagnostics remain disabled during performance benchmarks and do not replace visual inspection against the original PS4 game.
- **Native architecture:** the missing Scaleform draw is still being traced through the original game functions. Command-buffer replay has not recovered it. No runtime PM4 interpreter, emulation path or E6 fallback has been added to the production renderer. The original graphics library's remaining command generation and the final architecture audit are still outstanding.
- **Benchmark integrity:** a release-build option-removal bug was discovered and fixed in n190. Affected earlier on/off experiments require review where applicable; the corrected early-label switch-off check confirms the expected return to approximately 76 ms. The current accepted n189 baseline is protected while newer diagnostic builds are evaluated.
- **Next milestone:** once the heavier prologue scenes sustain 30 FPS, repeatable performance and graphical testing will expand to Chapter 1 with Sam, the Chapter 2 recap/movie and opening, cave sections, Chapter 5 with Mike at the sanatorium, and Chapter 6 with Chris and Ashley. Repeat those benchmarks at 45 and 60 FPS, with full-game stability and actual hardware testing before release.

### Major architectural milestone — independent production build (12 December)

- **Legacy renderer removal:** a new experimental production executable (`w50_n1`) has been built with E6 physically excluded. NGF is now the only rendering path in that build. E6's renderer, command reader, constant-buffer hardware model, memory-coherence implementation, translator modes and frame bookkeeping have been removed from the production configuration. E6 can still be built separately as a development reference. Further cleanup and integration validation are underway.
- **Native CPU and memory:** the remaining trap-based pointer-repair fallback has been removed, along with fault handlers that resumed game execution. Game data memory is no longer executable in the new build. Native Windows memory management and GPU-to-CPU visibility remain part of the implementation.
- **Native presentation:** NGF's own frame-flip path is enabled by default, and the game receives the actual display resolution and refresh rate instead of a fixed 1080p/59.94 Hz value.
- **Architectural verification:** the 12 December audit reported no CPU, GPU, memory or operating-system emulation executing in the tested NGF gameplay runs. The audit also identified legacy dependencies and remaining PS4 command generation. The subsequent no-E6 build removes many of these dependencies, but the game's original graphics library still generates unused PS4 command words. Final independent verification and full-game regression are outstanding.
- **Native graphics library:** the design for replacing the game's original Gnm command-writing functions with direct native graphics operations has been approved. Entry classification, command-buffer contract analysis and measurement are in progress. The replacement will preserve the game's software-level allocation, alignment, callback and return-value behaviour without generating or interpreting PS4 GPU commands. It has not yet been implemented.
- **Flickering:** in two sampled lodge runs, flickering-frame counts decreased from 9 and 11 in the previous baseline to 0 and 1 in the no-E6 test build. A kitchen comparison fell from 48 to 16 flickering frames. All reported runs finished normally, and the images otherwise matched the baseline. The cause of the reduction is not yet confirmed, and extended validation remains necessary.

### Graphical accuracy and performance (11–12 December)

- **Exposure and depth-of-field:** a native GPU readback experiment restored much more accurate brightness and background focus in the kitchen scene. Average screen brightness fell from 44.9 to 11.7 on a 0–255 scale in one shot (E6 reference: 12.0); another fell from 28.3 to 14.9 (reference: 16.7). Jess's stray hair strands also appeared sharper and less smoky. Comparisons against the original PS4 game support the visual improvement. However, intermittent full-white frames occurred in 2 of 5 lodge runs with the option and 0 of 8 without it. The correction remains experimental and is excluded from the accepted baseline until the issue is resolved.
- **Character rendering:** previously demonstrated face and eye corrections are now consistently included in the development baseline. Dr Hill's face flickering was absent in the reported baseline tests. Hair spikes, remaining transparency defects, exterior lighting and other visual inconsistencies remain open.
- **Depth handling:** an independent source review identified a real depth-target and storage-image synchronisation defect. A partial experimental correction successfully performed depth copies but did not visibly improve hair in the tested scene. Further correction and validation are required. The existing depth-clamp option has been enabled in the development baseline; its visible benefit in affected distant geometry still needs confirmation.
- **Performance:** the accepted combined development configuration increased measured gameplay performance from 10.54 to 12.19 FPS in a paired benchmark, approximately 15.6%. This is a measured improvement in a selected scene, not a general gameplay FPS claim. CPU recording, GPU completion waits and memory transfers remain significant costs. Native graphics library replacement is primarily an architectural milestone; its performance impact is not yet measured.
- **Testing:** a content-based frame-matching tool now helps compare equivalent moments between configurations despite differences in game timing. Development baseline enforcement and unique build-name checks preserve previously accepted corrections and prevent accidental overwrites. These tools support targeted validation, but are not a substitute for full-game regression.

### Performance and graphical development (7–10 December)

- **CPU performance:** four experimental optimisations have been combined successfully: skipping redundant memory fingerprints, copying outside the recording lock, narrowing memory reads to the required ranges, and reusing verified immutable memory ranges. The combined development build (P73) averaged 9.76 FPS in the measured gameplay section, compared with 8.68 FPS across two baseline runs, an improvement of 12.4%. Recording CPU time fell by approximately 8%. All three runs exited cleanly with no backend errors, and all four options were exercised. These options remained experimental at the time of the tests.
- **GPU synchronisation:** scoped barriers substantially reduced unnecessary full GPU barriers. In two gameplay windows, measured total GPU time fell from approximately 107 ms to 57 ms and from 71 ms to 43 ms (approximately 40–47%). Synchronisation validation was clean in the smoke tests. The standalone comparison did not demonstrate an FPS gain, and the increase in measured time inside render passes exceeded the predefined criterion. Combined CPU and GPU performance validation remains important.
- **Renderer performance comparison:** direct profiling of E6 and NGF identified excessive CPU recording and resource-binding work, and GPU overhead outside render passes, as major remaining performance problems. Time measured inside NGF's render passes was comparable to E6 in the sampled gameplay sections. This provides a clearer direction for optimisation without replacing the permanent native renderer. The sustained 60 FPS target remains outstanding.
- **Graphical progress:** development work on geometry, materials, character skin and eye shading, and lighting has continued. Selected geometry-buffer and ambient-lighting outputs matched E6 closely, including comparisons where the hair-related geometry target matched exactly. Visual consistency remained unresolved at the time.
- **Hair and transparency:** the original hair fragment-list rendering path was isolated as a contributor to the remaining hair corruption. Temporarily disabling the fragment draws removed some smoky transparency but also removed correct hair colour, so disabling the feature is not an acceptable permanent solution. The four relevant original shaders have been decoded from the locally installed game using the project's own tools. Fragment sorting, blending and shader translation were investigated. The subsequent exposure experiment has demonstrated that some of the smoky appearance is associated with post-processing, but a complete permanent hair fix has not been demonstrated.
- **Testing and diagnostics:** automatic prerequisite checks verify that experimental options are actually exercised, detect missing evidence at run end, and check log expectations before queuing. Reference-driven comparisons, draw-relative snapshots, camera-cut detection and text-only diagnostic dumps have also been developed. These improve the ability to investigate defects, but do not constitute formal renderer acceptance. Extended regression testing remains incomplete.

### Major milestone — independent native gameplay and lighting (6 December)

- **Independent native rendering (NGF):** the main menu and selected prologue scenes now run and present independently of E6. Multiple diagnostic gameplay runs completed with exit code 0 and reported no E6 rendering or emulation-path execution. This is not yet full-game or architectural acceptance.
- **Major graphical improvement (6 December):** an experimental native lighting-data fix restored recognisable character faces, clothing, environmental detail and lighting, substantially reducing the widespread scene blur. The investigation identified empty per-light GPU buffers and invalid floating-point results entering the HDR scene during lighting. The new path populates native GPU buffers from data supplied by the game's original API calls, without recreating the console constant engine or writing those tables into game memory. The candidate build and screenshots have been preserved; detailed validation remains underway.
- **Remaining graphical issues at this milestone:** geometry distortion, bright overlapping surfaces, exterior visibility and brightness, fog and transparency, dark patches on faces and clothing, eye shading, missing or blocky hair, square artefacts, camera-cut corruption and inconsistent lighting/exposure. These are tracked separately. Visual parity with the original PS4 game has not been achieved.

### Architecture and stability

- **Native functionality extraction (P0):** completed and integrated, including native GPU selection and pipeline-cache handling.
- **Native memory management (P1):** experimental device-aware memory tiers and capacity diagnostics have been implemented. In a 4,500-frame independent Beth test (Q36), a 256 MB kept region and 512 MB circular ring eliminated the previously observed capacity-related losses. Peak use was 202 MB and 428 MB respectively. A 128 MB write-back ring peaked at 104 MB. Full-game demand, lower-memory support and formal acceptance remain outstanding.
- **Rendering-pass integrity:** an experimental pass-atomic recording fix reduced backend errors from 1,694 to zero in the Beth comparison, with approximately 400,000 complete passes published. Q36 and Q37 reported no dropped records or lost draws and exited cleanly.
- **GPU write-back (P1d) and CPU-write tracking (P1e):** existing functional development gates remain complete. Independent write-back submission resolved the earlier circular wait that froze the main menu. Extended correctness and resource-lifetime testing remain open, including an identified write-back path that can overwrite newer CPU data.
- **Native GPU synchronisation (P2):** independent gameplay and clean shutdown have been demonstrated in selected runs, with zero reported S4 validation failures in Q36. More targeted synchronisation checks and scoped-barrier experiments have since been completed. Full integration and long-duration validation remain outstanding.
- **Native presentation (P3):** independent on-screen menu and prologue presentation are demonstrated. The 12 December test build uses NGF's own presentation path by default and reports the actual display configuration. Full-game visual correctness and presentation validation remain open.
- **Legacy renderer removal (P4):** E6 is physically absent from the new experimental production executable. E6 remains available as a separate development reference build only. Final integration, verification of leftover references and wider regression are pending.
- **Native CPU independence (P5):** the assigned CPU implementation work and integration regression have passed, including 25/25 CPU self-tests. CPU-only v1.00 testing has passed in selected prologue scenes. The remaining trap-based pointer repair has been removed in the new test build. Full validation of that change, v1.00 rendering and wider hardware validation remain outstanding.
- **Architecture verification (P6):** the final architecture must contain no CPU, GPU, memory or other console hardware emulation, no PS4 command-processor or constant-engine model, and no E6 dependency or fallback. The 12 December audit reported no emulation executing during the sampled NGF runs. Native replacement of the game's original command-generating graphics library, final independent audit and full-game coverage remain outstanding.

### Performance, memory and testing

- **Performance:** still substantially below the final target. The earlier Q36 run recorded a median frame time of 63 ms (approximately 16 FPS equivalent), with a median GPU time of 21 ms. These figures reflect a different test configuration and are not directly comparable with the later gameplay averages. The recent combined CPU experiments achieved 12.4% and subsequently 15.6% gains in their respective measured sections. Scoped barriers reduced measured GPU time without a standalone FPS improvement. CPU recording overhead and frame-time spikes remain major bottlenecks.
- **Hardware compatibility:** Q36 reported approximately 5.1 GB device-local VRAM use on the development GPU. The earlier Q34 run peaked at 10.4 GB resident RAM and 16.1 GB committed memory. The 8 GB RAM / 6 GB VRAM compatibility target is not yet demonstrated. Device limits, adaptive allocation and lower-memory configurations need further testing.
- **Testing improvements:** targeted checks and gameplay are used for isolated experimental changes, with full regression testing reserved for major integration, formal milestone acceptance and release candidates. Existing tests and historical results are preserved. All 28 scaled memory-overflow tests passed in the reported host configuration. The 10 December daytime regression was partial: menu and Episode 2 runs completed cleanly, while other scenarios require follow-up because of test configuration, timeouts or an observed temporary stall. Experimental gameplay results do not constitute formal acceptance.
