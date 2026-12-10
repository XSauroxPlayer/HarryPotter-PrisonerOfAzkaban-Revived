/* The game's registry keys kept in registry.ini in the game folder, never in the Windows registry: every key under
   HKLM\Software or HKCU\Software but Microsoft's (D3DDrv's D3DX reads HKLM\Software\Microsoft\Direct3D, left to
   Windows). Engine.dll uses RegCreateKeyExA / RegSetValueExA.

   The modules of the game folder get the functions below through their import tables (main.c hooks them as they
   load); GetProcAddress answers them too (registry_proc). A write to any other key is refused and logged. */
#include "port.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <intrin.h>

typedef struct {
    char name[128];
    DWORD type, size;
    BYTE *data;
} Value;

typedef struct {
    char path[260];                 /* "HKLM\Software\Electronic Arts\..." */
    Value *values;
    int count, cap;
} Key;

static Key *g_keys;
static int g_nkeys, g_capkeys;
static char g_file[MAX_PATH];
static CRITICAL_SECTION g_lock;

/* open handles of ours: HKEY values FAKE_BASE + 4 * slot */
#define FAKE_BASE 0x5241f000u
#define MAX_OPEN 256
static char *g_open[MAX_OPEN];


static LSTATUS (WINAPI *real_RegOpenKeyExA)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
static LSTATUS (WINAPI *real_RegOpenKeyA)(HKEY, LPCSTR, PHKEY);
static LSTATUS (WINAPI *real_RegCreateKeyExA)(HKEY, LPCSTR, DWORD, LPSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
static LSTATUS (WINAPI *real_RegCreateKeyA)(HKEY, LPCSTR, PHKEY);
static LSTATUS (WINAPI *real_RegQueryValueExA)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
static LSTATUS (WINAPI *real_RegSetValueExA)(HKEY, LPCSTR, DWORD, DWORD, const BYTE *, DWORD);
static LSTATUS (WINAPI *real_RegDeleteKeyA)(HKEY, LPCSTR);
static LSTATUS (WINAPI *real_RegDeleteValueA)(HKEY, LPCSTR);
static LSTATUS (WINAPI *real_RegCloseKey)(HKEY);
static LSTATUS (WINAPI *real_RegEnumKeyExA)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPSTR, LPDWORD, PFILETIME);
static LSTATUS (WINAPI *real_RegEnumKeyA)(HKEY, DWORD, LPSTR, DWORD);
static LSTATUS (WINAPI *real_RegEnumValueA)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
static LSTATUS (WINAPI *real_RegQueryInfoKeyA)(HKEY, LPSTR, LPDWORD, LPDWORD, LPDWORD, LPDWORD, LPDWORD, LPDWORD,
                                               LPDWORD, LPDWORD, LPDWORD, PFILETIME);

/* ---- keys in memory ---- */

static Key *find_key(const char *path)
{
    for (int i = 0; i < g_nkeys; i++)
        if (!lstrcmpiA(g_keys[i].path, path)) return &g_keys[i];
    return NULL;
}

static BOOL below(const char *p, const char *path, int n) { return !_strnicmp(p, path, n) && (!p[n] || p[n] == '\\'); }

/* a key exists if it was created or one of its subkeys was */
static BOOL key_exists(const char *path)
{
    int n = lstrlenA(path);
    for (int i = 0; i < g_nkeys; i++)
        if (below(g_keys[i].path, path, n)) return TRUE;
    return FALSE;
}

static Key *add_key(const char *path)
{
    Key *k = find_key(path);
    if (k) return k;
    if (g_nkeys == g_capkeys) {
        g_capkeys = g_capkeys ? g_capkeys * 2 : 16;
        g_keys = realloc(g_keys, g_capkeys * sizeof *g_keys);
    }
    k = &g_keys[g_nkeys++];
    memset(k, 0, sizeof *k);
    lstrcpynA(k->path, path, sizeof k->path);
    return k;
}

static Value *find_value(Key *k, const char *name)
{
    for (int i = 0; k && i < k->count; i++)
        if (!lstrcmpiA(k->values[i].name, name)) return &k->values[i];
    return NULL;
}

