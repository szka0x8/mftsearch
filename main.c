#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <winioctl.h>
#include <commctrl.h>
#include <shellapi.h>
#include <objbase.h>
#include <uxtheme.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <stdio.h>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#define WM_APP_STATUS (WM_APP + 1)
#define WM_APP_DONE   (WM_APP + 2)
#define ID_EDIT    100
#define ID_LIST    101
#define ID_STATUS  102
#define ID_TIMER   1
#define CMD_OPEN   200
#define CMD_FOLDER 201
#define CMD_COPY   202
#define NO_IDX     UINT32_MAX
#define PATH_CAP   32768

typedef struct {
    uint64_t frn;
    uint64_t parent_frn;
    uint32_t name_off;
    uint32_t parent;
    uint16_t name_len;
    uint8_t  drive;
    uint8_t  is_dir;
} Entry;

static Entry    *g_entries;
static uint32_t  g_count, g_cap;
static wchar_t  *g_names, *g_lower;
static size_t    g_names_len, g_names_cap;
static uint32_t *g_table;
static uint32_t  g_table_mask;
static uint32_t *g_results;
static uint32_t  g_result_count;
static DWORD     g_index_ms;
static BOOL      g_ready;

static HWND  g_hwnd, g_edit, g_list, g_status;
static HFONT g_font;
static UINT  g_dpi = 96;
static wchar_t g_path[PATH_CAP];

static int scale(int v) { return MulDiv(v, g_dpi, 96); }

static void *xrealloc(void *p, size_t size)
{
    void *r = realloc(p, size);
    if (!r) {
        MessageBoxW(NULL, L"out of memory", L"mftsearch", MB_ICONERROR);
        ExitProcess(1);
    }
    return r;
}

static void add_entry(const USN_RECORD_V2 *rec, uint8_t drive)
{
    if ((rec->FileReferenceNumber & 0x0000FFFFFFFFFFFFULL) == 5)
        return;

    if (g_count == g_cap) {
        g_cap = g_cap ? g_cap * 2 : 1 << 16;
        g_entries = xrealloc(g_entries, (size_t)g_cap * sizeof(Entry));
    }

    uint16_t len = (uint16_t)(rec->FileNameLength / sizeof(wchar_t));
    const wchar_t *name = (const wchar_t *)((const BYTE *)rec + rec->FileNameOffset);

    if (g_names_len + len + 1 > g_names_cap) {
        while (g_names_len + len + 1 > g_names_cap)
            g_names_cap = g_names_cap ? g_names_cap * 2 : 1 << 20;
        g_names = xrealloc(g_names, g_names_cap * sizeof(wchar_t));
        g_lower = xrealloc(g_lower, g_names_cap * sizeof(wchar_t));
    }

    Entry *e = &g_entries[g_count++];
    e->frn = rec->FileReferenceNumber;
    e->parent_frn = rec->ParentFileReferenceNumber;
    e->name_off = (uint32_t)g_names_len;
    e->name_len = len;
    e->parent = NO_IDX;
    e->drive = drive;
    e->is_dir = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

    wmemcpy(g_names + g_names_len, name, len);
    g_names[g_names_len + len] = 0;
    wmemcpy(g_lower + g_names_len, name, len);
    CharLowerBuffW(g_lower + g_names_len, len);
    g_lower[g_names_len + len] = 0;
    g_names_len += len + 1;
}

static void index_drive(wchar_t letter, uint8_t drive)
{
    wchar_t path[] = L"\\\\.\\X:";
    path[4] = letter;

    HANDLE vol = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (vol == INVALID_HANDLE_VALUE)
        return;

    MFT_ENUM_DATA_V0 med = { 0, 0, MAXLONGLONG };
    DWORD size = 1 << 20, bytes = 0;
    BYTE *buf = malloc(size);
    BOOL created = FALSE;

    while (buf) {
        if (!DeviceIoControl(vol, FSCTL_ENUM_USN_DATA, &med, sizeof(med), buf, size, &bytes, NULL)) {
            if (GetLastError() == ERROR_JOURNAL_NOT_ACTIVE && !created) {
                CREATE_USN_JOURNAL_DATA cj = { 0, 0 };
                DWORD tmp;
                DeviceIoControl(vol, FSCTL_CREATE_USN_JOURNAL, &cj, sizeof(cj), NULL, 0, &tmp, NULL);
                created = TRUE;
                continue;
            }
            break;
        }
        if (bytes <= sizeof(USN))
            break;

        BYTE *p = buf + sizeof(USN), *end = buf + bytes;
        while (p < end) {
            USN_RECORD_V2 *rec = (USN_RECORD_V2 *)p;
            if (rec->RecordLength == 0)
                break;
            if (rec->MajorVersion == 2)
                add_entry(rec, drive);
            p += rec->RecordLength;
        }
        med.StartFileReferenceNumber = *(DWORDLONG *)buf;
    }

    free(buf);
    CloseHandle(vol);
}

