#include "bar.h"
#include "index.h"
#include "tray.h"
#include <commctrl.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include <stdio.h>

#define ID_EDIT   100
#define ID_TIMER  1
#define ID_POLL   2
#define ID_HOTKEY 1

#define OPEN_FILE   0
#define OPEN_FOLDER 1
#define OPEN_COPY   2

#define PATH_CAP 32768

#define BAR_W    640
#define BAR_H    56
#define ROW_H    46
#define LIST_PAD 6
#define MAX_ROWS 8

#define CLR_BG     RGB(43, 42, 39)
#define CLR_BORDER RGB(78, 76, 71)
#define CLR_SEL    RGB(62, 60, 56)
#define CLR_TEXT   RGB(236, 234, 229)
#define CLR_DIM    RGB(150, 147, 140)

#define DWMA_DARK    20
#define DWMA_CORNER  33
#define DWMA_BORDER  34
#define CORNER_ROUND 2

#define GLYPH_SEARCH  L"\xE721"
#define GLYPH_CHEVRON L"\xE76C"

static HWND   g_hwnd, g_edit;
static HFONT  g_font_edit, g_font_name, g_font_path, g_font_icon;
static HBRUSH g_bg_brush;
static UINT   g_dpi = 96;
static UINT   g_taskbar_msg;
static BOOL   g_ready;
static uint32_t g_scope = INDEX_NONE;
static int    g_edit_y, g_edit_h, g_chip_w;

static uint32_t g_result_count, g_sel, g_top, g_vis;
static POINT    g_last_mouse;

static wchar_t g_path[PATH_CAP];
static wchar_t g_args[PATH_CAP + 16];

static int s(int v) { return MulDiv(v, g_dpi, 96); }

static int bar_height(uint32_t rows)
{
    return rows ? s(BAR_H) + 1 + s(LIST_PAD) * 2 + (int)rows * s(ROW_H) : s(BAR_H);
}

static int list_top(void)
{
    return s(BAR_H) + 1 + s(LIST_PAD);
}

static void resize_bar(void)
{
    SetWindowPos(g_hwnd, NULL, 0, 0, s(BAR_W), bar_height(g_vis), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void run_search(void)
{
    wchar_t q[512];
    GetWindowTextW(g_edit, q, 512);

    g_result_count = g_ready ? index_search(q, g_scope) : 0;
    g_sel = 0;
    g_top = 0;
    g_vis = g_result_count < MAX_ROWS ? g_result_count : MAX_ROWS;
    resize_bar();
}

static void move_sel(int64_t d)
{
    if (!g_result_count)
        return;
    int64_t v = (int64_t)g_sel + d;
    if (v < 0)
        v = 0;
    if (v >= (int64_t)g_result_count)
        v = g_result_count - 1;
    g_sel = (uint32_t)v;
    if (g_sel < g_top)
        g_top = g_sel;
    if (g_sel >= g_top + g_vis)
        g_top = g_sel - g_vis + 1;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void scroll_rows(int d)
{
    if (g_result_count <= g_vis)
        return;
    int64_t v = (int64_t)g_top + d;
    int64_t max = g_result_count - g_vis;
    g_top = (uint32_t)(v < 0 ? 0 : v > max ? max : v);
    if (g_sel < g_top)
        g_sel = g_top;
    if (g_sel >= g_top + g_vis)
        g_sel = g_top + g_vis - 1;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static int edit_base_x(void)
{
    return g_font_icon ? s(50) : s(20);
}

static void layout_edit(void)
{
    int x = edit_base_x();
    g_chip_w = 0;
    if (g_scope != INDEX_NONE) {
        uint16_t len;
        const wchar_t *name = index_name(g_scope, &len);
        HDC dc = GetDC(g_hwnd);
        HGDIOBJ old = SelectObject(dc, g_font_name);
        SIZE sz;
        GetTextExtentPoint32W(dc, name, len, &sz);
        SelectObject(dc, old);
        ReleaseDC(g_hwnd, dc);
        g_chip_w = sz.cx + s(20);
        if (g_chip_w > s(220))
            g_chip_w = s(220);
        x += g_chip_w + s(8);
    }
    MoveWindow(g_edit, x, g_edit_y, s(BAR_W) - x - s(18), g_edit_h, TRUE);
}

static void set_scope(uint32_t scope)
{
    g_scope = scope;
    SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)(scope == INDEX_NONE ? L"Search files" : L"Filter"));
    SetWindowTextW(g_edit, L"");
    KillTimer(g_hwnd, ID_TIMER);
    layout_edit();
    run_search();
}

static void update_tip(void)
{
    wchar_t tip[64];
    swprintf(tip, 64, L"mftsearch - %u files", index_count());
    tray_set_tip(tip);
}

void bar_show(void)
{
    POINT pt;
    GetCursorPos(&pt);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork;
    int x = wa.left + (wa.right - wa.left - s(BAR_W)) / 2;
    int y = wa.top + (wa.bottom - wa.top) / 4;

    run_search();
    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, s(BAR_W), bar_height(g_vis), SWP_SHOWWINDOW);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
}

static void bar_hide(void)
{
    ShowWindow(g_hwnd, SW_HIDE);
    if (g_scope != INDEX_NONE)
        set_scope(INDEX_NONE);
}

static void copy_text(const wchar_t *text)
{
    size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!h)
        return;
    memcpy(GlobalLock(h), text, bytes);
    GlobalUnlock(h);
    if (OpenClipboard(g_hwnd)) {
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, h))
            GlobalFree(h);
        CloseClipboard();
    } else {
        GlobalFree(h);
    }
}

