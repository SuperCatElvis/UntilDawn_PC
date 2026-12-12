# v0.6.0 — Development Progress

[Back to README](README.md)

v0.6.0 focuses on completing the permanent native renderer and its supporting architecture, which have been in development since the start of the project, with E6 serving as a temporary solution to allow gameplay in the meantime. This transition better aligns with the project's original goals while aiming to improve graphical accuracy, performance and stability.

**Last updated: 12 December 2026**

![Estimated overall development progress: 95%, renderer 98%, architecture 98%, release preparation 67%](docs/progress/overview.svg)

<details>
<summary>Show progress since 10 December</summary>

![Overall development progress since the previous published estimate, with lighter segments showing recent increases](docs/progress/overview-changes.svg)

</details>

## Detailed milestones

![Detailed renderer, architecture and release preparation progress](docs/progress/details.svg)

<details>
<summary>Show recent progress — previous estimates and new gains</summary>

![Detailed milestone estimates and percentage-point increases since 10 December 2026](docs/progress/details-changes.svg)

The solid part of each bar represents the previous estimate. The lighter segment represents progress since the last published update on 10 December. The `+` labels are percentage-point increases, not relative percentage growth.

</details>

**Colour key:** Red = 0–39%; orange = 40–79%; green = 80–100%. Overall progress is always green. Lighter segments in the comparison view indicate increases since the previous update.

## Latest development progress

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

## Current focus

- Complete the native graphics library replacement and verify that the production implementation no longer generates or interprets PS4 GPU commands, contains no E6 dependency or emulation fallback, and preserves correct game behaviour.
- Stabilise the demonstrated exposure and depth-of-field correction; resolve remaining hair, depth, geometry, material, fog, lighting and flickering defects against the original PS4 game.
- Complete native memory, synchronisation and presentation correctness across longer gameplay windows and chapter transitions; retain zero-loss requirements.
- Work towards a graphically correct, stable, playable development build at sustained 30 FPS at 1080p on the development PC. This is a development milestone, not a release commitment. The longer-term sustained 60 FPS and stretch 120 FPS targets remain unchanged.
- Complete full-game stability, original-game visual comparisons and real hardware compatibility testing before release.

## Compatibility and release status

Development testing is currently focused on the original game with update 1.03. CPU-only v1.00 tests have passed in selected prologue scenes, but native renderer support for v1.00 is still outstanding. Actual GPU development testing is on an NVIDIA RTX 3090 Ti. AMD and Intel hardware validation remains outstanding; simulated capability and memory-pressure tests are not substitutes for real hardware testing.

The permanent renderer remains an experimental development build. Selected gameplay has been demonstrated with E6 physically removed, and graphical and performance improvements have been measured. Full integration, native graphics library replacement, final independent architectural verification, full-game stability testing, visual parity and sustained performance targets remain pending. The current public release is still v0.5.0. No release date is confirmed.

## About these estimates

These figures are subjective development estimates, not measured completion percentages, visual accuracy scores or guarantees of release timing. Overall and category estimates are separate judgments, not arithmetic averages. Renderer estimates describe implementation progress rather than visual parity. Experimental progress is included where a working implementation or measurable improvement has been demonstrated, even when integration or validation remains outstanding. The exposure correction is not yet accepted, and P4 and P6 are not formally complete. The comparison views use the previous published estimates from 10 December; no separate 11 December snapshot is available. Gains are expressed in percentage points. Performance and compatibility estimates remain conservative because the game is still slow and the minimum hardware target is unverified.

<details>
<summary>Text version of detailed milestones</summary>

### Renderer

| Milestone | Estimated progress | Change since 10 December |
|---|---:|---:|
| Core Renderer | 98% | — |
| Geometry & Environments | 88% | +1 pp |
| Textures & Materials | 88% | +1 pp |
| Lighting & Shadows | 90% | +3 pp |
| Post-Processing | 85% | +5 pp |
| UI & Subtitles | 95% | — |
| Tessellation | 80% | — |
| Hair & Transparency | 92% | +2 pp |
| Fur Rendering | 65% | — |
| Native Geometry Shaders | 85% | — |

### Architecture

| Milestone | Estimated progress | Change since 10 December |
|---|---:|---:|
| P0 — Native Functionality | 100% | — |
| P1a — Shared GPU Memory | 100% | — |
| P1b — Arbitrary Buffer Offsets | 100% | — |
| P1c — Memory Management | 99% | — |
| P1d — GPU Write-Back (Functional) | 100% | — |
| P1e — CPU-Write Tracking | 100% | — |
| P2 — Native GPU Synchronisation | 93% | +1 pp |
| P3 — Native Display & Presentation | 97% | +7 pp |
| P4 — Legacy Renderer Removal | 90% | +90 pp |
| P5 — Native CPU Independence | 99% | — |
| P6 — Final Architectural Verification | 50% | +36 pp |

### Release Preparation

| Milestone | Estimated progress | Change since 10 December |
|---|---:|---:|
| Performance Optimisation | 40% | +5 pp |
| Gameplay & Stability Testing | 65% | +2 pp |
| Hardware Compatibility | 40% | — |

</details>
