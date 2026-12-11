#include "index.h"
#include <winioctl.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define NO_IDX UINT32_MAX

#define F_DIR        0x01
#define F_DELETED    0x02
#define F_APP        0x04
#define F_JUNK       0x08
#define F_JUNK_KNOWN 0x10
#define F_HIDDEN_SYS 0x20

#define WATCH_REASONS (USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME)

typedef struct {
    uint64_t frn;
    uint64_t parent_frn;
    uint32_t name_off;
    uint32_t parent;
    uint16_t name_len;
    uint8_t  drive;
    uint8_t  flags;
} Entry;

typedef struct {
    HANDLE    handle;
    uint8_t   drive;
    DWORDLONG journal_id;
    USN       next_usn;
} Volume;

static Entry    *g_entries;
static uint32_t  g_count, g_cap;
static wchar_t  *g_names, *g_lower;
static size_t    g_names_len, g_names_cap;
static uint32_t *g_table;
static uint32_t  g_table_size;
static uint32_t *g_results;
static uint64_t *g_keys;
static uint32_t  g_result_cap;

static Volume g_vols[26];
static int    g_vol_count;
static BYTE  *g_buf;

#define BUF_SIZE (1 << 20)

static const wchar_t *g_junk_dirs[] = {
    L"$recycle.bin", L"system volume information", L"$windows.~bt", L"$windows.~ws", L"$winreagent",
    L"$sysreset", L"winsxs", L"servicing", L"installer", L"softwaredistribution", L"prefetch",
    L"node_modules", L".git", L".vs", L"cache", L"code cache", L"gpucache", L"shadercache",
    L"inetcache", L"crashdumps",
};

static void *xrealloc(void *p, size_t size)
{
    void *r = realloc(p, size);
    if (!r) {
        MessageBoxW(NULL, L"out of memory", L"mftsearch", MB_ICONERROR);
        ExitProcess(1);
    }
    return r;
}

static uint32_t store_name(const wchar_t *name, uint16_t len)
{
    if (g_names_len + len + 1 > g_names_cap) {
        while (g_names_len + len + 1 > g_names_cap)
            g_names_cap = g_names_cap ? g_names_cap * 2 : 1 << 20;
        g_names = xrealloc(g_names, g_names_cap * sizeof(wchar_t));
        g_lower = xrealloc(g_lower, g_names_cap * sizeof(wchar_t));
    }

    uint32_t off = (uint32_t)g_names_len;
    wmemcpy(g_names + off, name, len);
    g_names[off + len] = 0;
    wmemcpy(g_lower + off, name, len);
    CharLowerBuffW(g_lower + off, len);
    g_lower[off + len] = 0;
    g_names_len += len + 1;
    return off;
}

static BOOL ends_with(const wchar_t *s, uint16_t len, const wchar_t *suffix)
{
    size_t n = wcslen(suffix);
    return len >= n && wcscmp(s + len - n, suffix) == 0;
}

