/* The tFS driver, unchanged, on an image file:
 *   tfsk_fuzz IMG fuzz SEED OPS [MB]   formats it, does random things checked against a model in memory, prints the tree the model has
 *   tfsk_fuzz IMG list                 mounts it (an old volume is checked and changed to version 2) and prints the tree that is there
 *   tfsk_fuzz IMG fault SEED OPS       does random things while one read or write in 150 fails (then: tfsk_check.py IMG --faults)
 *   tfsk_fuzz IMG empty                removes everything and prints how many blocks are free
 * Files are kept below MB megabytes in all (default: more than there is, so the disk gets full). -DOLD: the driver of version 1, which cannot
 * remove folders. tfsk_check.py looks at the image afterwards, on its own. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "vfs.h"
#include "ata.h"
#include "tfsk.h"

ata_device_t ata_devices[ATA_MAX_DEVICES];
int ata_device_count;
static int img;
static vfs_ops_t *ops;
static void *ctx;

static int faults;
static uint32_t fs_rand = 7;
static int fails(void) { fs_rand = fs_rand * 1103515245u + 12345u; return faults && fs_rand / 65536 % 150 == 0; }
int ata_read_sectors(ata_device_t *d, uint64_t lba, uint32_t n, void *b) { (void)d; if (fails()) { memset(b, 0x5A, n * 512); return -1; } return pread(img, b, n * 512, (off_t)lba * 512) == (ssize_t)(n * 512) ? 0 : -1; }
int ata_write_sectors(ata_device_t *d, uint64_t lba, uint32_t n, const void *b) { (void)d; if (fails()) return -1; return pwrite(img, b, n * 512, (off_t)lba * 512) == (ssize_t)(n * 512) ? 0 : -1; }
int ata_flush(ata_device_t *d) { (void)d; return 0; }
void *kcalloc(size_t n, size_t m) { return calloc(n, m); }
void serial_write(const char *s) { (void)s; }
void klog_write(const char *s) { fputs(s, stderr); }
void sprintf_u32(char *o, uint32_t v) { sprintf(o, "%u", v); }
uint32_t task_get_ticks(void) { return 1; }
uint32_t fs_unix_time(void) { return 1798250000u; }
uint32_t auth_uid(void) { return 1000; }
uint32_t auth_gid(void) { return 1000; }
int vfs_mount(const char *p, vfs_ops_t *o, void *d) { (void)p; ops = o; ctx = d; return 0; }

typedef struct { char path[120]; int dir; uint8_t *data; uint32_t size; } node_t;
#define MAXN 400
static node_t node[MAXN];
static int nn;
static uint64_t total, limit = ~0ull;

#define DIE(...) do { fprintf(stderr, "FUZZ FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } while (0)
static uint32_t rs = 1;
static uint32_t rnd(uint32_t n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs % n; }

static uint64_t hash(const uint8_t *d, uint32_t n) { uint64_t h = 1469598103934665603ull; for (uint32_t i = 0; i < n; i++) h = (h ^ d[i]) * 1099511628211ull; return h; }
static int find(const char *p) { for (int i = 0; i < nn; i++) if (!strcmp(node[i].path, p)) return i; return -1; }
static int kids(int i) { size_t l = strlen(node[i].path); for (int k = 0; k < nn; k++) if (!strncmp(node[k].path, node[i].path, l) && node[k].path[l] == '/') return 1; return 0; }
static void gone(int i) { total -= node[i].size; free(node[i].data); node[i] = node[--nn]; }
static int pick(int dir) { for (int t = 0; t < 50 && nn; t++) { int i = (int)rnd((uint32_t)nn); if (node[i].dir == dir) return i; } return -1; }

static void fresh(char *out)
{
    int d = rnd(4) ? pick(1) : -1;
    if (d >= 0 && strlen(node[d].path) > 90) d = -1;
    snprintf(out, 120, "%s/n%u", d >= 0 ? node[d].path : "", rnd(60));
}

static void append(int i, int fd, uint32_t len)
{
    uint8_t *b = malloc(len);
    for (uint32_t k = 0; k < len; k++) b[k] = (uint8_t)(rs >> (k % 24)) ^ (uint8_t)k;
    uint32_t done = 0;
    while (done < len) {
        uint32_t part = len - done > 65536 ? 65536 : len - done;
        int w = ops->write(ctx, fd, b + done, part);
        if (w <= 0) break;                                   /* full */
        done += (uint32_t)w;
        if ((uint32_t)w < part) break;
    }
    node[i].data = realloc(node[i].data, node[i].size + len + 1);
    memcpy(node[i].data + node[i].size, b, done);
    node[i].size += done; total += done;
    free(b);
}

