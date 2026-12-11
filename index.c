#include "index.h"
#include <winioctl.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define NO_IDX UINT32_MAX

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
static uint64_t *g_keys;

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

void index_build(void)
{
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

        index_drive(root[0], (uint8_t)i);
    }

    build_table();
    size_t n = g_count ? g_count : 1;
    g_results = xrealloc(NULL, n * sizeof(uint32_t));
    g_keys = xrealloc(NULL, n * sizeof(uint64_t));
}

uint32_t index_count(void)
{
    return g_count;
}

const wchar_t *index_name(uint32_t idx, uint16_t *len)
{
    *len = g_entries[idx].name_len;
    return g_names + g_entries[idx].name_off;
}

void index_path(uint32_t idx, BOOL self, wchar_t *out, size_t cap)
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

static int cmp_key(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

uint32_t index_search(const wchar_t *query)
{
    if (!g_results)
        return 0;

    wchar_t q[512];
    lstrcpynW(q, query, 512);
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
    if (nt == 0)
        return 0;

    // sort key: name starts with first word, then shorter names, then index
    uint32_t n = 0;
    size_t first_len = wcslen(tok[0]);
    for (uint32_t i = 0; i < g_count; i++) {
        const wchar_t *name = g_lower + g_entries[i].name_off;
        int t = 0;
        while (t < nt && wcsstr(name, tok[t]))
            t++;
        if (t != nt)
            continue;
        uint64_t prefix = wcsncmp(name, tok[0], first_len) == 0 ? 0 : 1;
        g_keys[n++] = (prefix << 63) | ((uint64_t)g_entries[i].name_len << 32) | i;
    }

    qsort(g_keys, n, sizeof(uint64_t), cmp_key);
    for (uint32_t i = 0; i < n; i++)
        g_results[i] = (uint32_t)g_keys[i];
    return n;
}

uint32_t index_result(uint32_t i)
{
    return g_results[i];
}