static void set_name(Entry *e, const USN_RECORD_V2 *rec)
{
    uint16_t len = (uint16_t)(rec->FileNameLength / sizeof(wchar_t));
    const wchar_t *name = (const wchar_t *)((const BYTE *)rec + rec->FileNameOffset);

    e->name_off = store_name(name, len);
    e->name_len = len;
    e->parent_frn = rec->ParentFileReferenceNumber;

    const wchar_t *lower = g_lower + e->name_off;
    e->flags = 0;
    if (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        e->flags |= F_DIR;
    else if (ends_with(lower, len, L".exe") || ends_with(lower, len, L".lnk"))
        e->flags |= F_APP;
    if ((rec->FileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
        e->flags |= F_HIDDEN_SYS;
}

static uint32_t add_entry(const USN_RECORD_V2 *rec, uint8_t drive)
{
    if (g_count == g_cap) {
        g_cap = g_cap ? g_cap * 2 : 1 << 16;
        g_entries = xrealloc(g_entries, (size_t)g_cap * sizeof(Entry));
    }

    Entry *e = &g_entries[g_count];
    e->frn = rec->FileReferenceNumber;
    e->parent = NO_IDX;
    e->drive = drive;
    set_name(e, rec);
    return g_count++;
}

static BOOL is_root(uint64_t frn)
{
    return (frn & 0x0000FFFFFFFFFFFFULL) == 5;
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
    return (uint32_t)mix(frn ^ ((uint64_t)drive << 56)) & (g_table_size - 1);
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
        h = (h + 1) & (g_table_size - 1);
    }
}

static void table_put(uint32_t i)
{
    uint32_t h = slot_of(g_entries[i].frn, g_entries[i].drive);
    while (g_table[h] != NO_IDX)
        h = (h + 1) & (g_table_size - 1);
    g_table[h] = i;
}

static void rebuild_table(void)
{
    uint32_t size = 1 << 16;
    while (size < g_count * 2)
        size <<= 1;

    g_table_size = size;
    g_table = xrealloc(g_table, (size_t)size * sizeof(uint32_t));
    memset(g_table, 0xFF, (size_t)size * sizeof(uint32_t));
    for (uint32_t i = 0; i < g_count; i++)
        table_put(i);
}

static uint32_t parent_of(uint32_t i)
{
    uint32_t p = find(g_entries[i].parent_frn, g_entries[i].drive);
    return p == i ? NO_IDX : p;
}

static BOOL name_is_junk(const Entry *e, const Entry *parent)
{
    if (!(e->flags & F_DIR))
        return FALSE;

    const wchar_t *name = g_lower + e->name_off;
    for (size_t k = 0; k < ARRAYSIZE(g_junk_dirs); k++)
        if (wcscmp(name, g_junk_dirs[k]) == 0)
            return TRUE;

    if (!parent)
        return FALSE;

    // these only count in their windows spots, not when the user has own folders with the name
    const wchar_t *pn = g_lower + parent->name_off;
    if (wcscmp(name, L"temp") == 0)
        return wcscmp(pn, L"local") == 0 || wcscmp(pn, L"windows") == 0;
    if (wcscmp(name, L"recent") == 0)
        return wcscmp(pn, L"windows") == 0;
    return FALSE;
}

static BOOL junk_of(uint32_t i)
{
    uint32_t chain[256];
    int n = 0;
    BOOL junk = FALSE;

    while (i != NO_IDX && n < 256) {
        Entry *e = &g_entries[i];
        if (e->flags & F_JUNK_KNOWN) {
            junk = (e->flags & F_JUNK) != 0;
            break;
        }
        Entry *p = e->parent != NO_IDX ? &g_entries[e->parent] : NULL;
        if (name_is_junk(e, p)) {
            e->flags |= F_JUNK_KNOWN | F_JUNK;
            junk = TRUE;
            break;
        }
        chain[n++] = i;
        i = e->parent;
    }

    for (int k = 0; k < n; k++)
        g_entries[chain[k]].flags |= F_JUNK_KNOWN | (junk ? F_JUNK : 0);
    return junk;
}

static void ensure_result_cap(void)
{
    if (g_count <= g_result_cap)
        return;
    g_result_cap = g_count + g_count / 4 + 1024;
    g_results = xrealloc(g_results, (size_t)g_result_cap * sizeof(uint32_t));
    g_keys = xrealloc(g_keys, (size_t)g_result_cap * sizeof(uint64_t));
}

static void enum_volume(Volume *v)
{
    MFT_ENUM_DATA_V0 med = { 0, 0, MAXLONGLONG };
    DWORD bytes = 0;

    while (DeviceIoControl(v->handle, FSCTL_ENUM_USN_DATA, &med, sizeof(med), g_buf, BUF_SIZE, &bytes, NULL)) {
        if (bytes <= sizeof(USN))
            break;

        BYTE *p = g_buf + sizeof(USN), *end = g_buf + bytes;
        while (p < end) {
            USN_RECORD_V2 *rec = (USN_RECORD_V2 *)p;
            if (rec->RecordLength == 0)
                break;
            if (rec->MajorVersion == 2 && !is_root(rec->FileReferenceNumber))
                add_entry(rec, v->drive);
            p += rec->RecordLength;
        }
        med.StartFileReferenceNumber = *(DWORDLONG *)g_buf;
    }
}

static BOOL open_volume(wchar_t letter, uint8_t drive, Volume *v)
{
    wchar_t path[] = L"\\\\.\\X:";
    path[4] = letter;

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;

    USN_JOURNAL_DATA_V0 jd;
    DWORD bytes;
    if (!DeviceIoControl(h, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &jd, sizeof(jd), &bytes, NULL)) {
        CREATE_USN_JOURNAL_DATA cj = { 0, 0 };
        DeviceIoControl(h, FSCTL_CREATE_USN_JOURNAL, &cj, sizeof(cj), NULL, 0, &bytes, NULL);
        if (!DeviceIoControl(h, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &jd, sizeof(jd), &bytes, NULL)) {
            CloseHandle(h);
            return FALSE;
        }
    }

    v->handle = h;
    v->drive = drive;
    v->journal_id = jd.UsnJournalID;
    v->next_usn = jd.NextUsn;
    return TRUE;
}

void index_build(void)
{
    g_buf = xrealloc(NULL, BUF_SIZE);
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

        Volume *v = &g_vols[g_vol_count];
        if (!open_volume(root[0], (uint8_t)i, v))
            continue;
        g_vol_count++;
        enum_volume(v);
    }

    rebuild_table();
    for (uint32_t i = 0; i < g_count; i++)
        g_entries[i].parent = parent_of(i);
    for (uint32_t i = 0; i < g_count; i++)
        junk_of(i);
    ensure_result_cap();
}

static BOOL apply_record(const USN_RECORD_V2 *rec, uint8_t drive)
{
    if (is_root(rec->FileReferenceNumber))
        return FALSE;

    uint32_t i = find(rec->FileReferenceNumber, drive);

    if (rec->Reason & USN_REASON_FILE_DELETE) {
        if (i == NO_IDX || (g_entries[i].flags & F_DELETED))
            return FALSE;
        g_entries[i].flags |= F_DELETED;
        return TRUE;
    }

    if (!(rec->Reason & (USN_REASON_FILE_CREATE | USN_REASON_RENAME_NEW_NAME)))
        return FALSE;

    if (i == NO_IDX) {
        i = add_entry(rec, drive);
        if (g_count * 2 > g_table_size)
            rebuild_table();
        else
            table_put(i);
        ensure_result_cap();
    } else {
        Entry *e = &g_entries[i];
        uint16_t len = (uint16_t)(rec->FileNameLength / sizeof(wchar_t));
        const wchar_t *name = (const wchar_t *)((const BYTE *)rec + rec->FileNameOffset);
        BOOL same = !(e->flags & F_DELETED) && e->parent_frn == rec->ParentFileReferenceNumber &&
                    e->name_len == len && wmemcmp(g_names + e->name_off, name, len) == 0;
        if (same)
            return FALSE;
        set_name(e, rec);
    }

    g_entries[i].parent = parent_of(i);
    junk_of(i);
    return TRUE;
}

static BOOL poll_volume(Volume *v)
{
    BOOL changed = FALSE;

    for (int rounds = 0; rounds < 64; rounds++) {
        READ_USN_JOURNAL_DATA_V0 rd = { 0 };
        rd.StartUsn = v->next_usn;
        rd.ReasonMask = WATCH_REASONS;
        rd.UsnJournalID = v->journal_id;

        DWORD bytes = 0;
        if (!DeviceIoControl(v->handle, FSCTL_READ_USN_JOURNAL, &rd, sizeof(rd), g_buf, BUF_SIZE, &bytes, NULL)) {
            // journal wrapped or got recreated, continue from its current end
            USN_JOURNAL_DATA_V0 jd;
            DWORD jb;
            if (DeviceIoControl(v->handle, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &jd, sizeof(jd), &jb, NULL)) {
                v->journal_id = jd.UsnJournalID;
                v->next_usn = jd.NextUsn;
            }
            break;
        }
        if (bytes < sizeof(USN))
            break;

        USN next = *(USN *)g_buf;
        BYTE *p = g_buf + sizeof(USN), *end = g_buf + bytes;
        while (p < end) {
            USN_RECORD_V2 *rec = (USN_RECORD_V2 *)p;
            if (rec->RecordLength == 0)
                break;
            if (rec->MajorVersion == 2 && apply_record(rec, v->drive))
                changed = TRUE;
            p += rec->RecordLength;
        }

        BOOL more = next != v->next_usn && bytes > sizeof(USN);
        v->next_usn = next;
        if (!more)
            break;
    }
    return changed;
}

BOOL index_poll(void)
{
    BOOL changed = FALSE;
    for (int i = 0; i < g_vol_count; i++)
        if (poll_volume(&g_vols[i]))
            changed = TRUE;
    return changed;
}

uint32_t index_count(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_count; i++)
        if (!(g_entries[i].flags & F_DELETED))
            n++;
    return n;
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

static BOOL in_scope(uint32_t i, uint32_t scope)
{
    uint32_t p = g_entries[i].parent;
    for (int d = 0; p != NO_IDX && d < 256; d++) {
        if (p == scope)
            return TRUE;
        p = g_entries[p].parent;
    }
    return FALSE;
}

static int cmp_browse(const void *a, const void *b)
{
    const Entry *x = &g_entries[*(const uint32_t *)a], *y = &g_entries[*(const uint32_t *)b];
    int xd = (x->flags & F_DIR) != 0, yd = (y->flags & F_DIR) != 0;
    if (xd != yd)
        return yd - xd;
    return wcscmp(g_lower + x->name_off, g_lower + y->name_off);
}

static uint32_t list_children(uint32_t scope)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_count; i++) {
        const Entry *e = &g_entries[i];
        if (e->parent == scope && !(e->flags & (F_DELETED | F_HIDDEN_SYS)))
            g_results[n++] = i;
    }
    qsort(g_results, n, sizeof(uint32_t), cmp_browse);
    return n;
}