static void compare(int i, int fd, const char *when)
{
    uint8_t *b = malloc(node[i].size + 10);
    uint32_t got = 0;
    for (int r; (r = ops->read(ctx, fd, b + got, node[i].size + 1 - got > 50000 ? 50000 : node[i].size + 1 - got)) > 0;) got += (uint32_t)r;
    if (got != node[i].size || memcmp(b, node[i].data ? node[i].data : b, got)) DIE("%s %s: %u bytes, wanted %u", when, node[i].path, got, node[i].size);
    free(b);
}

static uint32_t some_size(void) { uint32_t k = rnd(10); return k < 3 ? rnd(70) : k < 7 ? rnd(20000) : k < 9 ? rnd(400000) : rnd(6000000); }

#ifndef OLD
/* a file whose blocks are neighbours (tfsk_make_run), then filled as an ordinary one */
static void run_step(void)
{
    char p[120];
    static uint32_t blk[4000];
    uint32_t n = 1037 + rnd(2900), first = 0;
    fresh(p);
    if (find(p) >= 0 || nn >= MAXN || total + n * 4096ull >= limit) return;
    vfs_entry_t e;
    if (tfsk_make_run(ctx, p, n, &first) != 0) { if (ops->stat(ctx, p, &e) == 0) DIE("%s is there though it could not be made", p); return; }
    if (tfsk_file_blocks(ctx, p, blk, n) != 0) DIE("blocks of %s", p);
    for (uint32_t i = 0; i < n; i++) if (blk[i] != first + i) DIE("%s is in pieces", p);
    int i = nn++;
    memset(&node[i], 0, sizeof(node[i])); strcpy(node[i].path, p);
    node[i].size = n * 4096; node[i].data = malloc(node[i].size); total += node[i].size;
    for (uint32_t k = 0; k < node[i].size; k++) node[i].data[k] = (uint8_t)(k * 31 + (k >> 9) + n);
    int fd = ops->open(ctx, p, VFS_WRONLY);
    for (uint32_t o = 0, w; o < node[i].size; o += w) { w = 1 + rnd(300000); if (w > node[i].size - o) w = node[i].size - o; if (ops->write(ctx, fd, node[i].data + o, w) != (int)w) DIE("writing %s", p); }
    ops->close(ctx, fd);
}
#endif

#ifndef OLD
/* a symbolic link: for the driver a file whose data is the target; readlink says it, and the way to it is found from any path through it */
static void link_step(void)
{
    char p[120], t[4000], got[4100], q[200];
    fresh(p);
    if (nn >= MAXN) return;
    uint32_t n = rnd(4) ? 1 + rnd(80) : 1 + rnd(3900);
    for (uint32_t i = 0; i < n; i++) t[i] = (char)('a' + rnd(26));
    t[n] = 0;
    int was = find(p), r = ops->symlink(ctx, t, p);
    if (was >= 0) { if (r == 0) DIE("a link over %s", p); return; }
    if (r != 0) return;                                      /* full, or there is no such folder */
    int i = nn++, rest = -1;
    memset(&node[i], 0, sizeof(node[i])); strcpy(node[i].path, p);
    node[i].size = n; node[i].data = malloc(n); memcpy(node[i].data, t, n); total += n;
    vfs_entry_t e;
    if (ops->readlink(ctx, p, got, sizeof(got)) != (int)n || memcmp(got, t, n)) DIE("readlink %s", p);
    if (ops->stat(ctx, p, &e) != 0 || (e.mode & 0170000) != 0120000 || e.is_dir) DIE("stat of the link %s", p);
    if (ops->link(ctx, p, 0, got, sizeof(got), &rest) != 0) DIE("%s was followed", p);
    if (ops->link(ctx, p, 1, got, sizeof(got), &rest) != 1 || strcmp(got, t) || rest) DIE("%s was not followed", p);
    snprintf(q, sizeof(q), "%s/some/thing", p);
    if (ops->link(ctx, q, 0, got, sizeof(got), &rest) != 1 || strcmp(got, t) || rest != 11) DIE("the way through %s", p);
    if (ops->mkdir(ctx, q, 0755) == 0) DIE("a folder in the link %s", p);
}
#endif

