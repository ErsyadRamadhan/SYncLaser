# SYncLaser / LaserBridge Pro — Verified Feature & Parity Matrix

This matrix records the exact implementation and verification level of every feature in `SYncLaser` / `LaserBridge Pro` against the publicly documented [LaserBridge](https://laserbridge.net/docs) specification and desktop studio requirements.

### Verification Status Definitions
| Badge | Meaning |
| :--- | :--- |
| **Unit-Tested** | Exercised deterministically in automated C++20 unit/soak tests (`tests/test_suite.cpp` / module test harnesses) with non-`assert` checks. |
| **Simulated Integration** | Exercised end-to-end across loopback sockets, synthetic/procedural RGBA frames, or the built-in software galvo simulator without external hardware. |
| **Verified Software Integration** | Verified directly against real local Windows x64 binaries/APIs (`FFGLLaserBridge.dll` via `LoadLibraryA`+`plugMain`, `C:\BEYOND5.5\BEYONDIO.dll` x64 exports, native Win32/Direct2D `LaserBridge_Studio.exe` live window capture, headless `LaserBridge_BeyondDevice.exe`). |
| **Physical Hardware (Not Tested)** | Requires a connected Pangolin FB3/FB4 DAC, ILDA laser projector, and physical venue interlocks; not tested in software-only environments. |

---

## 1. Operational Modes (8 Modes — Video + Laser Synchronized)

| Mode | Laser Geometry | Synchronized GLSL Video FX | Verification Level | Notes |
| :--- | :---: | :---: | :--- | :--- |
| **Grid (Calibration)** | Outer `[-0.95, +0.95]` frame, 4×4 grid, center crosshair, diamond, corner L-brackets | 8×8 calibration grid + border + center crosshair | **Unit-Tested** + **Verified Software Integration** | Directly aligned in `[-1, +1]` space; available in FFGL & Desktop Studio (`1` hotkey). |
| **Trace Clip** | Outer contours + inner holes, RDP simplified, NN-ordered | Pass-through / `Show Mask` override | **Unit-Tested** + **Simulated Integration** | Zero-alloc steady-state path extraction (`2` hotkey). |
| **Beam Runners** | Equalized point budget, fading comet tails (`Tail`), speed variance (`Spread`), 5 directions (`FreeRun`, `L→R`, `T→B`, `CenterOut`, `CenterIn`) | Pass-through | **Unit-Tested** + **Simulated Integration** | FFGL display shows `N beams (M pts/beam)`. Fixed closed-loop wrap & removed static dwell stacking (`3` hotkey). |
| **Sweep** | Exact `0–360°` line-box intersection, `Erase`/`Reveal`, `Bar`/`Trace`, discrete `POINT_SPARK` embers, `Auto Sweep` + `Fire Sweep` | Locked wipe plane, `Bar Glow`, `Video Trail` glow + procedural sparks | **Unit-Tested** + **Simulated Integration** | Driven by shared `ShaderVisualState` from `LaserBridgeEngine` (`4` hotkey, `F` to fire). |
| **Trace Bars** | Euclidean `positiveMod` bands (`Left`, `Right`, `Top`, `Bottom`, `GridBoth`), beat-synced slot advance | Pass-through | **Unit-Tested** + **Simulated Integration** | Eliminates mirror glitch at coordinate `0`; subdivides segments across gaps (`5` hotkey). |
| **Spotlight** | Roaming circular aperture, orbit-to-chaotic wander, clamped range, contour clipping, `Spot White` / `Spot Hue` | Circular video aperture, glowing tinted rim, 8-sample cooling phosphor afterglow trail | **Unit-Tested** + **Simulated Integration** | Stateful 16-sample trail in engine; 8-sample trail synced to GLSL (`6` hotkey). |
| **Laser Cannon** | Persistent auto-scaled blast holes (up to 32), pulsed hot bolt, expanding tinted ripples, clip-trigger reset | Black cover + up to 16 persistent blasted holes + expanding shockwave rings | **Unit-Tested** + **Simulated Integration** | R2 quasi-random coverage guarantees full reveal at `Hit Count` (`7` hotkey). |
| **Trace Reveal** | Sequential single-pen contour tracing, fading `Tail`, `Draw Order` (`L/R/T/B`), clip-trigger reset | Progressive directional reveal + hot laser pen glow | **Unit-Tested** + **Simulated Integration** | Tracks completed contours in engine state (`8` hotkey). |

---

## 2. Image Conditioning, Masking & Vectorization

| Feature | Implementation (`src/core/`) | Verification Level | Notes |
| :--- | :--- | :--- | :--- |
| **Brightness & Contrast** | O(1) LUT pre-conditioning (`brightness -1..+1`, `contrast 0..3`) | **Unit-Tested** | Applied consistently in CPU `MaskExtractor` and FFGL GLSL shader. |
| **Invert Mask** | Binary inversion keeping 1-px outer border clear | **Unit-Tested** | Available in FFGL (`Image & Mask`) and Desktop Studio. |
| **Extract From (`Luma`/`Alpha`/`Edges`)** | BT.601 luma, alpha cutoff, 3×3 Sobel gradient magnitude | **Unit-Tested** | Zero-alloc reusable `ScratchBuffers`. |
| **Color Key & Key White** | Cylindrical HSV hue tolerance (`±5°..180°`) with saturation (`≥0.15`) & value (`≥0.12`) guards; achromatic white keying | **Unit-Tested** | Dark/gray pixels cannot false-match red (Hue `0°`). |
| **Min Size / Smooth / Max Shapes** | Perimeter/area pruning, iterative stack-based RDP simplification, descending perimeter cap | **Unit-Tested** | Closed-loop antipodal RDP splitting; handles inner holes and concave re-entries. |
| **Show Mask** | Diagnostic B&W mask preview replacing video output | **Verified Software Integration** | Toggleable in FFGL and Desktop Studio (`M` hotkey). |

---

## 3. Geometry Transforms, Calibration & Mapping Workspace

| Feature | Implementation | Verification Level | Notes |
| :--- | :--- | :--- | :--- |
| **Affine Transforms** | Position X/Y, Scale X/Y, Uniform Scale, Aspect Lock/Ratio, Rotation (`-180°..+180°`), Flip X/Y | **Unit-Tested** + **Verified Software Integration** | Identity fast-path in `GeometryTransformer`. |
| **4-Corner Perspective Homography** | Double-precision 8×8 Gaussian elimination with partial pivoting + bilinear degenerate fallback | **Unit-Tested** + **Verified Software Integration** | Interactive draggable `TL/TR/BR/BL` pins in `LaserBridge_Studio.exe` (`Ctrl+Z` resets). |
| **Editable Mapping Regions (ROI)** | Named rectangular ROI masks with enable/mute and optional per-region `target_zone` | **Unit-Tested** + **Verified Software Integration** | Draggable & resizable directly on the Direct2D Mapping Canvas. |
| **Per-Zone Calibration** | Independent `ZoneCalibration` (transform + intensity scale) per zone `1–16` | **Unit-Tested** + **Verified Software Integration** | Applied post-mode before galvo optimization / zone dispatch. |

---

## 4. Galvo Optimization, Timing & Beat Synchronization

| Feature | Implementation | Verification Level | Notes |
| :--- | :--- | :--- | :--- |
| **Nearest-Neighbor Path Ordering** | Greedy NN contour ordering with open-path reversal and closed-loop vertex rotation | **Unit-Tested** | Minimizes blanking jump distance and scanner wear. |
| **Galvo Ballistics** | Point Spacing interpolation, Corner Angle & Dwell, Distance-Scaled Blanking Transit (`1–24` pts), Blank Dwell, `Max Points` budget cap | **Unit-Tested** | Preserves `POINT_BLANKED`, `POINT_DWELL`, `POINT_CORNER`, `POINT_SPARK` flags. |
| **Video Delay (`+N ms`)** | 64-slot monotonic timestamp ring buffer (`0..500 ms`) | **Unit-Tested** | Safety blackout/disarm executes *after* the delay buffer (`0 ms` cutoff). |
| **Beat Sync (`… Sync`)** | `Off`, `4 Bars`, `2 Bars`, `1 Bar`, `1/2`, `1/4`, `1/8`, `1/16` | **Unit-Tested** + **Verified Software Integration** | Fed by Resolume native FFGL `SetBeatInfo()` + Webserver REST `:8080`; fails open to monotonic clock. |
| **Resolume Webserver Sync** | Deterministic bounded JSON parser (zero `std::regex`), persistent WinHttp, 40ms loopback probe | **Unit-Tested** + **Simulated Integration** | Distinguishes `connected` clips from `selected` preview clips; `0 ms` offline `stop()`. |

---

## 5. Resolume FFGL Plugin, Desktop Studio, Bridge & BEYOND Output

| Subsystem | Implementation | Verification Level | Notes |
| :--- | :--- | :--- | :--- |
| **FFGL 2.1/2.2 Plugin (`FFGLLaserBridge.dll`)** | 81 contiguous parameters in 10 FFGL 2.2 groups (`SetParamGroup`, `SetOptionParamInfo`, `FF_TYPE_HUE`), double-buffered async PBO, GL state save/restore, lock-free snapshot & triple-buffered pixel slots | **Verified Software Integration** | Verified via `LoadLibraryA` + `plugMain` (UID `LSRB`, API `2.1`, 81 params, fail-closed defaults). Live host rendering inside Resolume Arena requires local Resolume launch. |
| **Native Desktop Studio (`LaserBridge_Studio.exe`)** | Win32 + Direct2D/DirectWrite dark studio (60 Hz paced worker, `Composite`/`Laser`/`Mask`/`Grid` views, Test Pattern Generator, full parameter inspectors, telemetry strip, collapsible log drawer, keyboard hotkeys) | **Verified Software Integration** | Built with 0 warnings; live 1440×900 window captured & visually verified (`~58.5 FPS @ 1.5% CPU`, `0.23 ms` latency, clean exit `0`). |
| **Headless Device Bridge (`LaserBridge_BeyondDevice.exe`)** | Default launcher for Studio + `--headless --port <N>` CLI with ASCII simulator, Protocol v1+v2 decoding, fail-closed `master_armed = false`, `>250 ms` silence blanking | **Verified Software Integration** | Tested `--help` and `--headless --port 19022` bind and clean shutdown. |
| **Protocol v2 UDP Transport (`:9022` / `:9023`)** | 64-byte `LaserPacketHeader` v2 (+ v1 backward compatibility), `FRAME`, `PREVIEW_FRAME` (120×68 RGB24), `CONTROL_CMD`, `CONFIG_SYNC`, `TELEMETRY`, `HEARTBEAT`, shared `monotonicNowUs()` | **Unit-Tested** + **Simulated Integration** | Bidirectional Studio ↔ FFGL control verified over loopback UDP. |
| **Preset Manager (`PresetManager`)** | Header-only JSON schema v1, full CRUD (Create/Save/Load/Rename/Duplicate/Delete/Import/Export), atomic `MoveFileExW` writes, clamping, malformed-JSON handling, `AppPreferences` | **Unit-Tested** + **Verified Software Integration** | Always enforces `arm_laser = false` on save, load, and import. |
| **Pangolin BEYOND SDK (`BEYONDIO.dll` x64)** | Dynamic `LoadLibraryA` binding all 14 documented Zone Image SDK exports (`ldbCreate`, `ldbCreateZoneImage`, `ldbSendFrameToImage`, 256-byte `AZones`, `-scanRatePps`, `ldbBlackout`, `ldbDisableLaserOutput`, `ldbDeleteZoneImage`, `ldbDestroy`), reconnect state machine | **Verified Software Integration** (DLL API) / **Physical Hardware (Not Tested)** | Live `C:\BEYOND5.5\BEYONDIO.dll` x64 probe verified (`ldbCreate=1`, `ldbGetDllVersion=300`, fail-closed offline clamp). Live zone frame injection into a running `BEYOND.exe` with physical FB4/ILDA laser hardware requires a connected show setup. |

---

## 6. Fail-Closed Safety Interlocks

| Safety Mechanism | Behavior | Verification Level | Notes |
| :--- | :--- | :--- | :--- |
| **Fail-Closed Startup & Presets** | `arm_laser = false` on plugin init, Desktop Studio launch, headless bridge launch, and preset load/import | **Unit-Tested** + **Verified Software Integration** | `BeyondIpcAdapter::open()` never calls `ldbEnableLaserOutput()`. |
| **Instant Blackout (`Space` / `PARAM_BLACKOUT`)** | Blanks all points post-delay (`0 ms`), transmits blank frame, invokes `ldbBlackout()` & `ldbDisableLaserOutput()` | **Unit-Tested** + **Verified Software Integration** | Immediate override regardless of mode or `video_delay_ms`. |
| **Dual-Layer Static Guard (`static_guard = true`)** | Global spread guard + **32×32 localized spatial density grid** detecting stationary burning dots even while other shapes move | **Unit-Tested** | Auto-attenuates/blanks persistent hotspots and recovers on motion. |
| **Active Silence Timeout Blanking** | `>100 ms` watchdog (`>250 ms` headless bridge) blanks laser output if input frames stop arriving | **Unit-Tested** + **Simulated Integration** | Prevents frozen beams on host disconnect or crash. |
| **Coordinate & NaN Sanitization** | Blanks NaN/Inf points and strictly clamps all coordinates to `[-1.0, +1.0]` before `[-32768, +32767]` scaling | **Unit-Tested** | Executed unconditionally on every output frame. |
| **Physical Venue Safety (E-Stop, BAM, MPE)** | Delegated to Pangolin BEYOND & hardware interlocks | **Physical Hardware (Not Tested)** | Software safety complements — never replaces — certified hardware laser safety controls. |
