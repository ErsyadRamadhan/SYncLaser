# LaserBridge System Architecture & Integration Design (Phase 2 Contract)

## 1. Three-Tier Real-Time Architecture

LaserBridge bridges **Resolume Arena / Avenue (FFGL 2.1/2.2)** to **Pangolin BEYOND 5.5+** via a low-latency, fail-closed, three-tier architecture:

```mermaid
flowchart LR
    subgraph Tier1["Tier 1: Resolume Arena (FFGL 2.1/2.2 Plugin)"]
        GL["OpenGL Render Thread\nGLSL Pass + Video FX"]
        PBO["Double-Buffered Async PBO\n320x180 Readback"]
        Worker["FFGL Worker Thread\nMask -> Vector -> Modes -> Transform -> Galvo"]
        Sync["Beat/Clip Sync\nFFGL SetBeatInfo + REST :8080"]
        GL --> PBO --> Worker
        Sync --> Worker
    end

    subgraph Tier2["Tier 2: Protocol v2 & Companion Desktop Studio"]
        UDP["UDP Data :9022\nFrames + Preview + Telemetry"]
        CTRL["UDP Control :9023\nArm / Blackout / Params / Presets"]
        Studio["Native Win32 + Direct2D Studio\nLive Preview, Mapping Canvas, Presets"]
        Safety["Fail-Closed Safety Watchdog\n32x32 Hotspot Grid + Silence Blank"]
        Presets["PresetManager\nAtomic JSON + Fail-Closed Load"]
        UDP --> Safety --> Studio
        Studio --> CTRL
        Presets <--> Studio
    end

    subgraph Tier3["Tier 3: Pangolin BEYOND Output"]
        SDK["BEYONDIO.dll (x64)\nZone Image SDK API"]
        Zones["BEYOND Projection Zones 1-32\nGeometric Warp + BAM + Hardware E-Stop"]
        SDK --> Zones
    end

    Worker -->|Protocol v2 UDP / Local| UDP
    CTRL -.->|Bidirectional Overrides| Worker
    Safety -->|ldbSendFrameToImage| SDK
```

### Design Principles
- **Zero Video Pipeline Stalls:** Resolume's OpenGL render thread never performs synchronous `glReadPixels`, blocking I/O, or heavy CPU vectorization. It blits to an analysis FBO, initiates an async PBO transfer, reads the previous frame's PBO, and pushes into a lock-free SPSC `BoundedFrameQueue`.
- **Single-Owner BEYOND Connection (Desktop Studio or Direct Plugin):** Uses the documented x64 `BEYONDIO.dll` Zone Image API (`ldbCreateZoneImage`, `ldbSendFrameToImage`, `ldbDeleteZoneImage`), preserving all BEYOND safety zones, geometric correction, BAM, and hardware E-Stop interlocks.
- **Shared Monotonic Clock:** All producers and consumers stamp frames with `monotonicNowUs()` (`std::chrono::steady_clock::now().time_since_epoch()`), guaranteeing accurate sub-millisecond end-to-end latency telemetry across processes on the same host.

---

## 2. Thread Model & Synchronization Boundaries

| Thread | Owner | Responsibilities | Synchronization Mechanism |
| :--- | :--- | :--- | :--- |
| **Resolume GL Thread** | FFGL Host | Renders clip + synchronized video FX (`Show Mask`, `Grid`, `Sweep`, `Spotlight`, `Cannon`, `Reveal`); async PBO readback; writes parameter changes. | Writes `ThreadSafeSnapshot<LaserBridgeConfig>`; pushes `FrameTask` into SPSC `BoundedFrameQueue`; never locks on I/O. |
| **FFGL Worker Thread** | `FFGLLaserBridge` | Drains latest `FrameTask` (`popLatest`); runs `LaserBridgeEngine`; transmits Protocol v2 packets (frame + downscaled preview) and/or direct BEYOND output. | Reads `ThreadSafeSnapshot<LaserBridgeConfig>` via `loadIfChanged()`; strictly joined **before** closing adapters in `DeInitGL()`. |
| **Resolume Sync Thread** | `ResolumeSyncClient` | Optional background HTTP polling of `/api/v1/composition` for clip trigger state (supplements native FFGL `SetBeatInfo`). | Publishes tempo/trigger via atomics / snapshot; never mutates `LaserBridgeEngine` fields unsynchronized. |
| **UDP Receiver / Bridge Thread** | Desktop Studio / Bridge | Receives Protocol v2 packets on `:9022`; decodes v2 (and legacy v1) headers; updates `TelemetrySnapshot` & latest preview/frame buffers. | Publishes latest `LaserFrame`, preview RGB buffer, and `TelemetrySnapshot` via `ThreadSafeSnapshot`. |
| **BEYOND Output & Watchdog Thread** | Desktop Studio / Bridge | Pushes sanitized frames to `BEYONDIO.dll`; enforces 100ms silence timeout by emitting blanked frames & blackout when input stops; manages BEYOND reconnect state machine. | Owns `BeyondIpcAdapter` exclusively (no cross-thread `BEYONDIO.dll` calls); reads atomic arm/blackout flags. |
| **Win32 + Direct2D UI Thread** | Desktop Studio | 60 FPS hardware-accelerated laser preview, interactive corner-pin/region mapping canvas, parameter panels, telemetry HUD, preset CRUD, log viewer. | Reads `ThreadSafeSnapshot<TelemetrySnapshot>` and latest frame; sends `ControlCommandPacket` on `:9023`. |

---

## 3. Memory & Zero-Allocation Hot-Path Strategy

