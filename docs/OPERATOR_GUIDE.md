# SYncLaser / LaserBridge Pro — Operator Guide

This manual covers installation, Resolume Arena setup, Pangolin BEYOND projection zone configuration, Desktop Mapping Studio operation, safety procedures, and live-show troubleshooting.

---

## 1. Installation & Reproducible Build

### System Requirements
- **Operating System:** Windows 10 or Windows 11 (64-bit)
- **Resolume:** Resolume Arena or Avenue 7+ (64-bit)
- **Pangolin BEYOND:** Pangolin BEYOND 5.5+ (64-bit, `C:\BEYOND5.5\BEYONDIO.dll`)
- **Build Toolchain:** Bundled Zig 0.13.0 (`tools\zig\zig.exe`) — no Visual Studio or CMake install needed

### Building & Installing from Source
Open PowerShell or Command Prompt in the repository root and run:

```cmd
.\build.bat
```

`build.bat` performs 5 automated steps:
1. Compiles and runs `build\test_suite.exe` (aborts if any automated check fails).
2. Compiles `build\LaserBridge_BeyondDevice.exe` (bridge launcher + `--headless` CLI).
3. Compiles `build\LaserBridge_Studio.exe` (native Win32 + Direct2D Desktop Mapping Studio).
4. Compiles `build\FFGLLaserBridge.dll` (Resolume FFGL 2.1/2.2 effect plugin).
5. **Installs the FFGL plugin** automatically to:
   ```text
   %USERPROFILE%\Documents\Resolume Arena\Extra Effects\FFGLLaserBridge.dll
   ```
   and stages `BEYONDIO.dll` into `build\BEYONDIO.dll` (searching the repository root first, then `C:\BEYOND5.5\BEYONDIO.dll`).

