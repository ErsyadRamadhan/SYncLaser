#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winuser.h>
#endif

#include "FFGLSDK.h"
#include "../common/laser_types.hpp"
#include "../common/safety.hpp"
#include "../common/ring_buffer.hpp"
#include "../common/preset_manager.hpp"
#include "../core/engine.hpp"
#include "../beyond_adapter/beyond_adapter.hpp"
#include "../beyond_adapter/beyond_protocol.hpp"
#include "../sync_client/resolume_sync.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace laserbridge {

// Complete contiguous parameter table matching LaserBridge.net specification
// Grouped into FFGL 2.2 collapsible parameter groups via SetParamGroup().
enum LaserBridgeParam : FFUInt32 {
    // Group: Output & Scanner
    PARAM_MODE = 0,
    PARAM_ZONE,
    PARAM_ARM_LASER,
    PARAM_BLACKOUT,
    PARAM_STATIC_GUARD,
    PARAM_INTENSITY,
    PARAM_COLOR_MODE,
    PARAM_FIXED_COLOR_HUE,
    PARAM_SCAN_RATE,
    PARAM_POINT_SPACING,
    PARAM_CORNER_ANGLE,
    PARAM_CORNER_DWELL,
    PARAM_BLANK_DWELL,
    PARAM_MAX_POINTS,
    PARAM_VIDEO_DELAY,

    // Group: Image & Mask
    PARAM_BRIGHTNESS,
    PARAM_CONTRAST,
    PARAM_INVERT_MASK,
    PARAM_EXTRACT_FROM,
    PARAM_THRESHOLD,
    PARAM_COLOR_KEY,
    PARAM_KEY_HUE,
    PARAM_KEY_TOLERANCE,
    PARAM_KEY_WHITE,
    PARAM_MIN_SHAPE_SIZE,
    PARAM_SMOOTHING,
    PARAM_MAX_SHAPES,
    PARAM_SHOW_MASK,

    // Group: Geometry
    PARAM_POS_X,
    PARAM_POS_Y,
    PARAM_SCALE_X,
    PARAM_SCALE_Y,
    PARAM_ROTATION,
    PARAM_FLIP_X,
    PARAM_FLIP_Y,

    // Group: Beam Runners
    PARAM_RUNNER_COUNT,
    PARAM_RUNNER_DIRECTION,
    PARAM_RUNNER_SPEED,
    PARAM_RUNNER_TAIL,
    PARAM_RUNNER_SPREAD,
    PARAM_RUNNER_SYNC,

    // Group: Sweep
    PARAM_SWEEP_ACTION,
    PARAM_SWEEP_STYLE,
    PARAM_SWEEP_TIME,
    PARAM_SWEEP_ANGLE,
    PARAM_SWEEP_AUTO,
    PARAM_SWEEP_TRAIL_LEN,
    PARAM_SWEEP_BAR_GLOW,
    PARAM_SWEEP_SPARKS,
    PARAM_FIRE_SWEEP,
    PARAM_SWEEP_SYNC,

    // Group: Video Trail
    PARAM_TRAIL_STYLE,
    PARAM_TRAIL_AMOUNT,
    PARAM_SPARK_DENSITY,
    PARAM_SPARK_SIZE,
    PARAM_SPARK_GRAVITY,
    PARAM_SPARK_FADE,

    // Group: Trace Bars
    PARAM_BARS_DIRECTION,
    PARAM_BAR_WIDTH,
    PARAM_BAR_GAP,
    PARAM_BAR_SPEED,
    PARAM_BARS_SYNC,

    // Group: Spotlight
    PARAM_SPOT_SIZE,
    PARAM_SPOT_RANGE,
    PARAM_SPOT_SPEED,
    PARAM_SPOT_CHAOS,
    PARAM_SPOT_AFTERGLOW,
    PARAM_SPOT_RIM_GLOW,
    PARAM_SPOT_WHITE,
    PARAM_SPOT_HUE,
    PARAM_SPOT_SYNC,