static void set_value(Key *k, const char *name, DWORD type, const BYTE *data, DWORD size)
{
    Value *v = find_value(k, name);
    if (!v) {
        if (k->count == k->cap) {
            k->cap = k->cap ? k->cap * 2 : 8;
            k->values = realloc(k->values, k->cap * sizeof *k->values);
        }
        v = &k->values[k->count++];
        memset(v, 0, sizeof *v);
        lstrcpynA(v->name, name, sizeof v->name);
    }
    free(v->data);
    v->type = type;
    v->size = size;
    v->data = malloc(size ? size : 1);
    if (size) memcpy(v->data, data, size);
}

static void delete_value(Key *k, int i)
{
    free(k->values[i].data);
    memmove(&k->values[i], &k->values[i + 1], (k->count - i - 1) * sizeof *k->values);
    k->count--;
}

/* ---- registry.ini ----

   [HKLM\Software\Electronic Arts\...]
   Name=sz:text            (REG_SZ; \\ and \xHH for a backslash and control characters)
   Count=dword:00000001
   Data=hex:01ab           (any other type: hex(type):...)
   @ is the key's default value */

static void save(void)
{
    char tmp[MAX_PATH + 4];
    wsprintfA(tmp, "%s.tmp", g_file);
    FILE *f = fopen(tmp, "wb");
    if (!f) { log_line("registry: cannot write %s", tmp); return; }
    fputs("; The game's registry keys, kept here by System\\d3d8.dll in place of the Windows registry\r\n", f);
    for (int i = 0; i < g_nkeys; i++) {
        Key *k = &g_keys[i];
        fprintf(f, "\r\n[%s]\r\n", k->path);
        for (int j = 0; j < k->count; j++) {
            Value *v = &k->values[j];
            fprintf(f, "%s=", v->name[0] ? v->name : "@");
            if (v->type == REG_SZ || v->type == REG_EXPAND_SZ) {
                fputs(v->type == REG_SZ ? "sz:" : "expand:", f);
                for (DWORD n = 0; n < v->size && v->data[n]; n++) {
                    BYTE c = v->data[n];
                    if (c == '\\') fputs("\\\\", f);
                    else if (c < 0x20) fprintf(f, "\\x%02x", c);
                    else fputc(c, f);
                }
            } else if (v->type == REG_DWORD && v->size == 4) {
                fprintf(f, "dword:%08lx", *(DWORD *)v->data);
            } else {
                if (v->type == REG_BINARY) fputs("hex:", f);
                else fprintf(f, "hex(%lu):", v->type);
                for (DWORD n = 0; n < v->size; n++) fprintf(f, "%02x", v->data[n]);
            }
            fputs("\r\n", f);
        }
    }
    fclose(f);
    if (!MoveFileExA(tmp, g_file, MOVEFILE_REPLACE_EXISTING)) log_line("registry: cannot replace %s", g_file);
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void load(void)
{
    FILE *f = fopen(g_file, "rb");
    if (!f) return;
    char line[4096];
    Key *k = NULL;
    while (fgets(line, sizeof line, f)) {
        char *e = line + strlen(line);
        while (e > line && (e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
        if (line[0] == ';' || !line[0]) continue;
        if (line[0] == '[') {
            char *close = strrchr(line, ']');
            if (close) *close = 0;
            k = add_key(line + 1);
            continue;
        }
        char *eq = strchr(line, '='), *val, *colon;
        if (!k || !eq || !(colon = strchr(eq + 1, ':'))) continue;
        *eq = 0;
        *colon = 0;
        val = colon + 1;
        const char *name = strcmp(line, "@") ? line : "";
        const char *kind = eq + 1;
        static BYTE buf[4096];
        DWORD n = 0;
        if (!strcmp(kind, "sz") || !strcmp(kind, "expand")) {
            for (char *p = val; *p && n < sizeof buf - 1; p++) {
                if (p[0] == '\\' && p[1] == '\\') { buf[n++] = '\\'; p++; }
                else if (p[0] == '\\' && p[1] == 'x' && hexval(p[2]) >= 0 && hexval(p[3]) >= 0) {
                    buf[n++] = (BYTE)(hexval(p[2]) * 16 + hexval(p[3]));
                    p += 3;
                }
                else buf[n++] = *p;
            }
            buf[n++] = 0;
            set_value(k, name, strcmp(kind, "sz") ? REG_EXPAND_SZ : REG_SZ, buf, n);
        } else if (!strcmp(kind, "dword")) {
            DWORD d = strtoul(val, NULL, 16);
            set_value(k, name, REG_DWORD, (BYTE *)&d, 4);
        } else {
            DWORD type = REG_BINARY;
            if (!strncmp(kind, "hex(", 4)) type = strtoul(kind + 4, NULL, 10);
            for (char *p = val; hexval(p[0]) >= 0 && hexval(p[1]) >= 0 && n < sizeof buf; p += 2)
                buf[n++] = (BYTE)(hexval(p[0]) * 16 + hexval(p[1]));
            set_value(k, name, type, buf, n);
        }
    }
    fclose(f);
    log_line("registry: %d keys from %s", g_nkeys, g_file);
}

/* ---- handles ---- */

static char *fake_path(HKEY h)
{
    UINT_PTR v = (UINT_PTR)h - FAKE_BASE;
    if ((UINT_PTR)h < FAKE_BASE || v % 4 || v / 4 >= MAX_OPEN) return NULL;
    return g_open[v / 4];
}

static HKEY open_fake(const char *path)
{
    for (int i = 0; i < MAX_OPEN; i++)
        if (!g_open[i]) {
            g_open[i] = _strdup(path);
            return (HKEY)(UINT_PTR)(FAKE_BASE + 4 * i);
        }
    log_line("registry: too many open keys");
    return NULL;
}

/* Full path of root\sub if it is one of ours ("HKLM\Software\..."), else FALSE. */
static BOOL our_path(HKEY root, const char *sub, char *out, int size)
{
    const char *base = fake_path(root);
    lstrcpynA(out, "(another root)", size);
    if (!base) {
        if (root == HKEY_LOCAL_MACHINE) base = "HKLM";
        else if (root == HKEY_CURRENT_USER) base = "HKCU";
        else return FALSE;
    }
    while (sub && *sub == '\\') sub++;
    if (sub && *sub) _snprintf_s(out, size, _TRUNCATE, "%s\\%s", base, sub);
    else lstrcpynA(out, base, size);
    for (int n = lstrlenA(out); n > 0 && out[n - 1] == '\\'; ) out[--n] = 0;
    if (fake_path(root)) return TRUE;
    if (lstrlenA(out) >= 5 + 9 && below(out + 5, "Software", 8) && !below(out + 5, "Software\\Microsoft", 18))
        return TRUE;
    log_once("registry: %s left to Windows", out);
    return FALSE;
}

/* ---- the hooks ---- */

LSTATUS WINAPI my_RegOpenKeyExA(HKEY root, LPCSTR sub, DWORD opt, REGSAM sam, PHKEY out)
{
    char path[512];
    if (!our_path(root, sub, path, sizeof path)) return real_RegOpenKeyExA(root, sub, opt, sam, out);
    EnterCriticalSection(&g_lock);
    LSTATUS r = ERROR_FILE_NOT_FOUND;
    if (key_exists(path)) {
        *out = open_fake(path);
        r = *out ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
    }
    LeaveCriticalSection(&g_lock);
    log_debug("registry: open %s => %ld", path, r);
    return r;
}

LSTATUS WINAPI my_RegOpenKeyA(HKEY root, LPCSTR sub, PHKEY out)
{
    char path[512];
    if (!our_path(root, sub, path, sizeof path)) return real_RegOpenKeyA(root, sub, out);
    return my_RegOpenKeyExA(root, sub, 0, KEY_ALL_ACCESS, out);
}

LSTATUS WINAPI my_RegCreateKeyExA(HKEY root, LPCSTR sub, DWORD res, LPSTR cls, DWORD opt, REGSAM sam,
                                        LPSECURITY_ATTRIBUTES sa, PHKEY out, LPDWORD disp)
{
    char path[512];
    if (!our_path(root, sub, path, sizeof path)) {
        log_line("registry: create %s refused", path);
        return ERROR_ACCESS_DENIED;
    }
    EnterCriticalSection(&g_lock);
    BOOL existed = key_exists(path);
    if (!existed) {
        add_key(path);
        save();
    }
    if (disp) *disp = existed ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
    *out = open_fake(path);
    LeaveCriticalSection(&g_lock);
    log_debug("registry: create %s (%s)", path, existed ? "existed" : "new");
    return *out ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
}

LSTATUS WINAPI my_RegCreateKeyA(HKEY root, LPCSTR sub, PHKEY out)
{
    char path[512];
    if (!our_path(root, sub, path, sizeof path)) {
        log_line("registry: create %s refused", path);
        return ERROR_ACCESS_DENIED;
    }
    return my_RegCreateKeyExA(root, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, out, NULL);
}

LSTATUS WINAPI my_RegQueryValueExA(HKEY h, LPCSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb)
{
    const char *path = fake_path(h);
    if (!path) return real_RegQueryValueExA(h, name, res, type, data, cb);
    if (!name) name = "";
    EnterCriticalSection(&g_lock);
    Value *v = find_value(find_key(path), name);
    LSTATUS r = ERROR_FILE_NOT_FOUND;
    if (v) {
        if (type) *type = v->type;
        r = ERROR_SUCCESS;
        if (data && (!cb || *cb < v->size)) r = ERROR_MORE_DATA;
        else if (data) memcpy(data, v->data, v->size);
        if (cb) *cb = v->size;
    }
    if (v && (v->type == REG_SZ || v->type == REG_EXPAND_SZ))
        log_debug("registry: read %s\\%s => %ld \"%.80s\"", path, name, r, (char *)v->data);
    else if (v && v->type == REG_DWORD)
        log_debug("registry: read %s\\%s => %ld %lu", path, name, r, *(DWORD *)v->data);
    else
        log_debug("registry: read %s\\%s => %ld", path, name, r);
    LeaveCriticalSection(&g_lock);
    return r;
}

LSTATUS WINAPI my_RegSetValueExA(HKEY h, LPCSTR name, DWORD res, DWORD type, const BYTE *data, DWORD cb)
{
    const char *path = fake_path(h);
    if (!path) {
        log_line("registry: write %s to a key of Windows refused", name ? name : "@");
        return ERROR_ACCESS_DENIED;
    }
    if (!name) name = "";
    EnterCriticalSection(&g_lock);
    set_value(add_key(path), name, type, data, data ? cb : 0);
    save();
    LeaveCriticalSection(&g_lock);
    if (type == REG_DWORD && data && cb == 4) log_debug("registry: write %s\\%s = %lu", path, name, *(DWORD *)data);
    else if (type == REG_SZ && data) log_debug("registry: write %s\\%s = \"%.80s\"", path, name, (const char *)data);
    else log_debug("registry: write %s\\%s (type %lu, %lu bytes)", path, name, type, cb);
    return ERROR_SUCCESS;
}

LSTATUS WINAPI my_RegDeleteValueA(HKEY h, LPCSTR name)
{
    const char *path = fake_path(h);
    if (!path) {
        log_line("registry: delete %s from a key of Windows refused", name ? name : "@");
        return ERROR_ACCESS_DENIED;
    }
    if (!name) name = "";
    EnterCriticalSection(&g_lock);
    Key *k = find_key(path);
    LSTATUS r = ERROR_FILE_NOT_FOUND;
    for (int i = 0; k && i < k->count; i++)
        if (!lstrcmpiA(k->values[i].name, name)) {
            delete_value(k, i);
            save();
            r = ERROR_SUCCESS;
            break;
        }
    LeaveCriticalSection(&g_lock);
    log_debug("registry: delete %s\\%s => %ld", path, name, r);
    return r;
}

LSTATUS WINAPI my_RegDeleteKeyA(HKEY root, LPCSTR sub)
{
    char path[512];
    if (!our_path(root, sub, path, sizeof path)) {
        log_line("registry: delete %s refused", path);
        return ERROR_ACCESS_DENIED;
    }
    EnterCriticalSection(&g_lock);
    int n = lstrlenA(path), removed = 0;
    for (int i = g_nkeys - 1; i >= 0; i--)
        if (below(g_keys[i].path, path, n)) {
            while (g_keys[i].count) delete_value(&g_keys[i], 0);
            free(g_keys[i].values);
            memmove(&g_keys[i], &g_keys[i + 1], (g_nkeys - i - 1) * sizeof *g_keys);
            g_nkeys--;
            removed++;
        }
    if (removed) save();
    LeaveCriticalSection(&g_lock);
    log_debug("registry: delete key %s (%d keys)", path, removed);
    return removed ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}

/* The distinct names one level below `path`, in the order the keys were made: number `index`, or the count. */
static int subkey(const char *path, DWORD index, const char **child)
{
    int n = lstrlenA(path);
    DWORD found = 0;
    for (int i = 0; i < g_nkeys; i++) {
        const char *p = g_keys[i].path;
        if (_strnicmp(p, path, n) || p[n] != '\\') continue;
        const char *c = p + n + 1, *end = strchr(c, '\\');
        int len = end ? (int)(end - c) : lstrlenA(c);
        BOOL seen = FALSE;
        for (int j = 0; j < i && !seen; j++) {
            const char *q = g_keys[j].path;
            seen = !_strnicmp(q, path, n) && q[n] == '\\' && !_strnicmp(q + n + 1, c, len) &&
                   (!q[n + 1 + len] || q[n + 1 + len] == '\\');
        }
        if (seen) continue;
        if (child && found == index) {
            *child = c;
            return len;
        }
        found++;
    }
    return child ? -1 : (int)found;
}

LSTATUS WINAPI my_RegEnumKeyExA(HKEY h, DWORD index, LPSTR name, LPDWORD cch, LPDWORD res, LPSTR cls,
                                      LPDWORD cchcls, PFILETIME ft)
{
    const char *path = fake_path(h);
    if (!path) return real_RegEnumKeyExA(h, index, name, cch, res, cls, cchcls, ft);
    EnterCriticalSection(&g_lock);
    const char *child;
    int len = subkey(path, index, &child);
    LSTATUS r = ERROR_NO_MORE_ITEMS;
    if (len >= 0) {
        if ((DWORD)len >= *cch) r = ERROR_MORE_DATA;
        else {
            memcpy(name, child, len);
            name[len] = 0;
            *cch = len;
            if (cchcls) *cchcls = 0;
            if (ft) GetSystemTimeAsFileTime(ft);
            r = ERROR_SUCCESS;
        }
    }
    LeaveCriticalSection(&g_lock);
    log_debug("registry: enum %s #%lu => %ld %s", path, index, r, r ? "" : name);
    return r;
}

LSTATUS WINAPI my_RegEnumKeyA(HKEY h, DWORD index, LPSTR name, DWORD cch)
{
    if (!fake_path(h)) return real_RegEnumKeyA(h, index, name, cch);
    return my_RegEnumKeyExA(h, index, name, &cch, NULL, NULL, NULL, NULL);
}

LSTATUS WINAPI my_RegEnumValueA(HKEY h, DWORD index, LPSTR name, LPDWORD cch, LPDWORD res, LPDWORD type,
                                      LPBYTE data, LPDWORD cb)
{
    const char *path = fake_path(h);
    if (!path) return real_RegEnumValueA(h, index, name, cch, res, type, data, cb);
    EnterCriticalSection(&g_lock);
    Key *k = find_key(path);
    LSTATUS r = ERROR_NO_MORE_ITEMS;
    if (k && index < (DWORD)k->count) {
        /* Like Windows, a buffer too small changes neither the name nor its length: LHLogR.dll retries with a
           bigger data buffer and the same name length. */
        Value *v = &k->values[index];
        DWORD len = lstrlenA(v->name);
        if (len >= *cch) r = ERROR_MORE_DATA;
        else if (data && (!cb || *cb < v->size)) {
            r = ERROR_MORE_DATA;
            if (cb) *cb = v->size;
        } else {
            lstrcpyA(name, v->name);
            *cch = len;
            if (data) memcpy(data, v->data, v->size);
            if (cb) *cb = v->size;
            r = ERROR_SUCCESS;
        }
        if (type) *type = v->type;
    }
    LeaveCriticalSection(&g_lock);
    log_debug("registry: enum values %s #%lu => %ld", path, index, r);
    return r;
}

LSTATUS WINAPI my_RegQueryInfoKeyA(HKEY h, LPSTR cls, LPDWORD cchcls, LPDWORD res, LPDWORD subkeys,
                                         LPDWORD max_subkey, LPDWORD max_cls, LPDWORD values, LPDWORD max_value_name,
                                         LPDWORD max_value, LPDWORD sd, PFILETIME ft)
{
    const char *path = fake_path(h);
    if (!path)
        return real_RegQueryInfoKeyA(h, cls, cchcls, res, subkeys, max_subkey, max_cls, values, max_value_name,
                                     max_value, sd, ft);
    EnterCriticalSection(&g_lock);
    Key *k = find_key(path);
    if (cls && cchcls && *cchcls) cls[0] = 0;
    if (cchcls) *cchcls = 0;
    if (subkeys) *subkeys = subkey(path, 0, NULL);
    if (max_subkey) *max_subkey = 255;
    if (max_cls) *max_cls = 0;
    if (values) *values = k ? k->count : 0;
    DWORD mn = 0, mv = 0;
    for (int i = 0; k && i < k->count; i++) {
        mn = max(mn, (DWORD)lstrlenA(k->values[i].name));
        mv = max(mv, k->values[i].size);
    }
    if (max_value_name) *max_value_name = mn;
    if (max_value) *max_value = mv;
    if (sd) *sd = 0;
    if (ft) GetSystemTimeAsFileTime(ft);
    LeaveCriticalSection(&g_lock);
    return ERROR_SUCCESS;
}

LSTATUS WINAPI my_RegCloseKey(HKEY h)
{
    UINT_PTR v = (UINT_PTR)h - FAKE_BASE;
    if (!fake_path(h)) return real_RegCloseKey(h);
    EnterCriticalSection(&g_lock);
    free(g_open[v / 4]);
    g_open[v / 4] = NULL;
    LeaveCriticalSection(&g_lock);
    return ERROR_SUCCESS;
}

/* ---- set-up ---- */

static const struct { const char *name; void *hook; void **real; } HOOKS[] = {
    { "RegOpenKeyExA", my_RegOpenKeyExA, (void **)&real_RegOpenKeyExA },
    { "RegOpenKeyA", my_RegOpenKeyA, (void **)&real_RegOpenKeyA },
    { "RegCreateKeyExA", my_RegCreateKeyExA, (void **)&real_RegCreateKeyExA },
    { "RegCreateKeyA", my_RegCreateKeyA, (void **)&real_RegCreateKeyA },
    { "RegQueryValueExA", my_RegQueryValueExA, (void **)&real_RegQueryValueExA },
    { "RegSetValueExA", my_RegSetValueExA, (void **)&real_RegSetValueExA },
    { "RegDeleteKeyA", my_RegDeleteKeyA, (void **)&real_RegDeleteKeyA },
    { "RegDeleteValueA", my_RegDeleteValueA, (void **)&real_RegDeleteValueA },
    { "RegCloseKey", my_RegCloseKey, (void **)&real_RegCloseKey },
    { "RegEnumKeyExA", my_RegEnumKeyExA, (void **)&real_RegEnumKeyExA },
    { "RegEnumKeyA", my_RegEnumKeyA, (void **)&real_RegEnumKeyA },
    { "RegEnumValueA", my_RegEnumValueA, (void **)&real_RegEnumValueA },
    { "RegQueryInfoKeyA", my_RegQueryInfoKeyA, (void **)&real_RegQueryInfoKeyA },
};

void registry_init(void)
{
    InitializeCriticalSection(&g_lock);
    wsprintfA(g_file, "%s\\registry.ini", g_game);
    HMODULE adv = LoadLibraryA("advapi32.dll");
    for (size_t i = 0; i < ARRAYSIZE(HOOKS); i++) *HOOKS[i].real = (void *)GetProcAddress(adv, HOOKS[i].name);
    load();
}

void registry_hook(HMODULE mod)
{
    for (size_t i = 0; i < ARRAYSIZE(HOOKS); i++) hook_iat(mod, "ADVAPI32.dll", HOOKS[i].name, HOOKS[i].hook, NULL);
}

/* Our function for advapi32!name, or NULL. */
void *registry_proc(const char *name)
{
    if ((UINT_PTR)name < 0x10000) return NULL;
    for (size_t i = 0; i < ARRAYSIZE(HOOKS); i++)
        if (!strcmp(HOOKS[i].name, name)) return HOOKS[i].hook;
    return NULL;
}

/* Sets a value (the settings the port gives the game); with only_new, only if the key has none yet (the defaults an
   installer would have written). */
void registry_put(const char *key, const char *name, DWORD type, const void *data, DWORD size, BOOL only_new)
{
    EnterCriticalSection(&g_lock);
    Key *k = add_key(key);
    Value *v = find_value(k, name);
    if (!v || (!only_new && (v->type != type || v->size != size || memcmp(v->data, data, size)))) {
        set_value(k, name, type, data, size);
        save();
    }
    LeaveCriticalSection(&g_lock);
}

/* A value of ours into data (at most size bytes); FALSE if there is none. */
BOOL registry_get(const char *key, const char *name, void *data, DWORD size)
{
    EnterCriticalSection(&g_lock);
    Value *v = find_value(find_key(key), name);
    if (v) memcpy(data, v->data, v->size < size ? v->size : size);
    LeaveCriticalSection(&g_lock);
    return v != NULL;
}
