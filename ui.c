#include "ui.h"
#include <dwmapi.h>
#include <math.h>
#include <wchar.h>

#define DWMA_DARK   20
#define DWMA_CORNER 33
#define DWMA_BORDER 34

BOOL canvas_begin(Canvas *c, HDC ref, int w, int h, COLORREF bg)
{
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    c->bmp = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, (void **)&c->px, NULL, 0);
    if (!c->bmp)
        return FALSE;
    c->dc = CreateCompatibleDC(ref);
    c->old = SelectObject(c->dc, c->bmp);
    c->w = w;
    c->h = h;
    SetBkMode(c->dc, TRANSPARENT);

    uint32_t v = 0xFF000000u | ((uint32_t)GetRValue(bg) << 16) | ((uint32_t)GetGValue(bg) << 8) | GetBValue(bg);
    for (int i = 0; i < w * h; i++)
        c->px[i] = v;
    return TRUE;
}

void canvas_round_rect(Canvas *c, float x0, float y0, float x1, float y1, float r, COLORREF color)
{
    GdiFlush();

    int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0);
    int ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > c->w) ix1 = c->w;
    if (iy1 > c->h) iy1 = c->h;

    float cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);

    for (int y = iy0; y < iy1; y++) {
        float py = y + 0.5f;
        float dy = fmaxf(fmaxf(y0 + r - py, py - (y1 - r)), 0.0f);
        for (int x = ix0; x < ix1; x++) {
            float px = x + 0.5f;
            float dx = fmaxf(fmaxf(x0 + r - px, px - (x1 - r)), 0.0f);
            float a = 0.5f - (sqrtf(dx * dx + dy * dy) - r);
            if (a <= 0.0f)
                continue;
            if (a > 1.0f)
                a = 1.0f;

            uint32_t *p = &c->px[y * c->w + x];
            float b = (float)(*p & 0xFF), g = (float)((*p >> 8) & 0xFF), rr = (float)((*p >> 16) & 0xFF);
            uint32_t nb = (uint32_t)(b + (cb - b) * a + 0.5f);
            uint32_t ng = (uint32_t)(g + (cg - g) * a + 0.5f);
            uint32_t nr = (uint32_t)(rr + (cr - rr) * a + 0.5f);
            *p = 0xFF000000u | (nr << 16) | (ng << 8) | nb;
        }
    }
}

void canvas_end(Canvas *c, HDC target)
{
    BitBlt(target, 0, 0, c->w, c->h, c->dc, 0, 0, SRCCOPY);
    SelectObject(c->dc, c->old);
    DeleteObject(c->bmp);
    DeleteDC(c->dc);
}

HFONT ui_font(int px)
{
    return CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

HFONT ui_icon_font(int px)
{
    static const wchar_t *faces[] = { L"Segoe Fluent Icons", L"Segoe MDL2 Assets" };
    HDC dc = GetDC(NULL);
    HFONT found = NULL;
    for (int i = 0; i < 2 && !found; i++) {
        HFONT f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, faces[i]);
        HGDIOBJ old = SelectObject(dc, f);
        wchar_t got[LF_FACESIZE];
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, old);
        if (wcscmp(got, faces[i]) == 0)
            found = f;
        else
            DeleteObject(f);
    }
    ReleaseDC(NULL, dc);
    return found;
}

void ui_style_window(HWND hwnd, DWORD corner)
{
    BOOL dark = TRUE;
    COLORREF border = CLR_BORDER;
    DwmSetWindowAttribute(hwnd, DWMA_DARK, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, DWMA_CORNER, &corner, sizeof(corner));
    DwmSetWindowAttribute(hwnd, DWMA_BORDER, &border, sizeof(border));
}
