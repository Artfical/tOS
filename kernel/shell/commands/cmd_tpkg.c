#include "commands.h"
#include "shell.h"
#include "auth.h"
#include "terminal.h"
#include "string.h"
#include "memory.h"
#include "fsbridge.h"
#include "dns.h"
#include "http.h"
#include "https.h"
#include "sha256.h"
#include "p256.h"
#include "png.h"
#include "build.h"
#include "service.h"
#include "scheduler.h"
#include "tpkg_gui.h"
#include "serial.h"

/* The App Store runs these same routines on a task of its own: what they would print to the terminal is kept as
 * the job's last line instead (gui_mode), and the download's progress as a percentage. */
static int gui_mode, gui_pct;
static char gui_cur[96], gui_what[96];

static void tp_write(const char *s)
{
    if (!gui_mode) { terminal_writestring(s); return; }
    for (; *s; s++) {
        if (*s == '\n') {
            if (gui_cur[0]) { strcpy(gui_what, gui_cur); serial_write("App Store: "); serial_write(gui_cur); serial_write("\n"); }
            gui_cur[0] = 0;
            continue;
        }
        uint32_t n = (uint32_t)strlen(gui_cur);
        if (n < sizeof(gui_cur) - 1) { gui_cur[n] = *s; gui_cur[n + 1] = 0; }
    }
    if (gui_cur[0]) strcpy(gui_what, gui_cur);
}
static void tp_putc(char c) { char t[2] = { c, 0 }; if (gui_mode) tp_write(t); else terminal_putchar(c); }
#define terminal_writestring tp_write
#define terminal_putchar tp_putc

/* tpkg: tOS's package manager. Packages live on update.artfical.com:
 *   GET https://update.artfical.com/pkg/api/list
 *       one "name|version|license|desc|size|sha256|path" line per package
 *   GET http://update.artfical.com<path>
 *       the package: a gzip-compressed ustar archive. It comes over plain HTTP, the way Software
 *       Update fetches the kernel (its SHA-256 came over HTTPS and is checked; TLS in software is
 *       many times slower), and a broken download carries on from where it stopped.
 * A package unpacks into /system/pkg/<name> (on the disk of an installed system), and the
 * commands listed in its tpkg.commands ("name=path inside the package") go on the PATH. */

#define TPKG_HOST       "update.artfical.com"
#define TPKG_PKG_ROOT   "/system/pkg"
#define TPKG_PATH_FILE  "/system/path.tmbl"      /* name=/full/path, read by the shell */
#define TPKG_DB_FILE    "/system/tpkg_db.tmbl"   /* installed: name|version|destdir */
#define TPKG_CACHE_FILE "/system/tpkg_cache.tmbl"/* the last server list */
#define TPKG_SIG_FILE   "/system/tpkg_sigs.tmbl" /* the last signatures: name|version|key id|signature */
#define TPKG_LIST_CAP   (64 * 1024)

/* The keys whose signatures tpkg trusts (ECDSA P-256, the uncompressed point in hex). Every package is signed by the
 * package server; one that is not, or whose signature does not fit, is not installed (tpkg install NAME --unsigned
 * installs it anyway, after a warning). A new key is added here in a new tOS build, so the old one keeps working. */
static const struct { const char *id, *pub; } tpkg_keys[] = {
    { "tos-tpkg-1", "04cf785c5628fe1ba07599109973ee26e292f18beeca5fb9c121a9b60c5a62b2ff59e823a3e761254db458e2b52d5d08a819f0bd97a505fe93efbdbeab4fcdd126" },
};
static char *g_sigs;                  /* the signatures fetched for this install (malloc'd), or 0 */
static int   allow_unsigned;          /* --unsigned */

typedef struct {
    char name[40], version[32], license[32], desc[120], sha[65], path[128], deps[256];   /* deps: comma-separated names */
    uint32_t size;
} tpkg_entry_t;

static void print_uint(uint32_t n)
{
    char b[12];
    int i = 11;
    b[11] = 0;
    if (!n) { terminal_writestring("0"); return; }
    while (n && i) { b[--i] = (char)('0' + n % 10); n /= 10; }
    terminal_writestring(b + i);
}

static void print_uint_to(char *out, uint32_t n)
{
    char b[12];
    int i = 11;
    b[11] = 0;
    if (!n) b[--i] = '0';
    while (n && i) { b[--i] = (char)('0' + n % 10); n /= 10; }
    strcpy(out, b + i);
}

static void print_mb(uint32_t bytes)
{
    print_uint(bytes / 1000000);
    terminal_putchar('.');
    print_uint(bytes / 100000 % 10);
    terminal_writestring(" MB");
}

/* ---- files, through the VFS: /system is the disk on an installed system ---- */

static char *read_whole(const char *path, uint32_t *len)
{
    if (!fsbridge_exists(path)) return 0;
    uint32_t size = fsbridge_size(path);
    char *buf = malloc(size + 1);
    if (!buf) return 0;
    int n = size ? fsbridge_read(path, buf, size, 0) : 0;
    if (n < 0) { free(buf); return 0; }
    buf[n] = 0;
    if (len) *len = (uint32_t)n;
    return buf;
}

/* replaces the file's contents (a write never makes a file shorter) */
static int write_whole(const char *path, const void *data, uint32_t len)
{
    if (fsbridge_exists(path)) fsbridge_delete(path);
    if (fsbridge_create(path) != 0) { serial_write("tpkg: no new file "); serial_write(path); serial_write("\n"); return -1; }
    if (len && fsbridge_write(path, data, len, 0) != (int)len) { serial_write("tpkg: no room for the contents of "); serial_write(path); serial_write("\n"); return -1; }
    return 0;
}

/* every folder of `path` (and `path` itself if `self`), made if missing */
static void mkdir_p(const char *path, int self)
{
    char p[VFS_NAME_LEN];
    strncpy(p, path, sizeof(p) - 1);
    p[sizeof(p) - 1] = 0;
    int n = (int)strlen(p);
    for (int i = 1; i <= n; i++) {
        if (p[i] != '/' && !(self && i == n)) continue;
        char c = p[i];
        p[i] = 0;
        if (!fsbridge_exists(p)) fsbridge_mkdir(p);
        p[i] = c;
    }
}

/* the folder and everything in it */
static void remove_tree(const char *path)
{
    if (fsbridge_is_dir(path)) {
        int n;
        vfs_entry_t *list = fsbridge_list_all(path, &n);
        for (int i = 0; list && i < n; i++) {
            if (!strcmp(list[i].name, ".") || !strcmp(list[i].name, "..")) continue;
            char child[VFS_NAME_LEN];
            strcpy(child, path);
            if (strlen(child) + strlen(list[i].name) + 2 > sizeof(child)) continue;
            strcat(child, "/");
            strcat(child, list[i].name);
            remove_tree(child);
        }
        if (list) free(list);
    }
    fsbridge_delete(path);
}

/* ---- the line files: path.tmbl and the database ---- */

/* drops every line whose value (after '=' or the second '|') starts with `prefix`, or whose
 * key (before '=' or '|') is `key`; then appends `add` if given */
