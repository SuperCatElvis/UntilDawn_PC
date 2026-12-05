# v0.6.0 — Development Progress

[Back to README](README.md)

v0.6.0 focuses on completing the permanent native renderer and its supporting architecture, which have been in development since the start of the project, with E6 serving as a temporary solution to allow gameplay in the meantime. This transition better aligns with the project's original goals while aiming to improve graphical accuracy, performance and stability.

**Last updated: 5 December 2026**

![Estimated overall development progress: 86%, renderer 96%, architecture 94%, release preparation 51%](docs/progress/overview.svg)

## Detailed milestones

![Detailed renderer, architecture and release preparation progress](docs/progress/details.svg)

**Colour key:** Red = 0–39%; orange = 40–79%; green = 80–100%. Overall progress is always green.

## Latest development progress

- **Native functionality extraction (P0):** completed and integrated, including native GPU selection and pipeline-cache handling.
- **Native memory management (P1):** P1a and P1b remain complete. P1c remains open. The latest capacity correction passed synthetic regression testing, including the previously failing 39,401-record scenario with zero drops. Ten subsequent gameplay tests recorded no silent data losses, but heavy Lodge workloads still exceeded the memory limit and dropped records. Log analysis showed that the initial comparison mixed light and heavy versions of the scene; a regression attributable to the correction has not been established. A controlled A/B comparison is underway. The heavy workload has a reported live working set of approximately 130 MB; the 128 MB kept-memory budget remains unchanged. P1c is not accepted or closed.
- **GPU write-back (P1d):** the functional development gate remains complete. A new write-back correction was optimised from 60.7 ms to approximately 8 ms per frame in a synthetic stress test; this is not a live-game frame-time measurement. Further correctness and performance work remains under P1c.
- **CPU-write tracking (P1e):** development gate completed, including the fix for the Chapter 1 freeze caused by shared tracking and temporary renderer interaction.
- **Native GPU synchronisation (P2):** asynchronous GPU submission and fence-based resource release have progressed in isolated development builds, with standalone tests passing. Standalone fence-release and synchronisation-order tests have progressed, including the shared native release mechanism. Integration of game-visible completion, resource lifetimes and deliberately delayed GPU work still requires gameplay validation.
- **Native presentation (P3):** independent presentation and frame-counting components are being developed alongside memory work. An optional high-precision Windows frame-pacing timer reduced background/hidden-window p95 frame times from approximately 30 ms to 18 ms in development testing; normal running was unchanged. Independent on-screen gameplay and final integration remain outstanding.
- **Native CPU independence (P5):** the assigned CPU implementation work and integration regression have passed, including 25/25 CPU self-tests. CPU-only v1.00 testing has also passed in the tested prologue scenes. Removal of the remaining trap-based pointer repair, full v1.00 rendering and wider hardware validation remain outstanding.
- **Testing improvements:** a parallel regression gate has been validated against both a known passing and a known failing build, reproducing their scenario verdicts and record counts. Full development gates now take approximately 16–19 minutes rather than 110 minutes on the development PC (around six times faster). The latest build passed its parallel gate in 18.6 minutes. Full serial regression testing remains mandatory for formal P1 acceptance; real gameplay validation remains essential.

- **Low-memory support:** simulated VRAM-limit and allocation tests have progressed. A texture-reclamation design has been prepared to free unused textures before refusing allocations, without lowering texture detail. Implementation and real low-VRAM hardware testing remain outstanding.
- **Architecture verification:** static analysis, dynamic lookup checks and 19 tested scenes found no use of the original game’s compute-queue doorbells. The unused command-processing path is excluded from the planned production renderer; a fail-fast check and full-game coverage requirements remain in place.

## Current focus

- Complete P1c memory correctness, prioritising safe management of the heavy-scene live working set, fence-safe reclamation, zero dropped records and zero silent data loss under normal and deliberately slowed GPU workloads. Continue extended tests across chapter transitions.
- Continue P2 and P3 preparation in parallel. Validate game-visible GPU synchronisation and fence-based resource lifetimes before testing the permanent renderer independently.
- Progress to NGF-only gameplay after the required memory and synchronisation gates pass, then remove E6 and every remaining dependency on it. Temporary coexistence fixes are kept to the minimum needed for development.
- Investigate remaining geometry, lighting, fog, shadows, hair and camera-cut rendering issues against the original PS4 game, including investigation of intermittent blue eye flashes observed in E6 (NGF reproduction unconfirmed), and optimise overall frame times.
- Complete full-game stability, hardware compatibility and final architectural verification. The final v0.6.0 architecture is intended to operate without emulation or a legacy renderer fallback.

## Compatibility and release status

Development testing is currently focused on the original game with update 1.03. CPU-only v1.00 tests have passed in selected prologue scenes, but native renderer support for v1.00 is still outstanding. Actual GPU development testing is on an NVIDIA RTX 3090 Ti. AMD and Intel hardware validation remains outstanding; simulated capability and memory-pressure tests are not substitutes for real hardware testing.

The permanent renderer remains a development build. Independent on-screen presentation, complete E6 removal, full-game stability testing and sustained 60 FPS validation are still pending. No release date is confirmed.

## About these estimates

These figures are approximate development estimates, not measured completion percentages, visual accuracy scores or guarantees of release timing. They may change as testing uncovers additional work. Overall and category estimates are separate judgments, not arithmetic averages of the subparts. A completed subpart indicates its development gate has passed, not full-game validation or production readiness. P1c is reopened and remains incomplete; the P1d functional gate is complete, but performance and final independence checks remain open. P2 and P3 estimates include preparation and standalone implementation, not independent gameplay. P5 and the final architecture audit are not complete. The 5 December estimates reflect completed implementation and standalone validation in synchronisation, presentation, architectural investigation and release preparation. P1c and graphical completion estimates are unchanged pending further evidence. Faster developer testing supports regression coverage but is not an increase in game performance. Low-memory compatibility estimates include simulated testing and design work, not certification on physical low-VRAM hardware.

<details>
<summary>Text version of detailed milestones</summary>

### Renderer

| Milestone | Estimated progress |
|---|---:|
| Core Renderer | 96% |
| Geometry & Environments | 85% |
| Textures & Materials | 85% |
| Lighting & Shadows | 80% |
| Post-Processing | 75% |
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
| P1c — Memory Management | 95% |
| P1d — GPU Write-Back (Functional) | 100% |
| P1e — CPU-Write Tracking | 100% |
| P2 — Native GPU Synchronisation | 60% |
| P3 — Native Display & Presentation | 25% |
| P4 — Legacy Renderer Removal | 0% |
| P5 — Native CPU Independence | 99% |
| P6 — Final Architectural Verification | 12% |

### Release Preparation

| Milestone | Estimated progress |
|---|---:|
| Performance Optimisation | 28% |
| Gameplay & Stability Testing | 55% |
| Hardware Compatibility | 40% |

</details>
