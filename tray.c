#include "tray.h"
#include "bar.h"
#include <shellapi.h>
#include <commctrl.h>
#include <wchar.h>
#include <stdio.h>

#define CMD_SHOW      300
#define CMD_AUTOSTART 301
#define CMD_EXIT      302

static HWND g_hwnd;
static HICON g_icon;
static wchar_t g_tip[128] = L"mftsearch - indexing";

static void tray_set(DWORD msg)
{
    NOTIFYICONDATAW nid = { sizeof(nid) };
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = g_icon;
    lstrcpynW(nid.szTip, g_tip, ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(msg, &nid);
}

void tray_init(HWND hwnd)
{
    g_hwnd = hwnd;
    if (FAILED(LoadIconMetric(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), LIM_SMALL, &g_icon)))
        g_icon = LoadIconW(NULL, IDI_APPLICATION);
    ChangeWindowMessageFilterEx(hwnd, WM_APP_TRAY, MSGFLT_ALLOW, NULL);
    tray_set(NIM_ADD);
}

void tray_readd(void)
{
    tray_set(NIM_ADD);
}

void tray_set_tip(const wchar_t *tip)
{
    lstrcpynW(g_tip, tip, ARRAYSIZE(g_tip));
    tray_set(NIM_MODIFY);
}

void tray_remove(void)
{
    NOTIFYICONDATAW nid = { sizeof(nid) };
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

static DWORD run_hidden(const wchar_t *cmdline)
{
    wchar_t buf[2048];
    lstrcpynW(buf, cmdline, 2048);
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, buf, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return (DWORD)-1;
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

static BOOL autostart_enabled(void)
{
    return run_hidden(L"schtasks /query /tn mftsearch") == 0;
}

static void autostart_set(BOOL on)
{
    if (!on) {
        run_hidden(L"schtasks /delete /tn mftsearch /f");
        return;
    }

    wchar_t exe[MAX_PATH], user[256], dom[256], xml_path[MAX_PATH], cmd[1024];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    GetEnvironmentVariableW(L"USERNAME", user, 256);
    GetEnvironmentVariableW(L"USERDOMAIN", dom, 256);
    GetTempPathW(MAX_PATH, xml_path);
    lstrcatW(xml_path, L"mftsearch_task.xml");

    static wchar_t xml[4096];
    int n = swprintf(xml, 4096,
        L"\xFEFF<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>%ls\\%ls</UserId></LogonTrigger></Triggers>\r\n"
        L"<Principals><Principal id=\"Author\"><UserId>%ls\\%ls</UserId><LogonType>InteractiveToken</LogonType>"
        L"<RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
        L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
        L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
        L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
        L"<ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>4</Priority></Settings>\r\n"
        L"<Actions Context=\"Author\"><Exec><Command>%ls</Command><Arguments>--tray</Arguments></Exec></Actions>\r\n"
        L"</Task>\r\n",
        dom, user, dom, user, exe);
    if (n <= 0)
        return;

    HANDLE f = CreateFileW(xml_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD written;
    WriteFile(f, xml, (DWORD)n * sizeof(wchar_t), &written, NULL);
    CloseHandle(f);

    swprintf(cmd, 1024, L"schtasks /create /tn mftsearch /xml \"%ls\" /f", xml_path);
    if (run_hidden(cmd) != 0)
        MessageBoxW(g_hwnd, L"couldn't create the startup task", L"mftsearch", MB_ICONERROR);
    DeleteFileW(xml_path);
}

void tray_menu(void)
{
    POINT pt;
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, CMD_SHOW, L"Search\tAlt+Shift+Space");
    AppendMenuW(menu, MF_STRING | (autostart_enabled() ? MF_CHECKED : 0), CMD_AUTOSTART, L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, CMD_EXIT, L"Exit");

    SetForegroundWindow(g_hwnd);
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, NULL);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == CMD_SHOW)
        bar_show();
    else if (cmd == CMD_AUTOSTART)
        autostart_set(!autostart_enabled());
    else if (cmd == CMD_EXIT)
        DestroyWindow(g_hwnd);
}