static void edit_lines(const char *file, char sep, const char *key, const char *prefix, const char *add)
{
    uint32_t len = 0;
    char *old = read_whole(file, &len);
    uint32_t cap = len + (add ? strlen(add) : 0) + 2;
    char *out = malloc(cap);
    if (!out) { if (old) free(old); return; }
    uint32_t o = 0;
    for (char *p = old; p && *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        uint32_t ll = (uint32_t)(p - line);
        if (*p) p++;
        if (!ll) continue;
        char *s = 0;
        for (uint32_t i = 0; i < ll; i++) if (line[i] == sep) { s = line + i; break; }
        int drop = 0;
        if (s && key && (uint32_t)(s - line) == strlen(key) && !strncmp(line, key, strlen(key))) drop = 1;
        if (s && prefix) {
            const char *val = s + 1;
            if (sep == '|') { const char *v2 = 0; for (const char *c = val; c < line + ll; c++) if (*c == '|') { v2 = c + 1; break; } val = v2 ? v2 : val; }
            uint32_t pl = (uint32_t)strlen(prefix);
            if ((uint32_t)(line + ll - val) >= pl && !strncmp(val, prefix, pl)) drop = 1;
        }
        if (drop) continue;
        memcpy(out + o, line, ll);
        o += ll;
        out[o++] = '\n';
    }
    if (add) {
        uint32_t al = (uint32_t)strlen(add);
        memcpy(out + o, add, al);
        o += al;
        out[o++] = '\n';
    }
    if (!fsbridge_exists("/system")) fsbridge_mkdir("/system");
    write_whole(file, out, o);
    free(out);
    if (old) free(old);
}

static int db_find(const char *name, char *version, char *destdir)
{
    char *db = read_whole(TPKG_DB_FILE, 0);
    int found = 0;
    for (char *p = db; p && *p && !found;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *a = strchr(line, '|');
        if (!a) continue;
        *a = 0;
        char *b = strchr(a + 1, '|');
        if (!b) continue;
        *b = 0;
        if (strcmp(line, name)) continue;
        if (version) { strncpy(version, a + 1, 31); version[31] = 0; }
        if (destdir) { strncpy(destdir, b + 1, VFS_NAME_LEN - 1); destdir[VFS_NAME_LEN - 1] = 0; }
        found = 1;
    }
    if (db) free(db);
    return found;
}

/* ---- the server ---- */

static int field_copy(char **p, char *out, uint32_t cap)
{
    char *s = *p, *e = s;
    while (*e && *e != '|' && *e != '\n') e++;
    uint32_t n = (uint32_t)(e - s);
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
    *p = *e == '|' ? e + 1 : e;
    return *e == '|';
}

/* the n-th package line of a list (0-based); 0 when there is none */
static int list_entry(const char *list, int n, tpkg_entry_t *e)
{
    const char *p = list;
    for (int i = 0; p && *p; i++) {
        const char *line = p;
        while (*p && *p != '\n') p++;
        uint32_t ll = (uint32_t)(p - line);
        if (*p) p++;
        if (!ll || line[0] == '#') { i--; continue; }
        if (i != n) continue;
        char buf[1024];                               /* (a line cut short would lose the last names of deps) */
        if (ll >= sizeof(buf)) ll = sizeof(buf) - 1;
        memcpy(buf, line, ll);
        buf[ll] = 0;
        char *c = buf, size[16] = "";
        memset(e, 0, sizeof(*e));
        field_copy(&c, e->name, sizeof(e->name));
        field_copy(&c, e->version, sizeof(e->version));
        field_copy(&c, e->license, sizeof(e->license));
        field_copy(&c, e->desc, sizeof(e->desc));
        field_copy(&c, size, sizeof(size));
        field_copy(&c, e->sha, sizeof(e->sha));
        field_copy(&c, e->path, sizeof(e->path));
        field_copy(&c, e->deps, sizeof(e->deps));
        for (char *s = size; *s >= '0' && *s <= '9'; s++) e->size = e->size * 10 + (uint32_t)(*s - '0');
        return 1;
    }
    return 0;
}

static int find_entry(const char *list, const char *name, tpkg_entry_t *e)
{
    for (int i = 0; list_entry(list, i, e); i++) if (!strcmp(e->name, name)) return 1;
    return 0;
}

static int resolve(uint32_t *ip)
{
    int r = dns_resolve(TPKG_HOST, ip);
    if (r == 0) return 0;
    terminal_writestring("tpkg: can't reach " TPKG_HOST " (");
    terminal_writestring(dns_strerror(r));
    terminal_writestring("; check the network)\n");
    return -1;
}

static int header_end(const uint8_t *b, int n)
{
    for (int i = 0; i + 3 < n; i++) if (b[i] == '\r' && b[i + 1] == '\n' && b[i + 2] == '\r' && b[i + 3] == '\n') return i + 4;
    return -1;
}

/* the server's list, saved as the cache; a malloc'd string, or 0 */
static char *fetch_list(uint32_t ip, int quiet)
{
    uint8_t *resp = malloc(TPKG_LIST_CAP);
    if (!resp) return 0;
    /* the build: packages that need a newer tOS (64-bit programs...) are listed only for one */
    char path[48] = "/pkg/api/list?build=", num[12];
    print_uint_to(num, tos_build);
    strcat(path, num);
    int n = https_get(ip, TPKG_HOST, 443, path, resp, TPKG_LIST_CAP - 1);
    int he = n > 12 ? header_end(resp, n) : -1;
    if (n <= 12 || strncmp((char *)resp + 9, "200", 3) || he < 0) {
        if (!quiet) terminal_writestring("tpkg: the package server did not answer\n");
        free(resp);
        return 0;
    }
    uint32_t bl = (uint32_t)(n - he);
    char *list = malloc(bl + 1);
    if (list) {
        memcpy(list, resp + he, bl);
        list[bl] = 0;
        write_whole(TPKG_CACHE_FILE, list, bl);
    }
    free(resp);
    return list;
}

