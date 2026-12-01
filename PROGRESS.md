# v0.6.0 — Development Progress

[Back to README](README.md)

The next major update focuses on a new native renderer, independent supporting architecture, graphical accuracy, performance and stability. The renderer is currently being tested in development builds; independent gameplay and release validation are still pending.

**Last updated: 1 December 2026**

![Estimated overall development progress: 50%, renderer 85%, architecture 60%, release preparation 15%](docs/progress/overview.svg)

## Detailed milestones

![Detailed renderer, architecture and release preparation progress](docs/progress/details.svg)

**Colour key:** Red = 0–39%; orange = 40–79%; green = 80–100%. Overall progress is always green.

## Current focus

- Native memory management and CPU-write tracking: the diagnostic approach has been tested in the cave and Chapter 1; permanent implementation and lodge verification remain.
- Improve repeatability of graphical comparisons and investigate remaining lighting, hair and camera-cut issues.
- Complete independent GPU synchronisation and presentation, then remove the legacy renderer and validate the standalone build.

## About these estimates

These figures are approximate development estimates, not measured completion percentages, visual accuracy scores or guarantees of release timing. They may change as testing uncovers additional work. Overall and category estimates are separate judgments, not arithmetic averages of the subparts. A completed subpart does not imply full-game validation.

<details>
<summary>Text version of detailed milestones</summary>

### Renderer

| Milestone | Estimated progress |
|---|---:|
| Core Renderer | 85% |
| Geometry & Environments | 85% |
| Textures & Materials | 85% |
| Lighting & Shadows | 80% |
| Post-Processing | 75% |
| UI & Subtitles | 95% |
| Tessellation | 80% |
| Hair & Transparency | 50% |

### Architecture

| Milestone | Estimated progress |
|---|---:|
| Native Functionality | 60% |
| Shared GPU Memory | 95% |
| Arbitrary Buffer Offsets | 100% |
| Memory Management & Synchronisation | 90% |
| CPU-Write Tracking | 50% |
| Native GPU Synchronisation | 0% |
| Native Display & Presentation | 0% |
| Legacy Renderer Removal | 0% |
| Native CPU Independence | 75% |

### Release Preparation

| Milestone | Estimated progress |
|---|---:|
| Performance Optimisation | 15% |
| Gameplay & Stability Testing | 10% |
| Hardware Compatibility | 10% |
| Final Architectural Verification | 5% |

</details>
