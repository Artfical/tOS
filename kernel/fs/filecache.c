#include "filecache.h"
#include "debugmon.h"
#include "memory.h"
#include "paging.h"
#include "scheduler.h"
#include "string.h"
#include "vfs.h"

#define FILES     1024
#define AT_ONCE   16u                        /* pages read together */

typedef struct {
    char *path;                              /* inside its mount (vfs_real); 0 = free */
    uint32_t hash, size, mtime, inode, npages, last;
    int busy, stale;                         /* stale: the file changed; goes when nobody holds it */
    uint64_t *pg;
} file_t;

static file_t files[FILES];
static int nfiles;                           /* those that are in use lie below this */
static uint32_t clock;

static uint32_t hash_of(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }

/* (these two with preemption off) */
static void drop(file_t *f)
{
    if (f->busy) { f->stale = 1; return; }
    for (uint32_t i = 0; i < f->npages; i++) if (f->pg[i]) free_physical_page(f->pg[i]);      /* programs that map it keep it */
    free(f->pg);
    free(f->path);
    memset(f, 0, sizeof(*f));
}

static file_t *find(const char *abs, uint32_t h)
{
    for (int i = 0; i < nfiles; i++) if (files[i].path && files[i].hash == h && !files[i].stale && !strcmp(files[i].path, abs)) return &files[i];
    return 0;
}

int filecache_get(const char *path)
{
    char abs[VFS_NAME_LEN];
    vfs_entry_t e;
    if (vfs_real(path, abs, &e) != 0 || (e.mode & 0170000u) != 0100000u || e.is_dir || e.size < PAGE_SIZE) return -1;
    if (!strncmp(abs, "/dev/", 5) || !strncmp(abs, "/proc/", 6) || !strncmp(abs, "/sys/", 5) || !strncmp(abs, "/tmp/.memfd/", 12)) return -1;
    uint32_t h = hash_of(abs), np = (e.size + PAGE_SIZE - 1) / PAGE_SIZE;
    char *name = malloc(strlen(abs) + 1);
    uint64_t *pg = kcalloc(np, sizeof(uint64_t));
    int got = -1;
    task_preempt_disable();
    file_t *f = find(abs, h);
    if (f && (f->size != e.size || f->mtime != e.mtime || f->inode != e.inode)) { drop(f); f = 0; }
    if (!f && name && pg) {
        for (int i = 0; i < FILES; i++) {
            if (!files[i].path) { f = &files[i]; break; }
            if (!files[i].busy && (!f || files[i].last < f->last)) f = &files[i];
        }
        if (f) {
            if (f->path) drop(f);
            strcpy(name, abs);
            f->path = name; f->pg = pg; f->npages = np; f->hash = h;
            f->size = e.size; f->mtime = e.mtime; f->inode = e.inode;
            if (f - files >= nfiles) nfiles = (int)(f - files) + 1;
            name = 0; pg = 0;
        }
    }
    if (f) { f->busy++; f->last = ++clock; got = (int)(f - files); }
    task_preempt_enable();
    if (name) free(name);
    if (pg) free(pg);
    return got;
}

void filecache_put(int n)
{
    task_preempt_disable();
    file_t *f = &files[n];
    if (--f->busy == 0 && f->stale) drop(f);
    task_preempt_enable();
}

uint64_t filecache_page(int n, uint32_t idx) { return idx < files[n].npages ? files[n].pg[idx] : 0; }

static int short_of_memory(void) { return get_total_pages() - get_used_pages() < get_total_pages() / 16; }

uint32_t filecache_fill(int n, uint32_t first, uint32_t count)
{
    file_t *f = &files[n];
    uint32_t i = 0;
    int fd = -1;
    uint8_t *buf = 0;
    if (first >= f->npages) return 0;
    if (count > f->npages - first) count = f->npages - first;
    while (i < count) {
        if (f->pg[first + i]) { i++; continue; }
        if (short_of_memory()) { filecache_reclaim(get_total_pages() / 8); if (short_of_memory()) break; }
        if (!buf && !(buf = malloc(AT_ONCE * PAGE_SIZE))) break;
        if (fd < 0 && (fd = vfs_open(f->path, VFS_RDONLY)) < 0) break;
        uint32_t k = 1;
        while (k < AT_ONCE && i + k < count && !f->pg[first + i + k]) k++;
        uint32_t at = (first + i) * PAGE_SIZE, want = k * PAGE_SIZE;
        if (want > f->size - at) want = f->size - at;
        if (vfs_pread(fd, buf, want, at) != (int)want) break;
        for (uint32_t j = 0; j < k; j++) {
            uint32_t here = want > j * PAGE_SIZE ? want - j * PAGE_SIZE : 0;
            uint64_t ph = alloc_user_page();                 /* (zeroed: so is what lies behind the end of the file) */
            if (!ph) { count = i + j; break; }
            memcpy(P2V(ph), buf + j * PAGE_SIZE, here < PAGE_SIZE ? here : PAGE_SIZE);
            task_preempt_disable();
            if (!f->pg[first + i + j]) { f->pg[first + i + j] = ph; ph = 0; }        /* (another program may have read it meanwhile) */
            task_preempt_enable();
            if (ph) free_physical_page(ph);
        }
        i += k;
    }
    if (fd >= 0) vfs_close(fd);
    if (buf) free(buf);
    return i < count ? i : count;
}

void filecache_changed(const char *abs, int below)
{
    if (!nfiles) return;
    uint32_t h = hash_of(abs);
    size_t len = strlen(abs);
    task_preempt_disable();
    for (int i = 0; i < nfiles; i++) {
        file_t *f = &files[i];
        if (!f->path || f->stale) continue;
        if ((f->hash == h && !strcmp(f->path, abs)) || (below && !strncmp(f->path, abs, len) && f->path[len] == '/')) drop(f);
    }
    task_preempt_enable();
}

uint32_t filecache_reclaim(uint32_t pages)
{
    static uint64_t dry;                     /* nothing to let go of was found: not looked again for a moment */
    uint32_t got = 0;
    if (!nfiles || (pages != 0xFFFFFFFFu && debugmon_uptime_ms64() < dry)) return 0;
    task_preempt_disable();
    for (int round = 0; round < nfiles && got < pages; round++) {        /* the one used longest ago first */
        file_t *o = 0;
        for (int i = 0; i < nfiles; i++) {
            file_t *f = &files[i];
            if (f->path && !f->busy && f->last <= clock && !(f->stale & 2) && (!o || f->last < o->last)) o = f;
        }
        if (!o) break;
        uint32_t left = 0;
        for (uint32_t i = 0; i < o->npages; i++) {
            if (!o->pg[i]) continue;
            if (page_is_shared(o->pg[i])) { left++; continue; }
            free_physical_page(o->pg[i]);
            o->pg[i] = 0;
            got++;
        }
        if (left) o->stale |= 2;             /* looked at (taken back below) */
        else { o->stale = 0; drop(o); }
    }
    for (int i = 0; i < nfiles; i++) files[i].stale &= ~2;
    if (!got) dry = debugmon_uptime_ms64() + 200;
    task_preempt_enable();
    return got;
}

uint32_t filecache_unused(void)
{
    uint32_t n = 0;
    task_preempt_disable();
    for (int i = 0; i < nfiles; i++)
        for (uint32_t k = 0; files[i].path && k < files[i].npages; k++) if (files[i].pg[k] && !page_is_shared(files[i].pg[k])) n++;
    task_preempt_enable();
    return n;
}
