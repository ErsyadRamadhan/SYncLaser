# SYncLaser / LaserBridge Pro

**Real-Time Resolume Arena (FFGL 2.1/2.2) to Pangolin BEYOND Laser Mapping & Control Suite**

SYncLaser (LaserBridge Pro) is a production-grade C++20 desktop laser mapping, calibration, and real-time video-to-laser conversion suite engineered for live VJ and laser show workflows. Built with functional parity to [LaserBridge](https://laserbridge.net/) and extended with a native Win32 + Direct2D Desktop Mapping Studio, it connects **Resolume Arena / Avenue 7+** directly to **Pangolin BEYOND 5.5+** projection zones with zero-drift synchronization and fail-closed safety interlocks.

---

## Deliverables & Suite Components

| Deliverable | Binary / Location | Role |
| :--- | :--- | :--- |
| **Resolume FFGL 2.1/2.2 Plugin** | `build/FFGLLaserBridge.dll` (auto-installed to `%USERPROFILE%\Documents\Resolume Arena\Extra Effects\`) | Drops onto any Resolume clip, layer, or composition. Runs synchronized GLSL 4.10 video effects, double-buffered async PBO 320×180 readback, all 8 operational modes across 81 parameters in 10 collapsible groups, native `SetBeatInfo` + Webserver sync, and Protocol v2 / `BEYONDIO.dll` output. |
| **Native Desktop Mapping Studio** | `build/LaserBridge_Studio.exe` | Hardware-accelerated Win32 + Direct2D/DirectWrite dark studio app (`60 FPS`). Provides live composite/laser/mask/grid preview, interactive 4-corner perspective warp pins, editable ROI mapping regions, per-zone calibration, all 8 modes, preset CRUD + JSON import/export, fail-closed Arm/Blackout controls, real-time telemetry, and diagnostics log. |
| **Headless Device Bridge CLI** | `build/LaserBridge_BeyondDevice.exe` | Companion single-PC or LAN UDP bridge (`UDP :9022` data / `:9023` control). Launches `LaserBridge_Studio.exe` by default, or runs headless (`--headless --port <N>`) with ASCII laser preview, fail-closed silence blanking, and auto-reconnecting `BEYONDIO.dll` forwarding. |
| **Automated Verification Suite** | `build/test_suite.exe` | Multi-stage C++20 verification harness covering image conditioning, vectorization, 4-corner homography, galvo physics, all 8 modes, fail-closed safety/hotspot watchdogs, preset persistence, Protocol v2 UDP loopback, Resolume JSON parsing, live `BEYONDIO.dll` & `FFGLLaserBridge.dll` probes, and multithreaded soak benchmarks. |

---

## Architecture at a Glance

```mermaid
flowchart LR
    Resolume["Resolume Arena 7+\nFFGLLaserBridge.dll\n(Async PBO + GLSL 4.10)"]
    Studio["LaserBridge_Studio.exe\n(Win32 + Direct2D Mapping,\nPresets, Telemetry, Safety)"]
    BEYOND["Pangolin BEYOND 5.5+\nBEYONDIO.dll (x64)\nProjection Zones 1–32"]

    Resolume -->|"UDP :9022 (Protocol v2\nFrames + 120×68 Preview)"| Studio
    Studio -.->|"UDP :9023 (Arm, Blackout,\nMode, Geometry, Presets)"| Resolume
    Studio -->|"Zone Image SDK API\n(ldbSendFrameToImage)"| BEYOND
    Resolume -.->|"Direct Fallback when\nStudio is Offline"| BEYOND
```

For thread boundaries, memory management, Protocol v2 packet layouts, and the `BEYONDIO.dll` contract, see [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

---

## Core Capabilities

### 8 Operational Modes (Zero-Drift Video + Laser)
1. **Grid (Calibration):** Simultaneous outer border (`[-0.95, +0.95]`), internal grid, center crosshair, and corner registration marks on both video and laser for rapid BEYOND zone alignment.
2. **Trace Clip:** Continuous vector outline tracing of outer contours and inner holes with RDP simplification and nearest-neighbor path ordering.
3. **Beam Runners:** High-intensity beams racing along outlines with equalized point budget (`N beams (M pts/beam)`), fading comet tails, per-beam speed spread, and 5 directional flows (`Free Run`, `Left/Right`, `Top/Bottom`, `Center Out`, `Center In`).
4. **Sweep:** Synchronized video mask wipe and laser beam sweep at any angle (`0–360°`) with `Erase`/`Reveal`, `Bar`/`Trace`, `Auto Sweep` + manual `Fire Sweep`, video-side glow/sparks, and discrete laser spark embers.
5. **Trace Bars:** Moving rhythmic slicing bands (`Left`, `Right`, `Top`, `Bottom`, `Grid (both)`) with beat-synced slot stepping.
6. **Spotlight:** Roaming circular laser aperture with smooth-to-chaotic wander, video-side masking, rim glow, and cooling phosphor afterglow trail.
7. **Laser Cannon:** Pulsed laser bolts blasting persistent auto-scaled holes through a black video cover with expanding tinted energy ripples; resets automatically on clip trigger.
8. **Trace Reveal:** Single hot laser pen tracing shapes sequentially with fading tail, permanently revealing shapes in order (`L→R`, `R→L`, `T→B`, `B→T`) and resetting on clip re-trigger.

### Mapping, Geometry & Image Conditioning
- **Image Conditioning:** Brightness (`-1..+1`), Contrast (`0..3`), Invert Mask, Extract From (`Luma`, `Alpha`, `3×3 Sobel Edges`), HSV-guarded Color Key (`Hue`, `Tolerance`, `Key White`), Min Shape Size, RDP Smoothing, Max Shapes, and Show Mask.
- **Geometry & Perspective Mapping:** Position X/Y, Uniform/Independent Scale, Aspect Lock, Rotation (`-180°..+180°`), Flip X/Y, exact double-precision **4-corner perspective homography**, editable **ROI Mapping Regions** (with per-region zone routing), and **Per-Zone Calibration** overrides (Zones 1–16 / custom multi-zone up to 32).
- **Galvo Physics & Timing:** Scan Rate (`8–40 kpps`), Point Spacing, Corner Angle & Corner Dwell, Distance-Scaled Blanking Transit & Blank Dwell, Nearest-Neighbor Contour Ordering, Max Points budget, `Video Delay (+N ms)` ring buffer, and musical `… Sync` (`Off`, `4 Bars`..`1/16`).

### Fail-Closed Laser Safety
- **Disarmed by Default:** Both the FFGL plugin and Desktop Studio boot `DISARMED` (`arm_laser = false`); presets always save/load/import `DISARMED`.
- **Instant Blackout (`Space`):** Immediately blanks frames (`0 ms`, bypassing any `Video Delay` buffer) and invokes `ldbBlackout()` / `ldbDisableLaserOutput()`.
- **Dual-Layer Static Guard:** Monitors both global bounding spread and a **32×32 localized spatial density grid** to catch stationary burning hotspots even while other shapes animate.
- **Active Silence Timeout Blanking:** Automatically emits blanked frames when input stops (`>100 ms` engine / `>250 ms` bridge).
- **BEYOND Ownership:** Never bypasses Pangolin BEYOND's physical E-Stop, hardware zone boundaries, or Beam Attenuation Maps (BAM).

---

## Quick Start & Reproducible Build

### Prerequisites
- **OS:** Windows 10 / 11 (x64)
- **Compiler:** Zig 0.13.0 (`tools/zig/zig.exe` — zero external IDE or SDK downloads required)
- **Target Software:** Resolume Arena / Avenue 7+ (x64) and Pangolin BEYOND 5.5+ (x64, `C:\BEYOND5.5\BEYONDIO.dll`)

### One-Click Build & Install
```cmd
.\build.bat
```

`build.bat` automatically compiles and stages:
1. `build\test_suite.exe` (and executes all automated verification checks)
2. `build\LaserBridge_BeyondDevice.exe`
3. `build\LaserBridge_Studio.exe`
4. `build\FFGLLaserBridge.dll` (and copies it to `%USERPROFILE%\Documents\Resolume Arena\Extra Effects\`)
5. Stages `BEYONDIO.dll` alongside the built executables when present locally or in `C:\BEYOND5.5\`.

### Launch
- **Desktop Mapping Studio (default):** Double-click `Start_LaserBridge.bat` or run `build\LaserBridge_Studio.exe`.
- **Headless Bridge CLI:** Run `Start_LaserBridge.bat --headless` (or `build\LaserBridge_BeyondDevice.exe --headless --port 9022`).

---

## Documentation Index

- **[`docs/OPERATOR_GUIDE.md`](docs/OPERATOR_GUIDE.md):** Step-by-step installation, Resolume FFGL parameter reference (all 81 parameters in 10 groups), BEYOND projection zone setup, Desktop Studio mapping & preset workflows, keyboard shortcuts, and troubleshooting.
- **[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md):** Three-tier system design, thread/synchronization model, zero-allocation hot path, fail-closed safety architecture, `BEYONDIO.dll` Zone Image contract, and Protocol v2 packet catalog.
- **[`docs/FEATURE_MATRIX.md`](docs/FEATURE_MATRIX.md):** Verified parity and test status matrix distinguishing Unit-Tested, Simulated Integration, Verified Software Integration, and Physical Hardware requirements.
- **[`docs/FEATURE_INVENTORY.md`](docs/FEATURE_INVENTORY.md):** Reference functional inventory derived from public LaserBridge specifications.
- **[`docs/INTEGRATION_FEASIBILITY.md`](docs/INTEGRATION_FEASIBILITY.md):** Resolume REST API, FFGL, and BEYOND integration notes.
- **[`docs/DEPENDENCIES_AND_LICENSING.md`](docs/DEPENDENCIES_AND_LICENSING.md):** Third-party SDK and open-source dependency summary.

---

## Verification Scope Notice

All core algorithms, safety watchdogs, presets, Protocol v2 UDP transport, `FFGLLaserBridge.dll` exports/parameters, `BEYONDIO.dll` x64 loading, and `LaserBridge_Studio.exe` live rendering are verified in software on Windows x64. **Physical laser projection output has not been verified without a connected ILDA/FB4 laser DAC and projector**; always verify zone bounds, BAM, and hardware E-Stop inside Pangolin BEYOND before arming physical laser emission.