    // Group: Laser Cannon
    PARAM_CANNON_RATE,
    PARAM_CANNON_CHAOS,
    PARAM_CANNON_HIT_COUNT,
    PARAM_CANNON_RIPPLE,
    PARAM_CANNON_RIPPLE_HUE,
    PARAM_CANNON_SYNC,

    // Group: Trace Reveal
    PARAM_REVEAL_ORDER,
    PARAM_REVEAL_SPEED,
    PARAM_REVEAL_TAIL,
    PARAM_REVEAL_SYNC,

    PARAM_COUNT
};

// Synchronized visual state pushed from worker/engine to GLSL fragment shader (POD, lock-free snapshot)
struct PluginVideoVisualState {
    // Sweep
    float sweep_progress = 0.0f;
    float sweep_angle_deg = 0.0f;
    int   sweep_action = 0;

    // Spotlight + phosphor afterglow trail
    float spot_x = 0.0f;
    float spot_y = 0.0f;
    float spot_radius = 0.25f;
    float spot_trail[8][4] = {}; // {x, y, radius, alpha}

    // Laser Cannon persistent blast holes (up to 16 passed to GLSL)
    int   cannon_hole_count = 0;
    float cannon_holes[16][4] = {}; // {x, y, radius, ripple_age(0..1)}

    // Trace Reveal pen + directional progress
    float reveal_progress = 0.0f;
    float reveal_pen_x = 0.0f;
    float reveal_pen_y = 0.0f;
    int   reveal_order = 0;
};

class FFGLLaserBridge : public CFFGLPlugin {
public:
    FFGLLaserBridge();
    ~FFGLLaserBridge() override;

    // CFFGLPlugin interface
    FFResult InitGL(const FFGLViewportStruct* vp) override;
    FFResult ProcessOpenGL(ProcessOpenGLStruct* pGL) override;
    FFResult DeInitGL() override;

    FFResult SetFloatParameter(unsigned int dwIndex, float value) override;
    float GetFloatParameter(unsigned int index) override;
    char* GetParameterDisplay(unsigned int index) override;
    void SetBeatInfo(float bpm, float barPhase) override;

private:
    static constexpr int kAnalysisW = 320;
    static constexpr int kAnalysisH = 180;
    static constexpr size_t kAnalysisBytes = static_cast<size_t>(kAnalysisW) * kAnalysisH * 4;
    static constexpr int kPreviewW = 120;
    static constexpr int kPreviewH = 68;
    static constexpr size_t kPreviewPayloadBytes = static_cast<size_t>(kPreviewW) * kPreviewH * 3;

    void initParameters();
    void registerBeatSyncOption(unsigned int paramId, const char* name, const char* group);
    void updateConfigFromParams();
    void syncParamsFromConfig(const LaserBridgeConfig& cfg);
    void workerLoop();
    void stopWorkerAndAdapters();

    // Bidirectional UDP control (port 9023) & preview/heartbeat helpers (port 9022)
    void pollControlPort();
    void handleControlCommand(const ControlCommandPacket& cmd);
    void handleConfigSyncJson(const char* json_data, size_t json_len);
    void sendPreviewPacket(const uint8_t* rgba320x180, uint32_t frame_index);
    void sendHeartbeatPacket(const LaserBridgeConfig& cfg);

    // Visual state synchronization (zero-drift video shaders from LaserBridgeEngine::ShaderVisualState)
    void updateVisualStateFromEngine();

    // Color & parameter math helpers
    static void hsvHueToRgb(float hue01, uint8_t out_rgb[3]);
    static float rgbToHue01(const uint8_t rgb[3]);
    static int paramToModeIndex(float val);
    static int paramToOptionIndex(float val, int count);
    static const char* beatDivisionDisplayName(BeatDivision div);

    // Thread-safe parameter storage
    std::array<std::atomic<float>, PARAM_COUNT> m_params;
    char m_displayString[64];

    // Thread-safe config & visual state snapshots
    ThreadSafeSnapshot<LaserBridgeConfig> m_configSnapshot;
    ThreadSafeSnapshot<PluginVideoVisualState> m_visualSnapshot;

    // Rising-edge detector for Fire Sweep event button
    std::atomic<float> m_prevFireSweepParam{0.0f};

