# v0.6.0 — Development Progress

[Back to README](README.md)

v0.6.0 focuses on completing the permanent native renderer and its supporting architecture, which have been in development since the start of the project, with E6 serving as a temporary solution to allow gameplay in the meantime. This transition better aligns with the project's original goals while aiming to improve graphical accuracy, performance and stability.

**Last updated: 6 December 2026**

![Estimated overall development progress: 94%, renderer 98%, architecture 97%, release preparation 65%](docs/progress/overview.svg)

## Detailed milestones

![Detailed renderer, architecture and release preparation progress](docs/progress/details.svg)

**Colour key:** Red = 0–39%; orange = 40–79%; green = 80–100%. Overall progress is always green.

## Latest development progress

### Major milestone — independent native gameplay and lighting

- **Independent native rendering (NGF):** the main menu and selected prologue scenes now run and present independently of E6. Multiple diagnostic gameplay runs completed with exit code 0 and reported no E6 or emulation-path execution. This is not yet full-game or architectural acceptance.
- **Major graphical improvement (6 December):** an experimental native lighting-data fix restored recognisable character faces, clothing, environmental detail and lighting, substantially reducing the widespread scene blur. The investigation identified empty per-light GPU buffers and invalid floating-point results entering the HDR scene during lighting. The new path populates native GPU buffers from data supplied by the game's original API calls, without recreating the console constant engine or writing those tables into game memory. The candidate build and screenshots have been preserved; detailed validation remains underway.
- **Remaining graphical issues:** geometry distortion, bright overlapping surfaces, exterior visibility, fog and transparency, dark patches on faces and clothing, eye shading, missing or blocky hair, square artefacts and inconsistent lighting/exposure. These are tracked separately. Visual parity with the original PS4 game has not been achieved.

### Architecture and stability

- **Native functionality extraction (P0):** completed and integrated, including native GPU selection and pipeline-cache handling.
- **Native memory management (P1):** experimental device-aware memory tiers and capacity diagnostics have been implemented. In a 4,500-frame independent Beth test (Q36), a 256 MB kept region and 512 MB circular ring eliminated the previously observed capacity-related losses. Peak use was 202 MB and 428 MB respectively. A 128 MB write-back ring peaked at 104 MB. These configurations remain experimental; full-game demand, lower-memory support and formal acceptance remain outstanding.
- **Rendering-pass integrity:** an experimental pass-atomic recording fix reduced backend errors from 1,694 to zero in the Beth comparison, with approximately 400,000 complete passes published. Q36 and Q37 reported no dropped records or lost draws and exited cleanly.
- **GPU write-back (P1d) and CPU-write tracking (P1e):** existing functional development gates remain complete. Independent write-back submission resolved the earlier circular wait that froze the main menu. Extended correctness and resource-lifetime testing remains open.
- **Native GPU synchronisation (P2):** independent gameplay and clean shutdown have now been demonstrated in selected runs, with zero reported S4 validation failures in Q36. Full integration and long-duration validation remain outstanding.
- **Native presentation (P3):** independent on-screen menu and prologue presentation are demonstrated. Full-game visual correctness and presentation validation remain open.
- **Legacy renderer removal (P4):** E6 is not executed in the reported independent runs, but remains in the development tree as a temporary reference. Physical removal and dependency verification have not started.
- **Native CPU independence (P5):** the assigned CPU implementation work and integration regression have passed, including 25/25 CPU self-tests. CPU-only v1.00 testing has passed in selected prologue scenes. Removal of the remaining trap-based pointer repair, full v1.00 rendering and wider hardware validation remain outstanding.
- **Architecture verification (P6):** the final architecture must contain no CPU, GPU, memory or other console hardware emulation, no PS4 command-processor or constant-engine model, and no E6 dependency or fallback. Earlier static and dynamic checks found no compute-queue doorbell use across 19 tested scenes; full-game coverage and final independent audit remain required.

### Performance, memory and testing

- **Performance:** still substantially below the target. Q36's median frame time was 63 ms (approximately 16 FPS equivalent), with a median GPU time of 21 ms. CPU recording overhead and frame-time spikes remain major bottlenecks. The latest lighting fix has not demonstrated a performance improvement.
- **Hardware compatibility:** Q36 reported approximately 5.1 GB device-local VRAM use on the development GPU. The earlier Q34 run peaked at 10.4 GB resident RAM and 16.1 GB committed memory. The 8 GB RAM / 6 GB VRAM compatibility target is not yet demonstrated. Device limits, adaptive allocation and lower-memory configurations need further testing.
- **Testing improvements:** targeted checks and gameplay are now used for isolated experimental changes, with full regression testing reserved for major integration, formal milestone acceptance and release candidates. Existing tests and historical results are preserved. All 28 scaled memory-overflow tests passed in the reported host configuration; experimental gameplay results do not constitute formal acceptance.

## Current focus

- Validate the native lighting-data fix, including unresolved table data and remaining invalid rendering values, then address the separately tracked geometry, material, hair, eye, transparency and exposure defects.
- Complete native memory, synchronisation and presentation correctness across longer gameplay windows and chapter transitions; retain zero-loss requirements.
- Optimise CPU recording overhead, GPU frame times and memory consumption towards sustained 60 FPS, with 120 FPS as a stretch target.
- Permanently remove E6 and its dependencies, complete the remaining native CPU work and conduct a final architectural audit.
- Complete full-game stability, original-game visual comparisons and real hardware compatibility testing before release.

## Compatibility and release status

Development testing is currently focused on the original game with update 1.03. CPU-only v1.00 tests have passed in selected prologue scenes, but native renderer support for v1.00 is still outstanding. Actual GPU development testing is on an NVIDIA RTX 3090 Ti. AMD and Intel hardware validation remains outstanding; simulated capability and memory-pressure tests are not substitutes for real hardware testing.

The permanent renderer remains an experimental development build. Independent on-screen presentation and selected prologue gameplay have been demonstrated, with a major visual improvement in the latest candidate. Complete E6 removal, full-game stability testing, visual parity and sustained 60 FPS validation remain pending. No release date is confirmed.

## About these estimates

These figures are subjective development estimates, not measured completion percentages, visual accuracy scores or guarantees of release timing. Overall and category estimates are separate judgments, not arithmetic averages. Renderer estimates describe implementation progress rather than visual parity. P1c, P2, P3 and P5 remain open pending formal acceptance; P4 remains at zero until physical removal begins. The latest increase reflects independent gameplay, clean diagnostic runs and the demonstrated lighting improvement, not a release-ready build. Performance and compatibility estimates remain conservative because the game is still slow and the minimum hardware target is unverified.

<details>
<summary>Text version of detailed milestones</summary>

### Renderer

| Milestone | Estimated progress |
|---|---:|
| Core Renderer | 98% |
| Geometry & Environments | 85% |
| Textures & Materials | 85% |
| Lighting & Shadows | 85% |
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
| P2 — Native GPU Synchronisation | 90% |
| P3 — Native Display & Presentation | 85% |
| P4 — Legacy Renderer Removal | 0% |
| P5 — Native CPU Independence | 99% |
| P6 — Final Architectural Verification | 14% |

### Release Preparation

| Milestone | Estimated progress |
|---|---:|
| Performance Optimisation | 30% |
| Gameplay & Stability Testing | 60% |
| Hardware Compatibility | 40% |

</details>
