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
#include <array>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <filesystem>

namespace laserbridge::studio {

inline const char* beatDivisionLabel(BeatDivision d) {
    switch (d) {
        case BeatDivision::Off:      return "Free";
        case BeatDivision::Div4Bars: return "4 Bars";
        case BeatDivision::Div2Bars: return "2 Bars";
        case BeatDivision::Div1Bar:  return "1 Bar";
        case BeatDivision::Div1_2:   return "1/2";
        case BeatDivision::Div1_4:   return "1/4";
        case BeatDivision::Div1_8:   return "1/8";
        case BeatDivision::Div1_16:  return "1/16";
    }
    return "Free";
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

inline const char* modeCardTitle(OperationalMode m) {
    switch (m) {
        case OperationalMode::Grid:        return "Calibration Grid";
        case OperationalMode::TraceClip:   return "Trace Clip";
        case OperationalMode::BeamRunners: return "Beam Runners";
        case OperationalMode::Sweep:       return "Sweep";
        case OperationalMode::TraceBars:   return "Trace Bars";
        case OperationalMode::Spotlight:   return "Spotlight";
        case OperationalMode::LaserCannon: return "Laser Cannon";
        case OperationalMode::TraceReveal: return "Trace Reveal";
    }
    return "Trace Clip";
}

inline const char* modeFullTooltip(OperationalMode m) {
    switch (m) {
        case OperationalMode::Grid:        return "Calibration Grid [1]";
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

inline std::string formatWithCommas(uint32_t v) {
    std::string s = std::to_string(v);
    if (s.size() > 3) {
        s.insert(s.size() - 3, ",");
    }
    return s;
}

class StudioApp {
public:
    static constexpr UINT_PTR kRenderTimerId = 1;
    static constexpr int kMinWindowW = 1280;
    static constexpr int kMinWindowH = 760;

    enum class InspectorTab : int {
        Controls = 0,
        Mapping = 1,
        Output = 2
    };

    StudioApp() {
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

        using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
            auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
            if (fn) fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }

        Logger::instance().setConsoleOutputEnabled(false);
        preset_mgr_.loadDirectory();
        if (!preset_mgr_.loadAppPreferences(prefs_path_, prefs_)) {
            prefs_ = AppPreferences{};
        }

        if (preset_mgr_.listPresets().empty()) {
            LaserBridgeConfig def_cfg;
            def_cfg.mode = OperationalMode::TraceClip;
            def_cfg.arm_laser = false;
            preset_mgr_.createOrSavePreset("Default Studio", def_cfg);
        }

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
        config_.arm_laser = false; // Strict fail-closed on launch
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

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = wndProcStatic;
        wc.hInstance = hinst_;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = CreateSolidBrush(RGB(12, 13, 16));
        wc.lpszClassName = L"LaserBridgeStudioMainWnd";
        RegisterClassExW(&wc);

        int wx = std::clamp(prefs_.window_x, 0, 2400);
        int wy = std::clamp(prefs_.window_y, 0, 1400);
        int ww = std::max(kMinWindowW, prefs_.window_w);
        int wh = std::max(kMinWindowH, prefs_.window_h);

        hwnd_ = CreateWindowExW(
            0, L"LaserBridgeStudioMainWnd", L"SYncLaser Studio",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            wx, wy, ww, wh, nullptr, nullptr, hinst_, this);
        if (!hwnd_) return false;

        QueryPerformanceFrequency(&qpc_freq_);
        QueryPerformanceCounter(&qpc_prev_);

        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(hwnd_, 20, &dark, sizeof(dark)))) {
            DwmSetWindowAttribute(hwnd_, 19, &dark, sizeof(dark));
        }

        backend_.start(config_, prefs_.udp_port);

        ShowWindow(hwnd_, prefs_.window_maximized ? SW_SHOWMAXIMIZED : nCmdShow);
        UpdateWindow(hwnd_);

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
                if (wp == kRenderTimerId) render();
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

    void showToast(const std::string& msg, uint32_t dot_col = theme::kAccent) {
        toast_text_ = msg;
        toast_dot_col_ = dot_col;
        toast_age_sec_ = 0.0f;
        toast_active_ = true;
    }

    void triggerReconnectBeyond() {
        backend_.requestReconnectBeyond();
        showToast("Reconnecting BEYOND...", theme::kAccent);
    }

    void toggleArm() {
        config_.arm_laser = !config_.arm_laser;
        if (config_.arm_laser) {
            config_.blackout = false;
            Logger::instance().warn("safety", "Laser output armed by operator.");
            backend_.queueControlCommand(ControlCommandType::ARM);
            showToast("Laser armed", theme::kAmber);
        } else {
            Logger::instance().info("safety", "Laser output returned to standby.");
            backend_.queueControlCommand(ControlCommandType::DISARM);
            showToast("Laser standby", theme::kTextSecondary);
        }
        pushConfigToBackend(true);
    }

    void toggleBlackout() {
        config_.blackout = !config_.blackout;
        if (config_.blackout) {
            config_.arm_laser = false;
            Logger::instance().warn("safety", "Blackout engaged (output disarmed and blanked).");
            backend_.queueControlCommand(ControlCommandType::BLACKOUT_ON);
            showToast("Blackout active", theme::kCrimson);
        } else {
            Logger::instance().info("safety", "Blackout cleared (remains in Standby).");
            backend_.queueControlCommand(ControlCommandType::BLACKOUT_OFF);
            showToast("Blackout cleared", theme::kEmerald);
        }
        pushConfigToBackend(true);
    }

    // 20-step fearless Undo / Redo stack
    static constexpr size_t kMaxUndoSteps = 20;

    void pushUndoSnapshot(const LaserBridgeConfig& before_cfg) {
        if (undo_stack_.size() >= kMaxUndoSteps) {
            undo_stack_.erase(undo_stack_.begin());
        }
        undo_stack_.push_back(before_cfg);
        redo_stack_.clear();
    }

    void performUndo() {
        if (undo_stack_.empty()) {
            showToast("Nothing to undo", theme::kTextMuted);
            return;
        }
        bool keep_arm = config_.arm_laser;
        bool keep_bo  = config_.blackout;
        redo_stack_.push_back(config_);
        if (redo_stack_.size() > kMaxUndoSteps) redo_stack_.erase(redo_stack_.begin());
        config_ = undo_stack_.back();
        undo_stack_.pop_back();
        // Preserve live safety gate (never accidentally re-arm via undo!)
        config_.arm_laser = keep_arm && config_.arm_laser;
        config_.blackout  = keep_bo;
        pushConfigToBackend(true);
        showToast("Undone", theme::kAccent);
    }

    void performRedo() {
        if (redo_stack_.empty()) {
            showToast("Nothing to redo", theme::kTextMuted);
            return;
        }
        bool keep_arm = config_.arm_laser;
        bool keep_bo  = config_.blackout;
        undo_stack_.push_back(config_);
        if (undo_stack_.size() > kMaxUndoSteps) undo_stack_.erase(undo_stack_.begin());
        config_ = redo_stack_.back();
        redo_stack_.pop_back();
        config_.arm_laser = keep_arm && config_.arm_laser;
        config_.blackout  = keep_bo;
        pushConfigToBackend(true);
        showToast("Redone", theme::kAccent);
    }

    void resetCurrentWarp() {
        pushUndoSnapshot(config_);
        auto& xf = MappingCanvas::getActiveTransform(config_, active_calib_zone_);
        xf.corner_pin[0][0] = -1.0f; xf.corner_pin[0][1] = -1.0f;
        xf.corner_pin[1][0] =  1.0f; xf.corner_pin[1][1] = -1.0f;
        xf.corner_pin[2][0] =  1.0f; xf.corner_pin[2][1] =  1.0f;
        xf.corner_pin[3][0] = -1.0f; xf.corner_pin[3][1] =  1.0f;
        pushConfigToBackend(true);
        Logger::instance().info("mapping", "Corner warp reset to identity.");
        showToast("Warp reset", theme::kAccent);
    }

    void handleKeyDown(WPARAM vk) {
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

        if (vk == VK_F1) {
            shortcuts_open_ = !shortcuts_open_;
            if (shortcuts_open_) preset_menu_open_ = false;
            return;
        }
        if (vk == VK_SPACE) { toggleBlackout(); return; }
        if (vk == 'A' && shift && !ctrl) { toggleArm(); return; }
        if (vk == 'S' && ctrl) { actionSavePreset(); return; }
        if (vk == 'Z' && ctrl && shift) { performRedo(); return; }
        if (vk == 'Y' && ctrl) { performRedo(); return; }
        if (vk == 'Z' && ctrl) { performUndo(); return; }
        if (vk == 'G' && !ctrl) { overlay_flags_.show_grid = !overlay_flags_.show_grid; return; }
        if (vk == 'M' && !ctrl) {
            pushUndoSnapshot(config_);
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
            showToast("Sweep triggered", theme::kAccent);
            return;
        }
        if (vk == VK_ESCAPE) {
            preset_menu_open_ = false;
            shortcuts_open_ = false;
            return;
        }
        if (!ctrl && !shift && vk >= '1' && vk <= '8') {
            static constexpr OperationalMode kBarOrder[8] = {
                OperationalMode::Grid, OperationalMode::TraceClip, OperationalMode::BeamRunners,
                OperationalMode::Sweep, OperationalMode::TraceBars, OperationalMode::Spotlight,
                OperationalMode::LaserCannon, OperationalMode::TraceReveal
            };
            if (config_.mode != kBarOrder[vk - '1']) {
                pushUndoSnapshot(config_);
                config_.mode = kBarOrder[vk - '1'];
                backend_.queueControlCommand(ControlCommandType::MODE_SELECT, 0, 0, static_cast<float>(config_.mode));
                pushConfigToBackend(true);
            }
        }
    }

    // Preset CRUD Actions (PresetManager + Win32 native dialogs)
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
        if (active_preset_name_.empty()) { actionNewPreset(); return; }
        std::string err;
        if (preset_mgr_.createOrSavePreset(active_preset_name_, config_, &err)) {
            Logger::instance().info("presets", "Saved preset '" + active_preset_name_ + "'.");
            showToast("Preset saved", theme::kEmerald);
        } else {
            Logger::instance().error("presets", err);
            showToast("Save failed", theme::kCrimson);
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
            if (!names.empty()) loadPresetByName(names[0]);
            else active_preset_name_.clear();
        } else {
            Logger::instance().error("presets", err);
        }
    }

    void actionExportPreset() {
        if (active_preset_name_.empty()) actionSavePreset();
        if (active_preset_name_.empty()) return;
        std::string path;
        if (showSaveFileDialog(hwnd_, L"Export SYncLaser Preset",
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
        if (showOpenFileDialog(hwnd_, L"Import SYncLaser Preset",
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
            config_.arm_laser = false;
            config_.blackout = keep_blackout;
            active_preset_name_ = entry->name;
            pushConfigToBackend(true);
            Logger::instance().info("presets", "Loaded preset '" + name + "' (standby).");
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

    // -------------------------------------------------------------------------
    // Main 60 FPS Render & Interaction Pass
    // -------------------------------------------------------------------------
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

        // High-precision frame dt for smooth zero-allocation GPU animations
        float dt = 0.016f;
        if (qpc_freq_.QuadPart > 0) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            dt = static_cast<float>(now.QuadPart - qpc_prev_.QuadPart) / static_cast<float>(qpc_freq_.QuadPart);
            qpc_prev_ = now;
        }
        input_.beginFrame(dt);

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

        const float left_w = theme::kLeftRailW;
        const float right_w = theme::kRightPanelW;
        const float center_w = std::max(320.0f, W - left_w - right_w);

        RectF top_rect{0, 0, W, theme::kTopBarH};
        RectF left_rect{0, body_y, left_w, body_h};
        RectF center_rect{left_w, body_y, center_w, body_h};
        RectF right_rect{left_w + center_w, body_y, right_w, body_h};
        RectF bottom_rect{0, body_y + body_h, W, bottom_h};

        UiInputState saved_input = input_;
        const bool modal_blocks =
            (preset_menu_open_ && preset_menu_rect_.contains(input_.mouse_x, input_.mouse_y)) ||
            (shortcuts_open_ && shortcuts_rect_.contains(input_.mouse_x, input_.mouse_y));
        if (modal_blocks) {
            input_.mouse_pressed = false;
            input_.mouse_double_click = false;
            input_.wheel_delta = 0.0f;
        }

        // Snapshot before frame edits so any discrete edit pushes clean 1-step Undo
        LaserBridgeConfig cfg_before = config_;

        // 1. Center Hero Stage Canvas (~62%+ width)
        if (canvas_.drawAndInteract(
                ui, d2d_factory_, center_rect, config_, active_calib_zone_, selected_region_idx_,
                overlay_flags_, prev_frame, video_snap, mask_snap,
                config_.arm_laser, config_.blackout, tele.static_guard_active,
                [this]() { resetCurrentWarp(); })) {
            if (input_.discrete_edit_began) pushUndoSnapshot(cfg_before);
            pushConfigToBackend(true);
        }

        // 2. Left Slim Navigation Rail (204px)
        drawLeftRail(ui, left_rect, tele);

        // 3. Right Focused Tabbed Inspector (320px)
        drawRightInspector(ui, right_rect, tele, cfg_before);

        // 4. Minimal Bottom Status Strip & Log Drawer
        drawBottomStatusStrip(ui, bottom_rect, tele);

        // 5. Clean Top SaaS Header (52px)
        drawTopHeader(ui, top_rect, tele);

        // 6. Floating Preset Popover
        if (preset_menu_open_) {
            input_.mouse_pressed = saved_input.mouse_pressed;
            drawPresetMenuOverlay(ui);
        }

        // 7. Dismissible '?' Shortcuts & Quick Guide Popover
        if (shortcuts_open_) {
            input_.mouse_pressed = saved_input.mouse_pressed;
            drawShortcutsPopover(ui, W, H);
        }

        // 8. Non-intrusive Floating Micro-Toast (bottom-center above status strip, zero layout shift)
        drawMicroToast(ui, center_rect, dt);

        // 9. Hover-intent Tooltip
        ui.drawTooltip(W, H);

        HRESULT hr = rt_->EndDraw();
        if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
            canvas_.releaseResources();
            releaseRenderTarget();
        }

        input_.endFrame();
    }

    // -------------------------------------------------------------------------
    // TOP HEADER (52px — SYncLaser Identity, Presets, Calm Status Pills, Safety)
    // -------------------------------------------------------------------------
    void drawTopHeader(UiContext& ui, const RectF& r, const TelemetrySnapshot& tele) {
        ui.fillRect(r, theme::kBgPanel);
        ui.drawLine(r.x, r.bottom() - 0.5f, r.right(), r.bottom() - 0.5f, theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);

        const float cy = r.y + r.h * 0.5f;
        float x = r.x + 16.0f;

        // Native Direct2D Prism Mark + SYncLaser Wordmark
        ui.drawBrandMark(x, cy - 11.0f, 22.0f);
        x += 30.0f;
        ui.drawText("SYncLaser", RectF{x, r.y, 88.0f, r.h}, fonts_.ui_brand, theme::kTextPrimary);
        x += 98.0f;

        // Subtle vertical divider
        ui.drawLine(x, r.y + 15.0f, x, r.bottom() - 15.0f, theme::kBorder, 1.0f, theme::kAlphaBorder);
        x += 16.0f;

        // Preset Pill Dropdown + Subtle Save
        const float ph = 30.0f;
        const float py = cy - ph * 0.5f;
        preset_btn_rect_ = RectF{x, py, 168.0f, ph};
        std::string p_lbl = active_preset_name_.empty() ? "Presets  \xE2\x96\xBE" : (active_preset_name_ + "  \xE2\x96\xBE");
        if (active_preset_name_.size() > 17) p_lbl = active_preset_name_.substr(0, 15) + "..  \xE2\x96\xBE";
        if (ui.button(preset_btn_rect_, p_lbl,
                      preset_menu_open_ ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Subtle,
                      "Manage presets (New, Save, Rename, Duplicate, Import, Export)", true, theme::kRadiusMd)) {
            preset_menu_open_ = !preset_menu_open_;
        }
        x += 174.0f;

        if (ui.button(RectF{x, py, 50.0f, ph}, "Save", UiContext::ButtonStyle::Ghost,
                      "Save active preset [Ctrl+S]", true, theme::kRadiusMd)) {
            actionSavePreset();
        }
        x += 58.0f;

        // Quiet circular '?' Shortcuts & Quick Guide trigger (F1)
        shortcuts_btn_rect_ = RectF{x, cy - 14.0f, 28.0f, 28.0f};
        if (ui.button(shortcuts_btn_rect_, "?",
                      shortcuts_open_ ? UiContext::ButtonStyle::NeutralActive : UiContext::ButtonStyle::Subtle,
                      "Keyboard shortcuts & gestures [F1]", true, theme::kRadiusPill)) {
            shortcuts_open_ = !shortcuts_open_;
            if (shortcuts_open_) preset_menu_open_ = false;
        }

        // Far-right Safety Cluster + Calm Connection Pills
        float rx = r.right() - 16.0f;
        const float pill_h = 28.0f;
        const float pill_y = cy - pill_h * 0.5f;

        // Blackout Pill [Space]
        const float bo_w = config_.blackout ? 114.0f : 96.0f;
        rx -= bo_w;
        if (ui.pillDotButton(RectF{rx, pill_y, bo_w, pill_h},
                             config_.blackout ? "Blackout On" : "Blackout",
                             config_.blackout ? 0xFFFFFF : theme::kCrimson,
                             config_.blackout ? UiContext::ButtonStyle::Danger : UiContext::ButtonStyle::DangerSubtle,
                             "Emergency laser blackout [Space]")) {
            toggleBlackout();
        }
        rx -= 8.0f;

        // Standby / Armed Pill [Shift+A]
        const float arm_w = 94.0f;
        rx -= arm_w;
        if (ui.pillDotButton(RectF{rx, pill_y, arm_w, pill_h},
                             config_.arm_laser ? "Armed" : "Standby",
                             config_.arm_laser ? theme::kAmber : theme::kTextMuted,
                             config_.arm_laser ? UiContext::ButtonStyle::Warning : UiContext::ButtonStyle::Subtle,
                             "Fail-closed laser output gate [Shift+A]")) {
            toggleArm();
        }
        rx -= 16.0f;

        // Subtle separator before connection status pills
        ui.drawLine(rx, r.y + 15.0f, rx, r.bottom() - 15.0f, theme::kBorder, 1.0f, theme::kAlphaBorder);
        rx -= 16.0f;

        auto drawStatusPill = [&](const char* label, bool online, float pw, const std::string& tip, bool clickable = false) -> bool {
            rx -= pw;
            RectF pr{rx, pill_y, pw, pill_h};
            bool hov = clickable && ui.isHovered(pr);
            bool clicked = hov && input_.mouse_pressed && input_.active_id == 0;
            ui.fillRound(pr, theme::kRadiusPill, online ? theme::kEmerald : (hov ? theme::kBgHover : theme::kBgCard),
                         online ? (hov ? 0.18f : 0.12f) : 1.0f);
            ui.drawRound(pr, theme::kRadiusPill, online ? theme::kEmerald : theme::kBorder,
                         1.0f, online ? 0.30f : (hov ? theme::kAlphaStrong : theme::kAlphaSubtle));
            ui.setColor(online ? theme::kEmerald : theme::kTextMuted, 1.0f);
            ui.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pr.x + 12.0f, pr.y + pr.h * 0.5f), 3.0f, 3.0f), ui.brush);
            ui.drawText(label, RectF{pr.x + 21.0f, pr.y, pr.w - 26.0f, pr.h},
                        fonts_.ui_small, (online || hov) ? theme::kTextPrimary : theme::kTextSecondary);
            ui.setTooltipIfHovered(pr, tip.c_str());
            rx -= 8.0f;
            return clicked;
        };

        std::string byd_tip = tele.beyond_connected
            ? (std::string("BEYOND connected · ") + tele.beyond_version + " · " +
               std::to_string(tele.beyond_zone_count) + " zones, " +
               std::to_string(tele.beyond_projector_count) + " projectors (click to reconnect)")
            : "BEYOND offline · Click to reconnect BEYOND IPC";
        if (drawStatusPill("BEYOND", tele.beyond_connected, 86.0f, byd_tip, true)) {
            triggerReconnectBeyond();
        }

        std::string res_tip = tele.resolume_connected
            ? ("Resolume live stream · " + backend_.getResolumePeerText() + " · " +
               std::to_string(tele.resolume_source_w) + "x" + std::to_string(tele.resolume_source_h))
            : "Resolume offline (listening on UDP:" + std::to_string(backend_.getUdpPort()) + ")";
        drawStatusPill("Resolume", tele.resolume_connected, 94.0f, res_tip, false);
    }