static void open_sel(int how)
{
    if (g_sel >= g_result_count)
        return;

    uint32_t idx = index_result(g_sel);
    BOOL dir = index_is_dir(idx);
    if (how == OPEN_FILE && dir) {
        set_scope(idx);
        return;
    }

    index_path(idx, TRUE, g_path, PATH_CAP);

    if (how == OPEN_COPY) {
        copy_text(g_path);
    } else {
        // going through explorer so things open unelevated
        BOOL select = how == OPEN_FOLDER && !dir;
        swprintf(g_args, PATH_CAP + 16, select ? L"/select,\"%ls\"" : L"\"%ls\"", g_path);
        ShellExecuteW(NULL, NULL, L"explorer.exe", g_args, NULL, SW_SHOWNORMAL);
    }
    bar_hide();
}

static void delete_word(HWND h)
{
    DWORD a, b;
    SendMessageW(h, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
    if (a == b) {
        wchar_t t[512];
        GetWindowTextW(h, t, 512);
        DWORD i = a;
        while (i > 0 && t[i - 1] == L' ')
            i--;
        while (i > 0 && t[i - 1] != L' ')
            i--;
        SendMessageW(h, EM_SETSEL, i, a);
    }
    SendMessageW(h, EM_REPLACESEL, TRUE, (LPARAM)L"");
}

static LRESULT CALLBACK edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id;
    (void)ref;
    BOOL ctrl = GetKeyState(VK_CONTROL) < 0;
    BOOL shift = GetKeyState(VK_SHIFT) < 0;

    if (msg == WM_KEYDOWN) {
        switch (wp) {
        case VK_DOWN:   move_sel(1); return 0;
        case VK_UP:     move_sel(-1); return 0;
        case VK_NEXT:   move_sel(MAX_ROWS); return 0;
        case VK_PRIOR:  move_sel(-MAX_ROWS); return 0;
        case VK_ESCAPE:
            if (g_scope != INDEX_NONE)
                set_scope(INDEX_NONE);
            else
                bar_hide();
            return 0;
        case VK_BACK:
            if (g_scope != INDEX_NONE && GetWindowTextLengthW(h) == 0) {
                set_scope(index_parent(g_scope));
                return 0;
            }
            break;
        case VK_RETURN: open_sel(ctrl ? OPEN_FOLDER : OPEN_FILE); return 0;
        case 'C':
            if (ctrl && shift) {
                open_sel(OPEN_COPY);
                return 0;
            }
            break;
        }
    }
    if (msg == WM_CHAR) {
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == 0x0A)
            return 0;
        if (wp == 1) {
            SendMessageW(h, EM_SETSEL, 0, -1);
            return 0;
        }
        if (wp == 0x7F) {
            delete_word(h);
            return 0;
        }
    }
    if (msg == WM_MOUSEWHEEL)
        return SendMessageW(g_hwnd, msg, wp, lp);
    return DefSubclassProc(h, msg, wp, lp);
}