#ifndef OLD
/* another length (ftruncate), or a write somewhere: in the middle, or behind the end, which leaves a hole that reads as zeros */
static void length_step(void)
{
    int i = pick(0);
    if (i < 0) return;
    int fd = ops->open(ctx, node[i].path, VFS_RDWR), other = rnd(2) ? ops->open(ctx, node[i].path, VFS_RDWR) : -1;
    if (fd < 0) DIE("open %s", node[i].path);
    for (int n = 1 + (int)rnd(4); n > 0; n--) {
        uint32_t was = node[i].size, to = rnd(3) ? some_size() : rnd(4) ? was / 2 + rnd(was + 200) : was / 4096 * 4096;
        if (rnd(2)) {
            if (total - was + to >= limit) continue;
            if (ops->truncate(ctx, fd, to) != 0) continue;       /* (full: it is what it was) */
            node[i].data = realloc(node[i].data, to + 1);
            if (to > was) memset(node[i].data + was, 0, to - was);
            node[i].size = to; total = total - was + to;
        } else {
            static uint8_t b[200000];
            uint32_t len = 1 + rnd(rnd(2) ? 100 : sizeof(b)), end = to + len;
            if (total + end >= limit) continue;
            for (uint32_t k = 0; k < len; k++) b[k] = (uint8_t)(rs >> (k % 24)) ^ (uint8_t)k;
            int use = other >= 0 && rnd(2) ? other : fd;
            if (ops->lseek(ctx, use, to, 0) != (int)to) DIE("a place behind the end of %s", node[i].path);
            int w = ops->write(ctx, use, b, len);
            vfs_entry_t e;
            if (ops->stat(ctx, node[i].path, &e) != 0) DIE("stat %s", node[i].path);
            uint32_t now = w > 0 && to + (uint32_t)w > was ? to + (uint32_t)w : was;
            if (w == (int)len ? e.size != now : e.size < was || e.size > (was > end ? was : end)) DIE("%s: %u bytes after a write of %d at %u, was %u", node[i].path, e.size, w, to, was);
            node[i].data = realloc(node[i].data, e.size + 1);
            if (e.size > was) memset(node[i].data + was, 0, e.size - was);
            if (w > 0) memcpy(node[i].data + to, b, (uint32_t)w);
            node[i].size = e.size; total = total - was + e.size;
        }
    }
    ops->lseek(ctx, fd, 0, 0);
    compare(i, fd, "another length:");
    if (other >= 0) ops->close(ctx, other);
    ops->close(ctx, fd);
}
#endif

