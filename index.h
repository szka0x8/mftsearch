#pragma once
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <stdint.h>

#define INDEX_NONE UINT32_MAX

void index_build(void);
BOOL index_poll(void);
uint32_t index_count(void);
uint32_t index_search(const wchar_t *query, uint32_t scope);
BOOL index_is_dir(uint32_t idx);
uint32_t index_parent(uint32_t idx);
uint32_t index_result(uint32_t i);
const wchar_t *index_name(uint32_t idx, uint16_t *len);
void index_path(uint32_t idx, BOOL self, wchar_t *out, size_t cap);