static uint64_t mix(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static uint32_t slot_of(uint64_t frn, uint8_t drive)
{
    return (uint32_t)mix(frn ^ ((uint64_t)drive << 56)) & g_table_mask;
}

static uint32_t find(uint64_t frn, uint8_t drive)
{
    uint32_t h = slot_of(frn, drive);
    for (;;) {
        uint32_t i = g_table[h];
        if (i == NO_IDX)
            return NO_IDX;
        if (g_entries[i].frn == frn && g_entries[i].drive == drive)
            return i;
        h = (h + 1) & g_table_mask;
    }
}

static void build_table(void)
{
    uint32_t size = 1;
    while (size < g_count * 2)
        size <<= 1;

    g_table = xrealloc(NULL, (size_t)size * sizeof(uint32_t));
    memset(g_table, 0xFF, (size_t)size * sizeof(uint32_t));
    g_table_mask = size - 1;

    for (uint32_t i = 0; i < g_count; i++) {
        uint32_t h = slot_of(g_entries[i].frn, g_entries[i].drive);
        while (g_table[h] != NO_IDX)
            h = (h + 1) & g_table_mask;
        g_table[h] = i;
    }

    for (uint32_t i = 0; i < g_count; i++) {
        uint32_t p = find(g_entries[i].parent_frn, g_entries[i].drive);
        g_entries[i].parent = p == i ? NO_IDX : p;
    }
}

static DWORD WINAPI index_thread(LPVOID arg)
{
    (void)arg;
    DWORD start = GetTickCount();
    DWORD mask = GetLogicalDrives();

    for (int i = 0; i < 26; i++) {
        if (!(mask & (1u << i)))
            continue;

        wchar_t root[] = L"X:\\";
        root[0] = (wchar_t)(L'A' + i);
        if (GetDriveTypeW(root) != DRIVE_FIXED)
            continue;

        wchar_t fs[16];
        if (!GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 16) || wcscmp(fs, L"NTFS") != 0)
            continue;

        PostMessageW(g_hwnd, WM_APP_STATUS, root[0], 0);
        index_drive(root[0], (uint8_t)i);
    }

    build_table();
    g_results = xrealloc(NULL, (size_t)(g_count ? g_count : 1) * sizeof(uint32_t));
    g_index_ms = GetTickCount() - start;
    PostMessageW(g_hwnd, WM_APP_DONE, 0, 0);
    return 0;
}

static void build_path(uint32_t idx, BOOL self, wchar_t *out, size_t cap)
{
    uint32_t chain[256];
    int n = 0;
    uint32_t i = self ? idx : g_entries[idx].parent;
    while (i != NO_IDX && n < 256) {
        chain[n++] = i;
        i = g_entries[i].parent;
    }

    size_t len = 0;
    out[len++] = (wchar_t)(L'A' + g_entries[idx].drive);
    out[len++] = L':';
    if (n == 0)
        out[len++] = L'\\';

    for (int k = n - 1; k >= 0; k--) {
        const Entry *e = &g_entries[chain[k]];
        if (len + 1 + e->name_len + 1 >= cap)
            break;
        out[len++] = L'\\';
        wmemcpy(out + len, g_names + e->name_off, e->name_len);
        len += e->name_len;
    }
    out[len] = 0;
}

static void set_status(const wchar_t *text)
{
    SendMessageW(g_status, SB_SETTEXTW, 0, (LPARAM)text);
}

static void run_search(void)
{
    if (!g_ready)
        return;

    wchar_t q[512];
    GetWindowTextW(g_edit, q, 512);
    CharLowerW(q);

    wchar_t *tok[16];
    int nt = 0;
    for (wchar_t *p = q; *p && nt < 16;) {
        while (*p == L' ')
            *p++ = 0;
        if (!*p)
            break;
        tok[nt++] = p;
        while (*p && *p != L' ')
            p++;
    }

    uint32_t n = 0;
    for (uint32_t i = 0; i < g_count; i++) {
        const wchar_t *name = g_lower + g_entries[i].name_off;
        int t = 0;
        while (t < nt && wcsstr(name, tok[t]))
            t++;
        if (t == nt)
            g_results[n++] = i;
    }
    g_result_count = n;

    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(g_list, n, 0);
    if (n)
        ListView_EnsureVisible(g_list, 0, FALSE);
    InvalidateRect(g_list, NULL, FALSE);

    wchar_t buf[128];
    if (nt == 0)
        swprintf(buf, 128, L"%u objects, indexed in %lu ms", n, g_index_ms);
    else
        swprintf(buf, 128, L"%u results", n);
    set_status(buf);
}