    // -------------------------------------------------------------------------
    // FLOATING PRESET POPOVER MENU
    // -------------------------------------------------------------------------
    void drawPresetMenuOverlay(UiContext& ui) {
        auto names = preset_mgr_.listPresets();
        const float item_h = 28.0f;
        const float max_list_h = std::min(224.0f, std::max(32.0f, static_cast<float>(names.size()) * item_h));
        const float mw = 248.0f;
        const float mh = max_list_h + 116.0f;
        preset_menu_rect_ = RectF{preset_btn_rect_.x, preset_btn_rect_.bottom() + 6.0f, mw, mh};

        if (input_.mouse_pressed && !preset_menu_rect_.contains(input_.mouse_x, input_.mouse_y) &&
            !preset_btn_rect_.contains(input_.mouse_x, input_.mouse_y)) {
            preset_menu_open_ = false;
            return;
        }

        // Subtle outer backdrop border + top specular edge for floating depth
        RectF shadow{preset_menu_rect_.x - 1.0f, preset_menu_rect_.y - 1.0f, mw + 2.0f, mh + 2.0f};
        ui.fillRound(shadow, theme::kRadiusCard + 1.0f, 0x050608, 0.72f);
        ui.fillRound(preset_menu_rect_, theme::kRadiusCard, theme::kBgCard, 0.98f);
        ui.drawRound(preset_menu_rect_, theme::kRadiusCard, theme::kBorderStrong, 1.0f, theme::kAlphaStrong);
        ui.drawTopSpecular(preset_menu_rect_, theme::kRadiusCard);

        float x = preset_menu_rect_.x + 10.0f;
        float y = preset_menu_rect_.y + 10.0f;
        float w = mw - 20.0f;

        int shown = 0;
        for (const auto& name : names) {
            if (shown >= 8) break;
            RectF ir{x, y, w, item_h - 3.0f};
            bool active = (name == active_preset_name_);
            if (ui.button(ir, name, active ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Ghost,
                          nullptr, true, theme::kRadiusSm)) {
                loadPresetByName(name);
                preset_menu_open_ = false;
            }
            y += item_h;
            shown++;
        }

        y = preset_menu_rect_.y + 10.0f + max_list_h + 4.0f;
        ui.drawLine(x, y, x + w, y, theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);
        y += 8.0f;

        float bw3 = (w - 8.0f) / 3.0f;
        if (ui.button(RectF{x, y, bw3, 26.0f}, "New", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionNewPreset();
        }
        if (ui.button(RectF{x + bw3 + 4.0f, y, bw3, 26.0f}, "Save", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionSavePreset();
        }
        if (ui.button(RectF{x + 2 * (bw3 + 4.0f), y, bw3, 26.0f}, "Rename", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionRenamePreset();
        }
        y += 30.0f;

        float bw2 = (w - 4.0f) / 2.0f;
        if (ui.button(RectF{x, y, bw2, 26.0f}, "Duplicate", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionDuplicatePreset();
        }
        if (ui.button(RectF{x + bw2 + 4.0f, y, bw2, 26.0f}, "Delete", UiContext::ButtonStyle::DangerSubtle, nullptr, true)) {
            preset_menu_open_ = false; actionDeletePreset();
        }
        y += 30.0f;

        if (ui.button(RectF{x, y, bw2, 26.0f}, "Import JSON", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionImportPreset();
        }
        if (ui.button(RectF{x + bw2 + 4.0f, y, bw2, 26.0f}, "Export JSON", UiContext::ButtonStyle::Default, nullptr, true)) {
            preset_menu_open_ = false; actionExportPreset();
        }
    }

    // -------------------------------------------------------------------------
    // LEFT SLIM NAVIGATION RAIL (204px — 8 Modes + Pinned Source Card)
    // -------------------------------------------------------------------------
    void drawLeftRail(UiContext& ui, const RectF& panel, const TelemetrySnapshot& tele) {
        ui.fillRect(panel, theme::kBgPanel);
        ui.drawLine(panel.right() - 0.5f, panel.y, panel.right() - 0.5f, panel.bottom(),
                    theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);

        const float pad = 12.0f;
        const float x = panel.x + pad;
        const float w = panel.w - pad * 2.0f;
        float y = panel.y + 14.0f;

        // Quiet Title Case section heading
        ui.drawText("Modes", RectF{x + 6.0f, y, w, 18.0f}, fonts_.ui_small, theme::kTextMuted);
        y += 24.0f;

        static constexpr OperationalMode kModes[8] = {
            OperationalMode::Grid, OperationalMode::TraceClip, OperationalMode::BeamRunners,
            OperationalMode::Sweep, OperationalMode::TraceBars, OperationalMode::Spotlight,
            OperationalMode::LaserCannon, OperationalMode::TraceReveal
        };

        for (int i = 0; i < 8; ++i) {
            RectF row{x, y, w, 34.0f};
            bool active = (config_.mode == kModes[i]);
            bool hov = ui.isHovered(row);
            ui.setTooltipIfHovered(row, modeFullTooltip(kModes[i]));

            if (hov && input_.mouse_pressed && input_.active_id == 0) {
                if (config_.mode != kModes[i]) {
                    pushUndoSnapshot(config_);
                    config_.mode = kModes[i];
                    backend_.queueControlCommand(ControlCommandType::MODE_SELECT, 0, 0, static_cast<float>(config_.mode));
                    pushConfigToBackend(true);
                }
                active = true;
            }

            if (active) {
                // Machined neutral pill with top specular edge + Optical Coral icon (no colored left stripe)
                ui.fillRound(row, theme::kRadiusMd, theme::kBgControl);
                ui.drawRound(row, theme::kRadiusMd, theme::kBorder, 1.0f, 0.10f);
                ui.drawTopSpecular(row, theme::kRadiusMd);
            } else if (hov) {
                ui.fillRound(row, theme::kRadiusMd, theme::kBgCard, 0.90f);
            }

            uint32_t icon_col = active ? theme::kAccent : (hov ? theme::kTextPrimary : theme::kTextSecondary);
            ui.drawModeIcon(kModes[i], row.x + 12.0f, row.y + 9.0f, icon_col, active ? 1.0f : 0.90f);

            ui.drawText(modeShortLabel(kModes[i]), RectF{row.x + 36.0f, row.y, row.w - 60.0f, row.h},
                        active ? fonts_.ui_semibold : fonts_.ui_regular,
                        active ? theme::kTextPrimary : (hov ? theme::kTextPrimary : theme::kTextSecondary));

            char hk[4];
            std::snprintf(hk, sizeof(hk), "%d", i + 1);
            ui.drawText(hk, RectF{row.right() - 24.0f, row.y, 16.0f, row.h},
                        fonts_.mono_small, theme::kTextMuted, active ? 0.95f : 0.80f);

            y += 37.0f;
        }

        // Bottom-pinned Source Card (clean progressive separation)
        const float card_h = 152.0f;
        const float card_y = std::max(y + 12.0f, panel.bottom() - card_h - 14.0f);
        ui.drawLine(panel.x + 12.0f, card_y - 10.0f, panel.right() - 12.0f, card_y - 10.0f,
                    theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);

        RectF scard{x, card_y, w, card_h};
        ui.drawCardBox(scard);

        float sx = scard.x + 10.0f;
        float sw = scard.w - 20.0f;
        float sy = scard.y + 10.0f;

        ui.drawText("Source", RectF{sx, sy, sw, 18.0f}, fonts_.ui_semibold, theme::kTextSecondary);
        sy += 22.0f;

        // 3-way segmented pill: Auto | Live | Pattern
        int src = static_cast<int>(backend_.getInputSource());
        if (ui.segmentedControl(RectF{sx, sy, sw, 28.0f}, src, {"Auto", "Live", "Pattern"}, true,
                                "Auto switches to Resolume Live UDP when connected, else Test Pattern")) {
            backend_.setInputSource(static_cast<InputSourceMode>(src));
        }
        sy += 34.0f;

        // Compact 3x2 Pattern Pill Grid (calm NeutralActive for selected pattern)
        const char* pats[6] = {"Logo", "Rings", "Star", "Bars", "Calib", "Off"};
        int cur_pat = static_cast<int>(backend_.getTestPattern());
        float pw = (sw - 8.0f) / 3.0f;
        for (int i = 0; i < 6; ++i) {
            int col = i % 3;
            int row_i = i / 3;
            RectF pr{sx + col * (pw + 4.0f), sy + row_i * 27.0f, pw, 23.0f};
            if (ui.button(pr, pats[i], (cur_pat == i) ? UiContext::ButtonStyle::NeutralActive : UiContext::ButtonStyle::Default,
                          "Built-in procedural test pattern", true, 5.0f)) {
                backend_.setTestPattern(static_cast<TestPatternType>(i));
            }
        }
        sy += 58.0f;

        // Split Source metadata cleanly left/right so it NEVER clips even at 1920x1080
        char meta_l[48], meta_r[32];
        std::snprintf(meta_l, sizeof(meta_l), "%ux%u \xC2\xB7 %.0f fps",
                      tele.resolume_source_w, tele.resolume_source_h, tele.input_fps);
        std::snprintf(meta_r, sizeof(meta_r), "%.0f bpm", tele.resolume_bpm);
        RectF meta_row{sx, sy, sw, 18.0f};
        ui.drawText(meta_l, RectF{sx, sy, sw * 0.68f, 18.0f}, fonts_.mono_small, theme::kTextMuted);
        ui.drawText(meta_r, RectF{sx + sw * 0.55f, sy, sw * 0.45f, 18.0f}, fonts_.mono_sm_r, theme::kTextMuted);
        std::string port_tip = "Listening on UDP port " + std::to_string(backend_.getUdpPort());
        ui.setTooltipIfHovered(meta_row, port_tip.c_str());
    }

    // -------------------------------------------------------------------------
    // RIGHT FOCUSED INSPECTOR (320px — 3 Clean Segmented Tabs + Soft Cards)
    // -------------------------------------------------------------------------
    void drawRightInspector(UiContext& ui, const RectF& panel, const TelemetrySnapshot& tele,
                            const LaserBridgeConfig& cfg_before) {
        ui.fillRect(panel, theme::kBgPanel);
        ui.drawLine(panel.x + 0.5f, panel.y, panel.x + 0.5f, panel.bottom(),
                    theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);

        // Sticky Top Segmented Tab Control: Controls | Mapping | Output (with damped sliding pill)
        const float pad = 14.0f;
        const float tab_y = panel.y + 12.0f;
        int cur_tab = static_cast<int>(active_tab_);
        if (ui.segmentedControl(RectF{panel.x + pad, tab_y, panel.w - pad * 2.0f, 32.0f},
                                cur_tab, {"Controls", "Mapping", "Output"}, false, nullptr, &tab_pill_x_)) {
            active_tab_ = static_cast<InspectorTab>(cur_tab);
        }

        const float body_top = tab_y + 42.0f;
        RectF scroll_area{panel.x, body_top, panel.w, std::max(80.0f, panel.bottom() - body_top)};

        float& tab_scroll = tab_scroll_[cur_tab];
        float& tab_target = tab_scroll_target_[cur_tab];
        float& tab_content_h = tab_content_h_[cur_tab];
        const float scroll_damp = 1.0f - std::exp(-input_.dt * 20.0f);
        tab_scroll += (tab_target - tab_scroll) * scroll_damp;
        if (std::fabs(tab_target - tab_scroll) < 0.25f) tab_scroll = tab_target;

        RectF prev_clip = ui.clip_rect;
        ui.clip_rect = scroll_area;
        ui.rt->PushAxisAlignedClip(scroll_area.d2d(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const float cx = panel.x + pad;
        const float cw = panel.w - pad * 2.0f - 4.0f;
        float y = body_top + 4.0f - tab_scroll;
        const float y_start = y;
        bool dirty = false;
        bool discrete_click_dirty = false;

        // Helper to draw a soft SaaS card with auto-fitted height (cached per card index, exact after frame 0)
        auto runCard = [&](int card_slot, auto&& body_fn) {
            float est_h = (card_heights_[card_slot] > 20.0f) ? card_heights_[card_slot] : 160.0f;
            RectF card_r{cx, y, cw, est_h};
            ui.drawCardBox(card_r);

            float ix = cx + 14.0f;
            float iw = cw - 28.0f;
            float iy = y + 14.0f;
            body_fn(ix, iy, iw);
            float actual_h = (iy - y) + 10.0f;
            card_heights_[card_slot] = actual_h;
            y += actual_h + 12.0f;
        };

        auto beatSyncRow = [&](float ix, float& iy, float iw, const char* lbl, BeatDivision& div) {
            ui.drawText(lbl, RectF{ix, iy, iw * 0.52f, 26.0f}, fonts_.ui_small, theme::kTextSecondary);
            if (ui.button(RectF{ix + iw * 0.52f, iy, iw * 0.48f, 26.0f}, beatDivisionLabel(div),
                          div != BeatDivision::Off ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                          "Click to cycle BPM beat sync division", true)) {
                div = static_cast<BeatDivision>((static_cast<int>(div) + 1) % 8);
                dirty = true;
            }
            iy += 32.0f;
        };

        // =====================================================================
        // TAB 1: CONTROLS (Active Mode + Image & Color + Collapsible Advanced)
        // =====================================================================
        if (active_tab_ == InspectorTab::Controls) {
            // Card 0: Active Mode Controls
            runCard(0, [&](float ix, float& iy, float iw) {
                ui.cardTitle(ix, iy, iw, modeCardTitle(config_.mode), "Active mode");

                switch (config_.mode) {
                    case OperationalMode::Grid: {
                        ui.drawText("Projection safe-zone grid and center mark.",
                                    RectF{ix, iy, iw, 20.0f}, fonts_.ui_small, theme::kTextSecondary);
                        iy += 26.0f;
                        if (ui.button(RectF{ix, iy, iw, 28.0f},
                                      overlay_flags_.show_corner_pins ? "Hide Warp Pins" : "Show Warp Pins",
                                      overlay_flags_.show_corner_pins ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                                      nullptr, true)) {
                            overlay_flags_.show_corner_pins = !overlay_flags_.show_corner_pins;
                        }
                        iy += 34.0f;
                        break;
                    }
                    case OperationalMode::TraceClip: {
                        ui.drawText("Continuously traces live contours from video.",
                                    RectF{ix, iy, iw, 20.0f}, fonts_.ui_small, theme::kTextSecondary);
                        iy += 24.0f;
                        if (ui.toggleRow(ix, iy, iw, "Show Binary Mask", config_.show_mask, "Toggle mask preview [M]")) {
                            overlay_flags_.view_mode = config_.show_mask ? CanvasViewMode::Mask : CanvasViewMode::Composite;
                            dirty = true;
                        }
                        break;
                    }
                    case OperationalMode::BeamRunners: {
                        int rc = static_cast<int>(config_.runner_count);
                        uint32_t pts_per = config_.maximum_points / std::max<uint32_t>(1, config_.runner_count);
                        char rc_lbl[64];
                        std::snprintf(rc_lbl, sizeof(rc_lbl), "Beams (%u pts each)", pts_per);
                        if (ui.sliderInt(ix, iy, iw, rc_lbl, rc, 1, 32, 4)) {
                            config_.runner_count = static_cast<uint16_t>(rc); dirty = true;
                        }
                        int rdir = static_cast<int>(config_.runner_direction);
                        if (ui.segmentedRow(ix, iy, iw, "Direction", rdir, {"Free", "L-R", "T-B", "Out", "In"})) {
                            config_.runner_direction = static_cast<uint8_t>(rdir); dirty = true;
                        }
                        dirty |= ui.sliderFloat(ix, iy, iw, "Speed", config_.runner_speed, 0.0f, 5.0f, 1.0f, "%.2fx");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Comet Tail", config_.runner_tail, 0.0f, 1.0f, 0.35f, "%.2f");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Speed Spread", config_.runner_spread, 0.0f, 1.0f, 0.2f, "%.2f");
                        beatSyncRow(ix, iy, iw, "Beat Sync", config_.runner_sync);
                        break;
                    }
                    case OperationalMode::Sweep: {
                        int act = static_cast<int>(config_.sweep_action);
                        if (ui.segmentedRow(ix, iy, iw, "Action", act, {"Erase", "Reveal"})) {
                            config_.sweep_action = static_cast<SweepAction>(act); dirty = true;
                        }
                        int sty = static_cast<int>(config_.sweep_style);
                        if (ui.segmentedRow(ix, iy, iw, "Style", sty, {"Laser Bar", "Trace Edge"})) {
                            config_.sweep_style = static_cast<SweepStyle>(sty); dirty = true;
                        }
                        dirty |= ui.sliderFloat(ix, iy, iw, "Duration", config_.sweep_time_sec, 0.3f, 12.0f, 2.0f, "%.2fs");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Angle", config_.sweep_angle_deg, 0.0f, 360.0f, 0.0f, "%.0f\xC2\xB0");
                        dirty |= ui.toggleRow(ix, iy, iw, "Auto Sweep on Trigger", config_.auto_sweep);
                        dirty |= ui.sliderFloat(ix, iy, iw, "Trail Length", config_.sweep_trail_length, 0.0f, 1.0f, 0.2f, "%.2f");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Bar Glow", config_.sweep_bar_glow, 0.0f, 2.0f, 1.0f, "%.2f");
                        int spk = static_cast<int>(config_.sweep_laser_sparks);
                        if (ui.sliderInt(ix, iy, iw, "Laser Sparks", spk, 0, 128, 0)) {
                            config_.sweep_laser_sparks = static_cast<uint16_t>(spk); dirty = true;
                        }
                        int ts = static_cast<int>(config_.trail_style);
                        if (ui.segmentedRow(ix, iy, iw, "Video Trail", ts, {"None", "Glow", "Sparks", "Both"})) {
                            config_.trail_style = static_cast<VideoTrailStyle>(ts); dirty = true;
                        }
                        beatSyncRow(ix, iy, iw, "Beat Sync", config_.sweep_sync);
                        if (ui.button(RectF{ix, iy, iw, 30.0f}, "Fire Sweep", UiContext::ButtonStyle::Primary,
                                      "Trigger immediate sweep cycle [F]", false, theme::kRadiusMd)) {
                            backend_.requestFireSweep();
                        }
                        iy += 36.0f;
                        break;
                    }
                    case OperationalMode::TraceBars: {
                        int bd = static_cast<int>(config_.bars_direction);
                        if (ui.segmentedRow(ix, iy, iw, "Direction", bd, {"Left", "Right", "Top", "Bot", "Grid"})) {
                            config_.bars_direction = static_cast<BarsDirection>(bd); dirty = true;
                        }
                        dirty |= ui.sliderFloat(ix, iy, iw, "Bar Width", config_.bar_width, 0.02f, 0.8f, 0.1f, "%.2f");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Bar Gap", config_.bar_gap, 0.02f, 0.8f, 0.2f, "%.2f");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Speed", config_.bar_speed, 0.0f, 5.0f, 1.0f, "%.2fx");
                        beatSyncRow(ix, iy, iw, "Beat Sync", config_.bars_sync);
                        break;
                    }
                    case OperationalMode::Spotlight: {
                        dirty |= ui.sliderFloat(ix, iy, iw, "Spot Size", config_.spot_size, 0.05f, 0.85f, 0.25f, "%.2f");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Wander Range", config_.spot_move_range, 0.0f, 1.0f, 0.6f, "%.2f");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Move Speed", config_.spot_move_speed, 0.0f, 5.0f, 1.0f, "%.2fx");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Randomness", config_.spot_randomness, 0.0f, 1.0f, 0.5f, "%.2f");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Afterglow", config_.spot_afterglow, 0.0f, 3.0f, 0.5f, "%.2fs");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Rim Glow", config_.spot_rim_glow, 0.0f, 2.0f, 0.6f, "%.2f");
                        dirty |= ui.toggleRow(ix, iy, iw, "White Beam", config_.spot_white);
                        if (!config_.spot_white) {
                            dirty |= ui.hueStripRow(ix, iy, iw, "Spot Hue", config_.spot_color, 202);
                        }
                        beatSyncRow(ix, iy, iw, "Beat Sync", config_.spot_sync);
                        break;
                    }
                    case OperationalMode::LaserCannon: {
                        dirty |= ui.sliderFloat(ix, iy, iw, "Fire Rate", config_.cannon_shots_per_sec, 0.5f, 20.0f, 4.0f, "%.1f/s");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Fire Chaos", config_.cannon_fire_chaos, 0.0f, 1.0f, 0.0f, "%.2f");
                        int hc = static_cast<int>(config_.cannon_hit_count);
                        if (ui.sliderInt(ix, iy, iw, "Hit Count", hc, 1, 64, 16)) {
                            config_.cannon_hit_count = static_cast<uint16_t>(hc); dirty = true;
                        }
                        dirty |= ui.sliderFloat(ix, iy, iw, "Ripple Intensity", config_.cannon_ripple_intensity, 0.0f, 2.0f, 1.0f, "%.2f");
                        dirty |= ui.hueStripRow(ix, iy, iw, "Ripple Tint", config_.cannon_ripple_tint, 303);
                        beatSyncRow(ix, iy, iw, "Beat Sync", config_.cannon_sync);
                        break;
                    }
                    case OperationalMode::TraceReveal: {
                        int ord = static_cast<int>(config_.reveal_draw_order);
                        if (ui.segmentedRow(ix, iy, iw, "Draw Order", ord, {"Left", "Right", "Top", "Bot"})) {
                            config_.reveal_draw_order = static_cast<DrawOrder>(ord); dirty = true;
                        }
                        dirty |= ui.sliderFloat(ix, iy, iw, "Trace Speed", config_.reveal_pen_speed, 0.1f, 5.0f, 1.0f, "%.2fx");
                        dirty |= ui.sliderFloat(ix, iy, iw, "Pen Tail", config_.reveal_tail_length, 0.0f, 1.0f, 0.25f, "%.2f");
                        beatSyncRow(ix, iy, iw, "Beat Sync", config_.reveal_sync);
                        break;
                    }
                }
            });

            // Card 1: Image & Color
            runCard(1, [&](float ix, float& iy, float iw) {
                ui.cardTitle(ix, iy, iw, "Image & Color");
                dirty |= ui.sliderFloat(ix, iy, iw, "Master Brightness", config_.intensity, 0.0f, 1.0f, 1.0f, "%.2f",
                                        "Global laser beam intensity (double-click to reset)");
                int cm = static_cast<int>(config_.color_mode);
                if (ui.segmentedRow(ix, iy, iw, "Color Mode", cm, {"Clip", "Fixed", "White"})) {
                    config_.color_mode = static_cast<ColorMode>(cm); dirty = true;
                }
                if (config_.color_mode == ColorMode::FixedColor) {
                    dirty |= ui.hueStripRow(ix, iy, iw, "Laser Hue", config_.fixed_color, 404);
                }
                dirty |= ui.sliderFloat(ix, iy, iw, "Brightness", config_.brightness, -1.0f, 1.0f, 0.0f, "%+.2f");
                dirty |= ui.sliderFloat(ix, iy, iw, "Contrast", config_.contrast, 0.0f, 3.0f, 1.0f, "%.2fx");
                dirty |= ui.sliderFloat(ix, iy, iw, "Threshold", config_.threshold, 0.0f, 1.0f, 0.5f, "%.2f");
                int ext = static_cast<int>(config_.extract_from);
                if (ui.segmentedRow(ix, iy, iw, "Extract Mode", ext, {"Luma", "Alpha", "Edges"})) {
                    config_.extract_from = static_cast<ExtractionMode>(ext); dirty = true;
                }
            });

            // Card 2: Collapsible Disclosure — Advanced Extraction (collapsed by default)
            runCard(2, [&](float ix, float& iy, float iw) {
                char sum[32];
                std::snprintf(sum, sizeof(sum), "%u shapes", config_.max_shapes);
                ui.collapsibleHeader(ix, iy, iw, "Advanced Extraction", adv_extract_open_, sum);
                if (adv_extract_open_) {
                    iy += 6.0f;
                    dirty |= ui.toggleRow(ix, iy, iw, "Invert Mask", config_.invert_mask);
                    dirty |= ui.toggleRow(ix, iy, iw, "Color Key Filter", config_.color_key);
                    if (config_.color_key) {
                        dirty |= ui.hueStripRow(ix, iy, iw, "Key Hue", config_.key_color, 101);
                        dirty |= ui.sliderFloat(ix, iy, iw, "Key Tolerance", config_.key_tolerance_deg, 1.0f, 180.0f, 30.0f, "%.0f\xC2\xB0");
                        dirty |= ui.toggleRow(ix, iy, iw, "Include White", config_.key_white);
                    }
                    dirty |= ui.sliderFloat(ix, iy, iw, "Min Shape Size", config_.min_shape_size, 0.001f, 0.25f, 0.01f, "%.3f");
                    dirty |= ui.sliderFloat(ix, iy, iw, "Smoothing (RDP)", config_.smoothing, 0.0005f, 0.05f, 0.005f, "%.4f");
                    int ms = static_cast<int>(config_.max_shapes);
                    if (ui.sliderInt(ix, iy, iw, "Max Shapes", ms, 1, 64, 16)) {
                        config_.max_shapes = static_cast<uint16_t>(ms); dirty = true;
                    }
                }
            });
        }

        // =====================================================================
        // TAB 2: MAPPING (Calibration Target + Transform + Mapping Regions ROI)
        // =====================================================================
        else if (active_tab_ == InspectorTab::Mapping) {
            // Card 3: Calibration Target
            runCard(3, [&](float ix, float& iy, float iw) {
                ui.cardTitle(ix, iy, iw, "Calibration Target", active_calib_zone_ == 0 ? "Global" : "Per-zone");
                if (ui.button(RectF{ix, iy, 30.0f, 28.0f}, "<", UiContext::ButtonStyle::Default, nullptr, true)) {
                    active_calib_zone_ = (active_calib_zone_ <= 0) ? 16 : (active_calib_zone_ - 1);
                    backend_.setActiveCalibZone(active_calib_zone_);
                }
                std::string cz_lbl = (active_calib_zone_ == 0) ? "Global Warp" : ("Zone " + std::to_string(active_calib_zone_));
                if (ui.button(RectF{ix + 34.0f, iy, iw - 68.0f, 28.0f}, cz_lbl,
                              active_calib_zone_ > 0 ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                              "Click to return to Global Warp", true)) {
                    active_calib_zone_ = 0;
                    backend_.setActiveCalibZone(0);
                }
                if (ui.button(RectF{ix + iw - 30.0f, iy, 30.0f, 28.0f}, ">", UiContext::ButtonStyle::Default, nullptr, true)) {
                    active_calib_zone_ = (active_calib_zone_ + 1) % 17;
                    backend_.setActiveCalibZone(active_calib_zone_);
                }
                iy += 36.0f;

                if (active_calib_zone_ > 0) {
                    MappingCanvas::getActiveTransform(config_, active_calib_zone_);
                    for (auto& zc : config_.zone_calibrations) {
                        if (zc.zone_index == static_cast<uint16_t>(active_calib_zone_)) {
                            dirty |= ui.sliderFloat(ix, iy, iw, "Zone Trim Intensity", zc.intensity_scale,
                                                    0.0f, 1.0f, 1.0f, "%.2f", nullptr, 700 + active_calib_zone_);
                            break;
                        }
                    }
                }
            });

            // Card 4: Transform
            runCard(4, [&](float ix, float& iy, float iw) {
                ui.cardTitle(ix, iy, iw, "Transform");
                GeometryTransform& xf = MappingCanvas::getActiveTransform(config_, active_calib_zone_);
                dirty |= ui.sliderFloat(ix, iy, iw, "Position X", xf.pos_x, -1.0f, 1.0f, 0.0f, "%+.2f");
                dirty |= ui.sliderFloat(ix, iy, iw, "Position Y", xf.pos_y, -1.0f, 1.0f, 0.0f, "%+.2f");
                if (ui.sliderFloat(ix, iy, iw, "Scale X", xf.scale_x, 0.05f, 3.0f, 1.0f, "%.2fx")) {
                    if (xf.uniform_scale) xf.scale_y = xf.scale_x;
                    dirty = true;
                }
                if (ui.sliderFloat(ix, iy, iw, "Scale Y", xf.scale_y, 0.05f, 3.0f, 1.0f, "%.2fx")) {
                    if (xf.uniform_scale) xf.scale_x = xf.scale_y;
                    dirty = true;
                }
                dirty |= ui.sliderFloat(ix, iy, iw, "Rotation", xf.rotation_deg, -180.0f, 180.0f, 0.0f, "%+.0f\xC2\xB0");
                dirty |= ui.toggleRow(ix, iy, iw, "Uniform Scale", xf.uniform_scale);
                dirty |= ui.toggleRow(ix, iy, iw, "Aspect Lock", xf.aspect_lock);
                dirty |= ui.toggleRow(ix, iy, iw, "Flip Horizontal", xf.flip_x);
                dirty |= ui.toggleRow(ix, iy, iw, "Flip Vertical", xf.flip_y);

                float bw = (iw - 8.0f) * 0.5f;
                if (ui.button(RectF{ix, iy, bw, 28.0f}, "Reset Transform", UiContext::ButtonStyle::Default, nullptr, true)) {
                    xf.reset(); dirty = true; discrete_click_dirty = true;
                    showToast("Transform reset", theme::kAccent);
                }
                if (ui.button(RectF{ix + bw + 8.0f, iy, bw, 28.0f}, "Reset Warp", UiContext::ButtonStyle::Default,
                              "Reset 4-corner perspective pins (undoable with Ctrl+Z)", true)) {
                    resetCurrentWarp(); dirty = true;
                }
                iy += 34.0f;
            });

            // Card 5: Mapping Regions (ROI)
            runCard(5, [&](float ix, float& iy, float iw) {
                char rmeta[24];
                std::snprintf(rmeta, sizeof(rmeta), "%zu active", config_.regions.size());
                ui.cardTitle(ix, iy, iw, "Mapping Regions", rmeta);

                if (ui.button(RectF{ix, iy, iw, 28.0f}, "+ Add Region", UiContext::ButtonStyle::Default,
                              "Create draggable ROI crop/zone region on stage", true)) {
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
                iy += 34.0f;

                if (config_.regions.empty()) {
                    ui.drawText("No regions yet. Add one to crop or route.",
                                RectF{ix, iy, iw, 20.0f}, fonts_.ui_small, theme::kTextMuted);
                    iy += 22.0f;
                } else {
                    for (int i = 0; i < static_cast<int>(config_.regions.size()); ++i) {
                        auto& reg = config_.regions[i];
                        bool sel = (i == selected_region_idx_);
                        RectF row{ix, iy, iw, 30.0f};
                        ui.fillRound(row, theme::kRadiusSm, sel ? theme::kAccent : theme::kBgPanel,
                                     sel ? theme::kAccentTintA : 1.0f);
                        ui.drawRound(row, theme::kRadiusSm, sel ? theme::kAccent : theme::kBorderSubtle,
                                     1.0f, sel ? theme::kAccentBorderA : theme::kAlphaSubtle);

                        RectF lbl_r{row.x + 8.0f, row.y, row.w - 116.0f, row.h};
                        if (ui.isHovered(lbl_r) && input_.mouse_pressed) selected_region_idx_ = i;
                        ui.drawText(reg.name, lbl_r, fonts_.ui_small, sel ? theme::kTextPrimary : theme::kTextSecondary);

                        if (ui.button(RectF{row.right() - 108.0f, row.y + 4.0f, 36.0f, 22.0f},
                                      reg.enabled ? "On" : "Off",
                                      reg.enabled ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Subtle, nullptr, true)) {
                            reg.enabled = !reg.enabled; dirty = true;
                        }
                        char zbuf[16];
                        std::snprintf(zbuf, sizeof(zbuf), "Z%u", reg.target_zone == 0 ? config_.zone : reg.target_zone);
                        if (ui.button(RectF{row.right() - 68.0f, row.y + 4.0f, 38.0f, 22.0f},
                                      zbuf, UiContext::ButtonStyle::Default, "Cycle target BEYOND zone", true)) {
                            reg.target_zone = (reg.target_zone % 16) + 1; dirty = true;
                        }
                        if (ui.button(RectF{row.right() - 26.0f, row.y + 4.0f, 22.0f, 22.0f},
                                      "\xC3\x97", UiContext::ButtonStyle::Ghost, "Delete region", true)) {
                            config_.regions.erase(config_.regions.begin() + i);
                            if (selected_region_idx_ >= static_cast<int>(config_.regions.size())) {
                                selected_region_idx_ = static_cast<int>(config_.regions.size()) - 1;
                            }
                            dirty = true;
                            break;
                        }
                        iy += 35.0f;
                    }
                }
            });
        }

        // =====================================================================
        // TAB 3: OUTPUT (Routing & BEYOND + Multi-Zone + Scanner + Galvo Tuning)
        // =====================================================================
        else {
            // Card 6: Routing & BEYOND
            runCard(6, [&](float ix, float& iy, float iw) {
                ui.cardTitle(ix, iy, iw, "Routing & BEYOND");

                int om = static_cast<int>(backend_.getOutputMode());
                if (ui.segmentedRow(ix, iy, iw, "Output Mode", om, {"Preview", "BEYOND", "Sim"})) {
                    backend_.setOutputMode(static_cast<OutputMode>(om));
                }

                // Calm BEYOND status block
                RectF sb{ix, iy, iw, 44.0f};
                ui.fillRound(sb, theme::kRadiusMd, theme::kBgPanel);
                ui.drawRound(sb, theme::kRadiusMd, tele.beyond_connected ? theme::kEmerald : theme::kBorderSubtle,
                             1.0f, tele.beyond_connected ? 0.30f : theme::kAlphaSubtle);
                ui.setColor(tele.beyond_connected ? theme::kEmerald : theme::kTextMuted);
                ui.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sb.x + 12.0f, sb.y + 15.0f), 3.5f, 3.5f), ui.brush);

                std::string s1 = tele.beyond_connected
                    ? (std::string("Connected  \xC2\xB7  ") + (tele.beyond_version[0] ? tele.beyond_version : "BEYOND"))
                    : "BEYOND offline";
                char s2[72];
                std::snprintf(s2, sizeof(s2), "%u zones  \xC2\xB7  %u projectors",
                              tele.beyond_zone_count, tele.beyond_projector_count);
                ui.drawText(s1, RectF{sb.x + 22.0f, sb.y + 5.0f, sb.w - 30.0f, 18.0f}, fonts_.ui_semibold,
                            tele.beyond_connected ? theme::kTextPrimary : theme::kTextSecondary);
                ui.drawText(s2, RectF{sb.x + 22.0f, sb.y + 23.0f, sb.w - 30.0f, 16.0f}, fonts_.mono_small, theme::kTextMuted);
                iy += 52.0f;

                if (ui.button(RectF{ix, iy, iw, 28.0f}, "Reconnect BEYOND", UiContext::ButtonStyle::Default,
                              "Retry BEYONDIO.dll handshake and zone discovery", true)) {
                    triggerReconnectBeyond();
                }
                iy += 34.0f;
            });

            // Card 7: Active Target Zones (8x2 clean grid 1-16)
            runCard(7, [&](float ix, float& iy, float iw) {
                char zcnt[24];
                std::snprintf(zcnt, sizeof(zcnt), "%u selected", config_.target_zone_count);
                ui.cardTitle(ix, iy, iw, "Active Target Zones", zcnt);

                const float zw = (iw - 7.0f * 4.0f) / 8.0f;
                for (int z = 1; z <= 16; ++z) {
                    int col = (z - 1) % 8;
                    int row_i = (z - 1) / 8;
                    RectF zr{ix + col * (zw + 4.0f), iy + row_i * 30.0f, zw, 26.0f};

                    bool selected = false;
                    for (uint8_t k = 0; k < config_.target_zone_count; ++k) {
                        if (config_.target_zones[k] == static_cast<uint8_t>(z)) { selected = true; break; }
                    }

                    char ztxt[8];
                    std::snprintf(ztxt, sizeof(ztxt), "%d", z);
                    if (ui.button(zr, ztxt, selected ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                                  "Toggle zone in multi-zone output list", true, theme::kRadiusSm)) {
                        std::vector<uint8_t> zlist;
                        for (uint8_t k = 0; k < config_.target_zone_count; ++k) {
                            if (config_.target_zones[k] != static_cast<uint8_t>(z)) zlist.push_back(config_.target_zones[k]);
                        }
                        if (!selected) zlist.push_back(static_cast<uint8_t>(z));
                        if (zlist.empty()) zlist.push_back(static_cast<uint8_t>(z));
                        std::sort(zlist.begin(), zlist.end());
                        config_.setTargetZones(zlist.data(), static_cast<uint8_t>(zlist.size()));
                        backend_.queueControlCommand(ControlCommandType::ZONE_SELECT, config_.zone);
                        dirty = true;
                    }
                }
                iy += 62.0f;
            });

            // Card 8: Scanner & Safety
            runCard(8, [&](float ix, float& iy, float iw) {
                ui.cardTitle(ix, iy, iw, "Scanner & Safety");
                dirty |= ui.toggleRow(ix, iy, iw, "Static Beam Guard", config_.static_guard,
                                      "32x32 spatial hotspot detector suppresses stationary beams");
                int sr = static_cast<int>(config_.scan_rate_kpps);
                if (ui.sliderInt(ix, iy, iw, "Scan Rate", sr, 8, 40, 30, " kpps")) {
                    config_.scan_rate_kpps = static_cast<uint16_t>(sr); dirty = true;
                }
                int mp = static_cast<int>(config_.maximum_points);
                if (ui.sliderInt(ix, iy, iw, "Max Points", mp, 100, 4000, 2000, " pts")) {
                    config_.maximum_points = static_cast<uint32_t>(mp); dirty = true;
                }
                dirty |= ui.sliderFloat(ix, iy, iw, "Video Delay", config_.video_delay_ms, 0.0f, 100.0f, 0.0f, "+%.0f ms");
            });

            // Card 9: Collapsible Disclosure — Galvo Tuning (collapsed by default)
            runCard(9, [&](float ix, float& iy, float iw) {
                char gsum[32];
                std::snprintf(gsum, sizeof(gsum), "%.3f spacing", config_.point_spacing);
                ui.collapsibleHeader(ix, iy, iw, "Galvo Tuning", galvo_tuning_open_, gsum);
                if (galvo_tuning_open_) {
                    iy += 6.0f;
                    dirty |= ui.sliderFloat(ix, iy, iw, "Point Spacing", config_.point_spacing, 0.005f, 0.15f, 0.035f, "%.3f");
                    dirty |= ui.sliderFloat(ix, iy, iw, "Corner Angle", config_.corner_angle_deg, 10.0f, 150.0f, 45.0f, "%.0f\xC2\xB0");
                    int cd = static_cast<int>(config_.corner_dwell);
                    if (ui.sliderInt(ix, iy, iw, "Corner Dwell", cd, 0, 16, 4, " pts")) {
                        config_.corner_dwell = static_cast<uint16_t>(cd); dirty = true;
                    }
                    int bd = static_cast<int>(config_.blank_dwell);
                    if (ui.sliderInt(ix, iy, iw, "Blank Dwell", bd, 0, 16, 4, " pts")) {
                        config_.blank_dwell = static_cast<uint16_t>(bd); dirty = true;
                    }
                }
            });
        }

        tab_content_h = (y - y_start) + 12.0f;

        ui.rt->PopAxisAlignedClip();
        ui.clip_rect = prev_clip;

        // Apply unconsumed mouse-wheel scroll AFTER sliders had first priority
        if (scroll_area.contains(input_.mouse_x, input_.mouse_y) && std::fabs(input_.wheel_delta) > 0.01f) {
            tab_target -= input_.wheel_delta * 44.0f;
            input_.wheel_delta = 0.0f;
        }
        float max_scroll = std::max(0.0f, tab_content_h - scroll_area.h + 18.0f);
        tab_target = std::clamp(tab_target, 0.0f, max_scroll);
        tab_scroll = std::clamp(tab_scroll, 0.0f, max_scroll);

        drawScrollbar(ui, scroll_area, tab_scroll, tab_content_h);

        // Push clean 1-step Undo snapshot on discrete edits / drag-start / slider-wheel / reset
        if (dirty) {
            if (input_.discrete_edit_began || discrete_click_dirty || input_.mouse_pressed) {
                pushUndoSnapshot(cfg_before);
            }
            if (!input_.reset_toast_label.empty()) {
                showToast(input_.reset_toast_label + " reset", theme::kAccent);
            }
            pushConfigToBackend(true);
        }
    }

    // -------------------------------------------------------------------------
    // MINIMAL BOTTOM STATUS STRIP (32px collapsed / 180px expanded)
    // -------------------------------------------------------------------------
    void drawBottomStatusStrip(UiContext& ui, const RectF& area, const TelemetrySnapshot& tele) {
        ui.fillRect(area, theme::kBgPanel);
        ui.drawLine(area.x, area.y + 0.5f, area.right(), area.y + 0.5f,
                    theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);

        RectF strip{area.x, area.y, area.w, theme::kBottomBarH};
        float x = strip.x + 16.0f;
        const float y = strip.y;
        const float h = strip.h;

        // Calm segmented tabular telemetry: monochrome fps/ms/pts + semantic Scan % + monochrome CPU %
        float lat = tele.resolume_connected ? tele.transport_latency_ms : tele.processing_latency_ms;
        char part_a[96];
        std::snprintf(part_a, sizeof(part_a), "%.0f fps  \xC2\xB7  %.1f ms  \xC2\xB7  %s / %s pts  \xC2\xB7",
                      tele.processing_fps, lat,
                      formatWithCommas(tele.point_count).c_str(),
                      formatWithCommas(tele.max_points).c_str());
        ui.drawText(part_a, RectF{x, y, 258.0f, h}, fonts_.mono, theme::kTextSecondary);

        char part_scan[32];
        std::snprintf(part_scan, sizeof(part_scan), "Scan %.0f%%", tele.scanner_load_pct);
        uint32_t scan_col = (tele.scanner_load_pct > 120.0f) ? theme::kCrimson
                          : (tele.scanner_load_pct > 95.0f ? theme::kAmber : theme::kTextSecondary);
        ui.drawText(part_scan, RectF{x + 258.0f, y, 66.0f, h}, fonts_.mono, scan_col);

        char part_cpu[32];
        std::snprintf(part_cpu, sizeof(part_cpu), "\xC2\xB7  CPU %.1f%%", tele.cpu_usage_pct);
        ui.drawText(part_cpu, RectF{x + 328.0f, y, 86.0f, h}, fonts_.mono, theme::kTextSecondary);

        // Actionable BEYOND recovery chip or plain error notice
        const bool is_beyond_err = (!tele.beyond_connected) ||
            (std::strstr(tele.last_error, "BEYOND") != nullptr);
        if (tele.last_error[0] != '\0' || is_beyond_err) {
            float ex = x + 422.0f;
            float max_ew = strip.right() - 102.0f - ex;
            if (max_ew > 90.0f) {
                std::string err_lbl = is_beyond_err
                    ? "BEYOND offline  \xC2\xB7  Click to reconnect"
                    : std::string(tele.last_error);
                float chip_w = std::min(max_ew, static_cast<float>(err_lbl.size()) * 6.4f + 26.0f);
                RectF chip{ex, y + 4.0f, chip_w, h - 8.0f};
                bool hov = is_beyond_err && ui.isHovered(chip);
                if (hov) {
                    ui.fillRound(chip, 10.0f, theme::kBgHover, 0.92f);
                    ui.drawRound(chip, 10.0f, theme::kBorderStrong, 1.0f, theme::kAlphaStrong);
                }
                if (hov && input_.mouse_pressed && input_.active_id == 0) {
                    triggerReconnectBeyond();
                }
                ui.setColor(is_beyond_err ? theme::kAmber : theme::kCrimson, 0.92f);
                ui.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(chip.x + 8.0f, y + h * 0.5f), 3.0f, 3.0f), ui.brush);
                ui.drawText(err_lbl, RectF{chip.x + 17.0f, y, chip.w - 22.0f, h},
                            fonts_.ui_small, hov ? theme::kTextPrimary : theme::kTextMuted);
            }
        }