/* the server's signatures for the packages of this build, saved as the cache; a malloc'd string, or 0 */
static char *fetch_sigs(uint32_t ip)
{
    uint8_t *resp = malloc(TPKG_LIST_CAP);
    if (!resp) return 0;
    char path[48] = "/pkg/api/sigs?build=", num[12];
    print_uint_to(num, tos_build);
    strcat(path, num);
    int n = https_get(ip, TPKG_HOST, 443, path, resp, TPKG_LIST_CAP - 1);
    int he = n > 12 ? header_end(resp, n) : -1;
    char *sigs = 0;
    if (n > 12 && !strncmp((char *)resp + 9, "200", 3) && he >= 0) {
        uint32_t bl = (uint32_t)(n - he);
        sigs = malloc(bl + 1);
        if (sigs) { memcpy(sigs, resp + he, bl); sigs[bl] = 0; write_whole(TPKG_SIG_FILE, sigs, bl); }
    }
    free(resp);
    return sigs;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_bytes(const char *h, uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) {
        int a = hex_nibble(h[2 * i]), b = a < 0 ? -1 : hex_nibble(h[2 * i + 1]);
        if (b < 0) return -1;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return 0;
}

/* Is there a signature for this package (name, version, size, sha256) that a trusted key made? 1 yes (the key's id in *key),
 * 0 none listed, -1 one is listed but it does not fit (the package or the signature was changed) */
static int sig_check(const char *sigs, const char *name, const char *version, uint32_t size, const char *sha, const char **key)
{
    char msg[200], num[12];
    strcpy(msg, "tOS-tpkg-v1|"); strcat(msg, name); strcat(msg, "|"); strcat(msg, version); strcat(msg, "|");
    print_uint_to(num, size); strcat(msg, num); strcat(msg, "|"); strcat(msg, sha);
    uint8_t digest[32];
    sha256_hash((const uint8_t *)msg, (uint32_t)strlen(msg), digest);
    int seen = 0;
    for (const char *p = sigs; p && *p;) {
        const char *line = p;
        while (*p && *p != '\n') p++;
        uint32_t ll = (uint32_t)(p - line);
        if (*p) p++;
        char buf[320];
        if (!ll || ll >= sizeof(buf)) continue;
        memcpy(buf, line, ll); buf[ll] = 0;
        char *f[4]; int nf = 0;
        for (char *c = buf; nf < 4;) { f[nf++] = c; while (*c && *c != '|') c++; if (!*c) break; *c++ = 0; }
        if (nf < 4 || strcmp(f[0], name) || strcmp(f[1], version) || strlen(f[3]) != 128) continue;
        seen = 1;
        uint8_t sig[64];
        if (hex_bytes(f[3], sig, 64) != 0) continue;
        for (unsigned k = 0; k < sizeof(tpkg_keys) / sizeof(tpkg_keys[0]); k++) {
            if (strcmp(f[2], tpkg_keys[k].id)) continue;
            uint8_t pub[65];
            if (hex_bytes(tpkg_keys[k].pub, pub, 65) != 0) continue;
            if (ec_ecdsa_verify(EC_CURVE_P256, pub, 65, sig, sig + 32, digest, 32) == 0) { if (key) *key = tpkg_keys[k].id; return 1; }
        }
    }
    return seen ? -1 : 0;
}

static char *cached_or_fetched(uint32_t ip)
{
    char *list = read_whole(TPKG_CACHE_FILE, 0);
    return list ? list : fetch_list(ip, 0);
}

/* ---- downloading ---- */

static uint32_t dl_total, dl_part, dl_shown;

static void on_progress(int received)
{
    uint32_t got = dl_part + (uint32_t)received;
    uint32_t pct = dl_total ? (uint32_t)((uint64_t)got * 100 / dl_total) : 0;
    if (pct > 100) pct = 100;
    if (gui_mode) { gui_pct = (int)pct; return; }
    if (pct >= dl_shown + 10) {
        dl_shown = pct - pct % 10;
        terminal_writestring(" ");
        print_uint(dl_shown);
        terminal_writestring("%");
    }
}

/* the whole file at `path`, `size` bytes, into *data (inside *buf, which the caller frees) */
/* what a try that failed says: the server's status when it answered with an error, or what went wrong on the way */
static void answer_status(int n, const uint8_t *b, char why[48])
{
    why[0] = 0;
    if (n > 12 && !strncmp((const char *)b, "HTTP/1.", 7)) {
        if (b[9] == '2') return;
        strcpy(why, "the server answered ");
        char c[4] = { (char)b[9], (char)b[10], (char)b[11], 0 };
        strcat(why, c);
    } else if (n < 0) strncpy(why, http_strerror(n), 47), why[47] = 0;
}

static int download(uint32_t ip, const char *path, uint32_t size, uint8_t **buf, uint8_t **data)
{
    int cap = (int)size + 32768;
    uint8_t *b = malloc((uint32_t)cap);
    if (!b) { terminal_writestring(" not enough memory\n"); return -1; }
    uint32_t got = 0;
    int he0 = -1;
    dl_total = size; dl_part = 0; dl_shown = 0;
    http_progress = on_progress;
    int failed = 0;                                   /* tries in a row that brought nothing: a pause before the next, longer each time (1, 2, 4, 8 s) */
    char why[48] = "";
    for (int attempt = 0; attempt < 12 && failed < 8 && (he0 < 0 || got < size); attempt++) {
        if (failed) task_sleep(1000u << (failed > 3 ? 3 : failed - 1));
        failed++;
        if (he0 < 0) {
            int n = http_get(ip, TPKG_HOST, 80, path, b, cap);
            answer_status(n, b, why);
            if (n <= 12 || strncmp((char *)b, "HTTP/1.", 7) || strncmp((char *)b + 9, "200", 3)) continue;
            he0 = header_end(b, n);
            if (he0 < 0) continue;
            got = (uint32_t)(n - he0);
            if (got) failed = 0;
        } else {
            /* the rest: read after what is there, then drop the answer's headers */
            uint8_t *dst = b + he0 + got;
            dl_part = got;
            int n = http_get_from(ip, TPKG_HOST, 80, path, got, dst, cap - he0 - (int)got);
            answer_status(n, dst, why);
            if (n <= 12 || strncmp((char *)dst, "HTTP/1.", 7) || strncmp((char *)dst + 9, "206", 3)) continue;
            int he = header_end(dst, n);
            if (he < 0) continue;
            memmove(dst, dst + he, (size_t)(n - he));
            got += (uint32_t)(n - he);
            if (n > he) failed = 0;
        }
    }
    http_progress = 0;
    terminal_putchar('\n');
    if (he0 < 0 || got != size) {
        free(b);
        terminal_writestring("tpkg: the download stopped (");
        terminal_writestring(why[0] ? why : "check the network");
        terminal_writestring("; try again later)\n");
        return -1;
    }
    *buf = b;
    *data = b + he0;
    return 0;
}

static int sha_ok(const uint8_t *d, uint32_t n, const char *want)
{
    uint8_t h[32];
    sha256_hash(d, n, h);
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++)
        if (want[2 * i] != hx[h[i] >> 4] || want[2 * i + 1] != hx[h[i] & 15]) return 0;
    return 1;
}

/* a gzip member -> its contents (malloc'd), or 0 */
static uint8_t *gunzip(const uint8_t *g, uint32_t n, uint32_t *out_len)
{
    if (n < 18 || g[0] != 0x1F || g[1] != 0x8B || g[2] != 8) return 0;
    uint8_t flags = g[3];
    uint32_t o = 10;
    if (flags & 4) { if (o + 2 > n) return 0; o += 2 + (uint32_t)(g[o] | (g[o + 1] << 8)); }   /* FEXTRA */
    if (flags & 8) { while (o < n && g[o]) o++; o++; }                                         /* FNAME */
    if (flags & 16) { while (o < n && g[o]) o++; o++; }                                        /* FCOMMENT */
    if (flags & 2) o += 2;                                                                     /* FHCRC */
    if (o + 8 > n) return 0;
    uint32_t isize = (uint32_t)g[n - 4] | ((uint32_t)g[n - 3] << 8) | ((uint32_t)g[n - 2] << 16) | ((uint32_t)g[n - 1] << 24);
    uint8_t *out = malloc(isize ? isize : 1);
    if (!out) return 0;
    uint32_t got = 0;
    if (inflate_raw_buffer(g + o, n - o - 8, out, isize, &got) != 0 || got != isize) { free(out); return 0; }
    *out_len = got;
    return out;
}