> **Important (`BEYONDIO.dll` Placement):** `LaserBridge_Studio.exe`, `LaserBridge_BeyondDevice.exe`, and `FFGLLaserBridge.dll` dynamically load `BEYONDIO.dll` at runtime. Ensure `BEYONDIO.dll` (64-bit) is present either in `build\` (next to the executables) or at `C:\BEYOND5.5\BEYONDIO.dll`. Restart Resolume Arena after installing or updating `FFGLLaserBridge.dll`.

---

## 2. Resolume Arena Setup

### Adding the Plugin & Effect-Chain Placement Rule
1. Open **Resolume Arena** and locate **LaserBridge** (`FFGLLaserBridge`, UID `LSRB`) in the **Effects** panel.
2. Drag **LaserBridge** onto a **Clip**, **Layer**, or **Composition**:
   - **Effects placed BEFORE LaserBridge** (colorize, transforms, auto mask, invert, blur) modify the pixels LaserBridge sees — affecting **both video and laser**.
   - **Effects placed AFTER LaserBridge** apply to the video output only and are **invisible to the laser**.
3. **Syncing Tempo & Clip Triggers:**
   - Resolume's native FFGL `SetBeatInfo()` feeds BPM and bar phase directly to LaserBridge even offline.
   - To enable automatic clip-trigger resets (`Auto Sweep`, `Laser Cannon`, `Trace Reveal`), enable Resolume's Webserver:
     `Preferences` → `Webserver` → tick **Enable Webserver & REST API** (keep default port `8080`).
   - LaserBridge distinguishes active (`connected`) clips from preview (`selected`) clicks and **fails open** to an internal monotonic clock if the Webserver goes offline.

### Complete Resolume FFGL Parameter Reference (81 Parameters across 10 Collapsible Groups)

| Group | Parameters | Key Behavior & Defaults |
| :--- | :--- | :--- |
| **1. Output & Scanner** (15) | `Mode`, `Zone`, `Arm Laser`, `Blackout`, `Static Guard`, `Intensity`, `Color Mode`, `Fixed Hue`, `Scan Rate`, `Point Spacing`, `Corner Angle`, `Corner Dwell`, `Blank Dwell`, `Max Points`, `Video Delay` | **Fail-closed defaults:** `Arm Laser = OFF`, `Blackout = OFF`, `Static Guard = ON`. `Zone` selects BEYOND zones `1–16` (Desktop Studio also supports multi-zone lists up to 32). `Scan Rate` `8–40 kpps` (default `30 kpps`; `8–12 kpps` often gives crisper corners on physical scanners). `Video Delay` displays `laser +N ms` (`0–500 ms`) to match LED wall latency. |
| **2. Image & Mask** (13) | `Brightness`, `Contrast`, `Invert Mask`, `Extract From`, `Threshold`, `Color Key`, `Key Hue`, `Key Tolerance`, `Key White`, `Min Shape Size`, `Smoothing`, `Max Shapes`, `Show Mask` | Tick `Show Mask` to replace video output with the B&W trace mask while tuning `Threshold`, `Extract From` (`Luma`, `Alpha`, `Edges`), `Color Key` (`Key Hue` + `Key Tolerance`), `Min Shape Size` (kills speckle flicker), `Smoothing` (RDP epsilon), and `Max Shapes` (`1–64`). |
| **3. Geometry** (7) | `Pos X`, `Pos Y`, `Scale X`, `Scale Y`, `Rotation`, `Flip X`, `Flip Y` | Live affine transform synchronized with Desktop Studio (4-corner perspective warp & ROI regions set in Desktop Studio are preserved when tweaking FFGL sliders). |
| **4. Beam Runners** (6) | `Runner Count`, `Runner Direction`, `Runner Speed`, `Runner Tail`, `Runner Spread`, `Runner Sync` | `Runner Count` readout shows `N beams (M pts/beam)`. `Direction`: `Free Run`, `Left/Right`, `Top/Bottom`, `Center Out`, `Center In`. `Tail` turns beam points into comet trails (`0` = pure hot beam). `Spread` varies per-beam speed. |
| **5. Sweep** (10) | `Sweep Action`, `Sweep Style`, `Sweep Time`, `Sweep Angle`, `Auto Sweep`, `Sweep Trail Len`, `Sweep Bar Glow`, `Laser Sparks`, `Fire Sweep`, `Sweep Sync` | `Erase`/`Reveal` + `Bar`/`Trace`, `0.3–12.0 s`, `0–360°`. `Auto Sweep` fires on clip trigger; `Fire Sweep` is MIDI/OSC/keyboard-mappable. Single engine progress locks video wipe + laser beam. |
| **6. Video Trail** (6) | `Trail Style`, `Trail Amount`, `Spark Density`, `Spark Size`, `Spark Gravity`, `Spark Fade` | Video-side trail styling for Sweep (`None`, `Glow`, `Sparks`, `Glow + Sparks`). |
| **7. Trace Bars** (5) | `Bars Direction`, `Bar Width`, `Bar Gap`, `Bar Speed`, `Bars Sync` | Moving bands (`Left`, `Right`, `Top`, `Bottom`, `Grid (both)`). When synced, advances 1 slot (`bar + gap`) per musical division. |
| **8. Spotlight** (9) | `Spot Size`, `Spot Range`, `Spot Speed`, `Spot Chaos`, `Spot Afterglow`, `Spot Rim Glow`, `Spot White`, `Spot Hue`, `Spot Sync` | Video renders inside the roaming laser circle + rim glow + cooling afterglow trail. `Chaos = 0` orbits smoothly; `1` wanders unpredictably. |
| **9. Laser Cannon** (6) | `Cannon Rate`, `Cannon Chaos`, `Cannon Hit Count`, `Ripple Intensity`, `Ripple Hue`, `Cannon Sync` | Starts covered; pulsed bolts blast persistent holes (`Hit Count` auto-scales hole radius) with expanding tinted ripples; resets on clip trigger. |
| **10. Trace Reveal** (4) | `Reveal Order`, `Reveal Speed`, `Reveal Tail`, `Reveal Sync` | Starts covered; single hot laser pen draws shapes in `Left/Right/Top/Bottom` order, permanently revealing each closed contour; resets on clip re-trigger. |

> **Beat Sync (`… Sync`):** Available on all 6 animated modes with options `Off`, `4 Bars`, `2 Bars`, `1 Bar`, `1/2`, `1/4`, `1/8`, `1/16`. When active, the speed parameter display reads `sync <division>`.

---

## 3. Pangolin BEYOND Setup & Safety Ownership

### Projection Zone SDK Image Workflow
1. Launch **Pangolin BEYOND 5.5+** first and confirm your FB3/FB4 hardware, **Projection Zones**, **Geometric Correction**, **Beam Attenuation Map (BAM)**, and **physical E-Stop** are configured.
2. LaserBridge connects via `BEYONDIO.dll` using the official **Projection Zone SDK Image API** (`ldbCreateZoneImage` → `ldbSendFrameToImage` with named images `LaserBridge_Zone<N>`). Because frames are routed into BEYOND Projection Zones (not raw hardware), all BEYOND safety zones, geometric warps, and BAM remain active at all times.
3. **Single-Owner Connection Rule:**
   - When `LaserBridge_Studio.exe` is running, the FFGL plugin detects the Studio heartbeat (`<2.5 s`) and yields direct `BEYONDIO.dll` control to Desktop Studio (streaming frames + preview to Studio over `UDP :9022`), preventing double-sending conflicts.
   - When Desktop Studio is closed, the FFGL plugin automatically takes over direct local `BEYONDIO.dll` output.
4. **Multi-Zone Selection:**
   - In Desktop Studio's **BEYOND Output & Zones** panel, toggle any combination of Zones `1–16` (or enter custom lists up to 32). Each selected zone receives the full frame independently without splitting point budget, and optional per-zone calibration overrides can refine alignment/intensity per projector.

### Fail-Closed Safety Protocol
- **Startup State:** LaserBridge **always** starts `DISARMED` (`Arm Laser = OFF`). Opening a BEYOND connection or loading/importing a preset never enables laser emission automatically.
- **Arming Checklist:**
  1. Confirm area safety, audience scan zones, and BEYOND hardware E-Stop.
  2. Preview geometry in Desktop Studio (`Composite` or `Laser Only`) or `Grid` mode while disarmed.
  3. Explicitly click **ARMED** (or press `Shift+A` in Studio / toggle `Arm Laser` in Resolume).
- **Emergency Blackout:** Press **`Space`** (or click crimson **BLACKOUT**) at any time. Blackout bypasses `Video Delay` (`0 ms`), immediately blanks every point, sends a blank frame, and invokes `ldbBlackout()` + `ldbDisableLaserOutput()`.
- **Static Guard (Enabled by Default):** Continuously monitors both global beam spread and a 32×32 localized spatial density grid. If a paused clip or degenerate shape leaves a burning stationary dot for >1 second, the zone is automatically suppressed and recovers immediately once motion resumes.

---

## 4. Desktop Mapping Studio (`LaserBridge_Studio.exe`) Workflow

Launch via `Start_LaserBridge.bat` or `build\LaserBridge_Studio.exe`.

### Workspace Layout
- **Top Command Bar:** 8-Mode selector (`1–8`), Preset menu (`New`, `Save`, `Rename`, `Duplicate`, `Delete`, `Import JSON`, `Export JSON`), live `RESOL` / `BEYOND` connection badges, output target selector (`Prev | BEYOND | Sim`), `DISARMED / ARMED` gate (`Shift+A`), and `BLACKOUT` (`Space`).
- **Center Interactive Mapping Canvas (60 FPS Direct2D):**
  - **View Modes:** `Composite` (video underlay + laser overlay), `Laser Only` (galvo preview), `Mask` (binary threshold mask), `Calib Grid`.
  - **Canvas Toggles:** `Blanking` (dashed cyan transit lines), `Dwell` (amber corner/hotspot rings), `Grid`, `Regions`, `Warp Pins`, and `Reset Warp`.
  - **Direct Manipulation:**
    - Drag any of the 4 corner handles (`TL`, `TR`, `BR`, `BL`) for real-time **4-corner perspective homography**.
    - Drag the center crosshair to adjust `Pos X / Pos Y`; scroll the mouse wheel over the canvas for `Uniform Scale`.
    - Create, select, drag, resize, mute, or route **ROI Mapping Regions** to restrict extraction to specific screen zones or LED tiles.
- **Left Inspector:** Input source status & built-in **Test Pattern Generator** (`Geo Logo`, `Rings`, `Star`, `Bars`, `Calib Grid`, `Off`) for standalone calibration without Resolume, Geometry & Per-Zone Calibration controls, and Image Conditioning / Edge Detection controls.
- **Right Inspector:** Dynamic mode-specific parameters for the active mode, Colour & Scanner tuning, and BEYOND Connection / Multi-Zone / Static Guard panel.
- **Bottom Telemetry & Diagnostics Strip:** Live FPS, pipeline latency (`ms`), point count vs budget, scanner load (`% kpps`), dropped frames, CPU%, and a collapsible timestamped **Diagnostics Log** with file export.

### Quick 2-Minute Calibration Procedure
1. Select **Grid** mode (`1`). If Resolume is running, the same calibration grid appears simultaneously on both the video wall and the laser preview.
2. In **Pangolin BEYOND**, warp the target Projection Zone corners until the physical laser grid overlaps the video wall grid (or fine-tune inside Desktop Studio with the 4 draggable **Warp Pins**).
3. Switch to **Trace Clip** (`2`) or any performance mode, enable **Show Mask** (`M`) briefly to dial in `Threshold` and `Min Shape Size`, then untick `Show Mask`.
4. If the LED processor introduces display latency, raise **Video Delay (`+N ms`)** until the laser locks onto fast-moving edges.
5. Press `Ctrl+S` to save the calibrated venue preset (saved atomically to `build\presets\`; always reloads safely `DISARMED`).

### Headless / Remote LAN Bridge (`LaserBridge_BeyondDevice.exe`)
For dedicated BEYOND PCs or dual-machine setups over wired Ethernet:
```cmd
Start_LaserBridge.bat --headless
```
Or specify a custom UDP port:
```cmd
build\LaserBridge_BeyondDevice.exe --headless --port 9022
```
Headless interactive keys: `[A]` Toggle Arm (starts `DISARMED`), `[B]` Blackout, `[L]` Export diagnostics log, `[Q]` Quit. If UDP input stops for `>250 ms`, the bridge automatically blanks output.

### Desktop Studio Keyboard Shortcuts
| Shortcut | Action |
| :--- | :--- |
| **`Space`** | Toggle immediate **BLACKOUT / E-Stop** (0 ms cutoff) |
| **`Shift + A`** | Toggle fail-closed **ARM / DISARM** laser gate |
| **`1` – `8`** | Switch mode (`1` Grid, `2` Trace Clip, `3` Beam Runners, `4` Sweep, `5` Trace Bars, `6` Spotlight, `7` Laser Cannon, `8` Trace Reveal) |
| **`G`** | Toggle calibration grid overlay on mapping canvas |
| **`M`** | Toggle **Mask Preview** (`Show Mask`) |
| **`F`** | Manually **Fire Sweep** trigger |
| **`Ctrl + S`** | Save active preset |
| **`Ctrl + Z`** | Reset current 4-corner warp to identity |
| **`Esc`** | Close open preset menu |
| **Slider Drag + `Shift`** | Fine-precision parameter adjustment (double-click any slider to reset to default) |

---

## 5. Troubleshooting & Error Recovery

| Symptom | Likely Cause | Fix |
| :--- | :--- | :--- |
| **BEYOND badge shows `OFFLINE`** | `BEYOND.exe` is not running, still loading, or `BEYONDIO.dll` is missing/32-bit. | Start Pangolin BEYOND (x64) and verify 64-bit `BEYONDIO.dll` is in `build\` or `C:\BEYOND5.5\`. Click **Reconnect** in Desktop Studio (auto-recovery also polls automatically and recreates zone images if BEYOND restarts). |
| **Laser preview moves in Studio, no output in BEYOND** | Fail-closed safety gate is `DISARMED`, `BLACKOUT` is active, output target is `Prev`/`Sim`, or BEYOND's own Enable Laser Output button is off. | Set Output Target to **BEYOND**, confirm **BLACKOUT** is off, arm with `Shift+A`, and verify laser output + zone enable inside BEYOND. |
| **Resolume clips don't auto-reset Sweep / Cannon / Reveal** | Resolume Webserver is disabled or on a non-default port. | In Resolume: `Preferences` → `Webserver` → enable **Webserver & REST API** on port `8080`. Note: BPM beat sync still works offline via native FFGL `SetBeatInfo()`. |
| **No stream arriving in Desktop Studio / Remote Bridge** | Windows Firewall blocking UDP `9022` (frames/preview) or `9023` (control/config sync), or mismatched host IP. | Allow `LaserBridge_Studio.exe`, `LaserBridge_BeyondDevice.exe`, and `Arena.exe` on Private/LAN networks for UDP ports `9022` and `9023`. Prefer wired Gigabit Ethernet over Wi-Fi. |
| **Laser flickers or drops detail on busy visuals** | Too many contours or point budget exceeding scanner speed (`kpps`). | Enable `Show Mask` (`M`), raise `Threshold` and `Min Shape Size`, increase `Smoothing`, cap `Max Shapes` (e.g. `4–8`), or switch to **Beam Runners** (fixed point budget across `N` beams). |
| **Motion-blurred or low-contrast video breaks up** | Gray/soft edges straddling the binary cutoff. | Increase `Contrast` (`1.2–2.0`) before lowering `Threshold`, or place Resolume's **Auto Mask** / **Threshold** *before* LaserBridge and set `Extract From = Alpha`. |
| **Laser leads the LED wall on fast motion** | Video wall / LED processor frame latency. | Increase **Video Delay (`+N ms`)** in `5–16 ms` steps (typically `16–64 ms`) until video and laser align. |
| **Laser suddenly fades out on a paused clip** | **Static Guard** triggered to prevent stationary hotspot dwell damage. | Expected safety behavior — resume clip playback or animate the source and output recovers immediately. Leave **Static Guard** enabled for all live shows. |
