#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// Embeddable custom-drawn panel for toolboxes / launchers.
// parent != NULL: creates a WS_CHILD panel inside parent at (x,y,width,height).
// parent == NULL: creates a borderless top-level panel window.
// Recommended size: 660 x 760 (the layout scales to the supplied client area).
// The panel talks to a running unlockfps_stealth.exe through the named pipe:
//   \\.\pipe\unlockfps_stealth_ctl
__declspec(dllimport) HWND UfPanelCreate(HWND parent, int x, int y, int width, int height);
__declspec(dllimport) void UfPanelDestroy(HWND hwnd);
__declspec(dllimport) void UfPanelRefresh(HWND hwnd);

#ifdef __cplusplus
}
#endif

/*
Example (C++/Win32 toolbox):
    HMODULE mod = LoadLibraryW(L"unlockfps_panel.dll");
    auto create = (decltype(&UfPanelCreate))GetProcAddress(mod, "UfPanelCreate");
    HWND panel = create(hParent, 0, 0, 660, 760);

Example (C# P/Invoke):
    [DllImport("unlockfps_panel.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr UfPanelCreate(IntPtr parent, int x, int y, int w, int h);
    IntPtr panel = UfPanelCreate(hostHandle, 0, 0, 660, 760);

Pipe protocol (UTF-8, request -> response):
    GET                                      -> FPS target=.. applied=.. heartbeat=.. state=..
    SET <fps>                                -> OK <fps>
    STATUS                                   -> STATUS target=.. applied=.. ... mode=..
    SETALL <fps> <fov_on> <fov> <fov_rec> <burst> <clamp> <bg> <render_on> <render> <guard>
                                             -> OK
The dialogue is plain ASCII; any toolbox can drive the core without loading this DLL.
*/