static HFONT make_font(int px, const wchar_t *face)
{
    return CreateFontW(-s(px), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

static HFONT make_icon_font(HDC dc, int px)
{
    // win11 has fluent icons, win10 only mdl2, same codepoints
    static const wchar_t *faces[] = { L"Segoe Fluent Icons", L"Segoe MDL2 Assets" };
    for (int i = 0; i < 2; i++) {
        HFONT f = make_font(px, faces[i]);
        HGDIOBJ old = SelectObject(dc, f);
        wchar_t got[LF_FACESIZE];
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, old);
        if (wcscmp(got, faces[i]) == 0)
            return f;
        DeleteObject(f);
    }
    return NULL;
}

static void on_create(HWND hwnd)
{
    g_hwnd = hwnd;
    g_bg_brush = CreateSolidBrush(CLR_BG);
    g_font_edit = make_font(17, L"Segoe UI");
    g_font_name = make_font(14, L"Segoe UI");
    g_font_path = make_font(12, L"Segoe UI");

    BOOL dark = TRUE;
    DWORD corner = CORNER_ROUND;
    COLORREF border = CLR_BORDER;
    DwmSetWindowAttribute(hwnd, DWMA_DARK, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, DWMA_CORNER, &corner, sizeof(corner));
    DwmSetWindowAttribute(hwnd, DWMA_BORDER, &border, sizeof(border));

    HDC dc = GetDC(hwnd);
    g_font_icon = make_icon_font(dc, 16);
    HGDIOBJ old = SelectObject(dc, g_font_edit);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);

    g_edit_h = tm.tmHeight + s(2);
    g_edit_y = (s(BAR_H) - g_edit_h) / 2;
    int ex = edit_base_x();
    g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                             ex, g_edit_y, s(BAR_W) - ex - s(18), g_edit_h,
                             hwnd, (HMENU)(INT_PTR)ID_EDIT, GetModuleHandleW(NULL), NULL);
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_font_edit, TRUE);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search files");
    SetWindowSubclass(g_edit, edit_proc, 1, 0);

    g_taskbar_msg = RegisterWindowMessageW(L"TaskbarCreated");
    ChangeWindowMessageFilterEx(hwnd, g_taskbar_msg, MSGFLT_ALLOW, NULL);
    tray_init(hwnd);

    if (!RegisterHotKey(hwnd, ID_HOTKEY, MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, VK_SPACE))
        MessageBoxW(hwnd, L"Alt+Shift+Space is already used by another app.\nYou can still open the search from the tray icon.",
                    L"mftsearch", MB_ICONWARNING);
}

