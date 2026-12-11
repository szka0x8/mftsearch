#pragma once
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <stdint.h>

#define CLR_BG     RGB(43, 42, 39)
#define CLR_BORDER RGB(78, 76, 71)
#define CLR_SEL    RGB(62, 60, 56)
#define CLR_TEXT   RGB(236, 234, 229)
#define CLR_DIM    RGB(150, 147, 140)

#define CORNER_ROUND       2
#define CORNER_ROUND_SMALL 3

typedef struct {
    HDC      dc;
    HBITMAP  bmp;
    HGDIOBJ  old;
    uint32_t *px;
    int      w, h;
} Canvas;

BOOL canvas_begin(Canvas *c, HDC ref, int w, int h, COLORREF bg);
void canvas_round_rect(Canvas *c, float x0, float y0, float x1, float y1, float r, COLORREF color);
void canvas_end(Canvas *c, HDC target);

HFONT ui_font(int px);
HFONT ui_icon_font(int px);
void ui_style_window(HWND hwnd, DWORD corner);