static void step(void)
{
    char p[120];
#ifndef OLD
    if (rnd(8) == 0) { length_step(); return; }
    if (rnd(14) == 0) { link_step(); return; }
    if (rnd(40) == 0) { run_step(); return; }
#endif
    uint32_t k = rnd(100);
    int i;
    if (k < 32) {                                            /* a file, new or over an old one */
        fresh(p);
        i = find(p);
        if (i >= 0 && node[i].dir) return;
        if (i < 0 && nn >= MAXN) return;
        int fd = ops->open(ctx, p, VFS_RDWR | VFS_CREAT | VFS_TRUNC);
        if (fd < 0) { if (i >= 0 && ops->open(ctx, p, VFS_RDONLY) < 0) gone(i); return; }        /* (full: the old one may be gone, as the driver removes it first) */
        if (i < 0) { i = nn++; memset(&node[i], 0, sizeof(node[i])); strcpy(node[i].path, p); }
        else { total -= node[i].size; free(node[i].data); node[i].data = 0; node[i].size = 0; }
        uint32_t len = some_size();
        if (total + len < limit) append(i, fd, len);
        ops->close(ctx, fd);
    } else if (k < 45) {                                     /* more at the end */
        if ((i = pick(0)) < 0) return;
        int fd = ops->open(ctx, node[i].path, VFS_RDWR);
        if (fd < 0) DIE("open %s", node[i].path);
        if (ops->lseek(ctx, fd, 0, 2) != (int)node[i].size) DIE("size of %s", node[i].path);
        uint32_t len = some_size() / 2;
        if (total + len < limit) append(i, fd, len);
        ops->close(ctx, fd);
    } else if (k < 55) {                                     /* a folder */
        fresh(p);
        if (find(p) >= 0 || nn >= MAXN) return;
        if (ops->mkdir(ctx, p, 0755) != 0) return;
        i = nn++; memset(&node[i], 0, sizeof(node[i])); strcpy(node[i].path, p); node[i].dir = 1;
    } else if (k < 73) {                                     /* a file goes, sometimes while it is open */
        if ((i = pick(0)) < 0) return;
        int fd = rnd(3) ? -1 : ops->open(ctx, node[i].path, VFS_RDWR);
        if (ops->unlink(ctx, node[i].path) != 0) DIE("unlink %s", node[i].path);
        vfs_entry_t e;
        if (ops->stat(ctx, node[i].path, &e) == 0) DIE("%s is still there", node[i].path);
        if (fd >= 0) {
#ifndef OLD
            int o = ops->open(ctx, "/other", VFS_RDWR | VFS_CREAT | VFS_TRUNC);     /* what is written now must not land in it */
            if (o >= 0) { static uint8_t z[300000]; memset(z, 0xAA, sizeof(z)); ops->write(ctx, o, z, sizeof(z)); ops->close(ctx, o); if (ops->unlink(ctx, "/other") != 0) DIE("unlink /other"); }
            compare(i, fd, "deleted while open:");
#endif
            ops->close(ctx, fd);
        }
        gone(i);
    } else if (k < 82) {                                     /* a folder goes, if it is empty */
        if ((i = pick(1)) < 0) return;
        int r = ops->unlink(ctx, node[i].path), full = kids(i);
        if (full && r == 0) DIE("a folder with something in it was removed: %s", node[i].path);
#ifndef OLD
        if (!full && r != 0) DIE("an empty folder was not removed: %s", node[i].path);
#endif
        if (r == 0) gone(i);
    } else if (k < 92) {                                     /* another name */
        if (!nn) return;
        i = (int)rnd((uint32_t)nn);
        fresh(p);
        size_t l = strlen(node[i].path);
        int j = find(p);
        if (j == i || (!strncmp(p, node[i].path, l) && p[l] == '/')) return;
        if (node[i].dir) for (int c = 0; c < nn; c++) if (!strncmp(node[c].path, node[i].path, l) && node[c].path[l] == '/' && strlen(node[c].path) - l + strlen(p) > 110) return;
        char was[120];
        strcpy(was, node[i].path);
        int r = ops->rename(ctx, was, p), bad = j >= 0 && (node[i].dir || node[j].dir);
        if (bad && r == 0) DIE("rename %s over %s", was, p);
        if (r != 0) { vfs_entry_t e; if (j >= 0 && !bad && ops->stat(ctx, p, &e) != 0) gone(j); return; }
        if (j >= 0) { gone(j); i = find(was); }
        for (int c = 0; c < nn; c++) if (c != i && !strncmp(node[c].path, was, l) && node[c].path[l] == '/') { char t[260]; snprintf(t, 260, "%s%s", p, node[c].path + l); strcpy(node[c].path, t); }
        strcpy(node[i].path, p);
    } else {
        if ((i = pick(0)) < 0) return;
        int fd = ops->open(ctx, node[i].path, VFS_RDONLY);
        if (fd < 0) DIE("open %s", node[i].path);
        compare(i, fd, "read");
        ops->close(ctx, fd);
    }
}