To sustain 60–120+ FPS with <1 ms processing latency and zero GC/heap jitter:
- **Preallocated Scratch Buffers:** `MaskExtractor` (reusable luma/conditioned plane), `Vectorizer` (reusable `visited` byte map, contour buffers, and **iterative** index-based RDP stack), `GalvoOptimizer` (reusable `raw_points` buffer), and `BeyondIpcAdapter`/`BeyondNetAdapter` (reusable packet/point serialization buffers).
- **Fixed-Size Safety Grid:** `SafetyWatchdog` uses fixed `std::array<uint16_t, 1024>` (32x32 grid over `[-1, 1]^2`) with zero per-frame allocations.
- **Bounded Lock-Free Ring Buffers:** `BoundedFrameQueue<T, Capacity>` uses power-of-2 modulo masking and 64-byte cache-line-aligned `head_`/`tail_` atomics with `popLatest()` zero-queue-latency draining.
- **Structured Log Ring Buffer:** `Logger` stores entries in a fixed-capacity circular buffer (`kDefaultCapacity = 2048`) with `O(1)` insertion and thread-safe `localtime_s` timestamps.

---

## 4. Fail-Closed Safety Architecture

Laser safety is **strictly fail-closed** at every layer:
1. **Disarmed by Default:** `LaserBridgeConfig::arm_laser = false`, `LaserFrame::armed = false`, `SafetyWatchdog::armed_ = false`. Neither `open()` nor startup may ever call `ldbEnableLaserOutput()` automatically.
2. **Preset Load Safety:** `PresetManager` always serializes `arm_laser: false` and forcibly resets `config.arm_laser = false` on every `getPreset`, `deserializePresetJson`, and `importPreset` call.
3. **Blackout / E-Stop Gate:** Setting `blackout = true` (or pressing `Space` in Desktop Studio) immediately blanks all points (`POINT_BLANKED`, RGB=0), transmits a blank frame (`SafetyWatchdog::makeBlankFrame()`), and invokes `ldbBlackout()` / `ldbDisableLaserOutput()`.
4. **Active Silence Timeout Blanking:** `SafetyWatchdog::isTimedOut(monotonicNowUs(), timeout_ms)` is polled by the output thread; if no valid frame arrives for >100 ms, output automatically transitions to blanked frames so a crashed/disconnected host never leaves a frozen static laser beam active.
5. **Dual-Layer Stationary Hotspot Guard (`static_guard`):**
   - **Global Bounding Field:** Detects tight stationary single-beam frames (`radius < hotspot_min_radius_`).
   - **Localized 32x32 Spatial Density Grid:** Tracks consecutive frames with high point concentration per grid cell so a localized burning beam is caught and suppressed even when another shape is moving elsewhere in the frame.
6. **Coordinate Sanitization:** All NaN/Inf points are blanked and zeroed; all coordinates are strictly clamped to `[-1.0, +1.0]` before scaling to `[-32768, +32767]`.

---

## 5. BEYOND SDK Zone Image Contract (`BEYONDIO.dll`)

`C:\BEYOND5.5\BEYONDIO.dll` (x64 PE32+) is dynamically loaded via `LoadLibraryA` without calling `SetThreadDesktop`:
- **Lifecycle:** `ldbCreate()` -> poll `ldbBeyondExeReady() == 1` -> query `ldbGetBeyondVersion()`, `ldbGetZoneCount()`, `ldbGetProjectorCount()`.
- **Zone Image Binding:** Create named zone image via `ldbCreateZoneImage(zoneIndex0Based, "LaserBridge_ZoneN")`. Recreate automatically if `ldbBeyondExeReady()` transitions offline -> online or if target zone changes.
- **Frame Submission:** `ldbSendFrameToImage(imageName, count /* <= 8192 */, TSdkImagePoint* pts, uint8_t zones256[256] /* 1-based, 0-terminated, full 256B */, -scanRatePps)`.
- **Safety & Cleanup:** `ldbEnableLaserOutput()` ONLY on explicit arm; `ldbDisableLaserOutput()` / `ldbBlackout()` on disarm/E-Stop; `ldbDeleteZoneImage()` + `ldbDestroy()` + `FreeLibrary()` on shutdown.

---

## 6. Protocol v2 Packet Catalog

All packets begin with `magic = 0x4C535242 ('LSRB')`, `version = 2`, `packet_type`:
- `PacketType::FRAME (1)`: 64-byte `LaserPacketHeader` (supports multi-zone `active_zones[16]`, `monotonicNowUs()`, `mode`, source dimensions, armed/blackout/static_guard flags) + `N * 8`-byte `PangolinWirePoint` preserving `WIRE_PT_LIT`, `WIRE_PT_DWELL`, `WIRE_PT_CORNER`, `WIRE_PT_SPARK`. Receivers remain backward-compatible with 36-byte `LaserPacketHeaderV1` (`version = 0x0100`).
- `PacketType::CONFIG_SYNC (2)`: `ConfigSyncHeader` + UTF-8 JSON config snapshot.
- `PacketType::TELEMETRY (3)`: `TelemetryPacketHeader` + `TelemetrySnapshot`.
- `PacketType::CONTROL_CMD (4)`: `ControlCommandPacket` (`ARM`, `DISARM`, `BLACKOUT_ON`, `BLACKOUT_OFF`, `FIRE_SWEEP`, `ZONE_SELECT`, `MODE_SELECT`, `PARAM_OVERRIDE`, `RESET_TRIGGERS`).
- `PacketType::PREVIEW_FRAME (5)`: 32-byte `PreviewFrameHeader` + downscaled 120x68 RGB24 frame (~24.5 KB, single UDP datagram) for live video underlay in Desktop Studio.
- `PacketType::HEARTBEAT (6)`: `HeartbeatPacket` for link liveness & reply port discovery.