/* the ustar archive's files and folders under `dest`; returns how many files, or -1 */
static int untar(const uint8_t *t, uint32_t n, const char *dest)
{
    int files = 0;
    const uint8_t *longname = 0;                      /* GNU tar: the next entry's name, when it is longer than the header has room for */
    uint32_t longlen = 0;
    for (uint32_t at = 0; at + 512 <= n;) {
        const uint8_t *h = t + at;
        if (!h[0]) break;
        uint32_t size = 0;
        for (int i = 124; i < 136; i++) if (h[i] >= '0' && h[i] <= '7') size = size * 8 + (uint32_t)(h[i] - '0');
        if (h[156] == 'L') {
            if (at + 512 + size > n) return -1;
            longname = h + 512; longlen = size;
            at += 512 + ((size + 511) & ~511u);
            continue;
        }
        char name[VFS_NAME_LEN];
        int k = 0;
        if (longname) {
            while ((uint32_t)k < longlen && longname[k] && k < VFS_NAME_LEN - 1) { name[k] = (char)longname[k]; k++; }
            if ((uint32_t)k < longlen && longname[k]) { terminal_writestring("tpkg: a path in the package is too long\n"); return -1; }
        } else if (!memcmp(h + 257, "ustar\0", 6) && h[345]) {
            for (int i = 0; i < 155 && h[345 + i] && k < VFS_NAME_LEN - 2; i++) name[k++] = (char)h[345 + i];
            name[k++] = '/';
        }
        if (!longname) for (int i = 0; i < 100 && h[i] && k < VFS_NAME_LEN - 1; i++) name[k++] = (char)h[i];
        longname = 0;
        name[k] = 0;
        char *nm = name;
        while (nm[0] == '.' && nm[1] == '/') nm += 2;
        int len = (int)strlen(nm);
        while (len && nm[len - 1] == '/') nm[--len] = 0;
        char full[VFS_NAME_LEN];
        if (strlen(dest) + (uint32_t)len + 2 > sizeof(full)) { terminal_writestring("tpkg: a path in the package is too long\n"); return -1; }
        strcpy(full, dest);
        strcat(full, "/");
        strcat(full, nm);
        char type = (char)h[156];
        if (!len) {
            /* the archive's own "./" */
        } else if (type == '5') {
            mkdir_p(full, 1);
        } else if (type == '0' || type == 0) {
            if (at + 512 + size > n) return -1;
            mkdir_p(full, 0);
            if (write_whole(full, t + at + 512, size) != 0) { terminal_writestring("tpkg: could not write "); terminal_writestring(full); terminal_putchar('\n'); return -1; }
            files++;
            /* a program keeps its execute bits (git looks for them before it runs a helper) */
            uint32_t mode = 0;
            for (int i = 100; i < 107; i++) if (h[i] >= '0' && h[i] <= '7') mode = mode * 8 + (uint32_t)(h[i] - '0');
            if ((mode & 0111) && vfs_chmod_supported(full)) vfs_chmod(full, mode & 0777);
        }
        at += 512 + ((size + 511) & ~511u);
    }
    return files;
}

/* path.tmbl's entry for `cmd`, if there is one */
static int path_entry(const char *cmd, char *out)
{
    char *f = read_whole(TPKG_PATH_FILE, 0);
    int found = 0;
    uint32_t cl = (uint32_t)strlen(cmd);
    for (char *p = f; p && *p && !found;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        if (!strncmp(line, cmd, cl) && line[cl] == '=') {
            strncpy(out, line + cl + 1, VFS_NAME_LEN - 1);
            out[VFS_NAME_LEN - 1] = 0;
            found = 1;
        }
    }
    if (f) free(f);
    return found;
}

/* tpkg.commands in the package: "cmd=path inside it" -> path.tmbl. A command tOS already has
 * (its own, or another package's) is replaced, and the user is told which and how to undo it;
 * the ones that run the shell itself (cd, sudo, tpkg...) stay tOS's. */
/* the package an entry of path.tmbl points into ("/system/pkg/<name>/..."), or 0 */
static const char *owner_of(const char *path, char *out, uint32_t cap)
{
    static const char root[] = TPKG_PKG_ROOT "/";
    if (strncmp(path, root, sizeof(root) - 1)) return 0;
    const char *n = path + sizeof(root) - 1;
    uint32_t k = 0;
    while (n[k] && n[k] != '/' && k + 1 < cap) { out[k] = n[k]; k++; }
    out[k] = 0;
    return k ? out : 0;
}

static void list_add(char *list, uint32_t cap, const char *word)
{
    if (strlen(list) + strlen(word) + 3 >= cap) return;
    if (list[0]) strcat(list, ", ");
    strcat(list, word);
}

/* tpkg.commands in the package: "cmd=path inside it" -> path.tmbl. A command tOS already has
 * (its own, or another package's) is replaced, and the user is told which and how to undo it;
 * the ones that run the shell itself (cd, sudo, tpkg...) stay tOS's. With only_missing, only the
 * commands nobody has are added, quietly (another package was removed); returns how many. */
static int register_commands_ex(const char *name, const char *destdir, int only_missing)
{
    char f[VFS_NAME_LEN];
    strcpy(f, destdir);
    strcat(f, "/tpkg.commands");
    char *c = read_whole(f, 0);
    int n = 0, shown = 0;
    static char replaced[1024], kept[256], restored[512];
    /* commands taken from other packages, per package (node, npm and npx from another Node) */
    static char owner[4][40], took[4][256];
    int owners = 0;
    replaced[0] = kept[0] = restored[0] = 0;
    for (char *p = c; p && *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *eq = strchr(line, '=');
        if (!eq || eq == line) continue;
        *eq = 0;
        if (shell_keeps_builtin(line)) {
            if (!only_missing) list_add(kept, sizeof(kept), line);
            continue;
        }
        char old[VFS_NAME_LEN], who[40];
        int had = path_entry(line, old);
        if (only_missing) {
            if (had) continue;
            list_add(restored, sizeof(restored), line);
        } else if (had && strncmp(old, destdir, strlen(destdir))) {
            if (owner_of(old, who, sizeof(who)) && strcmp(who, name)) {
                int k = 0;
                while (k < owners && strcmp(owner[k], who)) k++;
                if (k == owners && owners < 4) { strcpy(owner[owners], who); took[owners][0] = 0; owners++; }
                if (k < owners) list_add(took[k], sizeof(took[k]), line);
            } else {
                list_add(replaced, sizeof(replaced), line);
            }
        } else if (!had && shell_is_builtin(line)) {
            list_add(replaced, sizeof(replaced), line);
        }
        char add[VFS_NAME_LEN + 64];
        strcpy(add, line);
        strcat(add, "=");
        strcat(add, destdir);
        strcat(add, "/");
        strcat(add, eq + 1);
        edit_lines(TPKG_PATH_FILE, '=', line, 0, add);
        if (!only_missing && shown < 12) { terminal_writestring("  "); terminal_writestring(line); shown++; }
        n++;
    }
    if (c) free(c);
    if (only_missing) {
        if (restored[0]) {
            terminal_writestring("  ");
            terminal_writestring(restored);
            terminal_writestring(" come from ");
            terminal_writestring(name);
            terminal_writestring(" again\n");
        }
        return n;
    }
    if (n > shown) { terminal_writestring("  ... "); print_uint((uint32_t)n); terminal_writestring(" commands"); }
    if (n) terminal_writestring("  (on the PATH)\n");
    for (int k = 0; k < owners; k++) {
        terminal_writestring("\nNote: ");
        terminal_writestring(took[k]);
        terminal_writestring(" came from the package ");
        terminal_writestring(owner[k]);
        terminal_writestring(", which is installed too;\nfrom now on they belong to ");
        terminal_writestring(name);
        terminal_writestring(". To have ");
        terminal_writestring(owner[k]);
        terminal_writestring("'s back: sudo tpkg remove ");
        terminal_writestring(name);
        terminal_writestring(" (or install ");
        terminal_writestring(owner[k]);
        terminal_writestring(" again)\n");
    }
    if (replaced[0]) {
        terminal_writestring("\nWarning: this package changes commands that already existed:\n  ");
        terminal_writestring(replaced);
        terminal_writestring("\nThey now run the package's versions. To undo this, uninstall the package:\n  sudo tpkg remove ");
        terminal_writestring(name);
        terminal_putchar('\n');
    }
    if (kept[0]) {
        terminal_writestring("Kept tOS's own ");
        terminal_writestring(kept);
        terminal_writestring(" (the shell needs them).\n");
    }
    return n;
}

