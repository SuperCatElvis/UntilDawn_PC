# v0.6.0 — Development Progress

[Back to README](README.md)

v0.6.0 focuses on completing the permanent native renderer and its supporting architecture, which have been in development since the start of the project, with E6 serving as a temporary solution to allow gameplay in the meantime. This transition better aligns with the project's original goals while aiming to improve graphical accuracy, performance and stability.

**Last updated: 10 December 2026**

![Estimated overall development progress: 94%, renderer 98%, architecture 97%, release preparation 65%](docs/progress/overview.svg)

## Detailed milestones

![Detailed renderer, architecture and release preparation progress](docs/progress/details.svg)

**Colour key:** Red = 0–39%; orange = 40–79%; green = 80–100%. Overall progress is always green.

## Latest development progress

### Performance and graphical development (7–10 December)

- **CPU performance:** four experimental optimisations have been combined successfully: skipping redundant memory fingerprints, copying outside the recording lock, narrowing memory reads to the required ranges, and reusing verified immutable memory ranges. The combined development build (P73) averaged 9.76 FPS in the measured gameplay section, compared with 8.68 FPS across two baseline runs, an improvement of 12.4%. Recording CPU time fell by approximately 8%. All three runs exited cleanly with no backend errors, and all four options were exercised. These options remain off by default pending full regression testing and approval.
- **GPU synchronisation:** scoped barriers substantially reduced unnecessary full GPU barriers. In two gameplay windows, measured total GPU time fell from approximately 107 ms to 57 ms and from 71 ms to 43 ms (approximately 40–47%). Synchronisation validation was clean in the smoke tests. The standalone comparison did not demonstrate an FPS gain, and the increase in measured time inside render passes exceeded the predefined criterion. The option remains experimental and off by default; combined CPU and GPU performance validation is outstanding.
- **Renderer performance comparison:** direct profiling of E6 and NGF identified excessive CPU recording and resource-binding work, and GPU overhead outside render passes, as major remaining performance problems. Time measured inside NGF's render passes was comparable to E6 in the sampled gameplay sections. This provides a clearer direction for optimisation without replacing the permanent native renderer. The sustained 60 FPS target remains outstanding.
- **Graphical progress:** development work on geometry, materials, character skin and eye shading, and lighting has continued. Selected geometry-buffer and ambient-lighting outputs match E6 closely, including comparisons where the hair-related geometry target matched exactly. Visual consistency remains unresolved, including a potential character-flicker regression associated with earlier face and eye changes.
- **Hair and transparency:** the original hair fragment-list rendering path has been isolated as a contributor to the remaining hair corruption. Temporarily disabling the fragment draws removed some smoky transparency but also removed correct hair colour, so disabling the feature is not an acceptable permanent solution. The four relevant original shaders have been decoded from the locally installed game using the project's own tools. Fragment sorting, blending and shader translation remain under investigation. No confirmed permanent hair fix has been demonstrated.
- **Testing and diagnostics:** automatic prerequisite checks now verify that experimental options are actually exercised, detect missing evidence at run end, and check log expectations before queuing. Reference-driven comparisons, draw-relative snapshots, camera-cut detection and text-only diagnostic dumps have also been developed. These improve the ability to investigate defects, but do not constitute formal renderer acceptance. Extended regression testing remains incomplete.

### Major milestone — independent native gameplay and lighting (6 December)

- **Independent native rendering (NGF):** the main menu and selected prologue scenes now run and present independently of E6. Multiple diagnostic gameplay runs completed with exit code 0 and reported no E6 or emulation-path execution. This is not yet full-game or architectural acceptance.
- **Major graphical improvement (6 December):** an experimental native lighting-data fix restored recognisable character faces, clothing, environmental detail and lighting, substantially reducing the widespread scene blur. The investigation identified empty per-light GPU buffers and invalid floating-point results entering the HDR scene during lighting. The new path populates native GPU buffers from data supplied by the game's original API calls, without recreating the console constant engine or writing those tables into game memory. The candidate build and screenshots have been preserved; detailed validation remains underway.
- **Remaining graphical issues:** geometry distortion, bright overlapping surfaces, exterior visibility and brightness, fog and transparency, dark patches on faces and clothing, eye shading, missing or blocky hair, square artefacts, camera-cut corruption and inconsistent lighting/exposure. These are tracked separately. Visual parity with the original PS4 game has not been achieved.

### Architecture and stability

- **Native functionality extraction (P0):** completed and integrated, including native GPU selection and pipeline-cache handling.
- **Native memory management (P1):** experimental device-aware memory tiers and capacity diagnostics have been implemented. In a 4,500-frame independent Beth test (Q36), a 256 MB kept region and 512 MB circular ring eliminated the previously observed capacity-related losses. Peak use was 202 MB and 428 MB respectively. A 128 MB write-back ring peaked at 104 MB. These configurations remain experimental; full-game demand, lower-memory support and formal acceptance remain outstanding.
- **Rendering-pass integrity:** an experimental pass-atomic recording fix reduced backend errors from 1,694 to zero in the Beth comparison, with approximately 400,000 complete passes published. Q36 and Q37 reported no dropped records or lost draws and exited cleanly.
- **GPU write-back (P1d) and CPU-write tracking (P1e):** existing functional development gates remain complete. Independent write-back submission resolved the earlier circular wait that froze the main menu. Extended correctness and resource-lifetime testing remains open.
- **Native GPU synchronisation (P2):** independent gameplay and clean shutdown have been demonstrated in selected runs, with zero reported S4 validation failures in Q36. More targeted synchronisation checks and scoped-barrier experiments have since been completed. Full integration and long-duration validation remain outstanding.
- **Native presentation (P3):** independent on-screen menu and prologue presentation are demonstrated, with further selected gameplay scenes exercised through NGF alone. Full-game visual correctness and presentation validation remain open.
- **Legacy renderer removal (P4):** E6 is not executed in the reported independent runs, but remains in the development tree as a temporary reference. Physical removal and dependency verification have not started.
- **Native CPU independence (P5):** the assigned CPU implementation work and integration regression have passed, including 25/25 CPU self-tests. CPU-only v1.00 testing has passed in selected prologue scenes. Removal of the remaining trap-based pointer repair, full v1.00 rendering and wider hardware validation remain outstanding.
- **Architecture verification (P6):** the final architecture must contain no CPU, GPU, memory or other console hardware emulation, no PS4 command-processor or constant-engine model, and no E6 dependency or fallback. Earlier static and dynamic checks found no compute-queue doorbell use across 19 tested scenes; full-game coverage and final independent audit remain required.