uint32_t index_search(const wchar_t *query, uint32_t scope)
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
        return scope == NO_IDX ? 0 : list_children(scope);

    // inside a junk folder the user asked for it, so don't filter junk there
    uint8_t skip = F_DELETED | F_HIDDEN_SYS;
    if (scope == NO_IDX || !(g_entries[scope].flags & F_JUNK))
        skip |= F_JUNK;

    // key: tier (prefix match first, then apps) | name length | index
    uint32_t n = 0;
    size_t first_len = wcslen(tok[0]);
    for (uint32_t i = 0; i < g_count; i++) {
        const Entry *e = &g_entries[i];
        if (e->flags & skip)
            continue;
        const wchar_t *name = g_lower + e->name_off;
        int t = 0;
        while (t < nt && wcsstr(name, tok[t]))
            t++;
        if (t != nt)
            continue;
        if (scope != NO_IDX && !in_scope(i, scope))
            continue;
        uint64_t not_prefix = wcsncmp(name, tok[0], first_len) == 0 ? 0 : 1;
        uint64_t not_app = (e->flags & F_APP) ? 0 : 1;
        uint64_t tier = (not_prefix << 1) | not_app;
        g_keys[n++] = (tier << 62) | ((uint64_t)e->name_len << 32) | i;
    }

    qsort(g_keys, n, sizeof(uint64_t), cmp_key);
    for (uint32_t i = 0; i < n; i++)
        g_results[i] = (uint32_t)g_keys[i];
    return n;
}

BOOL index_is_dir(uint32_t idx)
{
    return (g_entries[idx].flags & F_DIR) != 0;
}

uint32_t index_parent(uint32_t idx)
{
    return g_entries[idx].parent;
}

uint32_t index_result(uint32_t i)
{
    return g_results[i];
}
