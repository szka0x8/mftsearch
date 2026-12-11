#include "menu.h"

#define MENU_PAD   4
#define MENU_ROW   28
#define MENU_SEP   9
#define MENU_MIN_W 180

#define GLYPH_CHECK L"\xE73E"

static const MenuItem *g_items;
static int   g_item_count;
static int   g_sel = -1;
static int   g_result;
static BOOL  g_open;
static BOOL  g_tracking;
static UINT  g_dpi = 96;
static HFONT g_font_text, g_font_hint, g_font_icon;

static int s(int v) { return MulDiv(v, g_dpi, 96); }

static int item_height(int i)
{
    return g_items[i].cmd ? s(MENU_ROW) : s(MENU_SEP);
}

static int item_top(int i)
{
    int y = s(MENU_PAD);
    for (int k = 0; k < i; k++)
        y += item_height(k);
    return y;
}

static int hit(int y)
{
    int top = s(MENU_PAD);
    for (int i = 0; i < g_item_count; i++) {
        int h = item_height(i);
        if (y >= top && y < top + h)
            return g_items[i].cmd ? i : -1;
        top += h;
    }
    return -1;
}

static void close_menu(HWND hwnd, int result)
{
    if (!g_open)
        return;
    g_result = result;
    g_open = FALSE;
    ShowWindow(hwnd, SW_HIDE);
    PostMessageW(hwnd, WM_NULL, 0, 0);
}

static void move_sel(HWND hwnd, int d)
{
    int i = g_sel;
    for (int n = 0; n < g_item_count; n++) {
        i = i < 0 ? (d > 0 ? 0 : g_item_count - 1) : (i + d + g_item_count) % g_item_count;
        if (g_items[i].cmd)
            break;
    }
    g_sel = i;
    InvalidateRect(hwnd, NULL, FALSE);
}

static void paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    Canvas cv;
    if (!canvas_begin(&cv, hdc, rc.right, rc.bottom, CLR_BG)) {
        EndPaint(hwnd, &ps);
        return;
    }
    HDC dc = cv.dc;

    for (int i = 0; i < g_item_count; i++) {
        const MenuItem *it = &g_items[i];
        int y = item_top(i), h = item_height(i);

        if (!it->cmd) {
            RECT line = { s(10), y + h / 2, rc.right - s(10), y + h / 2 + 1 };
            HBRUSH b = CreateSolidBrush(CLR_BORDER);
            FillRect(dc, &line, b);
            DeleteObject(b);
            continue;
        }

        if (i == g_sel)
            canvas_round_rect(&cv, (float)s(4), (float)y, (float)(rc.right - s(4)), (float)(y + h), (float)s(4), CLR_SEL);

        if (it->checked && g_font_icon) {
            RECT cr = { s(10), y, s(28), y + h };
            SelectObject(dc, g_font_icon);
            SetTextColor(dc, CLR_TEXT);
            DrawTextW(dc, GLYPH_CHECK, 1, &cr, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        }

        RECT tr = { s(34), y, rc.right - s(12), y + h };
        SelectObject(dc, g_font_text);
        SetTextColor(dc, CLR_TEXT);
        DrawTextW(dc, it->text, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

        if (it->hint) {
            SelectObject(dc, g_font_hint);
            SetTextColor(dc, CLR_DIM);
            DrawTextW(dc, it->hint, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
        }
    }

    canvas_end(&cv, hdc);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK menu_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT:
        paint(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_tracking = TRUE;
        }
        int i = hit((short)HIWORD(lp));
        if (i != g_sel) {
            g_sel = i;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = FALSE;
        g_sel = -1;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP: {
        int i = hit((short)HIWORD(lp));
        if (i >= 0)
            close_menu(hwnd, g_items[i].cmd);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_DOWN)
            move_sel(hwnd, 1);
        else if (wp == VK_UP)
            move_sel(hwnd, -1);
        else if (wp == VK_RETURN && g_sel >= 0)
            close_menu(hwnd, g_items[g_sel].cmd);
        else if (wp == VK_ESCAPE)
            close_menu(hwnd, 0);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE)
            close_menu(hwnd, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int text_width(HDC dc, HFONT font, const wchar_t *text)
{
    if (!text)
        return 0;
    HGDIOBJ old = SelectObject(dc, font);
    SIZE sz;
    GetTextExtentPoint32W(dc, text, lstrlenW(text), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

int menu_run(POINT pt, const MenuItem *items, int count)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    static BOOL registered;
    if (!registered) {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = menu_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"mftsearch_menu";
        RegisterClassExW(&wc);
        registered = TRUE;
    }

    g_dpi = GetDpiForSystem();
    if (!g_font_text) {
        g_font_text = ui_font(s(13));
        g_font_hint = ui_font(s(12));
        g_font_icon = ui_icon_font(s(12));
    }

    g_items = items;
    g_item_count = count;
    g_sel = -1;
    g_result = 0;
    g_tracking = FALSE;

    HDC dc = GetDC(NULL);
    int w = 0;
    for (int i = 0; i < count; i++) {
        int iw = s(34) + text_width(dc, g_font_text, items[i].text) + s(12);
        if (items[i].hint)
            iw += s(24) + text_width(dc, g_font_hint, items[i].hint);
        if (iw > w)
            w = iw;
    }
    ReleaseDC(NULL, dc);
    if (w < s(MENU_MIN_W))
        w = s(MENU_MIN_W);
    int h = item_top(count) + s(MENU_PAD);

    SIZE size = { w, h };
    RECT pos;
    if (!CalculatePopupWindowPosition(&pt, &size, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_WORKAREA, NULL, &pos))
        SetRect(&pos, pt.x - w, pt.y - h, pt.x, pt.y);

    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"mftsearch_menu", L"", WS_POPUP,
                                pos.left, pos.top, w, h, NULL, NULL, inst, NULL);
    if (!hwnd)
        return 0;
    ui_style_window(hwnd, CORNER_ROUND_SMALL);

    g_open = TRUE;
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);

    MSG msg;
    while (g_open) {
        BOOL r = GetMessageW(&msg, NULL, 0, 0);
        if (r <= 0) {
            PostQuitMessage((int)msg.wParam);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyWindow(hwnd);
    return g_result;
}