static int register_commands(const char *name, const char *destdir)
{
    return register_commands_ex(name, destdir, 0);
}

/* after a removal: the other installed packages get back the commands nobody has now */
static void restore_commands(void)
{
    char *db = read_whole(TPKG_DB_FILE, 0);
    for (char *p = db; p && *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *a = strchr(line, '|');
        if (!a) continue;
        *a = 0;
        char *b = strchr(a + 1, '|');
        if (!b) continue;
        register_commands_ex(line, b + 1, 1);
    }
    if (db) free(db);
}

/* ---- the subcommands ---- */

static void tpkg_list_installed(void)
{
    char *db = read_whole(TPKG_DB_FILE, 0);
    if (!db || !db[0]) { terminal_writestring("No packages installed.\n"); if (db) free(db); return; }
    for (char *p = db; *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *a = strchr(line, '|');
        if (!a) continue;
        *a = 0;
        char *b = strchr(a + 1, '|');
        if (b) *b = 0;
        terminal_writestring(line);
        terminal_writestring("  ");
        terminal_writestring(a + 1);
        if (b) { terminal_writestring("  "); terminal_writestring(b + 1); }
        terminal_putchar('\n');
    }
    free(db);
}

static void print_list(const char *list)
{
    tpkg_entry_t e;
    int any = 0;
    for (int i = 0; list_entry(list, i, &e); i++) {
        any = 1;
        char ver[32];
        int have = db_find(e.name, ver, 0);
        terminal_writestring(e.name);
        terminal_writestring("  ");
        terminal_writestring(e.version);
        terminal_writestring("  ");
        print_mb(e.size);
        if (have) {
            terminal_writestring("  [installed "); terminal_writestring(ver);
            if (strcmp(ver, e.version)) terminal_writestring(" - older: sudo tpkg upgrade");
            terminal_writestring("]");
        }
        terminal_writestring("\n    ");
        terminal_writestring(e.desc);
        if (e.license[0]) { terminal_writestring(" ("); terminal_writestring(e.license); terminal_writestring(")"); }
        terminal_putchar('\n');
    }
    if (!any) terminal_writestring("The server has no packages.\n");
}

static int install_depth;

/* installs a package after what it depends on; 1 = installed */
static int tpkg_install(uint32_t ip, const char *name, const char *list)
{
    tpkg_entry_t e;
    if (!find_entry(list, name, &e)) {
        terminal_writestring("tpkg: no package called ");
        terminal_writestring(name);
        terminal_writestring(" (see: tpkg look)\n");
        return 0;
    }
    if (e.deps[0]) {
        char deps[sizeof(e.deps)];
        strcpy(deps, e.deps);
        for (char *t = deps; *t;) {
            char *end = t;
            while (*end && *end != ',') end++;
            char more = *end;
            *end = 0;
            if (*t && !db_find(t, 0, 0)) {
                tpkg_entry_t d;
                if (!find_entry(list, t, &d) || install_depth > 6) {
                    terminal_writestring("tpkg: "); terminal_writestring(e.name);
                    terminal_writestring(" needs "); terminal_writestring(t);
                    terminal_writestring(", which the server does not have\n");
                    return 0;
                }
                terminal_writestring(e.name); terminal_writestring(" needs "); terminal_writestring(t);
                terminal_writestring(": installing it first\n");
                install_depth++;
                int ok = tpkg_install(ip, t, list);
                install_depth--;
                if (!ok) {
                    terminal_writestring("tpkg: "); terminal_writestring(t);
                    terminal_writestring(" could not be installed, so "); terminal_writestring(e.name);
                    terminal_writestring(" was not\n");
                    return 0;
                }
            }
            if (!more) break;
            t = end + 1;
        }
    }
    if (strlen(e.sha) != 64 || !e.size || e.path[0] != '/') { terminal_writestring("tpkg: the server's entry for it is incomplete\n"); return 0; }
    terminal_writestring("Downloading ");
    terminal_writestring(e.name);
    terminal_writestring(" ");
    terminal_writestring(e.version);
    terminal_writestring(" (");
    print_mb(e.size);
    terminal_writestring(")");
    uint8_t *buf, *data;
    if (download(ip, e.path, e.size, &buf, &data) != 0) return 0;
    if (!sha_ok(data, e.size, e.sha)) {                 /* damaged on the way: once more from the start */
        free(buf);
        terminal_writestring("tpkg: the download is damaged (checksum); downloading it again");
        if (download(ip, e.path, e.size, &buf, &data) != 0) return 0;
    }
    if (!sha_ok(data, e.size, e.sha)) { free(buf); terminal_writestring("tpkg: the download is damaged (checksum); nothing was installed\n"); return 0; }
    {                                              /* the signature: made by the package server's key over name, version, size and checksum */
        if (!g_sigs) g_sigs = fetch_sigs(ip);
        const char *kid = 0;
        int sc = g_sigs ? sig_check(g_sigs, e.name, e.version, e.size, e.sha, &kid) : 0;
        if (sc == 1) { terminal_writestring("Signature: valid ("); terminal_writestring(kid); terminal_writestring(")\n"); }
        else if (allow_unsigned) terminal_writestring("tpkg: WARNING: no valid signature; installing it anyway (--unsigned)\n");
        else {
            free(buf);
            terminal_writestring(sc < 0 ? "tpkg: the signature of this package does not fit it (it was changed?); nothing was installed\n"
                                        : "tpkg: this package is not signed by tOS (or the signatures could not be fetched); nothing was installed\n(tpkg install NAME --unsigned installs it anyway)\n");
            return 0;
        }
    }

    terminal_writestring("Unpacking...\n");
    uint32_t tlen = 0;
    uint8_t *tar = gunzip(data, e.size, &tlen);
    free(buf);
    if (!tar) { terminal_writestring("tpkg: the package could not be unpacked (not enough memory, or not a .tar.gz)\n"); return 0; }

    char dest[VFS_NAME_LEN];
    strcpy(dest, TPKG_PKG_ROOT "/");
    strcat(dest, e.name);
    char oldv[32], olddir[VFS_NAME_LEN];
    if (db_find(e.name, oldv, olddir)) {                     /* an older version goes first */
        edit_lines(TPKG_PATH_FILE, '=', 0, olddir, 0);
        remove_tree(olddir);
    }
    if (fsbridge_exists(dest)) remove_tree(dest);
    mkdir_p(dest, 1);
    int files = untar(tar, tlen, dest);
    free(tar);
    if (files < 0) { remove_tree(dest); terminal_writestring("tpkg: installing failed; nothing was kept\n"); return 0; }

    char line[VFS_NAME_LEN + 80];
    strcpy(line, e.name); strcat(line, "|"); strcat(line, e.version); strcat(line, "|"); strcat(line, dest);
    edit_lines(TPKG_DB_FILE, '|', e.name, 0, line);
    terminal_writestring("Installed ");
    terminal_writestring(e.name);
    terminal_writestring(" ");
    terminal_writestring(e.version);
    terminal_writestring(" in ");
    terminal_writestring(dest);
    terminal_writestring(" (");
    print_uint((uint32_t)files);
    terminal_writestring(" files)\n");
    register_commands(e.name, dest);
    {
        /* tpkg.services: "name|command line|description" per line; tpkg.message: what the package wants said */
        char f[VFS_NAME_LEN];
        strcpy(f, dest); strcat(f, "/tpkg.services");
        char *sv = read_whole(f, 0);
        for (char *q = sv; q && *q;) {
            char *line = q;
            while (*q && *q != '\n') q++;
            if (*q) *q++ = 0;
            if (!line[0] || service_register(line, dest) != 0) continue;
            char *bar = strchr(line, '|');
            if (bar) *bar = 0;
            terminal_writestring("  service ");
            terminal_writestring(line);
            terminal_writestring("  (sudo service start ");
            terminal_writestring(line);
            terminal_writestring(", sudo service enable ");
            terminal_writestring(line);
            terminal_writestring(" to start it with tOS; Settings > Services)\n");
        }
        if (sv) free(sv);
        strcpy(f, dest); strcat(f, "/tpkg.message");
        char *msg = read_whole(f, 0);
        if (msg && msg[0]) { terminal_putchar('\n'); terminal_writestring(msg); if (msg[strlen(msg) - 1] != '\n') terminal_putchar('\n'); }
        if (msg) free(msg);
    }
    return 1;
}