static void faulty_step(void)
{
    char p[40], q[40];
    static uint8_t b[70000];
    int l = snprintf(p, 40, "/a%u", rnd(12)); if (rnd(3)) snprintf(p + l, 20, "/b%u", rnd(12));
    l = snprintf(q, 40, "/a%u", rnd(12)); if (rnd(3)) snprintf(q + l, 20, "/b%u", rnd(12));
    uint32_t k = rnd(10);
    uint32_t at;
    if (rnd(25) == 0) tfsk_make_run(ctx, p, 1037 + rnd(500), &at);
    else if (rnd(8) == 0) { memset(b, 'x', 3000); b[1 + rnd(2900)] = 0; ops->symlink(ctx, (char *)b, p); }
    else if (k < 2) ops->mkdir(ctx, p, 0755);
    else if (k < 4) ops->unlink(ctx, p);
    else if (k < 5) ops->rename(ctx, p, q);
    else {
        int fd = ops->open(ctx, p, VFS_RDWR | VFS_CREAT | (rnd(2) ? VFS_TRUNC : 0));
        if (fd < 0) return;
        ops->lseek(ctx, fd, 0, 2);
        for (uint32_t i = 0, n = rnd(12) ? rnd(4) : 90; i <= n; i++) { memset(b, (int)rs, sizeof(b)); ops->write(ctx, fd, b, 1 + rnd(65536)); }
        for (uint32_t i = rnd(4); i-- > 0;) {
            if (rnd(2)) ops->truncate(ctx, fd, rnd(3) ? some_size() : rnd(3000));
            else { ops->lseek(ctx, fd, some_size(), 0); ops->write(ctx, fd, b, 1 + rnd(65536)); }
        }
        if (rnd(4) == 0) ops->unlink(ctx, p);
        ops->close(ctx, fd);
    }
}

static void list(const char *p, int remove)
{
    vfs_entry_t *e = malloc(sizeof(*e) * 512);
    int n = ops->readdir(ctx, p, e, 512);
    for (int i = 0; i < n; i++) {
        if (!strcmp(e[i].name, ".") || !strcmp(e[i].name, "..")) continue;
        char q[600];
        snprintf(q, sizeof(q), "%s/%s", strcmp(p, "/") ? p : "", e[i].name);
        if (e[i].is_dir) { if (!remove) printf("d %s\n", q); list(q, remove); }
        else if (!remove) {
            uint8_t *b = malloc(e[i].size + 1);
            uint32_t got = 0;
            int fd = ops->open(ctx, q, VFS_RDONLY);
            for (int r; fd >= 0 && got < e[i].size && (r = ops->read(ctx, fd, b + got, e[i].size - got)) > 0;) got += (uint32_t)r;
            if (fd >= 0) ops->close(ctx, fd);
            printf("f %s %u %016llx\n", q, e[i].size, got == e[i].size ? (unsigned long long)hash(b, got) : 0ull);
            free(b);
        }
        if (remove && ops->unlink(ctx, q) != 0) DIE("could not remove %s", q);
    }
    free(e);
}

int main(int argc, char **argv)
{
    static tfsk_t fs;
    struct stat st;
    if (argc < 3 || (img = open(argv[1], O_RDWR)) < 0 || fstat(img, &st)) return 2;
    ata_device_count = 1; ata_devices[0].present = 1; ata_devices[0].sectors_28 = (int)(st.st_size / 512);
    int fuzz = !strcmp(argv[2], "fuzz"), fault = !strcmp(argv[2], "fault");
    if ((fuzz || fault) && tfsk_format(&ata_devices[0], (uint64_t)st.st_size / 4096, "test") < 0) DIE("format");
    if (tfsk_probe_and_mount(&fs) != 0) DIE("mount");
    tfsk_mount_vfs(&fs, "/mnt");
    if (fault) {
        rs = fs_rand = (uint32_t)atoi(argv[3]) * 7919u + 1;
        faults = 1;
        for (int i = 0, n = atoi(argv[4]); i < n; i++) faulty_step();
        faults = 0;
    } else if (fuzz) {
        rs = (uint32_t)atoi(argv[3]) * 7919u + 1;
        if (argc > 5) limit = (uint64_t)atoi(argv[5]) << 20;
        for (int i = 0, n = atoi(argv[4]); i < n; i++) step();
        for (int i = 0; i < nn; i++) {
            if (node[i].dir) printf("d %s\n", node[i].path);
            else printf("f %s %u %016llx\n", node[i].path, node[i].size, (unsigned long long)hash(node[i].data, node[i].size));
            free(node[i].data);
        }
    } else if (!strcmp(argv[2], "empty")) { list("/", 1); printf("free %llu version %u\n", (unsigned long long)fs.sb.free_blocks, fs.sb.version); }
    else list("/", 0);
    tfsk_umount(&fs);
    return 0;
}