    // Resolume native FFGL beat info
    std::atomic<float> m_hostBpm{120.0f};
    std::atomic<float> m_hostBarPhase{0.0f};
    std::atomic<bool>  m_hasHostBeatInfo{false};

    // Engine & Transport (opened in InitGL, closed in DeInitGL AFTER worker join)
    LaserBridgeEngine m_engine;
    std::unique_ptr<BeyondNetAdapter> m_adapter;
    std::unique_ptr<BeyondIpcAdapter> m_directBeyondAdapter;
    ResolumeSyncClient m_syncClient;

    // Non-blocking UDP control receiver (port 9023) & dual-stream timing
    ControlReceiver m_controlReceiver;
    uint64_t m_lastPreviewSentUs = 0;
    uint64_t m_lastHeartbeatSentUs = 0;
    std::atomic<uint64_t> m_lastDesktopHeartbeatUs{0};
    bool m_directWasActive = false;
    bool m_directOutputEnabled = false;

    // Zero-allocation triple-buffered pixel handoff (GL thread -> Worker thread)
    std::array<std::vector<uint8_t>, 3> m_pixelBuffers;
    int m_glWriteIdx = 0;
    int m_readyIdx = 1;
    int m_workerReadIdx = 2;
    bool m_hasNewFrame = false;
    uint16_t m_analysisSrcW = kAnalysisW;
    uint16_t m_analysisSrcH = kAnalysisH;
    std::mutex m_frameSlotMutex;

    // Worker thread
    std::atomic<bool> m_workerRunning{false};
    std::thread m_workerThread;

    // OpenGL resources (owned by GL thread)
    bool m_glInitialized = false;
    ffglex::FFGLShader m_shader;
    ffglex::FFGLScreenQuad m_quad;

    // FBO + Double-buffered Async PBO readback
    GLuint m_fbo = 0;
    GLuint m_fboTexture = 0;
    GLuint m_pbos[2] = {0, 0};
    int m_pboWriteIdx = 0;
    bool m_pboPrimed = false;
    bool m_pboAvailable = false;
    std::chrono::steady_clock::time_point m_lastAnalysisTime;

    // Shader uniform locations
    GLint m_locTexture = -1;
    GLint m_locAnalysisPass = -1;
    GLint m_locTexelSize = -1;
    GLint m_locActiveMode = -1;
    GLint m_locElapsedTime = -1;

    // Conditioning & Mask uniforms
    GLint m_locShowMask = -1;
    GLint m_locBrightness = -1;
    GLint m_locContrast = -1;
    GLint m_locInvertMask = -1;
    GLint m_locThreshold = -1;
    GLint m_locExtractMode = -1;
    GLint m_locColorKey = -1;
    GLint m_locKeyHue = -1;
    GLint m_locKeyTolerance = -1;
    GLint m_locKeyWhite = -1;

    // Sweep & Video Trail uniforms
    GLint m_locSweepProgress = -1;
    GLint m_locSweepAngle = -1;
    GLint m_locSweepAction = -1;
    GLint m_locSweepBarGlow = -1;
    GLint m_locSweepTrailLen = -1;
    GLint m_locTrailStyle = -1;
    GLint m_locTrailAmount = -1;
    GLint m_locSparkDensity = -1;
    GLint m_locSparkSize = -1;
    GLint m_locSparkGravity = -1;
    GLint m_locSparkFade = -1;

    // Spotlight uniforms
    GLint m_locSpotCenter = -1;
    GLint m_locSpotRadius = -1;
    GLint m_locSpotRimGlow = -1;
    GLint m_locSpotAfterglow = -1;
    GLint m_locSpotColor = -1;
    GLint m_locSpotTrail = -1;

    // Laser Cannon uniforms
    GLint m_locCannonHoleCount = -1;
    GLint m_locCannonHoles = -1;
    GLint m_locCannonRipple = -1;
    GLint m_locCannonRippleColor = -1;

    // Trace Reveal uniforms
    GLint m_locRevealProgress = -1;
    GLint m_locRevealOrder = -1;
    GLint m_locRevealPen = -1;
    GLint m_locRevealTail = -1;
};

} // namespace laserbridge