static void draw_row(HDC dc, uint32_t ri, int y, int w)
{
    uint32_t idx = index_result(ri);
    int rh = s(ROW_H);

    if (ri == g_sel) {
        HBRUSH b = CreateSolidBrush(CLR_SEL);
        HGDIOBJ ob = SelectObject(dc, b);
        HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, s(6), y, w - s(6) + 1, y + rh + 1, s(10), s(10));
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(b);
    }

    index_path(idx, TRUE, g_path, PATH_CAP);
    SHFILEINFOW sfi = { 0 };
    HIMAGELIST il = (HIMAGELIST)SHGetFileInfoW(g_path, 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
    if (il) {
        int ic = GetSystemMetrics(SM_CXSMICON);
        ImageList_Draw(il, sfi.iIcon, dc, s(20), y + (rh - ic) / 2, ILD_TRANSPARENT);
    }

    int right = w - s(18);
    if (index_is_dir(idx) && g_font_icon) {
        RECT cr = { w - s(42), y, w - s(18), y + rh };
        SelectObject(dc, g_font_icon);
        SetTextColor(dc, CLR_DIM);
        DrawTextW(dc, GLYPH_CHEVRON, 1, &cr, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        right = w - s(46);
    }

    uint16_t len;
    const wchar_t *name = index_name(idx, &len);
    RECT r = { s(50), y + s(5), right, y + s(25) };
    SelectObject(dc, g_font_name);
    SetTextColor(dc, CLR_TEXT);
    DrawTextW(dc, name, len, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

    index_path(idx, FALSE, g_path, PATH_CAP);
    r.top = y + s(24);
    r.bottom = y + s(41);
    SelectObject(dc, g_font_path);
    SetTextColor(dc, CLR_DIM);
    DrawTextW(dc, g_path, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS | DT_NOPREFIX);
}

static void on_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    HDC dc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
    HGDIOBJ old_bmp = SelectObject(dc, bmp);
    HGDIOBJ old_font = SelectObject(dc, g_font_name);
    SetBkMode(dc, TRANSPARENT);

    FillRect(dc, &rc, g_bg_brush);

    if (g_font_icon) {
        RECT ir = { s(16), 0, s(40), s(BAR_H) };
        SelectObject(dc, g_font_icon);
        SetTextColor(dc, CLR_DIM);
        DrawTextW(dc, GLYPH_SEARCH, 1, &ir, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    }

    if (g_scope != INDEX_NONE) {
        int cx = edit_base_x(), ch = s(28), cy = (s(BAR_H) - ch) / 2;
        HBRUSH b = CreateSolidBrush(CLR_SEL);
        HGDIOBJ ob = SelectObject(dc, b);
        HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, cx, cy, cx + g_chip_w + 1, cy + ch + 1, s(8), s(8));
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(b);

        uint16_t len;
        const wchar_t *name = index_name(g_scope, &len);
        RECT tr = { cx + s(10), cy, cx + g_chip_w - s(10), cy + ch };
        SelectObject(dc, g_font_name);
        SetTextColor(dc, CLR_TEXT);
        DrawTextW(dc, name, len, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    if (g_vis) {
        RECT line = { 0, s(BAR_H), rc.right, s(BAR_H) + 1 };
        HBRUSH lb = CreateSolidBrush(CLR_BORDER);
        FillRect(dc, &line, lb);
        DeleteObject(lb);

        for (uint32_t i = 0; i < g_vis && g_top + i < g_result_count; i++)
            draw_row(dc, g_top + i, list_top() + (int)i * s(ROW_H), rc.right);
    }

    BitBlt(hdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_font);
    SelectObject(dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

static int row_at(int y)
{
    int top = list_top();
    if (y < top)
        return -1;
    uint32_t r = (uint32_t)((y - top) / s(ROW_H));
    return r < g_vis && g_top + r < g_result_count ? (int)r : -1;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_taskbar_msg && g_taskbar_msg) {
        tray_readd();
        return 0;
    }

    switch (msg) {
    case WM_CREATE:
        on_create(hwnd);
        return 0;
    case WM_PAINT:
        on_paint(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, CLR_TEXT);
        SetBkColor((HDC)wp, CLR_BG);
        return (LRESULT)g_bg_brush;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_EDIT && HIWORD(wp) == EN_CHANGE)
            SetTimer(hwnd, ID_TIMER, 30, NULL);
        return 0;
    case WM_TIMER:
        if (wp == ID_TIMER) {
            KillTimer(hwnd, ID_TIMER);
            run_search();
        } else if (wp == ID_POLL && index_poll()) {
            update_tip();
            // only refresh visible results when the user isn't navigating them
            if (IsWindowVisible(hwnd) && g_sel == 0 && g_top == 0)
                run_search();
        }
        return 0;
    case WM_HOTKEY:
        if (IsWindowVisible(hwnd) && GetForegroundWindow() == hwnd)
            bar_hide();
        else
            bar_show();
        return 0;
    case WM_APP_SHOW:
        bar_show();
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE)
            bar_hide();
        return 0;
    case WM_MOUSEMOVE: {
        POINT pt;
        GetCursorPos(&pt);
        if (pt.x == g_last_mouse.x && pt.y == g_last_mouse.y)
            return 0;
        g_last_mouse = pt;
        int r = row_at((short)HIWORD(lp));
        if (r >= 0 && g_top + (uint32_t)r != g_sel) {
            g_sel = g_top + (uint32_t)r;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        int r = row_at((short)HIWORD(lp));
        if (r >= 0) {
            g_sel = g_top + (uint32_t)r;
            open_sel(OPEN_FILE);
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        scroll_rows(-GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * 3);
        return 0;
    case WM_APP_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP)
            bar_show();
        else if (LOWORD(lp) == WM_RBUTTONUP)
            tray_menu();
        return 0;
    case WM_APP_DONE: {
        g_ready = TRUE;
        update_tip();
        run_search();
        SetTimer(hwnd, ID_POLL, 1000, NULL);
        return 0;
    }
    case WM_DESTROY:
        UnregisterHotKey(hwnd, ID_HOTKEY);
        tray_remove();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND bar_create(HINSTANCE inst)
{
    g_dpi = GetDpiForSystem();

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"mftsearch";
    RegisterClassExW(&wc);

    return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"mftsearch", L"mftsearch", WS_POPUP | WS_CLIPCHILDREN,
                           0, 0, s(BAR_W), s(BAR_H), NULL, NULL, inst, NULL);
}
