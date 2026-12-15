#include "studio_app.hpp"

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    laserbridge::studio::StudioApp app;
    if (!app.init(hInstance, nCmdShow)) {
        MessageBoxW(nullptr, L"Failed to initialize Direct2D / Win32 Studio UI.", L"LaserBridge Studio", MB_ICONERROR | MB_OK);
        return 1;
    }
    int code = app.runMessageLoop();
    app.shutdown();
    return code;
}
