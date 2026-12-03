# v0.6.0 — Development Progress

[Back to README](README.md)

v0.6.0 focuses on completing the permanent native renderer and its supporting architecture, which have been in development since the start of the project, with E6 serving as a temporary solution to allow gameplay in the meantime. This transition better aligns with the project's original goals while aiming to improve graphical accuracy, performance and stability.

**Last updated: 3 December 2026**

![Estimated overall development progress: 86%, renderer 96%, architecture 94%, release preparation 51%](docs/progress/overview.svg)

## Detailed milestones

![Detailed renderer, architecture and release preparation progress](docs/progress/details.svg)

**Colour key:** Red = 0–39%; orange = 40–79%; green = 80–100%. Overall progress is always green.

## Latest development progress

- **Native functionality extraction (P0):** completed and integrated, including native GPU selection and pipeline-cache handling.
- **Native memory management (P1):** P1a and P1b remain complete. P1c has been reopened following extended testing that exposed allocation and write-back weaknesses. Several data-loss bugs have been corrected in synthetic tests, and a new span-based allocator passes key fragmentation tests without increasing the 128 MB kept-memory budget. Full correctness, throughput and extended gameplay validation remain outstanding.
- **GPU write-back (P1d):** the functional development gate remains complete. A new write-back correction was optimised from 60.7 ms to approximately 8 ms per frame in a synthetic stress test; this is not a live-game frame-time measurement. Further correctness and performance work remains under P1c.
- **CPU-write tracking (P1e):** development gate completed, including the fix for the Chapter 1 freeze caused by shared tracking and temporary renderer interaction.
- **Native GPU synchronisation (P2):** asynchronous GPU submission has been implemented in an isolated development build and passed standalone tests on the development GPU, including a 3,000-frame run. Game-visible synchronisation, fence-based resource recycling and in-game validation remain outstanding.
- **Native presentation (P3):** preparation has begun in parallel with memory work, including a plan for independent frame counting, video output and progressive NGF-only testing. Independent on-screen gameplay has not yet been demonstrated.
- **Native CPU independence (P5):** the assigned CPU implementation work and integration regression have passed, including 25/25 CPU self-tests. CPU-only v1.00 testing has also passed in the tested prologue scenes. Removal of the remaining trap-based pointer repair, full v1.00 rendering and wider hardware validation remain outstanding.
- **Testing improvements:** mandatory synthetic memory tests now catch many regressions in seconds before gameplay testing. A 100,000-frame synthetic memory soak completed in approximately 6.5 minutes with stable memory gauges. Automated chapter navigation, scene validation and early termination on definitive failures have also improved. These tests complement, rather than replace, real gameplay validation.

## Current focus

- Complete P1c memory correctness, including measured GPU-written ranges, partial CPU/GPU write merging, write-back throughput and extended tests across chapter transitions.
- Continue P2 and P3 preparation in parallel. Validate game-visible GPU synchronisation and fence-based resource lifetimes before testing the permanent renderer independently.
- Progress to NGF-only gameplay after the required memory and synchronisation gates pass, then remove E6 and every remaining dependency on it. Temporary coexistence fixes are kept to the minimum needed for development.
- Investigate remaining geometry, lighting, fog, shadows, hair and camera-cut rendering issues against the original PS4 game, and optimise overall frame times.
- Complete full-game stability, hardware compatibility and final architectural verification. The final v0.6.0 architecture is intended to operate without emulation or a legacy renderer fallback.

## Compatibility and release status

Development testing is currently focused on the original game with update 1.03. CPU-only v1.00 tests have passed in selected prologue scenes, but native renderer support for v1.00 is still outstanding. Actual GPU development testing is on an NVIDIA RTX 3090 Ti. AMD and Intel hardware validation remains outstanding; simulated capability and memory-pressure tests are not substitutes for real hardware testing.

The permanent renderer remains a development build. Independent on-screen presentation, complete E6 removal, full-game stability testing and sustained 60 FPS validation are still pending. No release date is confirmed.

## About these estimates

These figures are approximate development estimates, not measured completion percentages, visual accuracy scores or guarantees of release timing. They may change as testing uncovers additional work. Overall and category estimates are separate judgments, not arithmetic averages of the subparts. A completed subpart indicates its development gate has passed, not full-game validation or production readiness. P1c is reopened and remains incomplete; the P1d functional gate is complete, but performance and final independence checks remain open. P2 and P3 estimates include preparation and standalone implementation, not independent gameplay. P5 and the final architecture audit are not complete. Release preparation remains unchanged pending stronger gameplay and performance evidence.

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
| P2 — Native GPU Synchronisation | 45% |
| P3 — Native Display & Presentation | 5% |
| P4 — Legacy Renderer Removal | 0% |
| P5 — Native CPU Independence | 99% |
| P6 — Final Architectural Verification | 8% |

### Release Preparation

| Milestone | Estimated progress |
|---|---:|
| Performance Optimisation | 25% |
| Gameplay & Stability Testing | 50% |
| Hardware Compatibility | 35% |

</details>
