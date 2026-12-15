#pragma once

#include "studio_theme.hpp"
#include "ui_widgets.hpp"
#include "mapping_canvas.hpp"
#include "studio_backend.hpp"
#include "../common/preset_manager.hpp"
#include "../common/logger.hpp"

#include <dwmapi.h>
#include <windowsx.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <filesystem>

namespace laserbridge::studio {

inline const char* beatDivisionLabel(BeatDivision d) {
    switch (d) {
        case BeatDivision::Off:      return "Off (Free)";
        case BeatDivision::Div4Bars: return "4 Bars";
        case BeatDivision::Div2Bars: return "2 Bars";
        case BeatDivision::Div1Bar:  return "1 Bar";
        case BeatDivision::Div1_2:   return "1/2";
        case BeatDivision::Div1_4:   return "1/4";
        case BeatDivision::Div1_8:   return "1/8";
        case BeatDivision::Div1_16:  return "1/16";
    }
    return "Off";
}

inline const char* modeShortLabel(OperationalMode m) {
    switch (m) {
        case OperationalMode::Grid:        return "Grid";
        case OperationalMode::TraceClip:   return "Trace";
        case OperationalMode::BeamRunners: return "Runners";
        case OperationalMode::Sweep:       return "Sweep";
        case OperationalMode::TraceBars:   return "Bars";
        case OperationalMode::Spotlight:   return "Spot";
        case OperationalMode::LaserCannon: return "Cannon";
        case OperationalMode::TraceReveal: return "Reveal";
    }
    return "Trace";
}

inline const char* modeFullLabel(OperationalMode m) {
    switch (m) {
        case OperationalMode::Grid:        return "Grid Calibration [1]";
        case OperationalMode::TraceClip:   return "Trace Clip [2]";
        case OperationalMode::BeamRunners: return "Beam Runners [3]";
        case OperationalMode::Sweep:       return "Sweep [4]";
        case OperationalMode::TraceBars:   return "Trace Bars [5]";
        case OperationalMode::Spotlight:   return "Spotlight [6]";
        case OperationalMode::LaserCannon: return "Laser Cannon [7]";
        case OperationalMode::TraceReveal: return "Trace Reveal [8]";
    }
    return "Trace Clip";
}

class StudioApp {
public:
    static constexpr UINT_PTR kRenderTimerId = 1;
    static constexpr int kMinWindowW = 1280;
    static constexpr int kMinWindowH = 760;

    StudioApp() {
        // Resolve paths beside executable
        wchar_t exe_buf[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
        std::filesystem::path exe_dir = std::filesystem::path(exe_buf).parent_path();
        presets_dir_ = (exe_dir / "presets").string();
        prefs_path_ = (exe_dir / "laserbridge_prefs.json").string();
        preset_mgr_.setDirectory(presets_dir_);
    }

    ~StudioApp() {
        shutdown();
    }

    bool init(HINSTANCE hinst, int nCmdShow) {
        hinst_ = hinst;

        // Enable Per-Monitor DPI Awareness v2 cleanly via dynamic lookup
        using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
            auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
            if (fn) fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }

        // Load preferences & presets
        Logger::instance().setConsoleOutputEnabled(false);
        preset_mgr_.loadDirectory();
        if (!preset_mgr_.loadAppPreferences(prefs_path_, prefs_)) {
            prefs_ = AppPreferences{};
        }

        // Ensure at least one default starter preset exists on first run
        if (preset_mgr_.listPresets().empty()) {
            LaserBridgeConfig def_cfg;
            def_cfg.mode = OperationalMode::TraceClip;
            def_cfg.arm_laser = false;
            preset_mgr_.createOrSavePreset("Default Studio", def_cfg);
        }

        // Load last preset (strictly fail-closed arm_laser = false)
        if (!prefs_.last_preset.empty() && preset_mgr_.hasPreset(prefs_.last_preset)) {
            if (auto p = preset_mgr_.getPreset(prefs_.last_preset)) {
                config_ = p->config;
                active_preset_name_ = p->name;
            }
        } else {
            auto names = preset_mgr_.listPresets();
            if (!names.empty()) {
                if (auto p = preset_mgr_.getPreset(names[0])) {
                    config_ = p->config;
                    active_preset_name_ = p->name;
                }
            }
        }
        config_.arm_laser = false; // ALWAYS fail-closed on launch
        config_.blackout = false;
        config_.clampAndSanitize();

        overlay_flags_.show_blanking = prefs_.show_blanking_paths;
        if (prefs_.output_mode == "beyond_dll") {
            backend_.setOutputMode(OutputMode::BeyondLive);
        } else if (prefs_.output_mode == "simulator") {
            backend_.setOutputMode(OutputMode::Sim);
        } else {
            backend_.setOutputMode(OutputMode::Preview);
        }

        // Initialize Direct2D & DirectWrite factories
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory_))) {
            return false;
        }
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(&dwrite_factory_)))) {
            return false;
        }
        if (!fonts_.create(dwrite_factory_)) {
            return false;
        }

        // Register Win32 Window class
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = wndProcStatic;
        wc.hInstance = hinst_;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = CreateSolidBrush(RGB(15, 17, 21));
        wc.lpszClassName = L"LaserBridgeStudioMainWnd";
        RegisterClassExW(&wc);

        int wx = std::clamp(prefs_.window_x, 0, 2400);
        int wy = std::clamp(prefs_.window_y, 0, 1400);
        int ww = std::max(kMinWindowW, prefs_.window_w);
        int wh = std::max(kMinWindowH, prefs_.window_h);

        hwnd_ = CreateWindowExW(
            0, L"LaserBridgeStudioMainWnd", L"LaserBridge Studio — Resolume to BEYOND",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            wx, wy, ww, wh, nullptr, nullptr, hinst_, this);
        if (!hwnd_) return false;

        // Enable native Windows 10/11 dark titlebar
        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark)))) {
            DwmSetWindowAttribute(hwnd_, 19, &dark, sizeof(dark));
        }

        // Start background engine + UDP + BEYOND worker
        backend_.start(config_, prefs_.udp_port);

        ShowWindow(hwnd_, prefs_.window_maximized ? SW_SHOWMAXIMIZED : nCmdShow);
        UpdateWindow(hwnd_);

        // 60 FPS UI timer
        SetTimer(hwnd_, kRenderTimerId, 16, nullptr);
        return true;
    }

    int runMessageLoop() {
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return static_cast<int>(msg.wParam);
    }

    void shutdown() {
        if (hwnd_) {
            KillTimer(hwnd_, kRenderTimerId);
            savePreferences();
        }
        backend_.stop();
        canvas_.releaseResources();
        releaseRenderTarget();
        fonts_.release();
        if (dwrite_factory_) { dwrite_factory_->Release(); dwrite_factory_ = nullptr; }
        if (d2d_factory_) { d2d_factory_->Release(); d2d_factory_ = nullptr; }
    }

