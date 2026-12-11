#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <wchar.h>
#include "index.h"
#include "bar.h"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static DWORD WINAPI index_thread(LPVOID arg)
{
    index_build();
    PostMessageW((HWND)arg, WM_APP_DONE, 0, 0);
    return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev;
    (void)show;

    HANDLE mutex = CreateMutexW(NULL, FALSE, L"mftsearch_single_instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"mftsearch", NULL);
        if (other) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(other, WM_APP_SHOW, 0, 0);
        }
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    HWND hwnd = bar_create(inst);
    if (!hwnd)
        return 1;

    HANDLE th = CreateThread(NULL, 0, index_thread, hwnd, 0, NULL);
    if (th)
        CloseHandle(th);

    if (!wcsstr(cmd, L"--tray"))
        bar_show();

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    CloseHandle(mutex);
    return 0;
}