/* the installed packages that need `name` (their tpkg.depends lists it), comma-separated into out */
static void needed_by(const char *name, char *out, uint32_t cap)
{
    out[0] = 0;
    char *db = read_whole(TPKG_DB_FILE, 0);
    for (char *p = db; p && *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *a = strchr(line, '|');
        if (!a) continue;
        *a = 0;
        char *b = strchr(a + 1, '|');
        if (!b || !strcmp(line, name)) continue;
        char f[VFS_NAME_LEN];
        strcpy(f, b + 1);
        strcat(f, "/tpkg.depends");
        char *d = read_whole(f, 0);
        for (char *q = d; q && *q;) {
            char *w = q;
            while (*q && *q != '\n') q++;
            if (*q) *q++ = 0;
            if (!strcmp(w, name)) { list_add(out, cap, line); break; }
        }
        if (d) free(d);
    }
    if (db) free(db);
}

static void tpkg_remove(const char *name, int force)
{
    char ver[32], dir[VFS_NAME_LEN];
    if (!db_find(name, ver, dir)) { terminal_writestring("tpkg: "); terminal_writestring(name); terminal_writestring(" is not installed\n"); return; }
    char users[160];
    needed_by(name, users, sizeof(users));
    if (users[0] && !force) {
        terminal_writestring("tpkg: "); terminal_writestring(name);
        terminal_writestring(" is needed by ");
        terminal_writestring(users);
        terminal_writestring("; remove that first (or: sudo tpkg remove ");
        terminal_writestring(name);
        terminal_writestring(" --force)\n");
        return;
    }
    service_unregister_package(name);                      /* its services stop and go */
    edit_lines(TPKG_PATH_FILE, '=', 0, dir, 0);
    remove_tree(dir);
    edit_lines(TPKG_DB_FILE, '|', name, 0, 0);
    terminal_writestring("Removed ");
    terminal_writestring(name);
    terminal_putchar('\n');
    restore_commands();
}

/* the installed packages the server has a different version of: "git 2.56.0 -> 2.56.0-2" */
static void print_outdated(const char *list)
{
    char *db = read_whole(TPKG_DB_FILE, 0);
    int any = 0;
    for (char *p = db; p && *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *a = strchr(line, '|');
        if (!a) continue;
        *a = 0;
        char *b = strchr(a + 1, '|');
        if (b) *b = 0;
        tpkg_entry_t e;
        if (!find_entry(list, line, &e) || !strcmp(e.version, a + 1)) continue;
        if (!any) terminal_writestring("\nNewer versions of what is installed:\n");
        any = 1;
        terminal_writestring("  "); terminal_writestring(line);
        terminal_writestring("  "); terminal_writestring(a + 1);
        terminal_writestring(" -> "); terminal_writestring(e.version);
        terminal_putchar('\n');
    }
    if (any) terminal_writestring("Install them with: sudo tpkg upgrade\n");
    if (db) free(db);
}

static void tpkg_upgrade(uint32_t ip)
{
    char *list = fetch_list(ip, 0);
    if (!list) return;
    char *db = read_whole(TPKG_DB_FILE, 0);
    int any = 0;
    for (char *p = db; p && *p;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        char *a = strchr(line, '|');
        if (!a) continue;
        *a = 0;
        char *b = strchr(a + 1, '|');
        if (b) *b = 0;
        tpkg_entry_t e;
        if (!find_entry(list, line, &e) || !strcmp(e.version, a + 1)) continue;
        any = 1;
        tpkg_install(ip, line, list);
    }
    if (!any) terminal_writestring("Everything is up to date.\n");
    if (db) free(db);
    free(list);
}

/* ---- looking things up (no root): info, search, which ---- */

/* the last server list, or one fetched when there is none yet; a malloc'd string, or 0 */
static char *list_for_query(void)
{
    char *list = read_whole(TPKG_CACHE_FILE, 0);
    if (list) return list;
    uint32_t ip;
    if (resolve(&ip) != 0) return 0;
    return fetch_list(ip, 0);
}

static void print_field(const char *label, const char *value)
{
    terminal_writestring(label);
    terminal_writestring(value);
    terminal_putchar('\n');
}

