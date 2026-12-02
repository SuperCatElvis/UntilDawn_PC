# v0.6.0 — Development Progress

[Back to README](README.md)

v0.6.0 focuses on completing the permanent native renderer and its supporting architecture, which have been in development since the start of the project, with E6 serving as a temporary solution to allow gameplay in the meantime. This transition better aligns with the project's original goals while aiming to improve graphical accuracy, performance and stability.

**Last updated: 2 December 2026**

![Estimated overall development progress: 82%, renderer 95%, architecture 94%, release preparation 51%](docs/progress/overview.svg)

## Detailed milestones

![Detailed renderer, architecture and release preparation progress](docs/progress/details.svg)

**Colour key:** Red = 0–39%; orange = 40–79%; green = 80–100%. Overall progress is always green.

## Latest development progress

- **Native functionality extraction (P0):** completed and integrated, including native GPU selection and pipeline-cache handling.
- **Native memory management (P1a–P1c):** completed development gates, including memory allocation, lifetime management and texture-array fixes. Validation passed in the prologue lodge, Chapter 1 and the Chapter 10 cave.
- **GPU write-back (P1d):** functional development gate completed. The write-back hang was resolved, expensive Windows memory queries were eliminated, and no copies were dropped or left pending in the latest tests. Further performance work and final independence verification remain required.
- **Native CPU independence (P5):** all six implementation changes passed independent v1.03 testing and have been integrated into the development tree. Final integration regression, original v1.00 CPU testing and remaining cleanup are outstanding.
- **Testing improvements:** stronger scene, gameplay, feature-coverage, Vulkan validation and image-comparison checks. Simulated lower GPU capability checks have also passed; these do not establish full graphics compatibility.

## Current focus

- Resolve the Chapter 1 freeze involving the shared CPU-write tracking service and complete its validation (P1e).
- Complete independent GPU synchronisation and presentation, then remove E6 and validate the standalone native build.
- Improve remaining lighting, fog, shadows, hair and camera-cut rendering issues, and optimise GPU write-back and overall frame times.
- Complete CPU compatibility testing, final architectural verification and full-game regression testing.

## Compatibility and release status

Development testing is currently focused on the original game with update 1.03. Native renderer support for v1.00 is not yet implemented; CPU-only v1.00 testing is ongoing and does not establish full compatibility. Actual GPU development testing is on an NVIDIA RTX 3090 Ti. AMD and Intel hardware validation remains outstanding; simulated capability testing is not a substitute for real hardware testing.

The permanent renderer remains a development build. Independent on-screen presentation, complete E6 removal, full-game stability testing and sustained 60 FPS validation are still pending. No release date is confirmed.

## About these estimates

These figures are approximate development estimates, not measured completion percentages, visual accuracy scores or guarantees of release timing. They may change as testing uncovers additional work. Overall and category estimates are separate judgments, not arithmetic averages of the subparts. A completed subpart indicates its development gate has passed, not full-game validation or production readiness. The P1d functional gate is complete, but its performance target and E6 independence checks remain open. P5 and the final architecture audit are not complete.

<details>
<summary>Text version of detailed milestones</summary>

### Renderer

| Milestone | Estimated progress |
|---|---:|
| Core Renderer | 95% |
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
| P1c — Memory Management | 100% |
| P1d — GPU Write-Back (Functional) | 100% |
| P1e — CPU-Write Tracking | 88% |
| P2 — Native GPU Synchronisation | 20% |
| P3 — Native Display & Presentation | 0% |
| P4 — Legacy Renderer Removal | 0% |
| P5 — Native CPU Independence | 98% |
| P6 — Final Architectural Verification | 8% |

### Release Preparation

| Milestone | Estimated progress |
|---|---:|
| Performance Optimisation | 25% |
| Gameplay & Stability Testing | 50% |
| Hardware Compatibility | 35% |

</details>
