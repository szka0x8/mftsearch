#pragma once
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>

#define WM_APP_TRAY (WM_APP + 2)

void tray_init(HWND hwnd);
void tray_readd(void);
void tray_set_tip(const wchar_t *tip);
void tray_remove(void);
void tray_menu(void);