### Performance, memory and testing

- **Performance:** still substantially below the target. The earlier Q36 run recorded a median frame time of 63 ms (approximately 16 FPS equivalent), with a median GPU time of 21 ms. These figures reflect a different test configuration and are not directly comparable with the 10 December gameplay averages. The recent combined CPU experiment achieved a 12.4% FPS improvement in its measured section, while scoped barriers reduced measured GPU time without a standalone FPS improvement. CPU recording overhead and frame-time spikes remain major bottlenecks. Further optimisation and combined validation are required.
- **Hardware compatibility:** Q36 reported approximately 5.1 GB device-local VRAM use on the development GPU. The earlier Q34 run peaked at 10.4 GB resident RAM and 16.1 GB committed memory. The 8 GB RAM / 6 GB VRAM compatibility target is not yet demonstrated. Device limits, adaptive allocation and lower-memory configurations need further testing.
- **Testing improvements:** targeted checks and gameplay are used for isolated experimental changes, with full regression testing reserved for major integration, formal milestone acceptance and release candidates. Existing tests and historical results are preserved. All 28 scaled memory-overflow tests passed in the reported host configuration. The 10 December daytime regression was partial: menu and Episode 2 runs completed cleanly, while other scenarios require follow-up because of test configuration, timeouts or an observed temporary stall. Experimental gameplay results do not constitute formal acceptance.

## Current focus

- Correct the original hair fragment-rendering path, investigate the potential character face and eye regression, and address the remaining geometry, material, transparency, camera-cut and exposure defects. The original PS4 rendering behaviour remains the target, including features that E6 does not fully support.
- Complete native memory, synchronisation and presentation correctness across longer gameplay windows and chapter transitions; retain zero-loss requirements.
- Continue optimising CPU recording overhead, GPU frame times and memory consumption towards sustained 60 FPS, with 120 FPS as a stretch target. Validate successful experimental CPU optimisations and assess the combined effect of scoped GPU barriers.
- Permanently remove E6 and its dependencies, complete the remaining native CPU work and conduct a final architectural audit.
- Complete full-game stability, original-game visual comparisons and real hardware compatibility testing before release.

## Compatibility and release status

Development testing is currently focused on the original game with update 1.03. CPU-only v1.00 tests have passed in selected prologue scenes, but native renderer support for v1.00 is still outstanding. Actual GPU development testing is on an NVIDIA RTX 3090 Ti. AMD and Intel hardware validation remains outstanding; simulated capability and memory-pressure tests are not substitutes for real hardware testing.

The permanent renderer remains an experimental development build. Independent on-screen presentation and selected gameplay have been demonstrated, with further graphical development and measurable improvements in experimental CPU and GPU performance. Complete E6 removal, full-game stability testing, visual parity and sustained 60 FPS validation remain pending. No release date is confirmed.

## About these estimates

These figures are subjective development estimates, not measured completion percentages, visual accuracy scores or guarantees of release timing. Overall and category estimates are separate judgments, not arithmetic averages. Renderer estimates describe implementation progress rather than visual parity. P1c, P2, P3 and P5 remain open pending formal acceptance; P4 remains at zero until physical removal begins. The latest detailed increases reflect incremental rendering development, additional independent gameplay and presentation testing, and measured experimental performance improvements, not a release-ready build. Headline estimates are unchanged. Hair and transparency remain unchanged pending a confirmed fix. Performance and compatibility estimates remain conservative because the game is still slow and the minimum hardware target is unverified.

<details>
<summary>Text version of detailed milestones</summary>

### Renderer

| Milestone | Estimated progress |
|---|---:|
| Core Renderer | 98% |
| Geometry & Environments | 87% |
| Textures & Materials | 87% |
| Lighting & Shadows | 87% |
| Post-Processing | 80% |
| UI & Subtitles | 95% |
| Tessellation | 80% |
| Hair & Transparency | 90% |
| Fur Rendering | 65% |
| Native Geometry Shaders | 85% |

### Architecture

| Milestone | Estimated progress |
|---|---:|
| P0 — Native Functionality | 100% |
| P1a — Shared GPU Memory | 100% |
| P1b — Arbitrary Buffer Offsets | 100% |
| P1c — Memory Management | 99% |
| P1d — GPU Write-Back (Functional) | 100% |
| P1e — CPU-Write Tracking | 100% |
| P2 — Native GPU Synchronisation | 92% |
| P3 — Native Display & Presentation | 90% |
| P4 — Legacy Renderer Removal | 0% |
| P5 — Native CPU Independence | 99% |
| P6 — Final Architectural Verification | 14% |

### Release Preparation

| Milestone | Estimated progress |
|---|---:|
| Performance Optimisation | 35% |
| Gameplay & Stability Testing | 63% |
| Hardware Compatibility | 40% |

</details>
