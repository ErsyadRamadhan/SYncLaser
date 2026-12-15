# Integration Feasibility & Protocol Specification

## 1. Resolume FFGL 2.1 Video Effect Plugin

### 1.1. Host Architecture & Lifecycle
* **FFGL Specification:** FreeFrame GL 2.1 x64, dynamic load library (`.dll`).
* **Entry Point:** `plugMain(DWORD ffgFunction, LPVOID pParam, DWORD instanceID)`.
* **Execution Threading:** Resolume executes `ProcessOpenGL` on its dedicated rendering thread. The plugin must NEVER perform blocking disk I/O, synchronous network calls, or heavy CPU stalls on this thread.

### 1.2. Zero-Copy / Low-Latency Frame Capture
* Resolume supplies an input OpenGL texture handle (`GLuint`) through `ProcessOpenGLStruct`.
* To convert video pixels to laser vectors with minimal overhead:
  1. **GLSL Pre-Processing Shader:** Runs a full-screen quad compute/fragment pass that evaluates edge extraction, color keying, and thresholding directly on the GPU.
  2. **Double-Buffered PBO (Pixel Buffer Object) Readback:**
     * Frame $N$: GPU executes `glReadPixels` targeting PBO 0.
     * Frame $N+1$: CPU maps PBO 1 via `glMapBufferRange(..., GL_MAP_READ_BIT)` without stalling the GPU pipeline.
     * Downscaled Analysis Grid: Full 4K/1080p video is downsampled to an optimal analysis resolution (e.g., $320 \times 180$ or $480 \times 270$), providing sub-millimeter precision for laser galvos (which only resolve 1000–4000 points) while executing in under $0.4\text{ ms}$ on modern GPUs.

---

## 2. Resolume Webserver REST / WebSocket API

### 2.1. Verified Swagger Endpoints & Schemas
Inspected directly from Resolume Arena 7.x installation (`rest/docs/swagger.yaml`):
* **Endpoint:** `GET http://127.0.0.1:8080/api/v1/composition`
* **Tempo Extraction:**
  ```json
  "tempocontroller": {
    "tempo": {
      "bpm": { "value": 128.0 },
      "phase": { "value": 0.45 }
    }
  }
  ```
* **Clip State Discrimination:**
  * Active / Triggered: `clip.connected.value == true`
  * Preview Monitor: `clip.selected.value == true` and `clip.connected.value == false`
  * Layer Clear: `layer.clips` all have `connected.value == false`

### 2.2. Fail-Open Architecture
* The sync client polls every 250ms (or subscribes via WebSocket `ws://127.0.0.1:8080/api/v1`).
* If the webserver does not respond within $500\text{ ms}$, the plugin flags `webserver_connected = false` and smoothly switches its beat-sync clocks to an internal high-resolution monotonic timer (`QueryPerformanceCounter`). Video processing and laser output continue uninterrupted.

---

## 3. Pangolin BEYOND Integration Options

### 3.1. Direct Native Output Adapter (`beyond_adapter`)
* Pangolin provides `LD2000_64.dll` with 313 exports (`BeginSessionEx`, `DisplayFrame`, etc.) and the proprietary `BEYOND.dll` SDK.
* TouchDesigner and third-party tools interface with BEYOND via Win32 Inter-Process Communication (`WM_COPYDATA` / Registered Windows Messages) when running on the same machine.
* Point structure conforms to standard Pangolin frame conventions:
  ```cpp
  struct PangolinLaserPoint {
      int16_t x;       // -32768 to +32767
      int16_t y;       // -32768 to +32767
      uint8_t r;       // 0 to 255
      uint8_t g;       // 0 to 255
      uint8_t b;       // 0 to 255
      uint8_t status;  // Bit 0: blanked (0 = blank, 1 = lit), Bit 1: repeat
  };
  ```

### 3.2. Network Bridge Protocol (`LaserBridge_BeyondDevice`)
For cross-machine or separate-PC configurations (e.g. Resolume on Mac/PC and BEYOND on dedicated PC):
* **Transport:** UDP / TCP datagram socket streaming.
* **Header:**
  ```cpp
  #pragma pack(push, 1)
  struct LaserPacketHeader {
      uint32_t magic;         // 0x4C535242 ('LSRB')
      uint16_t version;       // 0x0100 (v1.0)
      uint16_t zone_index;    // 1 to 32
      uint32_t frame_index;   // Monotonic frame counter
      uint32_t timestamp_us;  // High-resolution sender timestamp
      uint16_t point_count;   // Number of laser points in payload
      uint16_t scan_rate_kpps;// Target scan rate (e.g. 30)
      uint8_t  flags;         // Bit 0: ArmLaser, Bit 1: E-Stop/Blank
  };
  #pragma pack(pop)
  ```
* High-throughput, zero-allocation serialization with bounded UDP MTU packet splitting when point counts exceed standard datagram limits.

### 3.3. Built-In Laser Simulator & Projection Zone Visualizer
* Because physical laser projectors are dangerous without safety boundaries, an integrated high-precision laser simulator is mandatory.
* The simulator reproduces:
  * Galvo inertia and step response (second-order damping filter on scanner position).
  * Blanked travel lines (dim dashed red/gray trajectories).
  * Hot dwell points and corner burns (multi-pass bloom rendering).
  * Real-time metrics: FPS, frame latency, point count, kpps utilization, and stationary beam warnings.
