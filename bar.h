#pragma once
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>

#define WM_APP_DONE (WM_APP + 1)
#define WM_APP_SHOW (WM_APP + 3)

HWND bar_create(HINSTANCE inst);
void bar_show(void);