static int selected_row(void)
{
    int sel = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
    if (sel < 0 && g_result_count && GetFocus() == g_edit)
        sel = 0;
    return (sel >= 0 && (uint32_t)sel < g_result_count) ? sel : -1;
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

static void do_action(int cmd)
{
    int sel = selected_row();
    if (sel < 0)
        return;

    build_path(g_results[sel], TRUE, g_path, PATH_CAP);

    if (cmd == CMD_OPEN) {
        ShellExecuteW(g_hwnd, NULL, g_path, NULL, NULL, SW_SHOWNORMAL);
    } else if (cmd == CMD_FOLDER) {
        static wchar_t args[PATH_CAP + 16];
        swprintf(args, PATH_CAP + 16, L"/select,\"%ls\"", g_path);
        ShellExecuteW(g_hwnd, NULL, L"explorer.exe", args, NULL, SW_SHOWNORMAL);
    } else if (cmd == CMD_COPY) {
        copy_text(g_path);
    }
}

static void show_menu(LPARAM lp)
{
    if (selected_row() < 0)
        return;

    POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
    if (lp == -1)
        GetCursorPos(&pt);

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, CMD_OPEN, L"Open");
    AppendMenuW(menu, MF_STRING, CMD_FOLDER, L"Open folder");
    AppendMenuW(menu, MF_STRING, CMD_COPY, L"Copy path");
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, NULL);
    DestroyMenu(menu);
    if (cmd)
        do_action(cmd);
}

static LRESULT CALLBACK edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id;
    (void)ref;
    if (msg == WM_KEYDOWN && wp == VK_DOWN && g_result_count) {
        SetFocus(g_list);
        if (ListView_GetNextItem(g_list, -1, LVNI_SELECTED) < 0)
            ListView_SetItemState(g_list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        do_action(CMD_OPEN);
        return 0;
    }
    if (msg == WM_CHAR && wp == VK_RETURN)
        return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

static void on_create(HWND hwnd)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    g_hwnd = hwnd;
    g_dpi = GetDpiForWindow(hwnd);

    NONCLIENTMETRICSW ncm = { sizeof(ncm) };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);

    g_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                             0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)ID_EDIT, inst, NULL);
    g_list = CreateWindowExW(0, WC_LISTVIEWW, L"",
                             WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | LVS_SINGLESEL,
                             0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)ID_LIST, inst, NULL);
    g_status = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                               0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)ID_STATUS, inst, NULL);

    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_status, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search");

    SetWindowTheme(g_list, L"Explorer", NULL);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

    LVCOLUMNW col = { 0 };
    col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.pszText = L"Name";
    col.cx = scale(320);
    ListView_InsertColumn(g_list, 0, &col);
    col.pszText = L"Folder";
    col.cx = scale(640);
    ListView_InsertColumn(g_list, 1, &col);

    SetWindowSubclass(g_edit, edit_proc, 1, 0);
    set_status(L"Indexing...");

    HANDLE th = CreateThread(NULL, 0, index_thread, NULL, 0, NULL);
    if (th)
        CloseHandle(th);
}

static void on_size(int w, int h)
{
    SendMessageW(g_status, WM_SIZE, 0, 0);
    RECT sr;
    GetWindowRect(g_status, &sr);
    int sh = sr.bottom - sr.top;
    int pad = scale(8), eh = scale(26);

    MoveWindow(g_edit, pad, pad, w - 2 * pad, eh, TRUE);
    MoveWindow(g_list, 0, pad * 2 + eh, w, h - (pad * 2 + eh) - sh, TRUE);
}

static LRESULT on_notify(NMHDR *nm)
{
    if (nm->hwndFrom != g_list)
        return 0;

    switch (nm->code) {
    case LVN_GETDISPINFOW: {
        NMLVDISPINFOW *di = (NMLVDISPINFOW *)nm;
        if (!(di->item.mask & LVIF_TEXT) || di->item.iItem < 0 || (uint32_t)di->item.iItem >= g_result_count)
            break;
        uint32_t idx = g_results[di->item.iItem];
        if (di->item.iSubItem == 0) {
            lstrcpynW(di->item.pszText, g_names + g_entries[idx].name_off, di->item.cchTextMax);
        } else {
            build_path(idx, FALSE, g_path, PATH_CAP);
            lstrcpynW(di->item.pszText, g_path, di->item.cchTextMax);
        }
        break;
    }
    case NM_DBLCLK:
    case NM_RETURN:
        do_action(CMD_OPEN);
        break;
    }
    return 0;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        on_create(hwnd);
        return 0;
    case WM_SIZE:
        on_size(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_SETFOCUS:
        SetFocus(g_edit);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_EDIT && HIWORD(wp) == EN_CHANGE)
            SetTimer(hwnd, ID_TIMER, 60, NULL);
        return 0;
    case WM_TIMER:
        if (wp == ID_TIMER) {
            KillTimer(hwnd, ID_TIMER);
            run_search();
        }
        return 0;
    case WM_NOTIFY:
        return on_notify((NMHDR *)lp);
    case WM_CONTEXTMENU:
        if ((HWND)wp == g_list)
            show_menu(lp);
        return 0;
    case WM_APP_STATUS: {
        wchar_t buf[64];
        swprintf(buf, 64, L"Indexing %lc:...", (wchar_t)wp);
        set_status(buf);
        return 0;
    }
    case WM_APP_DONE:
        g_ready = TRUE;
        run_search();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev;
    (void)cmd;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"mftsearch";
    RegisterClassExW(&wc);

    UINT sdpi = GetDpiForSystem();
    HWND hwnd = CreateWindowExW(0, L"mftsearch", L"mftsearch", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(1000, sdpi, 96), MulDiv(650, sdpi, 96),
                                NULL, NULL, inst, NULL);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}