static char lower_c(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* does `hay` contain `needle`, ignoring case */
static int contains_i(const char *hay, const char *needle)
{
    uint32_t nl = (uint32_t)strlen(needle);
    for (; *hay; hay++) {
        uint32_t k = 0;
        while (k < nl && hay[k] && lower_c(hay[k]) == lower_c(needle[k])) k++;
        if (k == nl) return 1;
    }
    return 0;
}

static void tpkg_info(const char *name)
{
    tpkg_entry_t e;
    char ver[32], dir[VFS_NAME_LEN];
    int have = db_find(name, ver, dir);
    char *list = list_for_query();
    int on_server = list && find_entry(list, name, &e);
    if (!have && !on_server) {
        terminal_writestring("tpkg: no package named ");
        terminal_writestring(name);
        terminal_writestring(list ? " (tpkg look lists them)\n" : "\n");
        if (list) free(list);
        return;
    }
    print_field("Package:     ", name);
    if (on_server) {
        print_field("Version:     ", e.version);
        if (e.license[0]) print_field("License:     ", e.license);
        print_field("About:       ", e.desc);
        terminal_writestring("Download:    ");
        print_mb(e.size);
        terminal_putchar('\n');
        if (e.deps[0]) print_field("Needs:       ", e.deps);
        {
            char *sg = read_whole(TPKG_SIG_FILE, 0);
            const char *kid = 0;
            int sc = sg ? sig_check(sg, e.name, e.version, e.size, e.sha, &kid) : 0;
            print_field("Signature:   ", sc == 1 ? "signed by tOS (checked when installing)" : sc < 0 ? "the server's signature does not fit" : "not known yet (tpkg install checks it)");
            if (sg) free(sg);
        }
    }
    if (have) {
        char users[160];
        needed_by(name, users, sizeof(users));
        if (users[0]) print_field("Needed by:   ", users);
    }
    if (have) {
        terminal_writestring("Installed:   ");
        terminal_writestring(ver);
        terminal_writestring(" in ");
        terminal_writestring(dir);
        if (on_server && strcmp(ver, e.version)) {
            terminal_writestring("  (newer on the server: ");
            terminal_writestring(e.version);
            terminal_writestring("; sudo tpkg upgrade)");
        }
        terminal_putchar('\n');
    } else {
        terminal_writestring("Installed:   no (sudo tpkg install ");
        terminal_writestring(name);
        terminal_writestring(")\n");
    }
    if (have) {
        char f[VFS_NAME_LEN];
        strcpy(f, dir);
        strcat(f, "/tpkg.commands");
        char *c = read_whole(f, 0);
        int first = 1;
        for (char *p = c; p && *p;) {
            char *line = p;
            while (*p && *p != '\n') p++;
            if (*p) *p++ = 0;
            char *eq = strchr(line, '=');
            if (!eq || eq == line) continue;
            *eq = 0;
            char cur[VFS_NAME_LEN], who[40];
            terminal_writestring(first ? "Commands:    " : "             ");
            first = 0;
            terminal_writestring(line);
            if (path_entry(line, cur) && owner_of(cur, who, sizeof(who)) && strcmp(who, name)) {
                terminal_writestring("  (now runs ");
                terminal_writestring(who);
                terminal_writestring("'s)");
            } else if (!path_entry(line, cur)) {
                terminal_writestring("  (not on the PATH: tOS's own command wins)");
            }
            terminal_putchar('\n');
        }
        if (c) free(c);
    }
    if (list) free(list);
}

static void tpkg_search(const char *text)
{
    char *list = list_for_query();
    if (!list) return;
    tpkg_entry_t e;
    int found = 0;
    for (int i = 0; list_entry(list, i, &e); i++) {
        if (!contains_i(e.name, text) && !contains_i(e.desc, text)) continue;
        found++;
        terminal_writestring(e.name);
        terminal_writestring("  ");
        terminal_writestring(e.version);
        terminal_writestring("\n    ");
        terminal_writestring(e.desc);
        terminal_putchar('\n');
    }
    if (!found) terminal_writestring("Nothing matches.\n");
    free(list);
}

/* which package a command comes from */
static void tpkg_which(const char *cmd)
{
    char path[VFS_NAME_LEN], who[40];
    if (!path_entry(cmd, path)) {
        terminal_writestring(cmd);
        terminal_writestring(": not a command from a package\n");
        return;
    }
    terminal_writestring(cmd);
    terminal_writestring(" -> ");
    terminal_writestring(path);
    if (owner_of(path, who, sizeof(who))) {
        terminal_writestring("  (package ");
        terminal_writestring(who);
        terminal_writestring(")");
    }
    terminal_putchar('\n');
}


/* ---- for the App Store ---- */

static tpkg_app_t gui_apps[TPKG_GUI_MAX];
static int gui_napps;
static unsigned gui_gen;
static tpkg_job_t gui_job;
static int gui_op;
static char gui_name[40];

int tpkg_gui_apps(const tpkg_app_t **list) { *list = gui_apps; return gui_napps; }
unsigned tpkg_gui_gen(void) { return gui_gen; }
const tpkg_job_t *tpkg_gui_job(void)
{
    if (gui_job.state == TPKG_WORKING) { gui_job.pct = gui_pct; strcpy(gui_job.what, gui_what); }
    return &gui_job;
}

/* one line of the store list: name|title|category|icon|command|description|shot1,shot2 and the long text after a tab-less 8th field */
static void store_parse(const char *store, const char *list)
{
    int n = 0;
    for (const char *p = store; p && *p && n < TPKG_GUI_MAX;) {
        const char *line = p;
        while (*p && *p != '\n') p++;
        uint32_t ll = (uint32_t)(p - line);
        if (*p) p++;
        if (!ll || line[0] == '#') continue;
        char buf[1024];
        if (ll >= sizeof(buf)) ll = sizeof(buf) - 1;
        memcpy(buf, line, ll);
        buf[ll] = 0;
        char *c = buf, shots[300] = "";
        tpkg_app_t *a = &gui_apps[n];
        memset(a, 0, sizeof(*a));
        field_copy(&c, a->name, sizeof(a->name));
        field_copy(&c, a->title, sizeof(a->title));
        field_copy(&c, a->category, sizeof(a->category));
        field_copy(&c, a->icon, sizeof(a->icon));
        field_copy(&c, a->command, sizeof(a->command));
        field_copy(&c, a->desc, sizeof(a->desc));
        field_copy(&c, shots, sizeof(shots));
        field_copy(&c, a->text, sizeof(a->text));
        tpkg_entry_t e;
        if (!find_entry(list, a->name, &e)) continue;       /* in the store, but not built for this tOS */
        strcpy(a->version, e.version);
        a->size = e.size;
        for (char *q = shots; *q && a->nshots < TPKG_GUI_SHOTS;) {
            char *end = q;
            while (*end && *end != ',') end++;
            char more = *end;
            *end = 0;
            if (*q && strlen(q) < sizeof(a->shots[0])) strcpy(a->shots[a->nshots++], q);
            if (!more) break;
            q = end + 1;
        }
        char iv[32];
        if (db_find(a->name, iv, 0)) {
            a->installed = 1;
            strcpy(a->inst_version, iv);
            a->update = strcmp(iv, e.version) != 0;
        }
        n++;
    }
    gui_napps = n;
    gui_gen++;
}

static char *get_text(uint32_t ip, const char *host, const char *path)
{
    uint8_t *resp = malloc(TPKG_LIST_CAP);
    if (!resp) return 0;
    int n = https_get(ip, host, 443, path, resp, TPKG_LIST_CAP - 1);
    int he = n > 12 ? header_end(resp, n) : -1;
    char *out = 0;
    if (n > 12 && !strncmp((char *)resp + 9, "200", 3) && he >= 0) {
        uint32_t bl = (uint32_t)(n - he);
        out = malloc(bl + 1);
        if (out) { memcpy(out, resp + he, bl); out[bl] = 0; }
    }
    free(resp);
    return out;
}

static void gui_task(void)
{
    auth_saved_t saved;
    auth_become(0, 0, &saved);
    gui_mode = 1; gui_pct = 0; gui_cur[0] = 0; gui_what[0] = 0;
    int ok = 0;
    uint32_t ip;
    if (gui_op == TPKG_OP_REMOVE) {
        char ver[32], dir[VFS_NAME_LEN];
        if (db_find(gui_name, ver, dir)) { tpkg_remove(gui_name, 0); ok = !db_find(gui_name, 0, 0); }
        if (!ok && !gui_what[0]) strcpy(gui_what, "It could not be removed.");
        char *list = read_whole(TPKG_CACHE_FILE, 0);
        char *store = read_whole("/system/tpkg_store.tmbl", 0);
        if (list && store) store_parse(store, list);
        if (list) free(list);
        if (store) free(store);
    } else if (dns_resolve(TPKG_HOST, &ip) != 0) {
        strcpy(gui_what, "No connection to update.artfical.com. Check the network.");
    } else {
        char tmp[64];
        strcpy(tmp, "Looking for apps...");
        strcpy(gui_what, tmp);
        char *list = fetch_list(ip, 1);
        char *store = 0;                                   /* the store's list: from apps.artfical.com, or else from the package server */
        {
            uint32_t aip;
            if (dns_resolve("apps.artfical.com", &aip) == 0) store = get_text(aip, "apps.artfical.com", "/store.txt");
            if (!store) store = get_text(ip, TPKG_HOST, "/pkg/api/store");
        }
        if (store) write_whole("/system/tpkg_store.tmbl", store, (uint32_t)strlen(store));
        else store = read_whole("/system/tpkg_store.tmbl", 0);
        if (!list || !store) strcpy(gui_what, "The app list could not be fetched.");
        else {
            ok = 1;
            if (gui_op == TPKG_OP_INSTALL) {
                gui_what[0] = 0;
                ok = tpkg_install(ip, gui_name, list);
                if (g_sigs) { free(g_sigs); g_sigs = 0; }
                if (!ok && !gui_what[0]) strcpy(gui_what, "It could not be installed.");
            }
            if (ok || gui_op == TPKG_OP_REFRESH || gui_op == TPKG_OP_INSTALL) {
                int keep = ok;
                store_parse(store, list);
                ok = keep || gui_op == TPKG_OP_REFRESH;
                if (gui_op == TPKG_OP_REFRESH) gui_what[0] = 0;
            }
        }
        if (list) free(list);
        if (store) free(store);
    }
    gui_mode = 0;
    auth_restore(&saved);
    gui_job.pct = ok ? 100 : gui_pct;
    strcpy(gui_job.what, gui_what);
    gui_job.state = ok ? TPKG_DONE : TPKG_FAILED;
    task_exit();
}

int tpkg_gui_start(int op, const char *name)
{
    if (gui_job.state == TPKG_WORKING) return -1;
    gui_job.state = TPKG_WORKING;
    gui_job.op = op; gui_job.pct = 0;
    strncpy(gui_job.name, name ? name : "", sizeof(gui_job.name) - 1);
    gui_job.what[0] = 0;
    gui_op = op;
    strncpy(gui_name, name ? name : "", sizeof(gui_name) - 1);
    if (task_spawn(gui_task, "appstore") < 0) { gui_job.state = TPKG_FAILED; strcpy(gui_job.what, "Could not start."); return -1; }
    return 0;
}

void cmd_tpkg(int argc, char **args)
{
    if (argc < 2) {
        terminal_writestring(
            "usage: tpkg <subcommand>\n"
            "  list             installed packages\n"
            "  look             the packages on " TPKG_HOST "\n"
            "  info <name>      what a package is, its version, and the commands it brings\n"
            "  search <text>    packages whose name or description has the text\n"
            "  which <command>  the package a command comes from\n"
            "  update           refresh that list\n"
            "  install <name>   install a package (its commands go on the PATH)\n"
            "  remove <name>    uninstall a package (not while another needs it)\n"
            "  upgrade          install newer versions of what is installed\n");
        return;
    }
    /* everything that changes the system is for root */
    if (strcmp(args[1], "list") && strcmp(args[1], "look") && strcmp(args[1], "info") &&
        strcmp(args[1], "search") && strcmp(args[1], "which") && !auth_is_root()) {
        terminal_writestring("tpkg: permission denied: package management needs root (try: sudo tpkg ");
        terminal_writestring(args[1]);
        terminal_writestring(" ...)\n");
        return;
    }
    if (!strcmp(args[1], "list")) { tpkg_list_installed(); return; }
    if (!strcmp(args[1], "info")) {
        if (argc < 3) { terminal_writestring("usage: tpkg info <name>\n"); return; }
        tpkg_info(args[2]);
        return;
    }
    if (!strcmp(args[1], "search")) {
        if (argc < 3) { terminal_writestring("usage: tpkg search <text>\n"); return; }
        tpkg_search(args[2]);
        return;
    }
    if (!strcmp(args[1], "which")) {
        if (argc < 3) { terminal_writestring("usage: tpkg which <command>\n"); return; }
        tpkg_which(args[2]);
        return;
    }
    if (!strcmp(args[1], "remove")) {
        if (argc < 3) { terminal_writestring("usage: tpkg remove <name> [--force]\n"); return; }
        tpkg_remove(args[2], argc > 3 && !strcmp(args[3], "--force"));
        return;
    }
    uint32_t ip;
    if (resolve(&ip) != 0) return;
    if (!strcmp(args[1], "look") || !strcmp(args[1], "update")) {
        char *list = !strcmp(args[1], "look") ? cached_or_fetched(ip) : fetch_list(ip, 0);
        if (list) {
            print_list(list);
            if (!strcmp(args[1], "update")) print_outdated(list);
            free(list);
        }
    } else if (!strcmp(args[1], "install")) {
        if (argc < 3) { terminal_writestring("usage: tpkg install <name> [--unsigned]\n"); return; }
        char *list = fetch_list(ip, 0);
        if (!list) return;
        allow_unsigned = argc > 3 && !strcmp(args[3], "--unsigned");
        tpkg_install(ip, args[2], list);
        allow_unsigned = 0;
        if (g_sigs) { free(g_sigs); g_sigs = 0; }
        free(list);
    } else if (!strcmp(args[1], "upgrade")) {
        tpkg_upgrade(ip);
        if (g_sigs) { free(g_sigs); g_sigs = 0; }
    } else {
        terminal_writestring("tpkg: unknown subcommand (try: list, look, info, search, which, update, install, remove, upgrade)\n");
    }
}