private:
    static LRESULT CALLBACK wndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        StudioApp* app = reinterpret_cast<StudioApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            app = reinterpret_cast<StudioApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        if (app) return app->wndProc(hwnd, msg, wp, lp);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
                float scale = getDpiScale();
                mmi->ptMinTrackSize.x = static_cast<LONG>(kMinWindowW * scale);
                mmi->ptMinTrackSize.y = static_cast<LONG>(kMinWindowH * scale);
                return 0;
            }
            case WM_SIZE: {
                if (rt_) {
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                                            static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top))));
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_TIMER:
                if (wp == kRenderTimerId) {
                    render();
                }
                return 0;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(hwnd, &ps);
                render();
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_MOUSEMOVE: {
                float s = getDpiScale();
                input_.mouse_x = static_cast<float>(GET_X_LPARAM(lp)) / s;
                input_.mouse_y = static_cast<float>(GET_Y_LPARAM(lp)) / s;
                input_.shift_down = (wp & MK_SHIFT) != 0;
                input_.ctrl_down = (wp & MK_CONTROL) != 0;
                return 0;
            }
            case WM_LBUTTONDOWN: {
                float s = getDpiScale();
                input_.mouse_x = static_cast<float>(GET_X_LPARAM(lp)) / s;
                input_.mouse_y = static_cast<float>(GET_Y_LPARAM(lp)) / s;
                input_.mouse_down = true;
                input_.mouse_pressed = true;
                input_.shift_down = (wp & MK_SHIFT) != 0;
                input_.ctrl_down = (wp & MK_CONTROL) != 0;
                SetCapture(hwnd);
                render();
                return 0;
            }
            case WM_LBUTTONDBLCLK: {
                float s = getDpiScale();
                input_.mouse_x = static_cast<float>(GET_X_LPARAM(lp)) / s;
                input_.mouse_y = static_cast<float>(GET_Y_LPARAM(lp)) / s;
                input_.mouse_double_click = true;
                render();
                return 0;
            }
            case WM_LBUTTONUP: {
                float s = getDpiScale();
                input_.mouse_x = static_cast<float>(GET_X_LPARAM(lp)) / s;
                input_.mouse_y = static_cast<float>(GET_Y_LPARAM(lp)) / s;
                input_.mouse_down = false;
                input_.mouse_released = true;
                ReleaseCapture();
                render();
                return 0;
            }
            case WM_RBUTTONDOWN: {
                float s = getDpiScale();
                input_.mouse_x = static_cast<float>(GET_X_LPARAM(lp)) / s;
                input_.mouse_y = static_cast<float>(GET_Y_LPARAM(lp)) / s;
                input_.mouse_right_pressed = true;
                render();
                return 0;
            }
            case WM_MOUSEWHEEL: {
                input_.wheel_delta += static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / 120.0f;
                render();
                return 0;
            }
            case WM_KEYDOWN: {
                handleKeyDown(wp);
                render();
                return 0;
            }
            case WM_DESTROY:
                savePreferences();
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    float getDpiScale() const {
        if (!hwnd_) return 1.0f;
        using GetDpiFn = UINT(WINAPI*)(HWND);
        static GetDpiFn fn = []() -> GetDpiFn {
            if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
                return reinterpret_cast<GetDpiFn>(GetProcAddress(u32, "GetDpiForWindow"));
            }
            return nullptr;
        }();
        UINT dpi = fn ? fn(hwnd_) : 96;
        return (dpi > 0) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
    }

    bool ensureRenderTarget() {
        if (rt_) return true;
        if (!d2d_factory_ || !hwnd_) return false;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        D2D1_SIZE_U sz = D2D1::SizeU(
            static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
            static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
        HRESULT hr = d2d_factory_->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(hwnd_, sz, D2D1_PRESENT_OPTIONS_NONE),
            &rt_);
        if (FAILED(hr) || !rt_) return false;
        rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        hr = rt_->CreateSolidColorBrush(theme::hex(theme::kTextPrimary), &brush_);
        if (FAILED(hr)) {
            releaseRenderTarget();
            return false;
        }
        return true;
    }

    void releaseRenderTarget() {
        if (brush_) { brush_->Release(); brush_ = nullptr; }
        if (rt_) { rt_->Release(); rt_ = nullptr; }
    }

    void pushConfigToBackend(bool sync_resolume = true) {
        config_.clampAndSanitize();
        backend_.updateConfig(config_, sync_resolume);
    }

    void toggleArm() {
        config_.arm_laser = !config_.arm_laser;
        if (config_.arm_laser) {
            config_.blackout = false;
            Logger::instance().warn("safety", "LASER ARMED by operator.");
            backend_.queueControlCommand(ControlCommandType::ARM);
        } else {
            Logger::instance().info("safety", "Laser disarmed (output blanked).");
            backend_.queueControlCommand(ControlCommandType::DISARM);
        }
        pushConfigToBackend(true);
    }

    void toggleBlackout() {
        config_.blackout = !config_.blackout;
        if (config_.blackout) {
            config_.arm_laser = false; // Fail-closed: panic blackout disarms
            Logger::instance().warn("safety", "BLACKOUT PANIC ENGAGED (disarmed & blanked).");
            backend_.queueControlCommand(ControlCommandType::BLACKOUT_ON);
        } else {
            Logger::instance().info("safety", "Blackout cleared (remains DISARMED until manually armed).");
            backend_.queueControlCommand(ControlCommandType::BLACKOUT_OFF);
        }
        pushConfigToBackend(true);
    }

    void resetCurrentWarp() {
        auto& xf = MappingCanvas::getActiveTransform(config_, active_calib_zone_);
        xf.corner_pin[0][0] = -1.0f; xf.corner_pin[0][1] = -1.0f;
        xf.corner_pin[1][0] =  1.0f; xf.corner_pin[1][1] = -1.0f;
        xf.corner_pin[2][0] =  1.0f; xf.corner_pin[2][1] =  1.0f;
        xf.corner_pin[3][0] = -1.0f; xf.corner_pin[3][1] =  1.0f;
        pushConfigToBackend(true);
        Logger::instance().info("mapping", "Corner pin perspective warp reset to identity.");
    }

    void handleKeyDown(WPARAM vk) {
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

        if (vk == VK_SPACE) {
            toggleBlackout();
            return;
        }
        if (vk == 'A' && shift && !ctrl) {
            toggleArm();
            return;
        }
        if (vk == 'S' && ctrl) {
            actionSavePreset();
            return;
        }
        if (vk == 'Z' && ctrl) {
            resetCurrentWarp();
            return;
        }
        if (vk == 'G' && !ctrl) {
            overlay_flags_.show_grid = !overlay_flags_.show_grid;
            return;
        }
        if (vk == 'M' && !ctrl) {
            if (overlay_flags_.view_mode == CanvasViewMode::Mask) {
                overlay_flags_.view_mode = CanvasViewMode::Composite;
                config_.show_mask = false;
            } else {
                overlay_flags_.view_mode = CanvasViewMode::Mask;
                config_.show_mask = true;
            }
            pushConfigToBackend(true);
            return;
        }
        if (vk == 'F' && !ctrl) {
            backend_.requestFireSweep();
            Logger::instance().info("mode", "Sweep triggered [F].");
            return;
        }
        if (vk == VK_ESCAPE) {
            preset_menu_open_ = false;
            return;
        }

        // 1-8 Mode hotkeys matching Top Command Bar order
        if (!ctrl && !shift && vk >= '1' && vk <= '8') {
            static constexpr OperationalMode kBarOrder[8] = {
                OperationalMode::Grid,
                OperationalMode::TraceClip,
                OperationalMode::BeamRunners,
                OperationalMode::Sweep,
                OperationalMode::TraceBars,
                OperationalMode::Spotlight,
                OperationalMode::LaserCannon,
                OperationalMode::TraceReveal
            };
            config_.mode = kBarOrder[vk - '1'];
            backend_.queueControlCommand(ControlCommandType::MODE_SELECT, 0, 0, static_cast<float>(config_.mode));
            pushConfigToBackend(true);
        }
    }

    // Preset CRUD Actions (wired to PresetManager + Win32 native dialogs)
    void actionNewPreset() {
        std::string name;
        if (showTextInputModal(hwnd_, "New Preset", "Enter preset name:", "New Show Preset", name)) {
            std::string err;
            if (preset_mgr_.createOrSavePreset(name, config_, &err)) {
                active_preset_name_ = name;
                Logger::instance().info("presets", "Created preset '" + name + "'.");
            } else {
                Logger::instance().error("presets", err);
            }
        }
    }

    void actionSavePreset() {
        if (active_preset_name_.empty()) {
            actionNewPreset();
            return;
        }
        std::string err;
        if (preset_mgr_.createOrSavePreset(active_preset_name_, config_, &err)) {
            Logger::instance().info("presets", "Saved preset '" + active_preset_name_ + "'.");
        } else {
            Logger::instance().error("presets", err);
        }
    }

    void actionRenamePreset() {
        if (active_preset_name_.empty()) return;
        std::string new_name;
        if (showTextInputModal(hwnd_, "Rename Preset", "New name for '" + active_preset_name_ + "':",
                               active_preset_name_, new_name)) {
            std::string err;
            if (preset_mgr_.renamePreset(active_preset_name_, new_name, &err)) {
                active_preset_name_ = new_name;
                Logger::instance().info("presets", "Renamed preset to '" + new_name + "'.");
            } else {
                Logger::instance().error("presets", err);
            }
        }
    }

    void actionDuplicatePreset() {
        if (active_preset_name_.empty()) return;
        std::string copy_name;
        if (showTextInputModal(hwnd_, "Duplicate Preset", "Name for duplicate preset:",
                               active_preset_name_ + " Copy", copy_name)) {
            std::string err;
            if (preset_mgr_.duplicatePreset(active_preset_name_, copy_name, &err)) {
                active_preset_name_ = copy_name;
                Logger::instance().info("presets", "Duplicated preset as '" + copy_name + "'.");
            } else {
                Logger::instance().error("presets", err);
            }
        }
    }

    void actionDeletePreset() {
        if (active_preset_name_.empty()) return;
        std::string target = active_preset_name_;
        std::string err;
        if (preset_mgr_.deletePreset(target, &err)) {
            Logger::instance().info("presets", "Deleted preset '" + target + "'.");
            auto names = preset_mgr_.listPresets();
            if (!names.empty()) {
                loadPresetByName(names[0]);
            } else {
                active_preset_name_.clear();
            }
        } else {
            Logger::instance().error("presets", err);
        }
    }

    void actionExportPreset() {
        if (active_preset_name_.empty()) actionSavePreset();
        if (active_preset_name_.empty()) return;
        std::string path;
        if (showSaveFileDialog(hwnd_, L"Export LaserBridge Preset",
                               L"JSON Presets (*.json)\0*.json\0All Files (*.*)\0*.*\0",
                               L"json", active_preset_name_ + ".json", path)) {
            std::string err;
            if (preset_mgr_.exportPreset(active_preset_name_, path, &err)) {
                Logger::instance().info("presets", "Exported preset to " + path);
            } else {
                Logger::instance().error("presets", err);
            }
        }
    }

    void actionImportPreset() {
        std::string path;
        if (showOpenFileDialog(hwnd_, L"Import LaserBridge Preset",
                               L"JSON Presets (*.json)\0*.json\0All Files (*.*)\0*.*\0", path)) {
            std::string out_name, err;
            if (preset_mgr_.importPreset(path, out_name, &err)) {
                loadPresetByName(out_name);
                Logger::instance().info("presets", "Imported preset '" + out_name + "'.");
            } else {
                Logger::instance().error("presets", err);
            }
        }
    }

    void loadPresetByName(const std::string& name) {
        if (auto entry = preset_mgr_.getPreset(name)) {
            bool keep_blackout = config_.blackout;
            config_ = entry->config;
            config_.arm_laser = false; // Fail-closed on preset switch!
            config_.blackout = keep_blackout;
            active_preset_name_ = entry->name;
            pushConfigToBackend(true);
            Logger::instance().info("presets", "Loaded preset '" + name + "' (disarmed for safety).");
        }
    }

    void savePreferences() {
        if (hwnd_) {
            WINDOWPLACEMENT wp{};
            wp.length = sizeof(wp);
            if (GetWindowPlacement(hwnd_, &wp)) {
                prefs_.window_maximized = (wp.showCmd == SW_SHOWMAXIMIZED);
                prefs_.window_x = wp.rcNormalPosition.left;
                prefs_.window_y = wp.rcNormalPosition.top;
                prefs_.window_w = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
                prefs_.window_h = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
            }
        }
        prefs_.last_preset = active_preset_name_;
        prefs_.preferred_zone = config_.zone;
        prefs_.udp_port = backend_.getUdpPort();
        prefs_.show_blanking_paths = overlay_flags_.show_blanking;
        auto om = backend_.getOutputMode();
        prefs_.output_mode = (om == OutputMode::BeyondLive) ? "beyond_dll" :
                             (om == OutputMode::Sim ? "simulator" : "preview");
        preset_mgr_.saveAppPreferences(prefs_, prefs_path_);
    }

    // Main 60 FPS Direct2D Render & Immediate-Mode Interaction Pass
    void render() {
        if (!ensureRenderTarget()) return;

        D2D1_SIZE_F sz = rt_->GetSize();
        const float W = sz.width;
        const float H = sz.height;
        if (W < 64.0f || H < 64.0f) return;

        const TelemetrySnapshot tele = backend_.getTelemetry();
        const LaserFrame prev_frame = backend_.getPreviewFrame();
        const PreviewImageSnapshot video_snap = backend_.getVideoPreview();
        const PreviewImageSnapshot mask_snap = backend_.getMaskPreview();

        input_.beginFrame();

        UiContext ui;
        ui.rt = rt_;
        ui.brush = brush_;
        ui.fonts = &fonts_;
        ui.input = &input_;
        ui.clip_rect = RectF{0, 0, W, H};

        rt_->BeginDraw();
        rt_->Clear(theme::hex(theme::kBgRoot));

        const float bottom_h = log_drawer_open_ ? theme::kBottomDrawerH : theme::kBottomBarH;
        const float body_y = theme::kTopBarH;
        const float body_h = std::max(200.0f, H - theme::kTopBarH - bottom_h);

        const float left_w = theme::kLeftPanelW;
        const float right_w = theme::kRightPanelW;
        const float center_w = std::max(300.0f, W - left_w - right_w);

        RectF top_rect{0, 0, W, theme::kTopBarH};
        RectF left_rect{0, body_y, left_w, body_h};
        RectF center_rect{left_w, body_y, center_w, body_h};
        RectF right_rect{left_w + center_w, body_y, right_w, body_h};
        RectF bottom_rect{0, body_y + body_h, W, bottom_h};

        // Block interaction behind preset popup menu when open
        UiInputState saved_input = input_;
        if (preset_menu_open_ && preset_menu_rect_.contains(input_.mouse_x, input_.mouse_y)) {
            input_.mouse_pressed = false;
            input_.mouse_double_click = false;
        }

        // 1. Center Mapping & Preview Canvas
        if (canvas_.drawAndInteract(
                ui, d2d_factory_, center_rect, config_, active_calib_zone_, selected_region_idx_,
                overlay_flags_, prev_frame, video_snap, mask_snap,
                config_.arm_laser, config_.blackout, tele.static_guard_active,
                [this]() { resetCurrentWarp(); })) {
            pushConfigToBackend(true);
        }

        // 2. Left Inspector Panel (scrollable)
        drawLeftInspector(ui, left_rect, tele);

        // 3. Right Inspector Panel (scrollable)
        drawRightInspector(ui, right_rect, tele);

        // 4. Bottom Telemetry & Diagnostics Bar / Drawer
        drawBottomTelemetry(ui, bottom_rect, tele);

        // 5. Top Command Bar (48px)
        drawTopCommandBar(ui, top_rect, tele);

        // 6. Floating Preset Dropdown Menu (if open)
        if (preset_menu_open_) {
            input_.mouse_pressed = saved_input.mouse_pressed;
            drawPresetMenuOverlay(ui);
        }

        // 7. Tooltip on top
        ui.drawTooltip(W, H);

        HRESULT hr = rt_->EndDraw();
        if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
            canvas_.releaseResources();
            releaseRenderTarget();
        }

        input_.endFrame();
    }

    // -------------------------------------------------------------------------
    // TOP COMMAND BAR (48px)
    // -------------------------------------------------------------------------
    void drawTopCommandBar(UiContext& ui, const RectF& r, const TelemetrySnapshot& tele) {
        ui.fillRect(r, theme::kBgPanel);
        ui.drawLine(r.x, r.bottom() - 0.5f, r.right(), r.bottom() - 0.5f, theme::kBorder, 1.0f);

        float x = r.x + 12.0f;
        const float y_btn = r.y + 10.0f;
        const float h_btn = 28.0f;

        // Brand Mark
        ui.drawText("LASERBRIDGE", RectF{x, r.y + 7.0f, 102.0f, 18.0f}, fonts_.ui_brand, theme::kTextPrimary);
        ui.drawText("STUDIO", RectF{x, r.y + 24.0f, 102.0f, 14.0f}, fonts_.mono_small, theme::kAccent);
        x += 104.0f;

        ui.drawLine(x, r.y + 10.0f, x, r.bottom() - 10.0f, theme::kBorder, 1.0f);
        x += 10.0f;

        // 8 Live Mode Selector Tabs (1-8 hotkeys)
        static constexpr OperationalMode kModes[8] = {
            OperationalMode::Grid, OperationalMode::TraceClip, OperationalMode::BeamRunners,
            OperationalMode::Sweep, OperationalMode::TraceBars, OperationalMode::Spotlight,
            OperationalMode::LaserCannon, OperationalMode::TraceReveal
        };
        const float tab_w = (r.w >= 1420.0f) ? 60.0f : 52.0f;
        for (int i = 0; i < 8; ++i) {
            RectF tr{x, y_btn, tab_w, h_btn};
            bool active = (config_.mode == kModes[i]);
            if (ui.button(tr, modeShortLabel(kModes[i]),
                          active ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Subtle,
                          modeFullLabel(kModes[i]), true)) {
                config_.mode = kModes[i];
                backend_.queueControlCommand(ControlCommandType::MODE_SELECT, 0, 0, static_cast<float>(config_.mode));
                pushConfigToBackend(true);
            }
            x += tab_w + 2.0f;
        }

        x += 8.0f;
        ui.drawLine(x, r.y + 10.0f, x, r.bottom() - 10.0f, theme::kBorder, 1.0f);
        x += 10.0f;

        // Preset Dropdown + Quick Save
        const float preset_w = (r.w >= 1420.0f) ? 148.0f : 118.0f;
        preset_btn_rect_ = RectF{x, y_btn, preset_w, h_btn};
        std::string p_lbl = active_preset_name_.empty() ? "Presets \xE2\x96\xBE" : (active_preset_name_ + " \xE2\x96\xBE");
        if (active_preset_name_.size() > 15) p_lbl = active_preset_name_.substr(0, 13) + ".. \xE2\x96\xBE";
        if (ui.button(preset_btn_rect_, p_lbl,
                      preset_menu_open_ ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                      "Presets: Select, New, Save, Rename, Duplicate, Delete, Import, Export", true)) {
            preset_menu_open_ = !preset_menu_open_;
        }
        x += preset_w + 4.0f;

        if (ui.button(RectF{x, y_btn, 44.0f, h_btn}, "Save", UiContext::ButtonStyle::Default,
                      "Save active preset [Ctrl+S]", true)) {
            actionSavePreset();
        }
        x += 48.0f;

        // Right-aligned Safety Controls + Output Mode + Status Badges
        float rx = r.right() - 10.0f;

        // BLACKOUT [SPACE] Panic Button (prominent crimson)
        const float bo_w = 104.0f;
        rx -= bo_w;
        if (ui.button(RectF{rx, y_btn, bo_w, h_btn},
                      config_.blackout ? "BLACKOUT ON" : "BLACKOUT",
                      config_.blackout ? UiContext::ButtonStyle::Danger : UiContext::ButtonStyle::DangerSubtle,
                      "Emergency Laser Blackout Panic [SPACE]", true)) {
            toggleBlackout();
        }
        rx -= 6.0f;

        // ARM LASER Toggle (starts DISARMED; amber caution when armed)
        const float arm_w = 94.0f;
        rx -= arm_w;
        if (ui.button(RectF{rx, y_btn, arm_w, h_btn},
                      config_.arm_laser ? "ARMED" : "DISARMED",
                      config_.arm_laser ? UiContext::ButtonStyle::Warning : UiContext::ButtonStyle::Default,
                      "Fail-Closed Laser Arm Gate [Shift+A]", true)) {
            toggleArm();
        }
        rx -= 10.0f;

        // Output Mode Toggle (Preview | BEYOND | Sim)
        const float om_w = 148.0f;
        rx -= om_w;
        {
            const char* om_lbls[3] = {"Prev", "BEYOND", "Sim"};
            const float bw = (om_w - 4.0f) / 3.0f;
            int cur_om = static_cast<int>(backend_.getOutputMode());
            for (int i = 0; i < 3; ++i) {
                RectF obr{rx + i * (bw + 2.0f), y_btn, bw, h_btn};
                if (ui.button(obr, om_lbls[i],
                              (cur_om == i) ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Subtle,
                              "Output routing: Preview Only / Live BEYOND / Galvo Simulator", true)) {
                    backend_.setOutputMode(static_cast<OutputMode>(i));
                }
            }
        }
        rx -= 10.0f;

        // Status Badges: BEYOND & RESOLUME (real state dots, zero decorative pulse)
        auto drawBadge = [&](const char* label, bool online, const std::string& tip) {
            const float bw = 76.0f;
            if (rx - bw < x + 6.0f) return;
            rx -= bw;
            RectF br{rx, y_btn, bw, h_btn};
            ui.fillRound(br, 4.0f, online ? theme::kEmeraldTint : theme::kBgControl);
            ui.drawRound(br, 4.0f, online ? theme::kEmerald : theme::kBorder, 1.0f);
            ui.setColor(online ? theme::kEmerald : theme::kTextMuted);
            ui.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(br.x + 11.0f, br.y + br.h * 0.5f), 3.5f, 3.5f), ui.brush);
            ui.drawText(label, RectF{br.x + 19.0f, br.y, br.w - 22.0f, br.h},
                        fonts_.mono_small, online ? theme::kEmerald : theme::kTextSecondary);
            ui.setTooltipIfHovered(br, tip.c_str());
            rx -= 6.0f;
        };

        std::string byd_tip = tele.beyond_connected
            ? (std::string("BEYOND Online: ") + tele.beyond_version + " (" +
               std::to_string(tele.beyond_zone_count) + " zones, " +
               std::to_string(tele.beyond_projector_count) + " proj)")
            : "BEYOND Offline (BEYOND.exe not ready)";
        drawBadge("BEYOND", tele.beyond_connected, byd_tip);

        std::string res_tip = tele.resolume_connected
            ? ("Resolume Live UDP: " + backend_.getResolumePeerText() + " (" +
               std::to_string(tele.resolume_source_w) + "x" + std::to_string(tele.resolume_source_h) + ")")
            : "Resolume Offline (listening on UDP:" + std::to_string(backend_.getUdpPort()) + ")";
        drawBadge("RESOL", tele.resolume_connected, res_tip);
    }

    // -------------------------------------------------------------------------
    // FLOATING PRESET DROPDOWN MENU
    // -------------------------------------------------------------------------
    void drawPresetMenuOverlay(UiContext& ui) {
        auto names = preset_mgr_.listPresets();
        const float item_h = 24.0f;
        const float max_list_h = std::min(192.0f, std::max(28.0f, static_cast<float>(names.size()) * item_h));
        const float mw = 236.0f;
        const float mh = max_list_h + 106.0f;
        preset_menu_rect_ = RectF{preset_btn_rect_.x, preset_btn_rect_.bottom() + 4.0f, mw, mh};

        // Close if clicked outside
        if (input_.mouse_pressed && !preset_menu_rect_.contains(input_.mouse_x, input_.mouse_y) &&
            !preset_btn_rect_.contains(input_.mouse_x, input_.mouse_y)) {
            preset_menu_open_ = false;
            return;
        }

        ui.fillRound(preset_menu_rect_, 5.0f, 0x131720, 0.98f);
        ui.drawRound(preset_menu_rect_, 5.0f, theme::kBorderStrong, 1.0f);

        float x = preset_menu_rect_.x + 8.0f;
        float y = preset_menu_rect_.y + 8.0f;
        float w = mw - 16.0f;

        // Preset List
        int shown = 0;
        for (const auto& name : names) {
            if (shown >= 8) break;
            RectF ir{x, y, w, item_h - 2.0f};
            bool active = (name == active_preset_name_);
            if (ui.button(ir, name, active ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Subtle, nullptr, true)) {
                loadPresetByName(name);
                preset_menu_open_ = false;
            }
            y += item_h;
            shown++;
        }

        y = preset_menu_rect_.y + 8.0f + max_list_h + 4.0f;
        ui.drawLine(x, y, x + w, y, theme::kBorder, 1.0f);
        y += 8.0f;

        // Row 1: New | Save | Rename
        float bw3 = (w - 8.0f) / 3.0f;
        if (ui.button(RectF{x, y, bw3, 24.0f}, "New", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionNewPreset();
        }
        if (ui.button(RectF{x + bw3 + 4.0f, y, bw3, 24.0f}, "Save", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionSavePreset();
        }
        if (ui.button(RectF{x + 2 * (bw3 + 4.0f), y, bw3, 24.0f}, "Rename", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionRenamePreset();
        }
        y += 28.0f;

        // Row 2: Duplicate | Delete
        float bw2 = (w - 4.0f) / 2.0f;
        if (ui.button(RectF{x, y, bw2, 24.0f}, "Duplicate", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionDuplicatePreset();
        }
        if (ui.button(RectF{x + bw2 + 4.0f, y, bw2, 24.0f}, "Delete", UiContext::ButtonStyle::Warning, nullptr, true)) {
            preset_menu_open_ = false; actionDeletePreset();
        }
        y += 28.0f;

        // Row 3: Import JSON | Export JSON
        if (ui.button(RectF{x, y, bw2, 24.0f}, "Import JSON", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionImportPreset();
        }
        if (ui.button(RectF{x + bw2 + 4.0f, y, bw2, 24.0f}, "Export JSON", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionExportPreset();
        }
    }

    // -------------------------------------------------------------------------
    // LEFT INSPECTOR PANEL (~292px, scrollable)
    // -------------------------------------------------------------------------
    void drawLeftInspector(UiContext& ui, const RectF& panel, const TelemetrySnapshot& tele) {
        ui.fillRect(panel, theme::kBgPanel);
        ui.drawLine(panel.right() - 0.5f, panel.y, panel.right() - 0.5f, panel.bottom(), theme::kBorder, 1.0f);

        if (panel.contains(input_.mouse_x, input_.mouse_y) && std::fabs(input_.wheel_delta) > 0.01f) {
            left_scroll_ -= input_.wheel_delta * 38.0f;
        }
        float max_scroll = std::max(0.0f, left_content_h_ - panel.h + 20.0f);
        left_scroll_ = std::clamp(left_scroll_, 0.0f, max_scroll);

        RectF prev_clip = ui.clip_rect;
        ui.clip_rect = panel;
        ui.rt->PushAxisAlignedClip(panel.d2d(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const float x = panel.x + 12.0f;
        const float w = panel.w - 28.0f;
        float y = panel.y + 8.0f - left_scroll_;
        const float y_start = y;
        bool dirty = false;

        // --- SECTION 1: INPUT SOURCE ---
        ui.sectionHeader(x, y, w, "INPUT SOURCE");
        {
            int src = static_cast<int>(backend_.getInputSource());
            if (ui.segmentedRow(x, y, w, nullptr, src, {"Auto", "Resolume UDP", "Test Pattern"},
                                "Auto switches to Resolume UDP when live, else built-in Test Pattern")) {
                backend_.setInputSource(static_cast<InputSourceMode>(src));
            }

            // Built-in Test Pattern 3x2 grid
            const char* pats[6] = {"Geo Logo", "Rings", "Star", "Bars", "Calib Grid", "Off"};
            int cur_pat = static_cast<int>(backend_.getTestPattern());
            float pw = (w - 6.0f) / 3.0f;
            for (int i = 0; i < 6; ++i) {
                int col = i % 3;
                int row = i / 3;
                RectF pr{x + col * (pw + 3.0f), y + row * 25.0f, pw, 22.0f};
                if (ui.button(pr, pats[i], (cur_pat == i) ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                              "Select built-in procedural test pattern", true)) {
                    backend_.setTestPattern(static_cast<TestPatternType>(i));
                }
            }
            y += 54.0f;

            // Live Input Info Strip (Real numbers)
            RectF info_box{x, y, w, 38.0f};
            ui.fillRound(info_box, 4.0f, theme::kBgControl);
            ui.drawRound(info_box, 4.0f, theme::kBorderSubtle, 1.0f);
            char line1[96], line2[96];
            std::snprintf(line1, sizeof(line1), "RES: %ux%u   FPS: %.1f",
                          tele.resolume_source_w, tele.resolume_source_h, tele.input_fps);
            std::snprintf(line2, sizeof(line2), "BPM: %.1f   PORT: UDP:%u",
                          tele.resolume_bpm, backend_.getUdpPort());
            ui.drawText(line1, RectF{x + 8.0f, y + 3.0f, w - 16.0f, 16.0f}, fonts_.mono_small, theme::kTextPrimary);
            ui.drawText(line2, RectF{x + 8.0f, y + 19.0f, w - 16.0f, 16.0f}, fonts_.mono_small, theme::kTextSecondary);
            y += 44.0f;
        }

        // --- SECTION 2: IMAGE CONDITIONING ---
        ui.sectionHeader(x, y, w, "IMAGE CONDITIONING");
        dirty |= ui.sliderFloat(x, y, w, "Brightness", config_.brightness, -1.0f, 1.0f, 0.0f, "%+.2f",
                                "Pre-threshold brightness offset (double-click to reset)");
        dirty |= ui.sliderFloat(x, y, w, "Contrast", config_.contrast, 0.0f, 3.0f, 1.0f, "%.2fx",
                                "Pre-threshold contrast gain");
        dirty |= ui.sliderFloat(x, y, w, "Threshold", config_.threshold, 0.0f, 1.0f, 0.5f, "%.2f",
                                "Binary mask extraction threshold");

        {
            int ext = static_cast<int>(config_.extract_from);
            if (ui.segmentedRow(x, y, w, "Extract Mode", ext, {"Luma", "Alpha", "Edges"})) {
                config_.extract_from = static_cast<ExtractionMode>(ext);
                dirty = true;
            }
        }

        dirty |= ui.toggleRow(x, y, w, "Invert Mask", config_.invert_mask, "Invert binary mask before vectorization");
        dirty |= ui.toggleRow(x, y, w, "Color Key Filter", config_.color_key, "Restrict extraction to selected key hue");
        if (config_.color_key) {
            dirty |= ui.hueStripRow(x, y, w, "Key Hue", config_.key_color, 101);
            dirty |= ui.sliderFloat(x, y, w, "Key Tolerance", config_.key_tolerance_deg, 1.0f, 180.0f, 30.0f, "%.0f deg");
            dirty |= ui.toggleRow(x, y, w, "Include White (Key White)", config_.key_white);
        }

        dirty |= ui.sliderFloat(x, y, w, "Min Shape Size", config_.min_shape_size, 0.001f, 0.25f, 0.01f, "%.3f",
                                "Filter out tiny noise contours");
        dirty |= ui.sliderFloat(x, y, w, "Smoothing (RDP)", config_.smoothing, 0.0005f, 0.05f, 0.005f, "%.4f",
                                "Douglas-Peucker contour simplification");
        {
            int ms = static_cast<int>(config_.max_shapes);
            if (ui.sliderInt(x, y, w, "Max Shapes", ms, 1, 64, 16, "", "Maximum concurrent vectorized contours")) {
                config_.max_shapes = static_cast<uint16_t>(ms);
                dirty = true;
            }
        }

        // --- SECTION 3: GEOMETRY & MAPPING ---
        std::string geo_hdr = (active_calib_zone_ == 0)
            ? "GEOMETRY & MAPPING (GLOBAL)"
            : ("GEOMETRY (ZONE " + std::to_string(active_calib_zone_) + " CALIB)");
        ui.sectionHeader(x, y, w, geo_hdr.c_str());

        GeometryTransform& xf = MappingCanvas::getActiveTransform(config_, active_calib_zone_);
        dirty |= ui.sliderFloat(x, y, w, "Pos X", xf.pos_x, -1.0f, 1.0f, 0.0f, "%+.2f", "Horizontal shift (or drag crosshair)");
        dirty |= ui.sliderFloat(x, y, w, "Pos Y", xf.pos_y, -1.0f, 1.0f, 0.0f, "%+.2f", "Vertical shift (or drag crosshair)");
        if (ui.sliderFloat(x, y, w, "Scale X", xf.scale_x, 0.05f, 3.0f, 1.0f, "%.2fx", "Horizontal scale (or scroll canvas)")) {
            if (xf.uniform_scale) xf.scale_y = xf.scale_x;
            dirty = true;
        }
        if (ui.sliderFloat(x, y, w, "Scale Y", xf.scale_y, 0.05f, 3.0f, 1.0f, "%.2fx", "Vertical scale")) {
            if (xf.uniform_scale) xf.scale_x = xf.scale_y;
            dirty = true;
        }
        dirty |= ui.sliderFloat(x, y, w, "Rotation", xf.rotation_deg, -180.0f, 180.0f, 0.0f, "%+.0f deg");
        dirty |= ui.toggleRow(x, y, w, "Uniform Scale", xf.uniform_scale);
        dirty |= ui.toggleRow(x, y, w, "Aspect Lock", xf.aspect_lock);
        dirty |= ui.toggleRow(x, y, w, "Flip X", xf.flip_x);
        dirty |= ui.toggleRow(x, y, w, "Flip Y", xf.flip_y);

        {
            float bw = (w - 6.0f) * 0.5f;
            if (ui.button(RectF{x, y, bw, 24.0f}, "Reset Transform", UiContext::ButtonStyle::Default, nullptr, true)) {
                xf.reset();
                dirty = true;
            }
            if (ui.button(RectF{x + bw + 6.0f, y, bw, 24.0f}, "Reset Pins", UiContext::ButtonStyle::Default, nullptr, true)) {
                resetCurrentWarp();
                dirty = true;
            }
            y += 30.0f;
        }

        // --- MAPPING REGIONS (ROI) ---
        ui.sectionHeader(x, y, w, "MAPPING REGIONS (ROI)");
        if (ui.button(RectF{x, y, w, 24.0f}, "+ Add Mapping Region", UiContext::ButtonStyle::Default,
                      "Add draggable ROI crop/routing box on canvas", true)) {
            MappingRegion nr;
            nr.id = next_region_id_++;
            char rname[32];
            std::snprintf(rname, sizeof(rname), "Region %u", nr.id);
            nr.setName(rname);
            float off = 0.08f * static_cast<float>(config_.regions.size() % 4);
            nr.x = 0.15f + off;
            nr.y = 0.15f + off;
            nr.w = 0.45f;
            nr.h = 0.45f;
            nr.target_zone = config_.zone;
            config_.regions.push_back(nr);
            selected_region_idx_ = static_cast<int>(config_.regions.size()) - 1;
            overlay_flags_.show_regions = true;
            dirty = true;
        }
        y += 28.0f;

        for (int i = 0; i < static_cast<int>(config_.regions.size()); ++i) {
            auto& reg = config_.regions[i];
            bool sel = (i == selected_region_idx_);
            RectF row{x, y, w, 26.0f};
            ui.fillRound(row, 4.0f, sel ? theme::kAccentTint : theme::kBgControl);
            ui.drawRound(row, 4.0f, sel ? theme::kAccent : theme::kBorderSubtle, 1.0f);

            RectF lbl_r{row.x + 6.0f, row.y, row.w - 114.0f, row.h};
            if (ui.isHovered(lbl_r) && input_.mouse_pressed) {
                selected_region_idx_ = i;
            }
            ui.drawText(reg.name, lbl_r, fonts_.ui_small, sel ? theme::kAccentBright : theme::kTextPrimary);

            // Toggle Enable
            if (ui.button(RectF{row.right() - 106.0f, row.y + 3.0f, 34.0f, 20.0f},
                          reg.enabled ? "ON" : "OFF",
                          reg.enabled ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Subtle, nullptr, true)) {
                reg.enabled = !reg.enabled;
                dirty = true;
            }
            // Cycle Target Zone
            char zbuf[16];
            std::snprintf(zbuf, sizeof(zbuf), "Z%u", reg.target_zone == 0 ? config_.zone : reg.target_zone);
            if (ui.button(RectF{row.right() - 68.0f, row.y + 3.0f, 38.0f, 20.0f},
                          zbuf, UiContext::ButtonStyle::Default, "Click to cycle region target BEYOND zone", true)) {
                reg.target_zone = (reg.target_zone % 16) + 1;
                dirty = true;
            }
            // Delete Region
            if (ui.button(RectF{row.right() - 26.0f, row.y + 3.0f, 22.0f, 20.0f},
                          "X", UiContext::ButtonStyle::Warning, "Delete mapping region", true)) {
                config_.regions.erase(config_.regions.begin() + i);
                if (selected_region_idx_ >= static_cast<int>(config_.regions.size())) {
                    selected_region_idx_ = static_cast<int>(config_.regions.size()) - 1;
                }
                dirty = true;
                break;
            }
            y += 30.0f;
        }

        left_content_h_ = (y - y_start) + 16.0f;

        ui.rt->PopAxisAlignedClip();
        ui.clip_rect = prev_clip;

        drawScrollbar(ui, panel, left_scroll_, left_content_h_);

        if (dirty) pushConfigToBackend(true);
    }

    // -------------------------------------------------------------------------
    // RIGHT INSPECTOR PANEL (~304px, scrollable)
    // -------------------------------------------------------------------------
    void drawRightInspector(UiContext& ui, const RectF& panel, const TelemetrySnapshot& tele) {
        ui.fillRect(panel, theme::kBgPanel);
        ui.drawLine(panel.x + 0.5f, panel.y, panel.x + 0.5f, panel.bottom(), theme::kBorder, 1.0f);

        if (panel.contains(input_.mouse_x, input_.mouse_y) && std::fabs(input_.wheel_delta) > 0.01f) {
            right_scroll_ -= input_.wheel_delta * 38.0f;
        }
        float max_scroll = std::max(0.0f, right_content_h_ - panel.h + 20.0f);
        right_scroll_ = std::clamp(right_scroll_, 0.0f, max_scroll);

        RectF prev_clip = ui.clip_rect;
        ui.clip_rect = panel;
        ui.rt->PushAxisAlignedClip(panel.d2d(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const float x = panel.x + 12.0f;
        const float w = panel.w - 28.0f;
        float y = panel.y + 8.0f - right_scroll_;
        const float y_start = y;
        bool dirty = false;

        // --- SECTION 1: ACTIVE MODE CONTROLS (Dynamic) ---
        std::string mode_hdr = std::string("MODE: ") + modeShortLabel(config_.mode);
        for (char& c : mode_hdr) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        ui.sectionHeader(x, y, w, mode_hdr.c_str());

        auto beatSyncRow = [&](const char* lbl, BeatDivision& div) {
            ui.drawText(lbl, RectF{x, y, w * 0.50f, 24.0f}, fonts_.ui_small, theme::kTextSecondary);
            if (ui.button(RectF{x + w * 0.50f, y, w * 0.50f, 23.0f}, beatDivisionLabel(div),
                          div != BeatDivision::Off ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                          "Click to cycle BPM beat sync division", true)) {
                div = static_cast<BeatDivision>((static_cast<int>(div) + 1) % 8);
                dirty = true;
            }
            y += 28.0f;
        };

        switch (config_.mode) {
            case OperationalMode::Grid: {
                ui.drawText("Projection calibration grid (95% safe zone + center).",
                            RectF{x, y, w, 18.0f}, fonts_.ui_small, theme::kTextSecondary);
                y += 22.0f;
                if (ui.button(RectF{x, y, w, 24.0f}, "Toggle Corner Warp Pins",
                              overlay_flags_.show_corner_pins ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                              nullptr, true)) {
                    overlay_flags_.show_corner_pins = !overlay_flags_.show_corner_pins;
                }
                y += 30.0f;
                break;
            }
            case OperationalMode::TraceClip: {
                ui.drawText("Continuously traces live contours from video mask.",
                            RectF{x, y, w, 18.0f}, fonts_.ui_small, theme::kTextSecondary);
                y += 22.0f;
                if (ui.toggleRow(x, y, w, "Show Binary Mask View [M]", config_.show_mask)) {
                    overlay_flags_.view_mode = config_.show_mask ? CanvasViewMode::Mask : CanvasViewMode::Composite;
                    dirty = true;
                }
                break;
            }
            case OperationalMode::BeamRunners: {
                int rc = static_cast<int>(config_.runner_count);
                uint32_t pts_per = config_.maximum_points / std::max<uint32_t>(1, config_.runner_count);
                char rc_lbl[64];
                std::snprintf(rc_lbl, sizeof(rc_lbl), "Beams (%u pts/beam)", pts_per);
                if (ui.sliderInt(x, y, w, rc_lbl, rc, 1, 32, 4)) {
                    config_.runner_count = static_cast<uint16_t>(rc);
                    dirty = true;
                }
                int rdir = static_cast<int>(config_.runner_direction);
                if (ui.segmentedRow(x, y, w, "Direction", rdir, {"Free", "L-R", "T-B", "Out", "In"})) {
                    config_.runner_direction = static_cast<uint8_t>(rdir);
                    dirty = true;
                }
                dirty |= ui.sliderFloat(x, y, w, "Runner Speed", config_.runner_speed, 0.0f, 5.0f, 1.0f, "%.2fx");
                dirty |= ui.sliderFloat(x, y, w, "Comet Tail", config_.runner_tail, 0.0f, 1.0f, 0.35f, "%.0f%%");
                dirty |= ui.sliderFloat(x, y, w, "Speed Spread", config_.runner_spread, 0.0f, 1.0f, 0.2f, "%.2f");
                beatSyncRow("Speed Sync", config_.runner_sync);
                break;
            }
            case OperationalMode::Sweep: {
                int act = static_cast<int>(config_.sweep_action);
                if (ui.segmentedRow(x, y, w, "Sweep Action", act, {"Erase", "Reveal"})) {
                    config_.sweep_action = static_cast<SweepAction>(act); dirty = true;
                }
                int sty = static_cast<int>(config_.sweep_style);
                if (ui.segmentedRow(x, y, w, "Sweep Style", sty, {"Laser Bar", "Trace Edge"})) {
                    config_.sweep_style = static_cast<SweepStyle>(sty); dirty = true;
                }
                dirty |= ui.sliderFloat(x, y, w, "Sweep Time", config_.sweep_time_sec, 0.3f, 12.0f, 2.0f, "%.2fs");
                dirty |= ui.sliderFloat(x, y, w, "Sweep Angle", config_.sweep_angle_deg, 0.0f, 360.0f, 0.0f, "%.0f deg");
                dirty |= ui.toggleRow(x, y, w, "Auto Sweep (Clip Trigger)", config_.auto_sweep);
                dirty |= ui.sliderFloat(x, y, w, "Trail Length", config_.sweep_trail_length, 0.0f, 1.0f, 0.2f, "%.2f");
                dirty |= ui.sliderFloat(x, y, w, "Bar Glow", config_.sweep_bar_glow, 0.0f, 2.0f, 1.0f, "%.2f");
                int spk = static_cast<int>(config_.sweep_laser_sparks);
                if (ui.sliderInt(x, y, w, "Laser Sparks", spk, 0, 128, 0)) {
                    config_.sweep_laser_sparks = static_cast<uint16_t>(spk); dirty = true;
                }
                int ts = static_cast<int>(config_.trail_style);
                if (ui.segmentedRow(x, y, w, "Video Trail", ts, {"None", "Glow", "Sparks", "Both"})) {
                    config_.trail_style = static_cast<VideoTrailStyle>(ts); dirty = true;
                }
                beatSyncRow("Sweep Sync", config_.sweep_sync);
                if (ui.button(RectF{x, y, w, 26.0f}, "Fire Sweep [F]", UiContext::ButtonStyle::Primary,
                              "Trigger immediate sweep cycle [F]")) {
                    backend_.requestFireSweep();
                }
                y += 32.0f;
                break;
            }
            case OperationalMode::TraceBars: {
                int bd = static_cast<int>(config_.bars_direction);
                if (ui.segmentedRow(x, y, w, "Bars Direction", bd, {"Left", "Right", "Top", "Bot", "Grid"})) {
                    config_.bars_direction = static_cast<BarsDirection>(bd); dirty = true;
                }
                dirty |= ui.sliderFloat(x, y, w, "Bar Width", config_.bar_width, 0.02f, 0.8f, 0.1f, "%.2f");
                dirty |= ui.sliderFloat(x, y, w, "Bar Gap", config_.bar_gap, 0.02f, 0.8f, 0.2f, "%.2f");
                dirty |= ui.sliderFloat(x, y, w, "Bar Speed", config_.bar_speed, 0.0f, 5.0f, 1.0f, "%.2fx");
                beatSyncRow("Bars Sync", config_.bars_sync);
                break;
            }
            case OperationalMode::Spotlight: {
                dirty |= ui.sliderFloat(x, y, w, "Spot Size", config_.spot_size, 0.05f, 0.85f, 0.25f, "%.2f");
                dirty |= ui.sliderFloat(x, y, w, "Wander Range", config_.spot_move_range, 0.0f, 1.0f, 0.6f, "%.2f");
                dirty |= ui.sliderFloat(x, y, w, "Move Speed", config_.spot_move_speed, 0.0f, 5.0f, 1.0f, "%.2fx");
                dirty |= ui.sliderFloat(x, y, w, "Randomness / Chaos", config_.spot_randomness, 0.0f, 1.0f, 0.5f, "%.2f");
                dirty |= ui.sliderFloat(x, y, w, "Afterglow", config_.spot_afterglow, 0.0f, 3.0f, 0.5f, "%.2fs");
                dirty |= ui.sliderFloat(x, y, w, "Rim Glow", config_.spot_rim_glow, 0.0f, 2.0f, 0.6f, "%.2f");
                dirty |= ui.toggleRow(x, y, w, "Spot White", config_.spot_white);
                if (!config_.spot_white) {
                    dirty |= ui.hueStripRow(x, y, w, "Spot Color", config_.spot_color, 202);
                }
                beatSyncRow("Spot Sync", config_.spot_sync);
                break;
            }
            case OperationalMode::LaserCannon: {
                dirty |= ui.sliderFloat(x, y, w, "Fire Rate", config_.cannon_shots_per_sec, 0.5f, 20.0f, 4.0f, "%.1f/s");
                dirty |= ui.sliderFloat(x, y, w, "Fire Chaos", config_.cannon_fire_chaos, 0.0f, 1.0f, 0.0f, "%.2f");
                int hc = static_cast<int>(config_.cannon_hit_count);
                if (ui.sliderInt(x, y, w, "Hit Count", hc, 1, 64, 16)) {
                    config_.cannon_hit_count = static_cast<uint16_t>(hc); dirty = true;
                }
                dirty |= ui.sliderFloat(x, y, w, "Ripple Intensity", config_.cannon_ripple_intensity, 0.0f, 2.0f, 1.0f, "%.2f");
                dirty |= ui.hueStripRow(x, y, w, "Ripple Tint", config_.cannon_ripple_tint, 303);
                beatSyncRow("Cannon Sync", config_.cannon_sync);
                break;
            }
            case OperationalMode::TraceReveal: {
                int ord = static_cast<int>(config_.reveal_draw_order);
                if (ui.segmentedRow(x, y, w, "Draw Order", ord, {"Left", "Right", "Top", "Bot"})) {
                    config_.reveal_draw_order = static_cast<DrawOrder>(ord); dirty = true;
                }
                dirty |= ui.sliderFloat(x, y, w, "Trace Speed", config_.reveal_pen_speed, 0.1f, 5.0f, 1.0f, "%.2fx");
                dirty |= ui.sliderFloat(x, y, w, "Pen Tail Length", config_.reveal_tail_length, 0.0f, 1.0f, 0.25f, "%.2f");
                beatSyncRow("Reveal Sync", config_.reveal_sync);
                break;
            }
        }

        // --- SECTION 2: COLOR & SCANNER OPTIMIZATION ---
        ui.sectionHeader(x, y, w, "COLOR & SCANNER");
        {
            int cm = static_cast<int>(config_.color_mode);
            if (ui.segmentedRow(x, y, w, "Color Mode", cm, {"Clip Color", "Fixed Color", "Fixed White"})) {
                config_.color_mode = static_cast<ColorMode>(cm);
                dirty = true;
            }
        }
        if (config_.color_mode == ColorMode::FixedColor) {
            dirty |= ui.hueStripRow(x, y, w, "Fixed Laser Hue", config_.fixed_color, 404);
        }

        dirty |= ui.sliderFloat(x, y, w, "Master Brightness", config_.intensity, 0.0f, 1.0f, 1.0f, "%.2f",
                                "Global laser output intensity");
        {
            int sr = static_cast<int>(config_.scan_rate_kpps);
            if (ui.sliderInt(x, y, w, "Scan Rate", sr, 8, 40, 30, " kpps", "Galvo scanner speed (8-40 kpps)")) {
                config_.scan_rate_kpps = static_cast<uint16_t>(sr); dirty = true;
            }
            int mp = static_cast<int>(config_.maximum_points);
            if (ui.sliderInt(x, y, w, "Max Points", mp, 100, 4000, 2000, " pts", "Per-frame scanner point budget")) {
                config_.maximum_points = static_cast<uint32_t>(mp); dirty = true;
            }
        }
        dirty |= ui.sliderFloat(x, y, w, "Point Spacing", config_.point_spacing, 0.005f, 0.15f, 0.035f, "%.3f");
        dirty |= ui.sliderFloat(x, y, w, "Corner Angle", config_.corner_angle_deg, 10.0f, 150.0f, 45.0f, "%.0f deg");
        {
            int cd = static_cast<int>(config_.corner_dwell);
            if (ui.sliderInt(x, y, w, "Corner Dwell", cd, 0, 16, 4, " pts")) {
                config_.corner_dwell = static_cast<uint16_t>(cd); dirty = true;
            }
            int bd = static_cast<int>(config_.blank_dwell);
            if (ui.sliderInt(x, y, w, "Blank Dwell", bd, 0, 16, 4, " pts")) {
                config_.blank_dwell = static_cast<uint16_t>(bd); dirty = true;
            }
        }
        dirty |= ui.sliderFloat(x, y, w, "Video Delay", config_.video_delay_ms, 0.0f, 100.0f, 0.0f, "+%.0f ms",
                                "Laser-to-projector synchronization delay");

        // --- SECTION 3: BEYOND OUTPUT & MULTI-ZONE ---
        ui.sectionHeader(x, y, w, "BEYOND OUTPUT & ZONES");
        {
            RectF card{x, y, w, 40.0f};
            ui.fillRound(card, 4.0f, theme::kBgControl);
            ui.drawRound(card, 4.0f, tele.beyond_connected ? theme::kEmerald : theme::kBorderSubtle, 1.0f);
            char b1[96], b2[96];
            std::snprintf(b1, sizeof(b1), "BEYOND: %s  (%s)",
                          tele.beyond_connected ? "CONNECTED" : "OFFLINE",
                          tele.beyond_version[0] ? tele.beyond_version : "n/a");
            std::snprintf(b2, sizeof(b2), "ZONES: %u   PROJECTORS: %u",
                          tele.beyond_zone_count, tele.beyond_projector_count);
            ui.drawText(b1, RectF{x + 8.0f, y + 3.0f, w - 16.0f, 16.0f}, fonts_.mono_small,
                        tele.beyond_connected ? theme::kEmerald : theme::kTextSecondary);
            ui.drawText(b2, RectF{x + 8.0f, y + 20.0f, w - 16.0f, 16.0f}, fonts_.mono_small, theme::kTextMuted);
            y += 46.0f;
        }

        // Active Zone Picker (1-16 multi-select 8x2 grid)
        ui.drawText("Active Target Zones (Multi-Select 1-16)", RectF{x, y, w, 16.0f}, fonts_.ui_small, theme::kTextSecondary);
        y += 18.0f;
        {
            const float zw = (w - 7.0f * 3.0f) / 8.0f;
            for (int z = 1; z <= 16; ++z) {
                int col = (z - 1) % 8;
                int row = (z - 1) / 8;
                RectF zr{x + col * (zw + 3.0f), y + row * 25.0f, zw, 22.0f};

                bool selected = false;
                for (uint8_t k = 0; k < config_.target_zone_count; ++k) {
                    if (config_.target_zones[k] == static_cast<uint8_t>(z)) { selected = true; break; }
                }

                char ztxt[8];
                std::snprintf(ztxt, sizeof(ztxt), "%d", z);
                if (ui.button(zr, ztxt, selected ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                              "Click to toggle zone in active multi-zone output list", true)) {
                    std::vector<uint8_t> zlist;
                    for (uint8_t k = 0; k < config_.target_zone_count; ++k) {
                        if (config_.target_zones[k] != static_cast<uint8_t>(z)) {
                            zlist.push_back(config_.target_zones[k]);
                        }
                    }
                    if (!selected) zlist.push_back(static_cast<uint8_t>(z));
                    if (zlist.empty()) zlist.push_back(static_cast<uint8_t>(z));
                    std::sort(zlist.begin(), zlist.end());
                    config_.setTargetZones(zlist.data(), static_cast<uint8_t>(zlist.size()));
                    backend_.queueControlCommand(ControlCommandType::ZONE_SELECT, config_.zone);
                    dirty = true;
                }
            }
            y += 54.0f;
        }

        // Per-Zone Calibration Selector
        {
            ui.drawText("Calibration Target", RectF{x, y, w * 0.44f, 24.0f}, fonts_.ui_small, theme::kTextSecondary);
            float cx = x + w * 0.44f;
            float cw = w * 0.56f;
            if (ui.button(RectF{cx, y, 24.0f, 23.0f}, "<", UiContext::ButtonStyle::Default, nullptr, true)) {
                active_calib_zone_ = (active_calib_zone_ <= 0) ? 16 : (active_calib_zone_ - 1);
                backend_.setActiveCalibZone(active_calib_zone_);
            }
            std::string cz_lbl = (active_calib_zone_ == 0) ? "Global" : ("Zone " + std::to_string(active_calib_zone_));
            if (ui.button(RectF{cx + 27.0f, y, cw - 54.0f, 23.0f}, cz_lbl,
                          active_calib_zone_ > 0 ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                          "Switch between Global Warp and per-zone independent calibration", true)) {
                active_calib_zone_ = 0;
                backend_.setActiveCalibZone(0);
            }
            if (ui.button(RectF{cx + cw - 24.0f, y, 24.0f, 23.0f}, ">", UiContext::ButtonStyle::Default, nullptr, true)) {
                active_calib_zone_ = (active_calib_zone_ + 1) % 17;
                backend_.setActiveCalibZone(active_calib_zone_);
            }
            y += 28.0f;

            if (active_calib_zone_ > 0) {
                MappingCanvas::getActiveTransform(config_, active_calib_zone_);
                for (auto& zc : config_.zone_calibrations) {
                    if (zc.zone_index == static_cast<uint16_t>(active_calib_zone_)) {
                        dirty |= ui.sliderFloat(x, y, w, "Zone Trim Intensity", zc.intensity_scale, 0.0f, 1.0f, 1.0f, "%.2f",
                                                "Per-zone output intensity multiplier", 700 + active_calib_zone_);
                        break;
                    }
                }
            }
        }

        dirty |= ui.toggleRow(x, y, w, "Static Beam Guard", config_.static_guard,
                              "32x32 hotspot detector prevents stationary burning beams");

        if (ui.button(RectF{x, y, w, 26.0f}, "Reconnect BEYOND IPC", UiContext::ButtonStyle::Default,
                      "Retry BEYONDIO.dll handshake and zone discovery")) {
            backend_.requestReconnectBeyond();
        }
        y += 34.0f;

        right_content_h_ = (y - y_start) + 16.0f;

        ui.rt->PopAxisAlignedClip();
        ui.clip_rect = prev_clip;

        drawScrollbar(ui, panel, right_scroll_, right_content_h_);

        if (dirty) pushConfigToBackend(true);
    }

    // -------------------------------------------------------------------------
    // BOTTOM LIVE TELEMETRY & DIAGNOSTICS BAR / DRAWER
    // -------------------------------------------------------------------------
    void drawBottomTelemetry(UiContext& ui, const RectF& area, const TelemetrySnapshot& tele) {
        ui.fillRect(area, theme::kBgPanel);
        ui.drawLine(area.x, area.y + 0.5f, area.right(), area.y + 0.5f, theme::kBorder, 1.0f);

        RectF strip{area.x, area.y, area.w, theme::kBottomBarH};
        float x = strip.x + 12.0f;
        const float y = strip.y + 1.0f;
        const float h = strip.h - 2.0f;

        auto drawMetric = [&](const char* key, const std::string& val, uint32_t val_col, float mw) {
            if (x + mw > strip.right() - 102.0f) return;
            ui.drawText(key, RectF{x, y, 42.0f, h}, fonts_.mono_small, theme::kTextMuted);
            ui.drawText(val, RectF{x + 38.0f, y, mw - 42.0f, h}, fonts_.mono, val_col);
            x += mw;
            ui.drawLine(x - 6.0f, strip.y + 9.0f, x - 6.0f, strip.bottom() - 9.0f, theme::kBorderSubtle, 1.0f);
        };

        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.0f", tele.input_fps);
        drawMetric("IN", buf, theme::kTextPrimary, 78.0f);

        std::snprintf(buf, sizeof(buf), "%.0f", tele.processing_fps);
        drawMetric("PROC", buf, theme::kTextPrimary, 86.0f);

        std::snprintf(buf, sizeof(buf), "%.0f", tele.output_fps);
        drawMetric("OUT", buf, tele.output_fps > 1.0f ? theme::kEmerald : theme::kTextSecondary, 82.0f);

        float lat = tele.resolume_connected ? tele.transport_latency_ms : tele.processing_latency_ms;
        std::snprintf(buf, sizeof(buf), "%.2fms", lat);
        drawMetric("LAT", buf, lat > 25.0f ? theme::kAmber : theme::kTextPrimary, 102.0f);

        std::snprintf(buf, sizeof(buf), "%u/%u", tele.point_count, tele.max_points);
        drawMetric("PTS", buf, tele.point_count >= tele.max_points ? theme::kAmber : theme::kAccentBright, 130.0f);

        std::snprintf(buf, sizeof(buf), "%.0f%%", tele.scanner_load_pct);
        uint32_t load_col = (tele.scanner_load_pct > 95.0f) ? theme::kCrimson :
                            (tele.scanner_load_pct > 75.0f ? theme::kAmber : theme::kEmerald);
        drawMetric("SCAN", buf, load_col, 92.0f);

        std::snprintf(buf, sizeof(buf), "%.1f%%", tele.cpu_usage_pct);
        drawMetric("CPU", buf, theme::kTextPrimary, 92.0f);

        std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(tele.dropped_frames));
        drawMetric("DROP", buf, tele.dropped_frames > 0 ? theme::kAmber : theme::kTextSecondary, 88.0f);

        drawMetric("GRD", tele.static_guard_active ? "TRIP" : "OK",
                   tele.static_guard_active ? theme::kAmber : theme::kEmerald, 88.0f);

        if (tele.last_error[0] != '\0' && x < strip.right() - 120.0f) {
            ui.drawText(std::string("ERR: ") + tele.last_error,
                        RectF{x, y, strip.right() - 108.0f - x, h}, fonts_.mono_small, theme::kCrimson);
        }

        // Toggle Live Diagnostics Log Drawer button
        RectF log_btn{strip.right() - 94.0f, strip.y + 5.0f, 84.0f, 24.0f};
        if (ui.button(log_btn, log_drawer_open_ ? "Logs \xE2\x96\xBE" : "Logs \xE2\x96\xB4",
                      log_drawer_open_ ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                      "Toggle live diagnostics log drawer", true)) {
            log_drawer_open_ = !log_drawer_open_;
        }

        // Expanded Diagnostics Log Drawer
        if (log_drawer_open_ && area.h > theme::kBottomBarH + 20.0f) {
            RectF drawer{area.x, strip.bottom(), area.w, area.h - theme::kBottomBarH};
            ui.fillRect(drawer, theme::kBgRoot);
            ui.drawLine(drawer.x, drawer.y + 0.5f, drawer.right(), drawer.y + 0.5f, theme::kBorder, 1.0f);

            // Drawer sub-header
            ui.drawText("DIAGNOSTICS LOG", RectF{drawer.x + 12.0f, drawer.y + 4.0f, 160.0f, 22.0f},
                        fonts_.ui_semibold, theme::kTextSecondary);

            if (ui.button(RectF{drawer.right() - 166.0f, drawer.y + 4.0f, 64.0f, 22.0f}, "Clear",
                          UiContext::ButtonStyle::Subtle, nullptr, true)) {
                Logger::instance().clearLogs();
            }
            if (ui.button(RectF{drawer.right() - 96.0f, drawer.y + 4.0f, 86.0f, 22.0f}, "Export Log",
                          UiContext::ButtonStyle::Default, nullptr, true)) {
                std::string path;
                if (showSaveFileDialog(hwnd_, L"Export Diagnostics Log",
                                       L"Log Files (*.log;*.txt)\0*.log;*.txt\0All Files (*.*)\0*.*\0",
                                       L"log", "laserbridge_diagnostics.log", path)) {
                    Logger::instance().exportLogsToFile(path);
                }
            }

            // Recent log lines
            auto entries = Logger::instance().getRecentLogs(6);
            float ly = drawer.y + 30.0f;
            for (const auto& e : entries) {
                uint32_t col = theme::kTextSecondary;
                if (e.level == LogLevel::Error) col = theme::kCrimson;
                else if (e.level == LogLevel::Warning) col = theme::kAmber;
                else if (e.level == LogLevel::Info) col = theme::kTextPrimary;

                std::string line = "[" + e.timestamp + "] [" + Logger::levelTag(e.level) + "] [" +
                                   e.source + "] " + e.message;
                ui.drawText(line, RectF{drawer.x + 12.0f, ly, drawer.w - 24.0f, 17.0f}, fonts_.mono_small, col);
                ly += 17.5f;
            }
        }
    }

    void drawScrollbar(UiContext& ui, const RectF& panel, float scroll, float content_h) {
        if (content_h <= panel.h) return;
        float track_h = panel.h - 12.0f;
        float thumb_h = std::max(28.0f, track_h * (panel.h / content_h));
        float max_s = std::max(1.0f, content_h - panel.h + 20.0f);
        float frac = std::clamp(scroll / max_s, 0.0f, 1.0f);
        float ty = panel.y + 6.0f + frac * (track_h - thumb_h);
        ui.fillRound(RectF{panel.right() - 6.0f, ty, 4.0f, thumb_h}, 2.0f, theme::kBorderStrong, 0.75f);
    }

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    ID2D1Factory* d2d_factory_ = nullptr;
    IDWriteFactory* dwrite_factory_ = nullptr;
    ID2D1HwndRenderTarget* rt_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    StudioFonts fonts_;

    UiInputState input_;
    MappingCanvas canvas_;
    StudioBackend backend_;
    PresetManager preset_mgr_;
    AppPreferences prefs_;
    LaserBridgeConfig config_;
    CanvasOverlayFlags overlay_flags_;

    std::string presets_dir_;
    std::string prefs_path_;
    std::string active_preset_name_;

    int active_calib_zone_ = 0; // 0 = Global, 1..16 = Zone N
    int selected_region_idx_ = -1;
    uint32_t next_region_id_ = 1;

    bool preset_menu_open_ = false;
    RectF preset_btn_rect_{};
    RectF preset_menu_rect_{};

    bool log_drawer_open_ = false;
    float left_scroll_ = 0.0f;
    float left_content_h_ = 900.0f;
    float right_scroll_ = 0.0f;
    float right_content_h_ = 900.0f;
};

} // namespace laserbridge::studio