        // Right-aligned Logs pill
        RectF log_btn{strip.right() - 88.0f, strip.y + 4.0f, 74.0f, 24.0f};
        if (ui.button(log_btn, log_drawer_open_ ? "Logs \xE2\x96\xBE" : "Logs \xE2\x96\xB4",
                      log_drawer_open_ ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Ghost,
                      "Toggle diagnostics log drawer", true, theme::kRadiusSm)) {
            log_drawer_open_ = !log_drawer_open_;
        }

        // Expanded Diagnostics Log Drawer
        if (log_drawer_open_ && area.h > theme::kBottomBarH + 20.0f) {
            RectF drawer{area.x, strip.bottom(), area.w, area.h - theme::kBottomBarH};
            ui.fillRect(drawer, theme::kBgRoot);
            ui.drawLine(drawer.x, drawer.y + 0.5f, drawer.right(), drawer.y + 0.5f,
                        theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);

            ui.drawText("Diagnostics Log", RectF{drawer.x + 16.0f, drawer.y + 6.0f, 160.0f, 22.0f},
                        fonts_.ui_semibold, theme::kTextSecondary);

            if (ui.button(RectF{drawer.right() - 170.0f, drawer.y + 5.0f, 64.0f, 24.0f}, "Clear",
                          UiContext::ButtonStyle::Ghost, nullptr, true)) {
                Logger::instance().clearLogs();
            }
            if (ui.button(RectF{drawer.right() - 100.0f, drawer.y + 5.0f, 86.0f, 24.0f}, "Export Log",
                          UiContext::ButtonStyle::Subtle, nullptr, true)) {
                std::string path;
                if (showSaveFileDialog(hwnd_, L"Export Diagnostics Log",
                                       L"Log Files (*.log;*.txt)\0*.log;*.txt\0All Files (*.*)\0*.*\0",
                                       L"log", "synclaser_diagnostics.log", path)) {
                    Logger::instance().exportLogsToFile(path);
                }
            }

            auto entries = Logger::instance().getRecentLogs(6);
            float ly = drawer.y + 34.0f;
            for (const auto& e : entries) {
                uint32_t col = theme::kTextSecondary;
                if (e.level == LogLevel::Error) col = theme::kCrimsonSoft;
                else if (e.level == LogLevel::Warning) col = theme::kAmber;
                else if (e.level == LogLevel::Info) col = theme::kTextPrimary;

                std::string line = "[" + e.timestamp + "] [" + Logger::levelTag(e.level) + "] [" +
                                   e.source + "] " + e.message;
                ui.drawText(line, RectF{drawer.x + 16.0f, ly, drawer.w - 32.0f, 17.5f}, fonts_.mono_small, col);
                ly += 18.0f;
            }
        }
    }

    // -------------------------------------------------------------------------
    // DISMISSIBLE '?' KEYBOARD SHORTCUTS & GESTURES POPOVER (F1 / Esc)
    // -------------------------------------------------------------------------
    void drawShortcutsPopover(UiContext& ui, float win_w, float win_h) {
        const float mw = 348.0f;
        const float mh = 350.0f;
        float px = std::clamp(shortcuts_btn_rect_.x, 12.0f, win_w - mw - 12.0f);
        float py = shortcuts_btn_rect_.bottom() + 6.0f;
        if (py + mh > win_h - 12.0f) py = win_h - mh - 12.0f;
        shortcuts_rect_ = RectF{px, py, mw, mh};

        if (input_.mouse_pressed && !shortcuts_rect_.contains(input_.mouse_x, input_.mouse_y) &&
            !shortcuts_btn_rect_.contains(input_.mouse_x, input_.mouse_y)) {
            shortcuts_open_ = false;
            return;
        }

        RectF shadow{px - 1.0f, py - 1.0f, mw + 2.0f, mh + 2.0f};
        ui.fillRound(shadow, theme::kRadiusCard + 1.0f, 0x050608, 0.76f);
        ui.fillRound(shortcuts_rect_, theme::kRadiusCard, theme::kBgCard, 0.98f);
        ui.drawRound(shortcuts_rect_, theme::kRadiusCard, theme::kBorderStrong, 1.0f, theme::kAlphaStrong);
        ui.drawTopSpecular(shortcuts_rect_, theme::kRadiusCard);

        const float x = px + 16.0f;
        const float w = mw - 32.0f;
        float y = py + 14.0f;

        ui.drawText("Keyboard Shortcuts", RectF{x, y, w - 50.0f, 20.0f}, fonts_.ui_card, theme::kTextPrimary);
        ui.drawText("Esc to close", RectF{x + w - 76.0f, y, 76.0f, 20.0f}, fonts_.ui_right_sm, theme::kTextMuted);
        y += 26.0f;

        auto drawKeyRow = [&](const char* keycap, const char* desc) {
            float kw = std::max(46.0f, static_cast<float>(std::strlen(keycap)) * 6.8f + 14.0f);
            RectF kr{x, y + 1.0f, kw, 19.0f};
            ui.fillRound(kr, 4.0f, theme::kBgControl);
            ui.drawRound(kr, 4.0f, theme::kBorder, 1.0f, 0.12f);
            ui.drawText(keycap, kr, fonts_.ui_center_sm, theme::kTextPrimary);
            ui.drawText(desc, RectF{x + kw + 10.0f, y, w - kw - 10.0f, 21.0f}, fonts_.ui_small, theme::kTextSecondary);
            y += 23.0f;
        };

        drawKeyRow("Space", "Emergency Blackout / Resume");
        drawKeyRow("Shift+A", "Arm Laser / Standby");
        drawKeyRow("1 - 8", "Switch Laser Modes");
        drawKeyRow("Ctrl+Z / Y", "Undo / Redo Edit");
        drawKeyRow("Ctrl+S", "Save Active Preset");
        drawKeyRow("G", "Toggle Alignment Guides");
        drawKeyRow("M", "Toggle Binary Mask View");
        drawKeyRow("F", "Fire Sweep Trigger");
        drawKeyRow("F1", "Toggle Shortcuts Guide");

        y += 4.0f;
        ui.drawLine(x, y, x + w, y, theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);
        y += 8.0f;

        ui.drawText("Canvas & Slider Gestures", RectF{x, y, w, 18.0f}, fonts_.ui_semibold, theme::kTextPrimary);
        y += 22.0f;
        drawKeyRow("Drag Pins", "4-Corner Perspective Warp");
        drawKeyRow("Scroll", "Uniform Scale / Slider Fine-Tune (Shift 10x)");
        drawKeyRow("Dbl-Click", "Reset Slider to Default");
    }

    // Non-intrusive floating micro-toast (bottom-center above status strip, zero layout shift)
    void drawMicroToast(UiContext& ui, const RectF& center_rect, float dt) {
        if (!toast_active_) return;
        toast_age_sec_ += dt;
        constexpr float kFadeIn = 0.12f;
        constexpr float kHold   = 1.80f;
        constexpr float kFadeOut = 0.25f;
        constexpr float kTotal  = kFadeIn + kHold + kFadeOut;

        if (toast_age_sec_ >= kTotal) {
            toast_active_ = false;
            return;
        }

        float alpha = 1.0f;
        if (toast_age_sec_ < kFadeIn) {
            alpha = toast_age_sec_ / kFadeIn;
        } else if (toast_age_sec_ > kFadeIn + kHold) {
            alpha = 1.0f - ((toast_age_sec_ - kFadeIn - kHold) / kFadeOut);
        }
        alpha = std::clamp(alpha, 0.0f, 1.0f);

        float tw = std::clamp(static_cast<float>(toast_text_.size()) * 7.0f + 42.0f, 120.0f, 280.0f);
        float th = 30.0f;
        float tx = center_rect.x + (center_rect.w - tw) * 0.5f;
        float ty = center_rect.bottom() - th - 14.0f + (1.0f - alpha) * 6.0f;

        RectF r{tx, ty, tw, th};
        ui.fillRound(r, theme::kRadiusPill, 0x1A1D26, 0.96f * alpha);
        ui.drawRound(r, theme::kRadiusPill, theme::kBorderStrong, 1.0f, theme::kAlphaStrong * alpha);
        ui.drawTopSpecular(r, theme::kRadiusPill);

        ui.setColor(toast_dot_col_, alpha);
        ui.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.x + 15.0f, r.y + r.h * 0.5f), 3.2f, 3.2f), ui.brush);
        ui.drawText(toast_text_, RectF{r.x + 25.0f, r.y, r.w - 34.0f, r.h}, fonts_.ui_semibold, theme::kTextPrimary, alpha);
    }

    void drawScrollbar(UiContext& ui, const RectF& panel, float scroll, float content_h) {
        if (content_h <= panel.h) return;
        float track_h = panel.h - 14.0f;
        float thumb_h = std::max(28.0f, track_h * (panel.h / content_h));
        float max_s = std::max(1.0f, content_h - panel.h + 18.0f);
        float frac = std::clamp(scroll / max_s, 0.0f, 1.0f);
        float ty = panel.y + 7.0f + frac * (track_h - thumb_h);
        RectF thumb{panel.right() - 6.0f, ty, 4.0f, thumb_h};
        bool hov = RectF{panel.right() - 12.0f, panel.y, 12.0f, panel.h}.contains(input_.mouse_x, input_.mouse_y);
        ui.fillRound(thumb, 2.0f, theme::kTextMuted, hov ? 0.65f : 0.35f);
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

    InspectorTab active_tab_ = InspectorTab::Controls;
    bool adv_extract_open_ = false;
    bool galvo_tuning_open_ = false;
    std::array<float, 3> tab_scroll_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> tab_scroll_target_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> tab_content_h_{600.0f, 600.0f, 600.0f};
    std::array<float, 10> card_heights_{};

    std::vector<LaserBridgeConfig> undo_stack_;
    std::vector<LaserBridgeConfig> redo_stack_;

    int active_calib_zone_ = 0;
    int selected_region_idx_ = -1;
    uint32_t next_region_id_ = 1;

    bool preset_menu_open_ = false;
    RectF preset_btn_rect_{};
    RectF preset_menu_rect_{};

    bool shortcuts_open_ = false;
    RectF shortcuts_btn_rect_{};
    RectF shortcuts_rect_{};

    bool log_drawer_open_ = false;

    // Frame timing & GPU micro-interaction state
    LARGE_INTEGER qpc_freq_{};
    LARGE_INTEGER qpc_prev_{};
    float tab_pill_x_ = 0.0f;

    // Micro-toast overlay state
    bool toast_active_ = false;
    float toast_age_sec_ = 0.0f;
    uint32_t toast_dot_col_ = theme::kAccent;
    std::string toast_text_;
};

} // namespace laserbridge::studio
