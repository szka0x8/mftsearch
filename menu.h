#pragma once
#include "ui.h"

typedef struct {
    const wchar_t *text;
    const wchar_t *hint;
    int            cmd;
    BOOL           checked;
} MenuItem;

int menu_run(POINT pt, const MenuItem *items, int count);
