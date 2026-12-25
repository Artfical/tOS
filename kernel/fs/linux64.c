/* 64-bit Linux programs (the x86-64 ABI): their address space, the ELF64 loader (with the dynamic
 * linker a program names in PT_INTERP) and the syscall instruction's numbers. Most calls go to
 * the same code 32-bit programs use (syscall.c, i386 numbering) when the structures they pass
 * look the same; the rest (stat, iovec, msghdr, timeval, sigaction, clone...) are here. */
#include "gdt.h"
#include "linux_abi.h"
#include "syscall.h"
#include "proc.h"
#include "ptrace.h"
#include "scheduler.h"
#include "paging.h"
#include "fbwin.h"
#include "virtio_gpu.h"
#include "virtgpu_drm.h"
#include "memory.h"
#include "string.h"
#include "vfs.h"
#include "fsbridge.h"
#include "errno.h"
#include "serial.h"
#include "auth.h"
#include "csprng.h"
#include "io.h"
#include "debugmon.h"
#include "usermode.h"

void sprintf_u32(char *out, uint32_t v);

#define MSR_EFER   0xC0000080u
#define MSR_STAR   0xC0000081u
#define MSR_LSTAR  0xC0000082u
#define MSR_FMASK  0xC0000084u
#define MSR_FS     0xC0000100u
#define MSR_GS     0xC0000101u

#define PROT_READ  1u
#define PROT_WRITE 2u
#define PROT_EXEC  4u

#define MAP_SHARED    0x01u
#define MAP_PRIVATE   0x02u
#define MAP_FIXED     0x10u
#define MAP_ANONYMOUS 0x20u
#define MAP_FIXED_NOREPLACE 0x100000u

/* where things go in a 64-bit address space */
#define STACK_TOP      0x00007FFFFFFFE000ull
#define STACK_SIZE     (8ull << 20)               /* reserved; pages come when touched */
#define MMAP_TOP       0x00007F0000000000ull       /* mmap without a hint: downwards from here */
#define MMAP_BOTTOM    0x0000000010000000ull
#define PIE_BASE       0x0000555555554000ull
#define INTERP_BASE    0x00007FF000000000ull

static void wrmsr(uint32_t msr, uint64_t v)
{
    asm volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

extern void syscall_entry64(void);

void linux64_init(void)
{
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1u);                     /* SCE: the syscall instruction */
    /* kernel CS 0x08 (SS 0x10); sysret's base 0x23: CS 0x33, SS 0x2B */
    wrmsr(MSR_STAR, (0x23ull << 48) | (0x08ull << 32));
    wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)syscall_entry64);
    wrmsr(MSR_FMASK, 0x47700u);                                 /* IF, TF, DF, AC, NT off on entry */
}

/* ------------------------------------------------------------------ the address space */

typedef struct {
    uint64_t start, end;
    uint32_t prot;
} vma_t;

/* a file mapped MAP_SHARED and writable: what the program writes into it goes back to the file (munmap, msync, exit) */
typedef struct { uint64_t start, end, off; char path[VFS_NAME_LEN]; } fmap_t;
#define FMAP_MAX 8

typedef struct mm64 {
    vma_t *v;
    int n, cap;
    uint64_t brk_base, brk;
    fmap_t fm[FMAP_MAX];
    int nfm;
} mm64_t;

static mm64_t *mm_of(proc_t *p) { return p ? (mm64_t *)p->mm64 : 0; }

static uint64_t pte_flags(uint32_t prot)
{
    if (!(prot & (PROT_READ | PROT_WRITE | PROT_EXEC))) return 0;      /* PROT_NONE: kept, not present */
    uint64_t f = PTE_PRESENT | PTE_USER;
    if (prot & PROT_WRITE) f |= PTE_WRITABLE;
    if (!(prot & PROT_EXEC)) f |= PTE_NX;
    return f;
}

static int vma_index(mm64_t *mm, uint64_t addr)
{
    int lo = 0, hi = mm->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (addr < mm->v[mid].start) hi = mid - 1;
        else if (addr >= mm->v[mid].end) lo = mid + 1;
        else return mid;
    }
    return -1;
}

static int vma_grow(mm64_t *mm, int need)
{
    if (mm->n + need <= mm->cap) return 0;
    int cap = mm->cap ? mm->cap * 2 : 64;
    while (cap < mm->n + need) cap *= 2;
    vma_t *nv = malloc(sizeof(vma_t) * (uint32_t)cap);
    if (!nv) return -1;
    if (mm->v) { memcpy(nv, mm->v, sizeof(vma_t) * (uint32_t)mm->n); free(mm->v); }
    mm->v = nv;
    mm->cap = cap;
    return 0;
}

/* frees the pages of [start, end) in the tables, visiting only the parts that exist */
static void unmap_level(uint64_t *t, int level, uint64_t base, uint64_t start, uint64_t end)
{
    uint64_t span = 1ull << (12 + 9 * (level - 1));
    for (int i = 0; i < 512; i++) {
        uint64_t lo = base + (uint64_t)i * span, hi = lo + span;
        if (hi <= start || lo >= end) continue;
        if (!(t[i] & PTE_PRESENT) && !(level == 1 && (t[i] & PTE_SAVED))) continue;
        uint64_t phys = t[i] & 0x000FFFFFFFFFF000ull;
        if (level == 1) {
            free_physical_page(phys);
            t[i] = 0;
            asm volatile("invlpg (%0)" : : "r"(lo) : "memory");
            continue;
        }
        uint64_t *next = (uint64_t *)P2V(phys);
        unmap_level(next, level - 1, lo, start, end);
        if (start <= lo && end >= hi) {                     /* the whole table: it goes too */
            free_physical_page(phys);
            t[i] = 0;
        }
    }
}

static void protect_level(uint64_t *t, int level, uint64_t base, uint64_t start, uint64_t end, uint64_t flags)
{
    uint64_t span = 1ull << (12 + 9 * (level - 1));
    for (int i = 0; i < 512; i++) {
        uint64_t lo = base + (uint64_t)i * span, hi = lo + span;
        if (hi <= start || lo >= end) continue;
        if (!(t[i] & PTE_PRESENT) && !(level == 1 && (t[i] & PTE_SAVED))) continue;
        if (level == 1) {
            /* no access at all: not present, the page kept (PTE_SAVED) for when access comes back */
            uint64_t phys = t[i] & 0x000FFFFFFFFFF000ull;
            uint64_t fl = flags | (t[i] & PTE_SHARED);                      /* a shared page stays shared */
            t[i] = (flags & PTE_PRESENT) ? phys | paging_cow_flags(phys, fl) : phys | PTE_SAVED | (t[i] & PTE_SHARED);
            asm volatile("invlpg (%0)" : : "r"(lo) : "memory");
            continue;
        }
        protect_level((uint64_t *)P2V(t[i] & 0x000FFFFFFFFFF000ull), level - 1, lo, start, end, flags);
    }
}

/* writes the pages of [lo, hi) that belong to writable file mappings back to their files; drop: forget the parts in it */
static void fmap_flush(proc_t *p, uint64_t lo, uint64_t hi, int drop)
{
    mm64_t *mm = mm_of(p);
    if (!mm || !p->pgdir) return;
    for (int i = 0; i < mm->nfm; i++) {
        fmap_t *f = &mm->fm[i];
        if (f->end <= lo || f->start >= hi) continue;
        uint64_t a = f->start > lo ? f->start : lo, b = f->end < hi ? f->end : hi;
        uint32_t fsz = fsbridge_size(f->path);
        for (uint64_t va = a & ~0xFFFull; va < b; va += PAGE_SIZE) {
            if (va < f->start) continue;
            uint64_t phys = paging_virt_to_phys(p->pgdir, va);
            uint64_t foff = f->off + (va - f->start);
            if (!phys || foff >= fsz) continue;
            uint64_t n = fsz - foff < PAGE_SIZE ? fsz - foff : PAGE_SIZE;
            fsbridge_write(f->path, (const uint8_t *)P2V(phys), (uint32_t)n, (uint32_t)foff);
        }
        if (drop && f->start >= lo && f->end <= hi) { *f = mm->fm[--mm->nfm]; i--; }     /* all of it is going */
    }
}

/* takes [start, end) out of the map (splitting regions) and frees its pages */
static int vma_remove(proc_t *p, uint64_t start, uint64_t end)
{
    mm64_t *mm = mm_of(p);
    if (vma_grow(mm, 1) != 0) return -1;
    for (int i = 0; i < mm->n; i++) {
        vma_t *r = &mm->v[i];
        if (r->end <= start || r->start >= end) continue;
        if (r->start < start && r->end > end) {             /* the hole is inside: split */
            memmove(&mm->v[i + 2], &mm->v[i + 1], sizeof(vma_t) * (uint32_t)(mm->n - i - 1));
            mm->v[i + 1] = *r;
            mm->v[i + 1].start = end;
            r->end = start;
            mm->n++;
            break;
        }
        if (r->start < start) { r->end = start; continue; }
        if (r->end > end) { r->start = end; continue; }
        memmove(&mm->v[i], &mm->v[i + 1], sizeof(vma_t) * (uint32_t)(mm->n - i - 1));
        mm->n--;
        i--;
    }
    unmap_level(p->pgdir, 4, 0, start, end);
    return 0;
}

/* a region (anything there before is gone); neighbours with the same protection join it */
static int vma_insert(proc_t *p, uint64_t start, uint64_t end, uint32_t prot)
{
    mm64_t *mm = mm_of(p);
    if (vma_remove(p, start, end) != 0 || vma_grow(mm, 1) != 0) return -1;
    int i = 0;
    while (i < mm->n && mm->v[i].start < start) i++;
    memmove(&mm->v[i + 1], &mm->v[i], sizeof(vma_t) * (uint32_t)(mm->n - i));
    mm->v[i].start = start;
    mm->v[i].end = end;
    mm->v[i].prot = prot;
    mm->n++;
    if (i + 1 < mm->n && mm->v[i + 1].start == end && mm->v[i + 1].prot == prot) {
        mm->v[i].end = mm->v[i + 1].end;
        memmove(&mm->v[i + 1], &mm->v[i + 2], sizeof(vma_t) * (uint32_t)(mm->n - i - 2));
        mm->n--;
    }
    if (i > 0 && mm->v[i - 1].end == start && mm->v[i - 1].prot == prot) {
        mm->v[i - 1].end = mm->v[i].end;
        memmove(&mm->v[i], &mm->v[i + 1], sizeof(vma_t) * (uint32_t)(mm->n - i - 1));
        mm->n--;
    }
    return 0;
}

/* changes the protection of [start, end): regions split where needed, mapped pages follow */
static int vma_protect(proc_t *p, uint64_t start, uint64_t end, uint32_t prot)
{
    mm64_t *mm = mm_of(p);
    /* every page of the range has to be in the map */
    uint64_t at = start;
    while (at < end) {
        int i = vma_index(mm, at);
        if (i < 0) return -ENOMEM;
        at = mm->v[i].end;
    }
    /* rebuild the covered part piece by piece with the new protection */
    at = start;
    while (at < end) {
        int i = vma_index(mm, at);
        uint64_t stop = mm->v[i].end < end ? mm->v[i].end : end;
        /* edited in place: vma_insert would free the pages */
        vma_t *r = &mm->v[i];
        if (r->prot != prot) {
            if (vma_grow(mm, 2) != 0) return -ENOMEM;
            r = &mm->v[i];
            vma_t old = *r;
            int parts = 0;
            vma_t piece[3];
            if (old.start < at) piece[parts++] = (vma_t){ old.start, at, old.prot };
            piece[parts++] = (vma_t){ at, stop, prot };
            if (stop < old.end) piece[parts++] = (vma_t){ stop, old.end, old.prot };
            memmove(&mm->v[i + parts], &mm->v[i + 1], sizeof(vma_t) * (uint32_t)(mm->n - i - 1));
            for (int k = 0; k < parts; k++) mm->v[i + k] = piece[k];
            mm->n += parts - 1;
        }
        at = stop;
    }
    protect_level(p->pgdir, 4, 0, start, end, pte_flags(prot));
    return 0;
}

/* a free stretch of `size` bytes: at the hint if it is free, else the highest gap below MMAP_TOP */
static uint64_t vma_find_free(mm64_t *mm, uint64_t hint, uint64_t size)
{
    if (hint && hint >= MMAP_BOTTOM && hint + size > hint && hint + size <= STACK_TOP - STACK_SIZE) {
        int clash = 0;
        for (int i = 0; i < mm->n && !clash; i++)
            if (mm->v[i].start < hint + size && mm->v[i].end > hint) clash = 1;
        if (!clash) return hint;
    }
    uint64_t top = MMAP_TOP;
    for (int i = mm->n - 1; i >= -1; i--) {
        uint64_t below = i >= 0 ? mm->v[i].end : MMAP_BOTTOM;
        if (i >= 0 && mm->v[i].start >= top) continue;
        if (below < MMAP_BOTTOM) below = MMAP_BOTTOM;
        if (top >= below + size) return top - size;
        if (i >= 0) top = mm->v[i].start;
    }
    return 0;
}

/* makes the page at `addr` present if the map allows the access; 1 = it is there now */
static int fault_in(proc_t *p, uint64_t addr, int write)
{
    mm64_t *mm = mm_of(p);
    if (!mm) return 0;
    int i = vma_index(mm, addr);
    if (i < 0) return 0;
    uint32_t prot = mm->v[i].prot;
    if (!(prot & (PROT_READ | PROT_WRITE | PROT_EXEC))) return 0;
    if (write && !(prot & PROT_WRITE)) return 0;
    uint64_t page = addr & ~0xFFFull;
    if (paging_virt_to_phys(p->pgdir, page)) {
        if (write && paging_cow_break(p->pgdir, page) < 0) return 0;     /* shared since a fork */
        return 1;
    }
    if (paging_saved_page(p->pgdir, page)) {          /* kept while it was PROT_NONE */
        protect_level(p->pgdir, 4, 0, page, page + PAGE_SIZE, pte_flags(prot));
        return 1;
    }
    uint64_t phys = alloc_user_page();
    if (!phys) return 0;
    memset(P2V(phys), 0, PAGE_SIZE);
    if (paging_map_in(p->pgdir, page, phys, pte_flags(prot)) != 0) { free_physical_page(phys); return 0; }
    return 1;
}

static uint64_t count_pages(uint64_t *t, int level, int entries)
{
    uint64_t n = 0;
    for (int i = 0; i < entries; i++) {
        if (level == 1) { if (t[i] & (PTE_PRESENT | PTE_SAVED)) n++; continue; }
        if ((t[i] & PTE_PRESENT) && !(t[i] & PTE_HUGE)) n += count_pages((uint64_t *)P2V(t[i] & 0x000FFFFFFFFFF000ull), level - 1, 512);
    }
    return n;
}

void lx_mem_usage(void *proc, uint64_t *size_kb, uint64_t *rss_kb)
{
    proc_t *p = (proc_t *)proc;
    uint64_t size = 0, pages = 0;
    task_preempt_disable();                                  /* (it may end meanwhile) */
    if (p->used && !p->done && p->pgdir) {
        pages = count_pages(p->pgdir, 4, 256);               /* the lower half: the program's */
        mm64_t *mm = mm_of(p);
        if (mm) for (int i = 0; i < mm->n; i++) size += (mm->v[i].end - mm->v[i].start) / 1024;
    }
    task_preempt_enable();
    *rss_kb = pages * 4;
    *size_kb = size > pages * 4 ? size : pages * 4;
}

/* /proc/PID/maps: the regions of a 64-bit program (permissions, no file names) */
int lx_maps_text(void *proc, char *b, int cap)
{
    proc_t *p = (proc_t *)proc;
    mm64_t *mm = mm_of(p);
    int n = 0;
    if (!mm) return 0;
    for (int i = 0; i < mm->n && n < cap - 80; i++) {
        vma_t *r = &mm->v[i];
        uint64_t v[2] = { r->start, r->end };
        for (int k = 0; k < 2; k++) {
            int started = 0;
            for (int sh = 60; sh >= 0; sh -= 4) {
                int d = (int)((v[k] >> sh) & 15);
                if (d || started || sh == 0) { b[n++] = "0123456789abcdef"[d]; started = 1; }
            }
            b[n++] = k ? ' ' : '-';
        }
        b[n++] = (r->prot & PROT_READ) ? 'r' : '-';
        b[n++] = (r->prot & PROT_WRITE) ? 'w' : '-';
        b[n++] = (r->prot & PROT_EXEC) ? 'x' : '-';
        b[n++] = 'p';
        const char *tail = " 00000000 00:00 0\n";
        for (const char *c = tail; *c; c++) b[n++] = *c;
    }
    return n;
}

int lx_fault_in(void *proc, uint64_t addr, int write) { return fault_in((proc_t *)proc, addr, write); }

int linux64_page_fault(uint64_t addr, uint64_t err)
{
    proc_t *p = proc_current();
    if (!p || p->linux_abi != 2 || (err & 1u)) return 0;           /* only pages not there yet */
    return fault_in(p, addr, (err & 2u) != 0);
}

/* the kernel is about to touch [addr, addr+len) of a 64-bit program: bring its pages in */
void linux64_prefault(uint64_t addr, uint64_t len, int write)
{
    proc_t *p = proc_current();
    if (!p || p->linux_abi != 2 || !len || addr + len < addr) return;
    for (uint64_t pg = addr & ~0xFFFull; pg < addr + len; pg += PAGE_SIZE)
        if (!fault_in(p, pg, write)) return;
}

/* copies `n` bytes of the file into the program's memory at `va` (pages made as needed) */
static int load_file_bytes(proc_t *p, const char *path, uint64_t off, uint64_t va, uint64_t n, uint32_t prot)
{
    uint8_t *buf = malloc(PAGE_SIZE);
    if (!buf) return -1;
    while (n) {
        uint64_t page = va & ~0xFFFull;
        uint64_t phys = paging_virt_to_phys(p->pgdir, page);
        if (!phys) {
            phys = alloc_user_page();
            if (!phys) { free(buf); return -1; }
            memset(P2V(phys), 0, PAGE_SIZE);
            if (paging_map_in(p->pgdir, page, phys, pte_flags(prot)) != 0) { free(buf); return -1; }
        } else {
            phys &= ~0xFFFull;
        }
        uint64_t in_page = PAGE_SIZE - (va & 0xFFF);
        uint64_t chunk = n < in_page ? n : in_page;
        int got = fsbridge_read(path, buf, (uint32_t)chunk, (uint32_t)off);
        if (got < 0) { free(buf); return -1; }
        memcpy((uint8_t *)P2V(phys) + (va & 0xFFF), buf, (size_t)got);
        if ((uint64_t)got < chunk) break;                               /* past the end of the file */
        va += chunk; off += chunk; n -= chunk;
    }
    free(buf);
    return 0;
}

/* The pages of a big program (a browser or an editor of 200 MB, started again for each of its helper processes) are kept once: the first program that
 * needs a page of the file reads it, the others map the same page. A segment that is written to gets its own copy of a page on the first write (the
 * same copy-on-write as after a fork). Only whole pages that lie inside the file's bytes are shared; the first and last page of a segment are read as usual. */
#define IMG_MIN_BYTES (8u << 20)
#define IMG_FILES 4
static struct { char path[VFS_NAME_LEN]; uint32_t size, npages; uint64_t *pg; } img[IMG_FILES];

static int img_slot(const char *path)
{
    uint32_t size = fsbridge_size(path);
    int free_slot = -1;
    for (int i = 0; i < IMG_FILES; i++) {
        if (!img[i].pg) { if (free_slot < 0) free_slot = i; continue; }
        if (strcmp(img[i].path, path)) continue;
        if (img[i].size == size) return i;
        for (uint32_t k = 0; k < img[i].npages; k++) if (img[i].pg[k]) free_physical_page(img[i].pg[k]);     /* the file changed: the pages are let go (running programs keep theirs) */
        free(img[i].pg);
        img[i].pg = 0;
        free_slot = i;
    }
    if (free_slot < 0 || size < IMG_MIN_BYTES) return -1;
    uint32_t np = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t *pg = (uint64_t *)malloc(np * sizeof(uint64_t));
    if (!pg) return -1;
    memset(pg, 0, np * sizeof(uint64_t));
    strncpy(img[free_slot].path, path, VFS_NAME_LEN - 1);
    img[free_slot].path[VFS_NAME_LEN - 1] = 0;
    img[free_slot].size = size; img[free_slot].npages = np; img[free_slot].pg = pg;
    return free_slot;
}

/* the page `idx` of the file, read in when first asked for; 0 = none */
static uint64_t img_page(int slot, uint32_t idx)
{
    if (idx >= img[slot].npages) return 0;
    if (!img[slot].pg[idx]) {
        uint64_t ph = alloc_user_page();
        if (!ph) return 0;
        int got = fsbridge_read(img[slot].path, P2V(ph), PAGE_SIZE, idx * PAGE_SIZE);
        if (got < 0) { free_physical_page(ph); return 0; }
        img[slot].pg[idx] = ph;
    }
    return img[slot].pg[idx];
}

/* maps the whole pages of [va, va + n) (the file's bytes from `off`) onto the shared pages; returns how many pages were done from `first_page_va` on (0 = none,
 * the caller reads everything itself) */
static int load_file_shared(proc_t *p, const char *path, uint64_t off, uint64_t va, uint64_t n, uint64_t *done_lo, uint64_t *done_hi)
{
    *done_lo = *done_hi = 0;
    if (((off - va) & 0xFFF) || n < 2 * PAGE_SIZE) return 0;
    int slot = img_slot(path);
    if (slot < 0) return 0;
    uint64_t lo = (va + 0xFFF) & ~0xFFFull, hi = (va + n) & ~0xFFFull;
    if (hi <= lo) return 0;
    uint64_t v;
    for (v = lo; v < hi; v += PAGE_SIZE) {
        uint64_t ph = img_page(slot, (uint32_t)((off + (v - va)) / PAGE_SIZE));
        if (!ph) break;
        if (paging_virt_to_phys(p->pgdir, v)) break;                       /* already something there: left to the caller */
        if (page_ref_inc(ph) != 0) break;
        if (paging_map_in(p->pgdir, v, ph, pte_flags(PROT_READ)) != 0) { free_physical_page(ph); break; }
    }
    if (v > lo) { *done_lo = lo; *done_hi = v; }
    return v > lo;
}

static const char *fd_path(proc_t *p, int fd)
{
    if (p && fd >= 0 && fd <= 2 && p->std_fd[fd] > 2) fd = p->std_fd[fd];      /* 0, 1 or 2 redirected to a file (dup2, or closed and reopened: git maps what it opened as 1): that file */
    if (!p || fd < 3 || fd - 3 >= PROC_MAX_FDS || p->fd[fd - 3] < 0) return 0;
    return p->fdpath[fd - 3];
}

/* ---- MAP_SHARED: pages that stay shared between a program and its children, and between programs that map the same file.
 * A file's shared pages are kept in a segment (by the file's name) that outlives the mappings until the file is removed;
 * they start as the file's bytes, and what is written into them is not written back to the file. ---- */
#define SHSEGS 1024                      /* (Firefox keeps hundreds of shared memories: each a memfd) */
typedef struct { int used, orphan; char path[VFS_NAME_LEN]; uint32_t npages; uint64_t *pg; } shseg_t;   /* orphan: the file was unlinked, the mappings (and a descriptor) still name it */
extern int lx_path_in_use(const char *path);          /* syscall.c */
static shseg_t *shsegs;                                   /* the table is made when the first is needed: it is big, and most runs never map a file shared */
static int shsegs_ready(void)
{
    if (!shsegs) { shsegs = malloc(sizeof(shseg_t) * SHSEGS); if (shsegs) memset(shsegs, 0, sizeof(shseg_t) * SHSEGS); }
    return shsegs != 0;
}

static shseg_t *shseg_find(const char *path)
{
    if (!shsegs) return 0;
    for (int i = 0; i < SHSEGS; i++) if (shsegs[i].used && !strcmp(shsegs[i].path, path)) return &shsegs[i];
    return 0;
}

/* page idx of the file's segment (made when first asked for, from the file's bytes); 0 when out of memory */
static uint64_t shseg_page(shseg_t *s, uint32_t idx)
{
    if (idx >= s->npages) {
        uint32_t nn = idx + 16;
        uint64_t *np = (uint64_t *)malloc(nn * sizeof(uint64_t));
        if (!np) return 0;
        memset(np, 0, nn * sizeof(uint64_t));
        if (s->pg) { memcpy(np, s->pg, s->npages * sizeof(uint64_t)); free(s->pg); }
        s->pg = np; s->npages = nn;
    }
    if (!s->pg[idx]) {
        uint64_t phys = alloc_user_page();
        if (!phys) return 0;
        memset(P2V(phys), 0, PAGE_SIZE);
        uint8_t *buf = (uint8_t *)malloc(PAGE_SIZE);
        if (buf) {
            int got = fsbridge_read(s->path, buf, PAGE_SIZE, idx * PAGE_SIZE);
            if (got > 0) memcpy(P2V(phys), buf, (size_t)got);
            free(buf);
        }
        s->pg[idx] = phys;
    }
    return s->pg[idx];
}

static void shseg_free(shseg_t *s)
{
    for (uint32_t i = 0; i < s->npages; i++) if (s->pg[i]) free_physical_page(s->pg[i]);
    free(s->pg);
    memset(s, 0, sizeof(*s));
}

/* segments nobody has any more: a memfd (or a file that was unlinked) whose pages no program maps and whose file no program has open. Firefox makes
 * and drops thousands of them; without this they filled the table (and the memory) and its next shared memory failed. */
static void shseg_gc(void)
{
    for (int i = 0; shsegs && i < SHSEGS; i++) {
        shseg_t *g = &shsegs[i];
        if (!g->used || !(g->orphan || !strncmp(g->path, "/tmp/.memfd/", 12))) continue;
        int mapped = 0;
        for (uint32_t k = 0; k < g->npages && !mapped; k++) if (g->pg[k] && page_is_shared(g->pg[k])) mapped = 1;
        if (mapped || lx_path_in_use(g->path)) continue;
        shseg_free(g);
    }
}

/* the file is unlinked: its name is gone but what is mapped through it stays, and so does the segment, because a program that has the
 * file open (Wine's server passes such descriptors to its clients, and they map the same pages) is mapped to the same pages by its
 * path. It ends when a new file is made under the name (map_shared). */
void lx_shseg_drop(const char *path)
{
    shseg_t *s = shseg_find(path);
    if (s) s->orphan = 1;
}

void lx_shseg_rename(const char *from, const char *to)
{
    shseg_t *s = shseg_find(from);
    if (s) { shseg_t *old = shseg_find(to); if (old) shseg_free(old); s->orphan = 0; strncpy(s->path, to, VFS_NAME_LEN - 1); s->path[VFS_NAME_LEN - 1] = 0; }
}

/* the pages of a MAP_SHARED mapping: made now (the file's segment's, or fresh zero ones), each one more owner */
static int map_shared(proc_t *p, const char *path, uint64_t off, uint64_t start, uint64_t size, uint32_t prot)
{
    shseg_t *seg = 0;
    if (path) {
        seg = shseg_find(path);
        if (seg && seg->orphan && fsbridge_exists(path)) { shseg_free(seg); seg = 0; }          /* a new file has the name now */
        { static uint32_t made; if (shsegs && (++made & 31) == 0) shseg_gc(); }
        if (!seg && shsegs_ready()) for (int pass = 0; pass < 2 && !seg; pass++) { if (pass) shseg_gc(); for (int i = 0; i < SHSEGS; i++) if (!shsegs[i].used) { seg = &shsegs[i]; seg->used = 1; strncpy(seg->path, path, VFS_NAME_LEN - 1); seg->path[VFS_NAME_LEN - 1] = 0; break; }
            }
        if (!seg) return -1;
    }
    for (uint64_t va = start; va < start + size; va += PAGE_SIZE) {
        uint64_t phys;
        if (seg) {
            phys = shseg_page(seg, (uint32_t)((off + (va - start)) / PAGE_SIZE));
            if (!phys || page_ref_inc(phys) != 0) return -1;
        } else {
            phys = alloc_user_page();
            if (!phys) return -1;
            memset(P2V(phys), 0, PAGE_SIZE);
        }
        if (paging_map_in(p->pgdir, va, phys, pte_flags(prot) | PTE_SHARED) != 0) { free_physical_page(phys); return -1; }
    }
    return 0;
}

static uint64_t sys_mmap(uint64_t addr, uint64_t len, uint32_t prot, uint32_t flags, int fd, uint64_t off)
{
    proc_t *p = proc_current();
    mm64_t *mm = mm_of(p);
    if (!mm || !len || (off & 0xFFF)) return (uint64_t)-EINVAL;
    uint64_t size = (len + 0xFFF) & ~0xFFFull;
    if (size < len) return (uint64_t)-ENOMEM;
    const char *path = 0;
    if (!(flags & MAP_ANONYMOUS)) {
        path = fd_path(p, fd);
        if (!path) return (uint64_t)-EBADF;
    }
    uint64_t start;
    if (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) {
        if (addr & 0xFFF) return (uint64_t)-EINVAL;
        if (addr + size > PAGING_USER_END || addr < PAGE_SIZE) return (uint64_t)-ENOMEM;
        if (flags & MAP_FIXED_NOREPLACE)
            for (int i = 0; i < mm->n; i++)
                if (mm->v[i].start < addr + size && mm->v[i].end > addr) return (uint64_t)-EEXIST;
        start = addr;
    } else {
        start = vma_find_free(mm, addr & ~0xFFFull, size);
        if (!start) return (uint64_t)-ENOMEM;
    }
    if (vma_insert(p, start, start + size, prot) != 0) return (uint64_t)-ENOMEM;
    if (path && !strcmp(path, "/dev/dri/renderD128")) {      /* a virtio-gpu resource (VIRTGPU_MAP's offset): its pages, which the host reads and writes too */
        if (!virtio_gpu_3d()) { vma_remove(p, start, start + size); return (uint64_t)-ENODEV; }
        for (uint64_t va = start; va < start + size; va += PAGE_SIZE) {
            uint32_t phys = virtgpu_drm_page(off + (va - start));
            if (!phys || page_ref_inc(phys) != 0) { vma_remove(p, start, start + size); return (uint64_t)-EINVAL; }
            if (paging_map_in(p->pgdir, va, phys, pte_flags(prot | PROT_WRITE) | PTE_SHARED) != 0) { free_physical_page(phys); vma_remove(p, start, start + size); return (uint64_t)-ENOMEM; }
        }
        return start;
    }
    if (path && !strcmp(path, "/dev/dri/card0")) {          /* a dumb buffer (MAP_DUMB's offset): its pages, shared with the window that shows it */
        if (!fbwin_active()) { vma_remove(p, start, start + size); return (uint64_t)-ENODEV; }
        for (uint64_t va = start; va < start + size; va += PAGE_SIZE) {
            uint32_t phys = fbwin_drm_page(off + (va - start));
            if (!phys || page_ref_inc(phys) != 0) { vma_remove(p, start, start + size); return (uint64_t)-EINVAL; }
            if (paging_map_in(p->pgdir, va, phys, pte_flags(prot | PROT_WRITE) | PTE_SHARED) != 0) { free_physical_page(phys); vma_remove(p, start, start + size); return (uint64_t)-ENOMEM; }
        }
        return start;
    }
    if (path && !strcmp(path, "/dev/fb0")) {                 /* the window's pixels: its pages, shared with the desktop that draws them */
        if (!fbwin_active()) { vma_remove(p, start, start + size); return (uint64_t)-ENODEV; }
        for (uint64_t va = start; va < start + size; va += PAGE_SIZE) {
            uint64_t phys = fbwin_page((int)((off + (va - start)) / PAGE_SIZE));
            if (!phys) {                                    /* past the last row: nothing there */
                phys = alloc_user_page();
                if (!phys) { vma_remove(p, start, start + size); return (uint64_t)-ENOMEM; }
                memset(P2V(phys), 0, PAGE_SIZE);
            } else if (page_ref_inc(phys) != 0) { vma_remove(p, start, start + size); return (uint64_t)-ENOMEM; }
            if (paging_map_in(p->pgdir, va, phys, pte_flags(prot | PROT_WRITE) | PTE_SHARED) != 0) { free_physical_page(phys); vma_remove(p, start, start + size); return (uint64_t)-ENOMEM; }
        }
        return start;
    }
    /* a file mapped shared but only for reading (Go's compiler maps each package file it imports) is the file's bytes,
     * like a private mapping: it needs none of the shared segments, of which there are only a few */
    if ((flags & MAP_SHARED) && (prot & (PROT_READ | PROT_WRITE | PROT_EXEC)) && size <= (64ull << 20) &&
        !(path && !(prot & PROT_WRITE) && !shseg_find(path))) {       /* (read-only, but someone maps it for writing: it is that segment, to see what they write) */
        if (map_shared(p, path, off, start, size, prot) != 0) { vma_remove(p, start, start + size); return (uint64_t)-ENOMEM; }
        if (path && (prot & PROT_WRITE) && mm->nfm < FMAP_MAX) {
            fmap_t *f = &mm->fm[mm->nfm++];
            f->start = start; f->end = start + size; f->off = off;
            strncpy(f->path, path, VFS_NAME_LEN - 1); f->path[VFS_NAME_LEN - 1] = 0;
        }
        return start;
    }
    if (path) {
        /* a private copy of the file's bytes (MAP_SHARED files are read the same way: tOS writes
         * nothing back) */
        uint64_t fsize = fsbridge_size(path);
        uint64_t n = off < fsize ? fsize - off : 0;
        if (n > size) n = size;
        if (n && load_file_bytes(p, path, off, start, n, prot | PROT_WRITE) != 0) {
            vma_remove(p, start, start + size);
            return (uint64_t)-ENOMEM;
        }
        if (n) protect_level(p->pgdir, 4, 0, start, start + size, pte_flags(prot));
    }
    return start;
}

static uint64_t sys_munmap(uint64_t addr, uint64_t len)
{
    proc_t *p = proc_current();
    if (!mm_of(p) || (addr & 0xFFF) || !len) return (uint64_t)-EINVAL;
    uint64_t end = addr + ((len + 0xFFF) & ~0xFFFull);
    if (end > PAGING_USER_END || end < addr) return (uint64_t)-EINVAL;
    fmap_flush(p, addr, end, 1);
    return vma_remove(p, addr, end) == 0 ? 0 : (uint64_t)-ENOMEM;
}

/* ---- System V shared memory (shmget, shmat, shmdt, shmctl): MIT-SHM, which cairo uses to give the X server a picture without sending it ---- */
#define SYSV_SEGS 64
typedef struct { int used, removed, key; uint32_t size, npages, nattch, mode, uid, gid; uint64_t *pg; uint32_t cpid; uint64_t ctime; } sysv_seg_t;
static sysv_seg_t sysv[SYSV_SEGS];
typedef struct { uint32_t pid; uint64_t addr; int seg; } sysv_att_t;
static sysv_att_t sysv_att[256];

static void sysv_release(sysv_seg_t *g)
{
    for (uint32_t i = 0; i < g->npages; i++) if (g->pg[i]) free_physical_page(g->pg[i]);     /* what is still mapped keeps its own owners */
    free(g->pg);
    memset(g, 0, sizeof(*g));
}

static uint64_t sys_shmget(int key, uint64_t size, uint32_t flg)
{
    proc_t *p = proc_current();
    if (key != 0)
        for (int i = 0; i < SYSV_SEGS; i++)
            if (sysv[i].used && !sysv[i].removed && sysv[i].key == key) {
                if ((flg & 0x200u) && (flg & 0x400u)) return (uint64_t)-EEXIST;                  /* IPC_CREAT | IPC_EXCL */
                if (size > sysv[i].size) return (uint64_t)-EINVAL;
                return (uint64_t)(i + 1);
            }
    if (key != 0 && !(flg & 0x200u)) return (uint64_t)-ENOENT;
    if (!size || size > (256ull << 20)) return (uint64_t)-EINVAL;
    int slot = -1;
    for (int i = 0; i < SYSV_SEGS && slot < 0; i++) if (!sysv[i].used) slot = i;
    if (slot < 0)                                                                                 /* full: a removed one nobody has attached any more goes */
        for (int i = 0; i < SYSV_SEGS && slot < 0; i++) if (sysv[i].used && sysv[i].removed && !sysv[i].nattch) { sysv_release(&sysv[i]); slot = i; }
    if (slot < 0) return (uint64_t)-ENOSPC;
    sysv_seg_t *g = &sysv[slot];
    memset(g, 0, sizeof(*g));
    g->npages = (uint32_t)((size + 0xFFF) / PAGE_SIZE);
    g->pg = (uint64_t *)malloc(g->npages * sizeof(uint64_t));
    if (!g->pg) { memset(g, 0, sizeof(*g)); return (uint64_t)-ENOMEM; }
    for (uint32_t i = 0; i < g->npages; i++) {
        uint64_t ph = alloc_user_page();
        if (!ph) { g->npages = i; sysv_release(g); return (uint64_t)-ENOMEM; }
        memset(P2V(ph), 0, PAGE_SIZE);
        g->pg[i] = ph;
    }
    g->used = 1; g->key = key; g->size = (uint32_t)size; g->mode = flg & 0777u; g->cpid = p ? p->pid : 0;
    task_get_cred(&g->uid, &g->gid);
    return (uint64_t)(slot + 1);
}

static uint64_t sys_shmat(int id, uint64_t addr, uint32_t flg)
{
    proc_t *p = proc_current();
    mm64_t *mm = mm_of(p);
    if (!mm || id < 1 || id > SYSV_SEGS || !sysv[id - 1].used) return (uint64_t)-EINVAL;
    sysv_seg_t *g = &sysv[id - 1];
    uint32_t uid, gid, want = (flg & 0x1000u) ? 4 : 6;
    task_get_cred(&uid, &gid);
    if (uid && ((uid == g->uid ? g->mode >> 6 : gid == g->gid ? g->mode >> 3 : g->mode) & want) != want) return (uint64_t)-EACCES;
    uint64_t size = (uint64_t)g->npages * PAGE_SIZE, start;
    uint32_t prot = (flg & 0x1000u) ? PROT_READ : (PROT_READ | PROT_WRITE);                        /* SHM_RDONLY */
    if (addr) {
        start = (flg & 0x2000u) ? (addr & ~0xFFFull) : addr;                                      /* SHM_RND */
        if (start & 0xFFF) return (uint64_t)-EINVAL;
    } else {
        start = vma_find_free(mm, 0, size);
        if (!start) return (uint64_t)-ENOMEM;
    }
    int ai = -1;
    for (int i = 0; i < 256 && ai < 0; i++) if (!sysv_att[i].pid) ai = i;
    if (ai < 0) return (uint64_t)-ENOMEM;
    if (vma_insert(p, start, start + size, prot) != 0) return (uint64_t)-ENOMEM;
    for (uint32_t i = 0; i < g->npages; i++) {
        if (page_ref_inc(g->pg[i]) != 0) { vma_remove(p, start, start + size); return (uint64_t)-ENOMEM; }
        if (paging_map_in(p->pgdir, start + (uint64_t)i * PAGE_SIZE, g->pg[i], pte_flags(prot) | PTE_SHARED) != 0) {
            free_physical_page(g->pg[i]);
            vma_remove(p, start, start + size);
            return (uint64_t)-ENOMEM;
        }
    }
    g->nattch++;
    sysv_att[ai].pid = p->pid; sysv_att[ai].addr = start; sysv_att[ai].seg = id - 1;
    return start;
}

static uint64_t sys_shmdt(uint64_t addr)
{
    proc_t *p = proc_current();
    for (int i = 0; i < 256; i++) {
        if (sysv_att[i].pid != p->pid || sysv_att[i].addr != addr) continue;
        sysv_seg_t *g = &sysv[sysv_att[i].seg];
        uint64_t size = (uint64_t)g->npages * PAGE_SIZE;
        sysv_att[i].pid = 0;
        if (g->nattch) g->nattch--;
        vma_remove(p, addr, addr + size);
        if (g->used && g->removed && !g->nattch) sysv_release(g);
        return 0;
    }
    return (uint64_t)-EINVAL;
}

static uint64_t sys_shmctl(int id, int cmd, uint64_t buf)
{
    if (id < 1 || id > SYSV_SEGS || !sysv[id - 1].used) return (uint64_t)-EINVAL;
    sysv_seg_t *g = &sysv[id - 1];
    cmd &= 0xFF;                                                                                   /* (IPC_64 is the high bit) */
    if (cmd == 0) {                                                                                /* IPC_RMID */
        g->removed = 1;
        g->key = 0;
        if (!g->nattch) sysv_release(g);
        return 0;
    }
    if (cmd == 2 || cmd == 13) {                                                                   /* IPC_STAT, SHM_STAT */
        if (!lx_user_wr_ok(buf, 112)) return (uint64_t)-EFAULT;
        uint8_t b[112];
        memset(b, 0, sizeof b);
        uint32_t mode = g->mode;                                                                   /* (whose it is: the X server lets a client share only its own) */
        memcpy(b + 0, &g->key, 4); memcpy(b + 4, &g->uid, 4); memcpy(b + 8, &g->gid, 4); memcpy(b + 12, &g->uid, 4); memcpy(b + 16, &g->gid, 4);
        memcpy(b + 20, &mode, 4);
        uint64_t sz = g->size, nat = g->nattch;
        memcpy(b + 48, &sz, 8); memcpy(b + 80, &g->cpid, 4); memcpy(b + 84, &g->cpid, 4); memcpy(b + 88, &nat, 8);
        memcpy((void *)(uintptr_t)buf, b, sizeof b);
        return cmd == 13 ? (uint64_t)id : 0;
    }
    if (cmd == 1 || cmd == 11 || cmd == 12) return 0;                                              /* IPC_SET, SHM_LOCK, SHM_UNLOCK: accepted */
    return (uint64_t)-EINVAL;
}

static uint64_t sys_mprotect(uint64_t addr, uint64_t len, uint32_t prot)
{
    proc_t *p = proc_current();
    if (!mm_of(p) || (addr & 0xFFF)) return (uint64_t)-EINVAL;
    if (!len) return 0;
    uint64_t end = addr + ((len + 0xFFF) & ~0xFFFull);
    int r = vma_protect(p, addr, end, prot);
    return r ? (uint64_t)(int64_t)r : 0;
}

static uint64_t sys_brk(uint64_t want)
{
    proc_t *p = proc_current();
    mm64_t *mm = mm_of(p);
    if (!mm) return 0;
    if (want < mm->brk_base || want > mm->brk_base + (1ull << 32)) return mm->brk;
    uint64_t old_end = (mm->brk + 0xFFF) & ~0xFFFull, new_end = (want + 0xFFF) & ~0xFFFull;
    if (new_end > old_end) {
        for (int i = 0; i < mm->n; i++)
            if (mm->v[i].start < new_end && mm->v[i].end > old_end) return mm->brk;
        if (vma_insert(p, old_end, new_end, PROT_READ | PROT_WRITE) != 0) return mm->brk;
    } else if (new_end < old_end) {
        vma_remove(p, new_end, old_end);
    }
    mm->brk = want;
    return want;
}

/* mremap: grows or shrinks in place when it can, else moves (MREMAP_MAYMOVE) by copying */
static uint64_t sys_mremap(uint64_t old, uint64_t old_len, uint64_t new_len, uint32_t flags)
{
    proc_t *p = proc_current();
    mm64_t *mm = mm_of(p);
    if (!mm || (old & 0xFFF) || !new_len) return (uint64_t)-EINVAL;
    old_len = (old_len + 0xFFF) & ~0xFFFull;
    new_len = (new_len + 0xFFF) & ~0xFFFull;
    int i = vma_index(mm, old);
    if (i < 0) return (uint64_t)-EFAULT;
    uint32_t prot = mm->v[i].prot;
    if (new_len <= old_len) {
        if (new_len < old_len) vma_remove(p, old + new_len, old + old_len);
        return old;
    }
    int free_after = 1;
    for (int k = 0; k < mm->n; k++)
        if (mm->v[k].start < old + new_len && mm->v[k].end > old + old_len) free_after = 0;
    if (free_after) {
        vma_insert(p, old + old_len, old + new_len, prot);
        return old;
    }
    if (!(flags & 1u)) return (uint64_t)-ENOMEM;                           /* MREMAP_MAYMOVE */
    uint64_t dst = vma_find_free(mm, 0, new_len);
    if (!dst || vma_insert(p, dst, dst + new_len, prot) != 0) return (uint64_t)-ENOMEM;
    linux64_prefault(old, old_len, 0);
    linux64_prefault(dst, old_len, 1);
    for (uint64_t o = 0; o < old_len; o += PAGE_SIZE) {
        uint64_t s = paging_virt_to_phys(p->pgdir, old + o), d = paging_virt_to_phys(p->pgdir, dst + o);
        if (s && d) memcpy(P2V(d & ~0xFFFull), P2V(s & ~0xFFFull), PAGE_SIZE);
    }
    vma_remove(p, old, old + old_len);
    return dst;
}

int linux64_mm_clone(proc_t *child, proc_t *parent)
{
    mm64_t *src = mm_of(parent);
    child->mm64 = 0;
    if (!src) return 0;
    mm64_t *mm = malloc(sizeof(mm64_t));
    if (!mm) return -1;
    *mm = *src;
    mm->v = 0;
    mm->nfm = 0;
    if (src->cap) {
        mm->v = malloc(sizeof(vma_t) * (uint32_t)src->cap);
        if (!mm->v) { free(mm); return -1; }
        memcpy(mm->v, src->v, sizeof(vma_t) * (uint32_t)src->n);
    }
    child->mm64 = mm;
    return 0;
}

void linux64_mm_free(proc_t *p)
{
    mm64_t *mm = mm_of(p);
    if (!mm) return;
    if (mm->nfm) fmap_flush(p, 0, PAGING_USER_END, 1);
    if (mm->v) free(mm->v);
    free(mm);
    p->mm64 = 0;
}

/* ------------------------------------------------------------------ the ELF64 loader */

typedef struct {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed)) elf64_ehdr_t;

typedef struct {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} __attribute__((packed)) elf64_phdr_t;

#define PT_LOAD   1
#define PT_INTERP 3
#define PT_PHDR   6
#define PF_X 1u
#define PF_W 2u
#define PF_R 4u

int linux64_is_elf64(const char *path)
{
    uint8_t h[20];
    if (fsbridge_read(path, h, sizeof(h), 0) != (int)sizeof(h)) return 0;
    return h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 2 &&
           h[18] == 62;                                                          /* EM_X86_64 */
}

/* maps an ELF64's segments at `bias`; *entry, *phdr (in memory), *phnum, *interp (malloc'd) */
static int load_elf64(proc_t *p, const char *path, uint64_t *bias_io, uint64_t *entry,
                      uint64_t *phdr_va, uint16_t *phnum, char **interp, uint64_t *end_out)
{
    elf64_ehdr_t eh;
    if (fsbridge_read(path, &eh, sizeof(eh), 0) != (int)sizeof(eh)) return -ENOEXEC;
    if (eh.ident[4] != 2 || eh.machine != 62 || (eh.type != 2 && eh.type != 3) ||
        eh.phentsize != sizeof(elf64_phdr_t) || !eh.phnum || eh.phnum > 64) return -ENOEXEC;
    elf64_phdr_t ph[64];
    if (fsbridge_read(path, ph, (uint32_t)(eh.phnum * sizeof(elf64_phdr_t)), (uint32_t)eh.phoff) !=
        (int)(eh.phnum * sizeof(elf64_phdr_t))) return -ENOEXEC;
    uint64_t bias = eh.type == 3 ? *bias_io : 0;                                /* ET_DYN */
    uint64_t lo = ~0ull, hi = 0;
    *phdr_va = 0;
    if (interp) *interp = 0;
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type == PT_LOAD) {
            if (ph[i].vaddr < lo) lo = ph[i].vaddr;
            if (ph[i].vaddr + ph[i].memsz > hi) hi = ph[i].vaddr + ph[i].memsz;
        }
        if (ph[i].type == PT_PHDR) *phdr_va = ph[i].vaddr + bias;
        if (ph[i].type == PT_INTERP && interp && ph[i].filesz < 256) {
            char *s = malloc((uint32_t)ph[i].filesz + 1);
            if (!s) return -ENOMEM;
            fsbridge_read(path, s, (uint32_t)ph[i].filesz, (uint32_t)ph[i].offset);
            s[ph[i].filesz] = 0;
            *interp = s;
        }
    }
    if (hi <= lo) return -ENOEXEC;
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != PT_LOAD || !ph[i].memsz) continue;
        uint32_t prot = ((ph[i].flags & PF_R) ? PROT_READ : 0) | ((ph[i].flags & PF_W) ? PROT_WRITE : 0) |
                        ((ph[i].flags & PF_X) ? PROT_EXEC : 0);
        uint64_t va = ph[i].vaddr + bias;
        uint64_t start = va & ~0xFFFull, end = (va + ph[i].memsz + 0xFFF) & ~0xFFFull;
        if (end > PAGING_USER_END || start < PAGE_SIZE) return -ENOEXEC;
        int shared = vma_index(mm_of(p), start);
        if (shared >= 0) {
            /* the page the previous segment ends in: it keeps its contents and allows both */
            uint32_t both = mm_of(p)->v[shared].prot | prot;
            if (vma_protect(p, start, start + PAGE_SIZE, both) != 0) return -ENOMEM;
            start += PAGE_SIZE;
        }
        if (start < end && vma_insert(p, start, end, prot) != 0) return -ENOMEM;
        if (ph[i].filesz) {
            uint64_t dlo, dhi;
            if (load_file_shared(p, path, ph[i].offset, va, ph[i].filesz, &dlo, &dhi)) {
                uint64_t tail = va + ph[i].filesz;
                if (dlo > va && load_file_bytes(p, path, ph[i].offset, va, dlo - va, prot | PROT_WRITE) != 0) return -ENOMEM;
                if (dhi < tail && load_file_bytes(p, path, ph[i].offset + (dhi - va), dhi, tail - dhi, prot | PROT_WRITE) != 0) return -ENOMEM;
            } else if (load_file_bytes(p, path, ph[i].offset, va, ph[i].filesz, prot | PROT_WRITE) != 0)
                return -ENOMEM;
        }
        if (!*phdr_va && eh.phoff >= ph[i].offset && eh.phoff < ph[i].offset + ph[i].filesz)
            *phdr_va = va + (eh.phoff - ph[i].offset);
    }
    /* write access was for loading: every page gets its region's protection */
    {
        mm64_t *mm = mm_of(p);
        uint64_t lo_va = (lo + bias) & ~0xFFFull, hi_va = (hi + bias + 0xFFF) & ~0xFFFull;
        for (int k = 0; k < mm->n; k++) {
            uint64_t s0 = mm->v[k].start > lo_va ? mm->v[k].start : lo_va;
            uint64_t e0 = mm->v[k].end < hi_va ? mm->v[k].end : hi_va;
            if (s0 < e0) protect_level(p->pgdir, 4, 0, s0, e0, pte_flags(mm->v[k].prot));
        }
    }
    *entry = eh.entry + bias;
    *phnum = eh.phnum;
    *bias_io = bias;
    if (end_out) *end_out = (hi + bias + 0xFFF) & ~0xFFFull;
    return 0;
}

/* writes into the program's (already present) memory */
static int put_user(proc_t *p, uint64_t va, const void *src, uint64_t n)
{
    const uint8_t *s = src;
    while (n) {
        if (!fault_in(p, va, 1)) return -1;
        uint64_t phys = paging_virt_to_phys(p->pgdir, va);
        uint64_t chunk = PAGE_SIZE - (va & 0xFFF);
        if (chunk > n) chunk = n;
        memcpy(P2V(phys), s, (size_t)chunk);
        va += chunk; s += chunk; n -= chunk;
    }
    return 0;
}

/* Builds the address space of a 64-bit program: its segments, the dynamic linker (PT_INTERP),
 * the stack with argv, envp and the auxiliary vector. The process `p` must have its tables
 * (p->pgdir) and no map yet. */
int linux64_load(proc_t *p, const char *path, int argc, const char *const argv[],
                 int envc, const char *const envp[], uint64_t *entry_out, uint64_t *sp_out)
{
    mm64_t *mm = malloc(sizeof(mm64_t));
    if (!mm) return -ENOMEM;
    memset(mm, 0, sizeof(*mm));
    p->mm64 = mm;

    uint64_t bias = PIE_BASE, entry, phdr, end;
    uint16_t phnum;
    char *interp = 0;
    int rc = load_elf64(p, path, &bias, &entry, &phdr, &phnum, &interp, &end);
    if (rc) return rc;
    mm->brk_base = mm->brk = end;
    uint64_t start = entry, interp_base = 0;
    if (interp) {
        uint64_t ib = INTERP_BASE, ientry, iphdr;
        uint16_t iphnum;
        rc = load_elf64(p, interp, &ib, &ientry, &iphdr, &iphnum, 0, 0);
        free(interp);
        if (rc) return rc;
        interp_base = ib;
        start = ientry;
    }

    /* the stack: reserved whole, pages when touched */
    if (vma_insert(p, STACK_TOP - STACK_SIZE, STACK_TOP, PROT_READ | PROT_WRITE) != 0) return -ENOMEM;
    uint64_t sp = STACK_TOP;
    uint64_t *argv_va = malloc(sizeof(uint64_t) * (uint32_t)(argc + envc + 2));
    if (!argv_va) return -ENOMEM;
#define PUSH_STR(s, out) do { uint64_t l_ = strlen(s) + 1; sp -= l_; if (put_user(p, sp, (s), l_)) { free(argv_va); return -E2BIG; } (out) = sp; } while (0)
    uint64_t execfn;
    PUSH_STR(path, execfn);
    for (int i = envc - 1; i >= 0; i--) PUSH_STR(envp[i], argv_va[argc + 1 + i]);
    for (int i = argc - 1; i >= 0; i--) PUSH_STR(argv[i], argv_va[i]);
    uint64_t platform;
    PUSH_STR("x86_64", platform);
#undef PUSH_STR
    uint8_t rnd[16];
    csprng_fill(rnd, sizeof(rnd));
    sp -= 16;
    put_user(p, sp, rnd, 16);
    uint64_t random_va = sp;

    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
    uint64_t aux[] = {
        3, phdr, 4, sizeof(elf64_phdr_t), 5, phnum, 6, PAGE_SIZE, 7, interp_base, 8, 0, 9, entry,
        11, auth_uid(), 12, auth_uid(), 13, auth_gid(), 14, auth_gid(), 16, d, 17, 100,
        23, 0, 25, random_va, 31, execfn, 15, platform, 0, 0
    };
    uint64_t words = 1 + (uint64_t)argc + 1 + (uint64_t)envc + 1 + sizeof(aux) / 8;
    sp = (sp - words * 8) & ~15ull;
    uint64_t at = sp;
    uint64_t v = (uint64_t)argc;
    put_user(p, at, &v, 8); at += 8;
    for (int i = 0; i < argc; i++) { put_user(p, at, &argv_va[i], 8); at += 8; }
    v = 0; put_user(p, at, &v, 8); at += 8;
    for (int i = 0; i < envc; i++) { put_user(p, at, &argv_va[argc + 1 + i], 8); at += 8; }
    v = 0; put_user(p, at, &v, 8); at += 8;
    put_user(p, at, aux, sizeof(aux));
    p->auxv_va = at; p->auxv_len = (uint32_t)sizeof(aux);
    free(argv_va);
    *entry_out = start;
    *sp_out = sp;
    return 0;
}

/* ------------------------------------------------------------------ syscalls */

/* the shared code's 32-bit error values (0xFFFFF001..) become 64-bit ones */
static uint64_t sx(uint64_t r)
{
    if (r >= 0xFFFFF001ull && r <= 0xFFFFFFFFull) return (uint64_t)(int64_t)(int32_t)(uint32_t)r;
    return r;
}

static uint64_t call32(uint32_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                       uint64_t f, registers_t *r)
{
    return sx(lx_dispatch32(nr, a, b, c, d, e, f, r));
}

/* x86-64 struct stat from the shared i386 stat64 */
static uint64_t put_stat(uint64_t dst, const linux_stat64_t *s)
{
    struct {
        uint64_t dev, ino, nlink;
        uint32_t mode, uid, gid, pad0;
        uint64_t rdev;
        int64_t size, blksize, blocks;
        uint64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
        int64_t unused[3];
    } st;
    memset(&st, 0, sizeof(st));
    st.dev = s->st_dev;
    st.ino = s->st_ino;
    st.nlink = s->st_nlink;
    st.mode = s->st_mode;
    st.uid = s->st_uid;
    st.gid = s->st_gid;
    st.rdev = s->st_rdev;
    st.size = s->st_size;
    st.blksize = s->st_blksize;
    st.blocks = s->st_blocks;
    st.atime = (uint32_t)s->atime_sec; st.atime_ns = s->atime_nsec;
    st.mtime = (uint32_t)s->mtime_sec; st.mtime_ns = s->mtime_nsec;
    st.ctime = (uint32_t)s->ctime_sec; st.ctime_ns = s->ctime_nsec;
    if (!lx_user_wr_ok(dst, sizeof(st))) return (uint64_t)-EFAULT;
    memcpy((void *)(uintptr_t)dst, &st, sizeof(st));
    return 0;
}

int lx_at_enter(int dirfd, uint64_t path_ptr, char *saved);
int lx_fchdir(int fd);
int lx_fchmod(int fd, uint32_t mode);
void lx_at_restore(const char *saved);

/* an *at call (unlinkat, mkdirat...) with a directory descriptor: runs with that directory as the working one */
static uint64_t at_call(int dirfd, uint64_t path_ptr, uint32_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d, registers_t *r)
{
    char saved[VFS_NAME_LEN];
    int e = lx_at_enter(dirfd, path_ptr, saved);
    if (e < 0) return (uint64_t)(int64_t)e;
    uint64_t ret = call32(nr, a, b, c, d, 0, 0, r);
    if (e > 0) lx_at_restore(saved);
    return ret;
}

static uint64_t sys_stat_at(int dirfd, uint64_t path, uint64_t buf, uint32_t flags)
{
    linux_stat64_t s;
    int r = lx_stat_at(dirfd, path, flags, &s);
    if (r < 0) return (uint64_t)(int64_t)r;
    return put_stat(buf, &s);
}

/* readv/writev with 16-byte iovecs: one 32-bit read/write per piece */
static uint64_t sys_rwv(int write, int fd, uint64_t iov, uint64_t cnt, registers_t *r)
{
    if (cnt > 1024 || !lx_user_range_ok(iov, cnt * 16)) return (uint64_t)-EFAULT;
    const uint64_t *v = (const uint64_t *)(uintptr_t)iov;
    uint64_t total = 0;
    for (uint64_t i = 0; i < cnt; i++) {
        if (!v[2 * i + 1]) continue;
        uint64_t n = call32(write ? 4 : 3, (uint64_t)fd, v[2 * i], v[2 * i + 1], 0, 0, 0, r);
        if ((int64_t)n < 0) return total ? total : n;
        total += n;
        if (n < v[2 * i + 1]) break;
    }
    return total;
}

/* sendmsg/recvmsg: the x86-64 msghdr, done as sendto/recvfrom of each piece */
static uint64_t sys_msg(int send, int fd, uint64_t msg, uint32_t flags, registers_t *r)
{
    if (!lx_user_range_ok(msg, 56)) return (uint64_t)-EFAULT;
    uint64_t *m = (uint64_t *)(uintptr_t)msg;           /* name, namelen, iov, iovlen, control, controllen, flags */
    uint64_t name = m[0], namelen = (uint32_t)m[1], iov = m[2], iovlen = m[3];
    if (iovlen > 1024 || !lx_user_range_ok(iov, iovlen * 16)) return (uint64_t)-EFAULT;
    const uint64_t *v = (const uint64_t *)(uintptr_t)iov;
    uint64_t total = 0, want = 0, since = 0;
    uint64_t control = m[4], controllen = m[5];
    uint32_t room = 0;
    int groups[8], ng = 0, held = 0;
    for (uint64_t i = 0; i < iovlen; i++) want += v[2 * i + 1];
    if (send && control && controllen >= 16 && lx_user_range_ok(control, controllen)) {      /* SCM_RIGHTS: descriptors travel with the data */
        const uint8_t *c = (const uint8_t *)(uintptr_t)control;
        uint64_t off = 0;
        while (off + 16 <= controllen) {
            uint64_t clen;
            int32_t level, type;
            memcpy(&clen, c + off, 8); memcpy(&level, c + off + 8, 4); memcpy(&type, c + off + 12, 4);
            if (clen < 16 || off + clen > controllen) break;
            if (level == 1 && type == 1 && clen >= 20 && ng < 8) {
                int fds[64], n = (int)((clen - 16) / 4);
                if (n > 64) n = 64;
                memcpy(fds, c + off + 16, (size_t)n * 4);
                if (!held) {                                 /* they belong to the bytes written next: no other thread's may come between */
                    int rc = scm_begin(fd, flags, &room);
                    if (rc < 0) return (uint64_t)(int64_t)rc;
                    held = 1;
                }
                int rc = scm_send_fds(fd, fds, n, (uint32_t)want);
                if (rc < 0) { for (int k = 0; k < ng; k++) scm_sent(groups[k], 0); task_preempt_enable(); return (uint64_t)(int64_t)rc; }
                groups[ng++] = rc;
            }
            off += (clen + 7) & ~7ull;
        }
    }
    if (!send && (flags & 0x22u) == 0x22u && lx_netlink_next(fd) >= 0) {                     /* MSG_PEEK | MSG_TRUNC: how long is it (`ip` asks first) */
        int n = lx_netlink_next(fd);
        ((uint32_t *)m)[12] = 0x20;
        return n ? (uint64_t)n : (uint64_t)-EAGAIN;
    }
    if (!send) since = scm_read_pos(fd);
    uint64_t bad = 0;
    for (uint64_t i = 0; i < iovlen; i++) {
        uint64_t at = v[2 * i], left = v[2 * i + 1], n;
        if (!left) continue;
        if (held) {                                          /* what there is room for now goes with the descriptors, the rest may wait */
            uint64_t len = left < room ? left : room;
            n = call32(369, (uint64_t)fd, at, len, flags, i ? 0 : name, i ? 0 : namelen, r);
            held = 0;
            task_preempt_enable();
            if ((int64_t)n < 0) { bad = n; break; }
            total += n; at += n; left -= n;
            if (n < len) break;
            if (!left) continue;
        }
        if (send) n = call32(369, (uint64_t)fd, at, left, flags, i ? 0 : name, i ? 0 : namelen, r);
        else n = call32(371, (uint64_t)fd, at, left, flags | (total ? 0x40u : 0), i ? 0 : name, i ? 0 : (name ? msg + 8 : 0), r);
        if ((int64_t)n < 0) { bad = n; break; }
        total += n;
        if (n < left) break;
        if (!send && scm_passed(fd, since)) break;           /* a message's end */
    }
    if (held) task_preempt_enable();
    for (int k = 0; k < ng; k++) scm_sent(groups[k], (uint32_t)total);
    if (bad && !total) return bad;
    if (!send) {
        int got = 0, fds[64], maxfds = 0, lost = 0;
        if (control && controllen >= 20 && lx_user_range_ok(control, controllen)) maxfds = (int)((controllen - 16) / 4);
        if (maxfds > 64) maxfds = 64;
        if (!(flags & 2u)) got = scm_recv_fds(fd, since, fds, maxfds, (flags & 0x40000000u) != 0, &lost);     /* (MSG_PEEK leaves them) */
        if (got > 0) {
            uint8_t *c = (uint8_t *)(uintptr_t)control;
            uint64_t clen = 16 + (uint64_t)got * 4;
            int32_t level = 1, type = 1;
            memcpy(c, &clen, 8); memcpy(c + 8, &level, 4); memcpy(c + 12, &type, 4);
            memcpy(c + 16, fds, (size_t)got * 4);
            m[5] = (clen + 7) & ~7ull;
        }
        if (got <= 0) m[5] = 0;
        ((uint32_t *)m)[12] = lost ? 8 : 0;                                   /* MSG_CTRUNC */
    }
    return total;
}

/* the private pages of [start, end) are given back; the regions stay, and a page touched again is a new one, all zeros. Shared pages stay. */
static void discard_level(uint64_t *t, int level, uint64_t base, uint64_t start, uint64_t end)
{
    uint64_t span = 1ull << (12 + 9 * (level - 1));
    int first = start > base ? (int)((start - base) / span) : 0;
    for (int i = first; i < 512; i++) {
        uint64_t lo = base + (uint64_t)i * span;
        if (lo >= end) break;
        if (!(t[i] & PTE_PRESENT) && !(level == 1 && (t[i] & PTE_SAVED))) continue;
        uint64_t phys = t[i] & 0x000FFFFFFFFFF000ull;
        if (level > 1) { discard_level((uint64_t *)P2V(phys), level - 1, lo, start, end); continue; }
        if (t[i] & PTE_SHARED) continue;
        t[i] = 0;
        asm volatile("invlpg (%0)" : : "r"(lo) : "memory");
        free_physical_page(phys);                   /* (one owner fewer, where a fork shares it) */
    }
}

/* madvise: MADV_DONTNEED (4) gives anonymous memory back: what is read afterwards is zeros (jemalloc, Go and others check).
 * MADV_FREE (8) lets the system take it whenever it likes: now */
static uint64_t sys_madvise(uint64_t addr, uint64_t len, int advice)
{
    proc_t *p = proc_current();
    if (addr & 0xFFF) return (uint64_t)-EINVAL;
    if ((advice != 4 && advice != 8) || !p || !len) return 0;
    uint64_t end = (addr + len + 0xFFF) & ~0xFFFull;
    if (end <= addr || end > PAGING_USER_END) return (uint64_t)-ENOMEM;
    if (p->pgdir) discard_level(p->pgdir, 4, 0, addr, end);
    return 0;
}

/* timers: alarm, setitimer(ITIMER_REAL) and POSIX timers; they fire a signal at the program (see proc_timers_poll) */
static uint64_t ms_of(int64_t sec, int64_t sub, int64_t per_sec_sub) { return (uint64_t)sec * 1000u + (uint64_t)((sub * 1000) / per_sec_sub) + ((sub * 1000) % per_sec_sub ? 1 : 0); }

static uint64_t sys_timers(int nr, uint64_t a, uint64_t b, uint64_t c)
{
    proc_t *p = proc_current();
    if (!p) return (uint64_t)-ESRCH;
    proc_timers_poll(p);
    uint64_t now = debugmon_uptime_ms64();
    if (nr == 37) {                                                            /* alarm(seconds): the seconds that were left */
        uint64_t left = p->timers[7].used && p->timers[7].next > now ? (p->timers[7].next - now + 999) / 1000 : 0;
        p->timers[7].used = a != 0; p->timers[7].sig = 14; p->timers[7].interval = 0;
        p->timers[7].next = a ? now + a * 1000u : 0;
        return left;
    }
    if (nr == 36 || nr == 38) {                                                // getitimer(which, curr) / setitimer(which, new, old)
        if (a != 0) return (uint64_t)-EINVAL;                                  // only ITIMER_REAL
        uint64_t oldp = nr == 36 ? b : c;
        if (oldp) {
            int64_t v[4] = { 0, 0, 0, 0 };
            uint64_t rem = p->timers[7].used && p->timers[7].next > now ? p->timers[7].next - now : 0;
            v[0] = (int64_t)(p->timers[7].interval / 1000); v[1] = (int64_t)(p->timers[7].interval % 1000) * 1000;
            v[2] = (int64_t)(rem / 1000); v[3] = (int64_t)(rem % 1000) * 1000;
            if (!lx_user_wr_ok(oldp, 32)) return (uint64_t)-EFAULT;
            memcpy((void *)(uintptr_t)oldp, v, 32);
        }
        if (nr == 38 && b) {
            int64_t v[4];
            if (!lx_user_range_ok(b, 32)) return (uint64_t)-EFAULT;
            memcpy(v, (const void *)(uintptr_t)b, 32);
            uint64_t val = ms_of(v[2], v[3], 1000000), iv = ms_of(v[0], v[1], 1000000);
            p->timers[7].used = 1; p->timers[7].sig = 14; p->timers[7].interval = iv;
            p->timers[7].next = val ? now + val : 0;
        }
        return 0;
    }
    if (nr == 222) {                                                           // timer_create(clock, sigevent *, timer_t *)
        if (!lx_user_wr_ok(c, 4)) return (uint64_t)-EFAULT;
        int sig = 14, notify = 0;
        if (b) {
            if (!lx_user_range_ok(b, 20)) return (uint64_t)-EFAULT;
            int32_t sv[5]; memcpy(sv, (const void *)(uintptr_t)b, 20);
            sig = sv[2]; notify = sv[3] & 0xF;
            if (notify != 0 && notify != 1 && notify != 4) return (uint64_t)-EINVAL;
            if (notify == 1) sig = 0;                                           // SIGEV_NONE: nothing is sent
            else if (sig < 1 || sig > 64) return (uint64_t)-EINVAL;
        }
        for (int i = 0; i < 7; i++) {
            if (p->timers[i].used) continue;
            p->timers[i].used = 1; p->timers[i].sig = sig; p->timers[i].next = 0; p->timers[i].interval = 0;
            int32_t id = i;
            memcpy((void *)(uintptr_t)c, &id, 4);
            return 0;
        }
        return (uint64_t)-EAGAIN;
    }
    int id = (int)a;
    if (id < 0 || id >= 7 || !p->timers[id].used) return (uint64_t)-EINVAL;
    if (nr == 223) {                                                           // timer_settime(id, flags, new, old)
        uint64_t newp = c, oldp = 0;
        (void)oldp;
        if (!lx_user_range_ok(newp, 32)) return (uint64_t)-EFAULT;
        int64_t v[4]; memcpy(v, (const void *)(uintptr_t)newp, 32);
        uint64_t iv = ms_of(v[0], v[1], 1000000000), val = ms_of(v[2], v[3], 1000000000);
        if (b & 1) { uint64_t at = val; val = at > now ? at - now : 1; }       // TIMER_ABSTIME (of the monotonic clock)
        p->timers[id].interval = iv;
        p->timers[id].next = val ? now + val : 0;
        return 0;
    }
    if (nr == 224) {                                                           // timer_gettime(id, curr)
        if (!lx_user_wr_ok(b, 32)) return (uint64_t)-EFAULT;
        uint64_t rem = p->timers[id].next > now ? p->timers[id].next - now : 0;
        int64_t v[4] = { (int64_t)(p->timers[id].interval / 1000), (int64_t)(p->timers[id].interval % 1000) * 1000000, (int64_t)(rem / 1000), (int64_t)(rem % 1000) * 1000000 };
        memcpy((void *)(uintptr_t)b, v, 32);
        return 0;
    }
    if (nr == 225) return 0;                                                   // timer_getoverrun
    p->timers[id].used = 0; p->timers[id].next = 0;                            // timer_delete
    return 0;
}

static uint64_t sys_clock_gettime(uint32_t clk, uint64_t ts)
{
    return call32(403, clk, ts, 0, 0, 0, 0, 0);                            /* clock_gettime64 */
}

static uint64_t sys_gettimeofday(uint64_t tv)
{
    if (!tv) return 0;
    int64_t ts[2];
    if (!lx_user_wr_ok(tv, 16)) return (uint64_t)-EFAULT;
    uint64_t r = call32(403, 0, (uint64_t)(uintptr_t)tv, 0, 0, 0, 0, 0);
    if (r) return r;
    memcpy(ts, (void *)(uintptr_t)tv, 16);
    ts[1] /= 1000;
    memcpy((void *)(uintptr_t)tv, ts, 16);
    return 0;
}

static uint64_t sys_sysinfo(uint64_t dst)
{
    struct {
        int64_t uptime;
        uint64_t loads[3], totalram, freeram, sharedram, bufferram, totalswap, freeswap;
        uint16_t procs, pad;
        uint32_t pad2;
        uint64_t totalhigh, freehigh;
        uint32_t mem_unit;
        char rest[4];
    } si;
    memset(&si, 0, sizeof(si));
    si.uptime = (int64_t)(debugmon_uptime_ms64() / 1000);
    si.totalram = (uint64_t)get_total_pages() * PAGE_SIZE;
    si.freeram = (uint64_t)(get_total_pages() - get_used_pages()) * PAGE_SIZE;
    si.procs = 1;
    si.mem_unit = 1;
    if (!lx_user_wr_ok(dst, sizeof(si))) return (uint64_t)-EFAULT;
    memcpy((void *)(uintptr_t)dst, &si, sizeof(si));
    return 0;
}

static uint64_t sys_arch_prctl(uint32_t code, uint64_t addr)
{
    task_t *t = task_current();
    switch (code) {
        case 0x1002:                                                       /* ARCH_SET_FS */
            if (addr >= PAGING_USER_END) return (uint64_t)-EPERM;
            t->fs_base = addr;
            asm volatile("movl %0, %%fs" : : "r"(0));                        /* (Wine's 32-bit code has a selector in it) */
            wrmsr(MSR_FS, addr);
            return 0;
        case 0x1003:                                                       /* ARCH_GET_FS */
            if (!lx_user_wr_ok(addr, 8)) return (uint64_t)-EFAULT;
            *(uint64_t *)(uintptr_t)addr = t->fs_base;
            return 0;
        case 0x1001:                                                       /* ARCH_SET_GS (Wine's TEB) */
            if (addr >= PAGING_USER_END) return (uint64_t)-EPERM;
            t->gs_base = addr;
            wrmsr(MSR_GS, addr);
            return 0;
        case 0x1004:                                                       /* ARCH_GET_GS */
            if (!lx_user_wr_ok(addr, 8)) return (uint64_t)-EFAULT;
            *(uint64_t *)(uintptr_t)addr = t->gs_base;
            return 0;
        default:
            return (uint64_t)-EINVAL;
    }
}

/* ------------------------------------------------------------------ signals */

#define SA_SIGINFO   0x4u
#define SA_ONSTACK   0x08000000u
#define SA_RESTORER  0x04000000u
#define SA_NODEFER   0x40000000u
#define SA_RESETHAND 0x80000000u
#define SIGBIT(n) (1ull << ((n) - 1))

static uint64_t sys_rt_sigaction(int sig, uint64_t act, uint64_t oact, uint64_t size)
{
    proc_t *p = proc_current();
    if (!p || sig < 1 || sig > 64 || size != 8) return (uint64_t)-EINVAL;
    if (act && (sig == 9 || sig == 19)) return (uint64_t)-EINVAL;
    uint64_t in[4];
    if (act) {
        if (!lx_user_range_ok(act, 32)) return (uint64_t)-EFAULT;
        memcpy(in, (const void *)(uintptr_t)act, 32);           /* handler, flags, restorer, mask */
    }
    if (oact) {
        if (!lx_user_wr_ok(oact, 32)) return (uint64_t)-EFAULT;
        uint64_t out[4] = { p->sig_handler[sig], p->sig_flags[sig], p->sig_restorer[sig], p->sig_mask[sig] };
        memcpy((void *)(uintptr_t)oact, out, 32);
    }
    if (act) {
        p->sig_handler[sig] = in[0];
        p->sig_flags[sig] = in[1];
        p->sig_restorer[sig] = in[2];
        p->sig_mask[sig] = in[3] & ~(SIGBIT(9) | SIGBIT(19));
        if (in[0] <= 1) p->sig_pending &= ~SIGBIT(sig);         /* default or ignored: nothing to run */
    }
    return 0;
}

static uint64_t sys_rt_sigprocmask(int how, uint64_t set, uint64_t oset, uint64_t size)
{
    task_t *t = task_current();
    if (size != 8 || !t) return (uint64_t)-EINVAL;
    uint64_t in = 0;
    if (set) {
        if (!lx_user_range_ok(set, 8)) return (uint64_t)-EFAULT;
        memcpy(&in, (const void *)(uintptr_t)set, 8);
    }
    if (oset) {
        if (!lx_user_wr_ok(oset, 8)) return (uint64_t)-EFAULT;
        memcpy((void *)(uintptr_t)oset, &t->sig_blocked, 8);
    }
    if (set) {
        if (how == 0) t->sig_blocked |= in;                     /* SIG_BLOCK */
        else if (how == 1) t->sig_blocked &= ~in;               /* SIG_UNBLOCK */
        else if (how == 2) t->sig_blocked = in;                 /* SIG_SETMASK */
        else return (uint64_t)-EINVAL;
        t->sig_blocked &= ~(SIGBIT(9) | SIGBIT(19));
    }
    return 0;
}

/* the FPU/SSE state the program had at the system call: syscall_entry64 saved it below the frame */
static uint8_t *saved_fpu(registers_t *r) { return (uint8_t *)r - 520; }

/* the kernel's struct sigcontext (glibc's mcontext_t has the same layout) */
typedef struct {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15, rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2, fpstate, reserved[8];
} sigcontext64_t;

typedef struct {
    uint64_t flags, link;
    uint64_t ss_sp; int32_t ss_flags, pad; uint64_t ss_size;
    sigcontext64_t mc;
    uint64_t sigmask;
} ucontext64_t;

/* runs the handler of a signal that is waiting, when returning to the program: the frame Linux
 * builds (rt_sigframe: the restorer's address, ucontext, siginfo, FPU state) on its stack */
static void deliver_signal(registers_t *r)
{
    proc_t *p = proc_current();
    task_t *t = task_current();
    if (!p || !t || p->linux_abi != 2) return;
    uint64_t ready = (p->sig_pending | t->sig_tpending) & ~t->sig_blocked;
    if (!ready) {
        if (t->has_saved_sigmask) { t->sig_blocked = t->saved_sigmask; t->has_saved_sigmask = 0; }
        return;
    }
    int sig = 1;
    while (!(ready & SIGBIT(sig))) sig++;
    p->sig_pending &= ~SIGBIT(sig);
    t->sig_tpending &= ~SIGBIT(sig);
    uint64_t handler = p->sig_handler[sig];
    if (handler <= 1) {                                         /* changed meanwhile */
        if (t->has_saved_sigmask) { t->sig_blocked = t->saved_sigmask; t->has_saved_sigmask = 0; }
        return;
    }
    if (p->tracer) {                                            /* ptrace: the tracer sees the signal, and may change or drop it */
        int ns = ptrace_signal_stop(p, r, sig);
        if (ns != sig) {
            if (ns <= 0 || ns > 64) return;
            sig = ns;
            handler = p->sig_handler[sig];
            if (handler <= 1) { p->pt_deliver_mask |= 1ull << (sig - 1); proc_signal(p, sig); return; }
        }
    }

    uint64_t base = r->rsp;
    if ((p->sig_flags[sig] & SA_ONSTACK) && t->alt_size && !(t->alt_flags & 2u) &&      /* sigaltstack: Go runs its handlers there */
        !(r->rsp > t->alt_sp && r->rsp <= t->alt_sp + t->alt_size))
        base = t->alt_sp + t->alt_size;
    uint64_t sp = (base - 128) & ~63ull;                        /* past the red zone */
    sp -= 512;
    uint64_t fp = sp;                                           /* fxsave image, 64-byte aligned */
    uint64_t frame = ((fp - (8 + sizeof(ucontext64_t) + 128)) & ~15ull) - 8;
    uint64_t uc_va = frame + 8, si_va = uc_va + sizeof(ucontext64_t);

    ucontext64_t uc;
    memset(&uc, 0, sizeof(uc));
    sigcontext64_t *m = &uc.mc;
    m->r8 = r->r8; m->r9 = r->r9; m->r10 = r->r10; m->r11 = r->r11;
    m->r12 = r->r12; m->r13 = r->r13; m->r14 = r->r14; m->r15 = r->r15;
    m->rdi = r->rdi; m->rsi = r->rsi; m->rbp = r->rbp; m->rbx = r->rbx;
    m->rdx = r->rdx; m->rax = r->rax; m->rcx = r->rcx; m->rsp = r->rsp;
    m->rip = r->rip; m->eflags = r->rflags;
    m->cs = (uint16_t)r->cs; m->ss = (uint16_t)r->ss;           /* (0x23: it was in 32-bit code) */
    m->fpstate = fp;
    uc.sigmask = t->has_saved_sigmask ? t->saved_sigmask : t->sig_blocked;       /* after rt_sigsuspend: the mask from before it */
    uint8_t info[128];
    memset(info, 0, sizeof(info));
    int32_t code = sig == 17 ? 1 : 0;                           /* CLD_EXITED, SI_USER */
    memcpy(info, &sig, 4);
    memcpy(info + 8, &code, 4);
    uint64_t ret = p->sig_restorer[sig];
    if (put_user(p, fp, saved_fpu(r), 512) || put_user(p, si_va, info, sizeof(info)) ||
        put_user(p, uc_va, &uc, sizeof(uc)) || put_user(p, frame, &ret, 8)) {
        p->term_sig = 11;                                       /* no stack for it: as Linux, SIGSEGV */
        proc_exit(128 + 11);
    }
    if (t->has_saved_sigmask) { t->sig_blocked = t->saved_sigmask; t->has_saved_sigmask = 0; }
    t->sig_blocked |= p->sig_mask[sig];
    if (!(p->sig_flags[sig] & SA_NODEFER)) t->sig_blocked |= SIGBIT(sig);
    if (p->sig_flags[sig] & SA_RESETHAND) { p->sig_handler[sig] = 0; p->sig_flags[sig] = 0; }
    t->sig_blocked &= ~(SIGBIT(9) | SIGBIT(19));
    r->cs = GDT_USER64_CS; r->ss = GDT_USER_DS;
    r->rsp = frame;
    r->rip = handler;
    r->rdi = (uint64_t)sig;
    r->rsi = si_va;
    r->rdx = uc_va;
    r->rax = 0;
    r->rflags &= ~(0x400ull | 0x100ull | 0x40000ull);           /* DF, TF, AC */
}

/* A fault of a 64-bit program (a page that is not there, a divide by zero, an illegal instruction, int3, a general protection
 * fault) is a signal for its handler if it has one: SIGSEGV, SIGFPE, SIGILL, SIGTRAP or SIGBUS, with the address in siginfo and the
 * registers (and the fault's number and error code) in the ucontext, as Linux does. The handler may change the context it is given
 * (Wine turns the fault into a Windows exception that way); rt_sigreturn then continues from it. 0 = no handler: the program ends. */
int linux64_fault_signal(registers_t *r, int vector, uint64_t cr2, uint64_t err)
{
    proc_t *p = proc_current();
    task_t *t = task_current();
    if (!p || !t || p->linux_abi != 2) return 0;
    int sig, code = 0x80;                                       /* SI_KERNEL */
    uint64_t addr = 0;
    switch (vector) {
    case 0:  sig = 8; code = 1; addr = r->rip; break;           /* divide error: SIGFPE, FPE_INTDIV */
    case 1:  sig = 5; code = 2; break;                          /* debug: SIGTRAP, TRAP_TRACE */
    case 3:  sig = 5; break;                                    /* int3: SIGTRAP */
    case 6:  sig = 4; code = 1; addr = r->rip; break;           /* undefined instruction: SIGILL, ILL_ILLOPC */
    case 13: sig = 11; break;                                   /* general protection: SIGSEGV */
    case 14: sig = 11; code = (err & 1) ? 2 : 1; addr = cr2; break;       /* page fault: SEGV_ACCERR / SEGV_MAPERR */
    case 17: sig = 7; code = 1; addr = cr2; break;              /* alignment check: SIGBUS, BUS_ADRALN */
    default: return 0;
    }
    uint64_t handler = p->sig_handler[sig];
    {                                                           /* the first few faults go to the serial log: where, and at what address */
        static int logged;
        if (logged < 24) {
            logged++;
            char l[160] = "linux64 fault: sig=", h[20];
            uint64_t v[5] = { (uint64_t)sig, r->rip, addr, handler, r->rsp };
            static const char *const n[5] = { "", " rip=", " addr=", " handler=", " rsp=" };
            for (int k = 0; k < 5; k++) {
                if (k) strcat(l, n[k]);
                for (int i = 0; i < 16; i++) h[i] = "0123456789abcdef"[(v[k] >> (60 - 4 * i)) & 15];
                h[16] = 0; strcat(l, h);
            }
            strcat(l, "\n"); serial_write(l);
            {                                                   /* where the library the fault is in begins: the run of regions that touch, back from rip */
                mm64_t *fm = mm_of(p);
                uint64_t run = 0;
                for (int i = 0; fm && i < fm->n; i++) if (fm->v[i].start <= r->rip && r->rip < fm->v[i].end) run = fm->v[i].start;
                for (int again = run != 0, guard = 0; again && guard < 64; guard++) {
                    again = 0;
                    for (int i = 0; i < fm->n; i++) if (fm->v[i].end == run) { run = fm->v[i].start; again = 1; break; }
                }
                uint64_t vs = 0, pv = 0;                          /* the region rip is in, and the one just before it (a library's first segment) */
                for (int i = 0; fm && i < fm->n; i++) if (fm->v[i].start <= r->rip && r->rip < fm->v[i].end) vs = fm->v[i].start;
                for (int i = 0; fm && i < fm->n; i++) if (fm->v[i].end == vs) pv = fm->v[i].start;
                char b[100] = "  region run 0x", hx[20];
                uint64_t vv[3] = { run, vs, pv };
                static const char *const nn[3] = { "", " rip's region 0x", " the one before 0x" };
                for (int k = 0; k < 3; k++) {
                    for (int i = 0; i < 16; i++) hx[i] = "0123456789abcdef"[(vv[k] >> (60 - 4 * i)) & 15];
                    hx[16] = 0; if (k) strcat(b, nn[k]); strcat(b, hx);
                }
                strcat(b, "\n"); serial_write(b);
            }
            if (logged == 1) {                                  /* once: the regions, to turn the addresses into offsets in the libraries */
                static char mb[24576];
                int mn = lx_maps_text(p, mb, (int)sizeof(mb) - 1);
                mb[mn] = 0; serial_write(mb);
            }
        }
    }
    if (handler <= 1 || (t->sig_blocked & SIGBIT(sig))) return 0;        /* as Linux: no handler, or blocked: the default (it ends) */
    uint64_t base = r->rsp;
    if ((p->sig_flags[sig] & SA_ONSTACK) && t->alt_size && !(t->alt_flags & 2u) &&
        !(r->rsp > t->alt_sp && r->rsp <= t->alt_sp + t->alt_size))
        base = t->alt_sp + t->alt_size;
    uint64_t sp = (base - 128) & ~63ull;
    sp -= 512;
    uint64_t fp = sp;
    uint64_t frame = ((fp - (8 + sizeof(ucontext64_t) + 128)) & ~15ull) - 8;
    uint64_t uc_va = frame + 8, si_va = uc_va + sizeof(ucontext64_t);
    static uint8_t fpu[512] __attribute__((aligned(16)));       /* the program's FPU/SSE state, as the fault found it */
    asm volatile("fxsave %0" : "=m"(*(uint8_t (*)[512])fpu));
    ucontext64_t uc;
    memset(&uc, 0, sizeof(uc));
    sigcontext64_t *m = &uc.mc;
    m->r8 = r->r8; m->r9 = r->r9; m->r10 = r->r10; m->r11 = r->r11;
    m->r12 = r->r12; m->r13 = r->r13; m->r14 = r->r14; m->r15 = r->r15;
    m->rdi = r->rdi; m->rsi = r->rsi; m->rbp = r->rbp; m->rbx = r->rbx;
    m->rdx = r->rdx; m->rax = r->rax; m->rcx = r->rcx; m->rsp = r->rsp;
    m->rip = r->rip; m->eflags = r->rflags;
    m->cs = (uint16_t)r->cs; m->ss = (uint16_t)r->ss;           /* (0x23: it was in 32-bit code) */
    m->err = err; m->trapno = (uint64_t)vector; m->cr2 = cr2;
    m->fpstate = fp;
    uc.sigmask = t->sig_blocked;
    uint8_t info[128];
    memset(info, 0, sizeof(info));
    int32_t c32 = code;
    memcpy(info, &sig, 4);
    memcpy(info + 8, &c32, 4);
    memcpy(info + 16, &addr, 8);                                /* si_addr */
    uint64_t ret = p->sig_restorer[sig];
    if (put_user(p, fp, fpu, 512) || put_user(p, si_va, info, sizeof(info)) ||
        put_user(p, uc_va, &uc, sizeof(uc)) || put_user(p, frame, &ret, 8))
        return 0;                                               /* no stack for it: the program ends */
    t->sig_blocked |= p->sig_mask[sig];
    if (!(p->sig_flags[sig] & SA_NODEFER)) t->sig_blocked |= SIGBIT(sig);
    if (p->sig_flags[sig] & SA_RESETHAND) { p->sig_handler[sig] = 0; p->sig_flags[sig] = 0; }
    t->sig_blocked &= ~(SIGBIT(9) | SIGBIT(19));
    r->cs = GDT_USER64_CS; r->ss = GDT_USER_DS;
    r->rsp = frame;
    r->rip = handler;
    r->rdi = (uint64_t)sig;
    r->rsi = si_va;
    r->rdx = uc_va;
    r->rax = 0;
    r->rflags &= ~(0x400ull | 0x100ull | 0x40000ull);
    return 1;
}

/* back from a handler: the registers, FPU state and mask the frame holds */
static uint64_t sys_rt_sigreturn(registers_t *r)
{
    proc_t *p = proc_current();
    task_t *t = task_current();
    uint64_t uc_va = r->rsp;                                    /* the handler's ret took the restorer */
    ucontext64_t uc;
    if (!lx_user_range_ok(uc_va, sizeof(uc))) { p->term_sig = 11; proc_exit(128 + 11); }
    memcpy(&uc, (const void *)(uintptr_t)uc_va, sizeof(uc));
    sigcontext64_t *m = &uc.mc;
    if (m->rip >= PAGING_USER_END || m->rsp >= PAGING_USER_END) { p->term_sig = 11; proc_exit(128 + 11); }
    r->r8 = m->r8; r->r9 = m->r9; r->r10 = m->r10; r->r11 = m->r11;
    r->r12 = m->r12; r->r13 = m->r13; r->r14 = m->r14; r->r15 = m->r15;
    r->rdi = m->rdi; r->rsi = m->rsi; r->rbp = m->rbp; r->rbx = m->rbx;
    r->rdx = m->rdx; r->rcx = m->rcx; r->rsp = m->rsp; r->rip = m->rip;
    r->cs = m->cs == GDT_USER32_CS ? GDT_USER32_CS : GDT_USER64_CS;
    r->ss = GDT_USER_DS;
    if (r->cs == GDT_USER32_CS) { r->rip &= 0xFFFFFFFFu; r->rsp &= 0xFFFFFFFFu; }
    /* the flags a program may change (CF PF AF ZF SF TF DF OF AC), interrupts stay on */
    r->rflags = (r->rflags & ~0x40DD5ull) | (m->eflags & 0x40DD5ull) | 0x200ull;
    if (m->fpstate && lx_user_range_ok(m->fpstate, 512)) {
        uint8_t *dst = saved_fpu(r);
        memcpy(dst, (const void *)(uintptr_t)m->fpstate, 512);
        uint32_t mxcsr;
        memcpy(&mxcsr, dst + 24, 4);
        mxcsr &= 0xFFFFu;                                       /* reserved bits would fault fxrstor */
        memcpy(dst + 24, &mxcsr, 4);
    }
    t->sig_blocked = uc.sigmask & ~(SIGBIT(9) | SIGBIT(19));
    return m->rax;
}

/* sigaltstack(ss, old): the stack this thread's SA_ONSTACK handlers run on (stack_t: sp, flags, size) */
static uint64_t sys_sigaltstack(uint64_t ss, uint64_t old, registers_t *r)
{
    task_t *t = task_current();
    if (!t) return (uint64_t)-EINVAL;
    if (old) {
        uint64_t o[3];
        int on = t->alt_size && !(t->alt_flags & 2u) && r->rsp > t->alt_sp && r->rsp <= t->alt_sp + t->alt_size;
        o[0] = t->alt_size && !(t->alt_flags & 2u) ? t->alt_sp : 0;
        o[1] = (uint64_t)(uint32_t)(t->alt_size && !(t->alt_flags & 2u) ? (on ? 1u : 0u) : 2u);
        o[2] = t->alt_size;
        if (!lx_user_wr_ok(old, 24)) return (uint64_t)-EFAULT;
        memcpy((void *)(uintptr_t)old, o, 24);
    }
    if (ss) {
        uint64_t n[3];
        if (!lx_user_range_ok(ss, 24)) return (uint64_t)-EFAULT;
        memcpy(n, (const void *)(uintptr_t)ss, 24);
        uint32_t fl = (uint32_t)n[1];
        if (t->alt_size && !(t->alt_flags & 2u) && r->rsp > t->alt_sp && r->rsp <= t->alt_sp + t->alt_size)
            return (uint64_t)-EPERM;                            /* running on it now */
        if (fl & 2u) { t->alt_sp = 0; t->alt_size = 0; t->alt_flags = 2u; return 0; }
        if (n[2] < 2048) return (uint64_t)-ENOMEM;              /* MINSIGSTKSZ */
        t->alt_sp = n[0]; t->alt_size = n[2]; t->alt_flags = 0;
    }
    return 0;
}

/* tkill/tgkill: a handler if the program has one, else what the shared code does (abort...) */
static uint64_t sys_tgkill(int sig, uint32_t nr, uint64_t a, uint64_t b, uint64_t c, registers_t *r)
{
    proc_t *p = proc_current();
    /* a signal for another thread (Wine's server interrupts its clients' threads this way): that thread's own pending signal; a
     * thread of another process is signalled through the process (no handler: what the signal does by default) */
    {
        int tid = nr == 270 ? (int)b : (int)a;
        task_t *tt = tid > 0 ? task_by_pid((uint32_t)tid) : 0;
        if (tid > 0 && !tt) return (uint64_t)-ESRCH;                         /* no such thread */
        if (tt && tt != task_current() && tt->proc) {
            if (sig < 0 || sig > 64) return (uint64_t)-EINVAL;
            if (sig == 0) return 0;
            proc_t *tp = (proc_t *)tt->proc;
            if (tp->linux_abi == 2 && sig != 9 && sig != 19 && tp->sig_handler[sig] > 1) { tt->sig_tpending |= SIGBIT(sig); return 0; }
            return (uint64_t)(int64_t)proc_signal(tp, sig);
        }
    }
    if (p && sig > 0 && sig <= 64 && p->sig_handler[sig] > 1) {
        p->sig_pending |= SIGBIT(sig);
        return 0;
    }
    return call32(nr, a, b, c, 0, 0, 0, r);
}

int linux64_trace;


void linux64_syscall(registers_t *r)
{
    uint64_t nr = r->rax, a = r->rdi, b = r->rsi, c = r->rdx, d = r->r10, e = r->r8, f = r->r9;
    uint64_t ret = 0;
    proc_t *ptp = proc_current();
    if (ptp && ptp->tracer && ptp->pt_mode == 2) {                    /* ptrace: stopped at the entry of the call (the tracer may change it) */
        ptrace_syscall_stop(ptp, r, 1);
        nr = r->rax; a = r->rdi; b = r->rsi; c = r->rdx; d = r->r10; e = r->r8; f = r->r9;
    }
    proc_timers_poll(proc_current());                                  /* a timer that has run out signals the program now */
    proc_stop_wait(proc_current());                                    /* stopped (^Z, SIGSTOP): it goes on at SIGCONT */
    switch (nr) {
        case 0:   ret = call32(3, a, b, c, 0, 0, 0, r); break;                 /* read */
        case 1:   ret = call32(4, a, b, c, 0, 0, 0, r); break;                 /* write */
        case 2:   ret = call32(295, (uint64_t)-100, a, b, c, 0, 0, r); break;   /* open */
        case 3:   ret = call32(6, a, 0, 0, 0, 0, 0, r); break;                 /* close */
        case 436: {                                                            /* close_range(first, last, flags): glibc's closefrom */
            proc_t *cp = proc_current();
            uint64_t last = b < (uint64_t)(PROC_MAX_FDS + 2) ? b : (uint64_t)(PROC_MAX_FDS + 2);
            if (!cp || a > b || (c & ~6ull)) { ret = (uint64_t)-EINVAL; break; }
            for (uint64_t fdn = a < 3 && !(c & 4) ? 3 : a; fdn <= last; fdn++) {
                if (fdn < 3 || cp->fd[fdn - 3] == -1) continue;
                if (c & 4) cp->fd_flags[fdn - 3] |= 1u;                          /* CLOSE_RANGE_CLOEXEC */
                else call32(6, fdn, 0, 0, 0, 0, 0, r);
            }
            ret = 0;
            break;
        }
        case 4:   ret = sys_stat_at(-100, a, b, 0); break;                     /* stat */
        case 5: {                                                              /* fstat */
            linux_stat64_t st;
            int rr = lx_fd_stat((int)a, &st);
            ret = rr < 0 ? (uint64_t)(int64_t)rr : put_stat(b, &st);
            break;
        }
        case 6:   ret = sys_stat_at(-100, a, b, 0x100); break;                 /* lstat */
        case 7:   ret = call32(168, a, b, c, 0, 0, 0, r); break;               /* poll */
        case 8:   ret = ((int64_t)b > 0x7FFFFFFFll || (int64_t)b < -0x7FFFFFFFll) ? (uint64_t)-75 : call32(19, a, b, c, 0, 0, 0, r); break;   /* lseek (files are below 2 GB here: further is EOVERFLOW, not a wrapped offset) */
        case 9:   ret = sys_mmap(a, b, (uint32_t)c, (uint32_t)d, (int)e, f); break;
        case 10:  ret = sys_mprotect(a, b, (uint32_t)c); break;
        case 11:  ret = sys_munmap(a, b); break;
        case 29:  ret = sys_shmget((int)a, b, (uint32_t)c); break;                 /* shmget */
        case 30:  ret = sys_shmat((int)a, b, (uint32_t)c); break;                  /* shmat */
        case 31:  ret = sys_shmctl((int)a, (int)b, c); break;                      /* shmctl */
        case 67:  ret = sys_shmdt(a); break;                                       /* shmdt */
        case 12:  ret = sys_brk(a); break;
        case 13:  ret = sys_rt_sigaction((int)a, b, c, d); break;
        case 14:  ret = sys_rt_sigprocmask((int)a, b, c, d); break;
        case 15:  ret = sys_rt_sigreturn(r); break;
        case 16:  ret = call32(54, a, b, c, 0, 0, 0, r); break;                /* ioctl */
        case 17:  ret = d > 0x7FFFFFFFull ? (uint64_t)-75 : call32(180, a, b, c, d & 0xFFFFFFFFu, d >> 32, 0, r); break;  /* pread64 */
        case 18:  ret = d > 0x7FFFFFFFull ? (uint64_t)-27 : call32(181, a, b, c, d & 0xFFFFFFFFu, d >> 32, 0, r); break;  /* pwrite64 */
        case 19:  ret = sys_rwv(0, (int)a, b, c, r); break;                    /* readv */
        case 20:  ret = sys_rwv(1, (int)a, b, c, r); break;                    /* writev */
        case 21:  ret = call32(33, a, b, 0, 0, 0, 0, r); break;                /* access */
        case 22:  ret = call32(42, a, 0, 0, 0, 0, 0, r); break;                /* pipe */
        case 24:  ret = 0; task_yield(); break;                                /* sched_yield */
        case 25:  ret = sys_mremap(a, b, c, (uint32_t)d); break;
        case 135: {                                                            /* personality: kept, with no effect (a debugger turns address randomization off and checks) */
            proc_t *pp = proc_current();
            uint32_t old = pp ? pp->persona : 0;
            if (pp && (uint32_t)a != 0xFFFFFFFFu) pp->persona = (uint32_t)a;
            ret = old;
            break;
        }
        case 101: ret = sx(lx_ptrace(a, b, c, d, r)); break;                   /* ptrace: request, pid, addr, data */
        case 26:  if (a & 0xFFF) { ret = (uint64_t)-EINVAL; break; }                /* msync(addr, len, flags): to the file */
                  fmap_flush(proc_current(), a, a + ((b + 0xFFF) & ~0xFFFull), 0); ret = 0; break;
        case 28:  ret = sys_madvise(a, b, (int)c); break;                      /* madvise */
        case 32:  ret = call32(41, a, 0, 0, 0, 0, 0, r); break;                /* dup */
        case 33:  ret = call32(63, a, b, 0, 0, 0, 0, r); break;                /* dup2 */
        case 35:  ret = call32(407, 0, 0, a, b, 0, 0, r); break;               /* nanosleep: clock_nanosleep_time64 */
        case 39:  ret = call32(20, 0, 0, 0, 0, 0, 0, r); break;                /* getpid */
        case 41:  ret = call32(359, a, b, c, 0, 0, 0, r); break;               /* socket */
        case 42:  ret = call32(362, a, b, c, 0, 0, 0, r); break;               /* connect */
        case 44:  ret = call32(369, a, b, c, d, e, f, r); break;               /* sendto */
        case 45:  ret = call32(371, a, b, c, d, e, f, r); break;               /* recvfrom */
        case 46:  ret = sys_msg(1, (int)a, b, (uint32_t)c, r); break;          /* sendmsg */
        case 47:  ret = sys_msg(0, (int)a, b, (uint32_t)c, r); break;          /* recvmsg */
        case 48:  ret = call32(373, a, b, 0, 0, 0, 0, r); break;               /* shutdown */
        case 49:  ret = call32(361, a, b, c, 0, 0, 0, r); break;               /* bind */
        case 50:  ret = call32(363, a, b, 0, 0, 0, 0, r); break;               /* listen */
        case 43:  ret = call32(364, a, b, c, 0, 0, 0, r); break;               /* accept */
        case 288: ret = call32(364, a, b, c, d, 0, 0, r); break;               /* accept4 */
        case 51:  ret = call32(367, a, b, c, 0, 0, 0, r); break;               /* getsockname */
        case 52:  ret = call32(368, a, b, c, 0, 0, 0, r); break;               /* getpeername */
        case 53:  ret = call32(360, a, b, c, d, 0, 0, r); break;               /* socketpair */
        case 36: case 37: case 38: case 222: case 223: case 224: case 225: case 226:
            ret = sys_timers((int)nr, a, b, c); break;                         /* getitimer, alarm, setitimer, timer_create/settime/gettime/getoverrun/delete */
        case 34: {                                                             /* pause */
            proc_t *pp = proc_current();
            while (proc_timers_poll(pp), !((pp->sig_pending | task_current()->sig_tpending) & ~task_current()->sig_blocked)) task_sleep(20);
            ret = (uint64_t)-EINTR;
            break;
        }
        case 54:  ret = call32(366, a, b, c, d, e, 0, r); break;               /* setsockopt */
        case 55:  ret = call32(365, a, b, c, d, e, 0, r); break;               /* getsockopt */
        case 56:  ret = sx(lx_clone(r, (uint32_t)a, b, c, e, d)); break;       /* clone: flags, stack, ptid, ctid, tls */
        case 57:  ret = call32(2, 0, 0, 0, 0, 0, 0, r); break;                 /* fork */
        case 58:  ret = call32(190, 0, 0, 0, 0, 0, 0, r); break;               /* vfork */
        case 59:  ret = (uint64_t)(int64_t)lx_execve(a, b, c); break;          /* execve: only on failure */
        case 61:  ret = sx(lx_wait4((int)a, b, (uint32_t)c, d)); break;        /* wait4 */
        case 247: ret = sx(lx_waitid((int)a, (int)b, c, (uint32_t)d)); break;  /* waitid: idtype, id, siginfo, options */
        case 60:  ret = call32(1, a, 0, 0, 0, 0, 0, r); break;                 /* exit */
        case 62:  ret = call32(37, a, b, 0, 0, 0, 0, r); break;                /* kill */
        case 63:  ret = call32(122, a, 0, 0, 0, 0, 0, r); break;               /* uname */
        case 72:  ret = call32(221, a, b, c, 0, 0, 0, r); break;               /* fcntl */
        case 73:  ret = call32(143, a, b, 0, 0, 0, 0, r); break;               /* flock */
        case 74:  case 75: ret = 0; break;                                     /* fsync, fdatasync */
        case 77:  ret = b > 0x7FFFFFFFull ? (uint64_t)-27 : call32(93, a, b, 0, 0, 0, 0, r); break;   /* ftruncate: EFBIG past 2 GB */
        case 76:  ret = call32(92, a, b, 0, 0, 0, 0, r); break;                /* truncate */
        case 79:  ret = call32(183, a, b, 0, 0, 0, 0, r); break;               /* getcwd */
        case 80:  ret = call32(12, a, 0, 0, 0, 0, 0, r); break;                /* chdir */
        case 81:  ret = (uint64_t)(int64_t)lx_fchdir((int)a); break;           /* fchdir */
        case 162: ret = 0; break;                                              /* sync */
        case 307: {                                                            /* sendmmsg(fd, msgvec, vlen, flags): one sendmsg each */
            uint32_t n = 0;
            if (!lx_user_wr_ok(b, 64ull * (uint32_t)c)) { ret = (uint64_t)-EFAULT; break; }
            for (; n < (uint32_t)c; n++) {
                uint64_t one = sys_msg(1, (int)a, b + 64ull * n, (uint32_t)d, r);
                if ((int64_t)one < 0) { if (!n) ret = one; break; }
                *(uint32_t *)(uintptr_t)(b + 64ull * n + 56) = (uint32_t)one;
            }
            if (n) ret = n;
            break;
        }
        case 299: {                                                            /* recvmmsg(fd, msgvec, vlen, flags, timeout): the first message as asked, the others only if already there */
            uint32_t n = 0;
            if (!lx_user_wr_ok(b, 64ull * (uint32_t)c)) { ret = (uint64_t)-EFAULT; break; }
            for (; n < (uint32_t)c; n++) {
                uint64_t one = sys_msg(0, (int)a, b + 64ull * n, (uint32_t)d | (n ? 0x40u : 0u), r);
                if ((int64_t)one < 0) { if (!n) ret = one; break; }
                *(uint32_t *)(uintptr_t)(b + 64ull * n + 56) = (uint32_t)one;
            }
            if (n) ret = n;
            break;
        }
        case 187: ret = 0; break;                                              /* readahead: a hint only */
        case 40:  ret = (uint64_t)-EINVAL; break;                              /* sendfile: callers fall back to read and write on EINVAL */
        case 285: {                                                            /* fallocate(fd, mode, offset, len): mode 0 and KEEP_SIZE */
            linux_stat64_t fs_;
            if ((b & ~1ull) != 0) { ret = (uint64_t)-95; break; }
            int fr = lx_fd_stat((int)a, &fs_);
            if (fr < 0) { ret = (uint64_t)(int64_t)fr; break; }
            uint64_t want = c + d;
            if (!(b & 1) && want > (uint64_t)fs_.st_size) ret = want > 0x7FFFFFFFull ? (uint64_t)-27 : call32(93, a, want, 0, 0, 0, 0, r);
            else ret = 0;
            break;
        }
        case 85:  ret = call32(5, a, 0x241, b, 0, 0, 0, r); break;             /* creat */
        case 98: {                                                             /* getrusage: nothing is counted */
            if (!lx_user_wr_ok(b, 144)) { ret = (uint64_t)-EFAULT; break; }
            memset((void *)(uintptr_t)b, 0, 144); ret = 0; break;
        }
        case 127: {                                                            /* rt_sigpending(set, size) */
            proc_t *pp = proc_current(); task_t *t = task_current();
            if (b != 8 || !lx_user_wr_ok(a, 8)) { ret = (uint64_t)-EINVAL; break; }
            uint64_t pend = pp ? ((pp->sig_pending | t->sig_tpending) & t->sig_blocked) : 0;
            memcpy((void *)(uintptr_t)a, &pend, 8); ret = 0; break;
        }
        case 221: ret = 0; break;                                              /* fadvise64: only a hint */
        case 266: ret = at_call((int)b, c, 83, a, c, 0, 0, r); break;          /* symlinkat(target, newdirfd, linkpath) */
        case 130: {                                                            /* rt_sigsuspend(mask, size): wait for a signal under another mask */
            task_t *t = task_current(); proc_t *pp = proc_current();
            uint64_t m = 0;
            if (b != 8) { ret = (uint64_t)-EINVAL; break; }
            if (!lx_user_range_ok(a, 8)) { ret = (uint64_t)-EFAULT; break; }
            memcpy(&m, (const void *)(uintptr_t)a, 8);
            t->saved_sigmask = t->sig_blocked; t->has_saved_sigmask = 1;      /* put back after the handler (see deliver_signal) */
            t->sig_blocked = m & ~(SIGBIT(9) | SIGBIT(19));
            while (proc_timers_poll(pp), !((pp->sig_pending | t->sig_tpending) & ~t->sig_blocked)) task_sleep(20);
            ret = (uint64_t)-EINTR;
            break;
        }
        case 128: {                                                            /* rt_sigtimedwait(set, info, timeout, size): wait for a signal of the set (sigwait is this) */
            task_t *t = task_current(); proc_t *pp = proc_current();
            uint64_t m = 0, tmo[2] = { 0, 0 };
            if (d != 8) { ret = (uint64_t)-EINVAL; break; }
            if (!lx_user_range_ok(a, 8)) { ret = (uint64_t)-EFAULT; break; }
            memcpy(&m, (const void *)(uintptr_t)a, 8);
            m &= ~(SIGBIT(9) | SIGBIT(19));
            if (c) {
                if (!lx_user_range_ok(c, 16)) { ret = (uint64_t)-EFAULT; break; }
                memcpy(tmo, (const void *)(uintptr_t)c, 16);
            }
            uint64_t deadline = c ? debugmon_uptime_ms64() + tmo[0] * 1000 + tmo[1] / 1000000 : 0;
            for (;;) {
                proc_timers_poll(pp);
                uint64_t got = (pp->sig_pending | t->sig_tpending) & m;
                if (got) {                                                     /* one of them is waiting: it is taken, and no handler runs */
                    int sig = 1;
                    while (!(got & SIGBIT(sig))) sig++;
                    pp->sig_pending &= ~SIGBIT(sig); t->sig_tpending &= ~SIGBIT(sig);
                    if (b && lx_user_wr_ok(b, 128)) { memset((void *)(uintptr_t)b, 0, 128); *(int *)(uintptr_t)b = sig; }   /* siginfo: si_signo */
                    ret = (uint64_t)sig;
                    break;
                }
                if ((pp->sig_pending | t->sig_tpending) & ~t->sig_blocked & ~m) { ret = (uint64_t)-EINTR; break; }   /* another one has a handler to run */
                if (c && debugmon_uptime_ms64() >= deadline) { ret = (uint64_t)-EAGAIN; break; }
                task_sleep(20);
            }
            break;
        }
        case 82:  ret = call32(38, a, b, 0, 0, 0, 0, r); break;                /* rename */
        case 83:  ret = call32(39, a, b, 0, 0, 0, 0, r); break;                /* mkdir */
        case 84:  ret = call32(40, a, 0, 0, 0, 0, 0, r); break;                /* rmdir */
        case 86:  ret = call32(9, a, b, 0, 0, 0, 0, r); break;                 /* link */
        case 87:  ret = call32(10, a, 0, 0, 0, 0, 0, r); break;                /* unlink */
        case 88:  ret = call32(83, a, b, 0, 0, 0, 0, r); break;                /* symlink */
        case 89:  ret = call32(85, a, b, c, 0, 0, 0, r); break;                /* readlink */
        case 90:  ret = call32(15, a, b, 0, 0, 0, 0, r); break;                /* chmod */
        case 91:  ret = (uint64_t)(int64_t)lx_fchmod((int)a, (uint32_t)b); break;   /* fchmod */
        case 92: case 93: case 94: ret = 0; break;                             /* chown, fchown, lchown */
        case 95:  ret = call32(60, a, 0, 0, 0, 0, 0, r); break;                /* umask */
        case 96:  ret = sys_gettimeofday(a); break;
        case 97:  ret = call32(340, 0, a, 0, b, 0, 0, r); break;               /* getrlimit: prlimit64 */
        case 99:  ret = sys_sysinfo(a); break;
        case 102: ret = call32(199, 0, 0, 0, 0, 0, 0, r); break;               /* getuid */
        case 104: ret = call32(200, 0, 0, 0, 0, 0, 0, r); break;               /* getgid */
        case 107: ret = call32(201, 0, 0, 0, 0, 0, 0, r); break;               /* geteuid */
        case 108: ret = call32(202, 0, 0, 0, 0, 0, 0, r); break;               /* getegid */
        case 110: ret = call32(64, 0, 0, 0, 0, 0, 0, r); break;                /* getppid */
        case 111: ret = proc_pgid_of(proc_current()); break;                   /* getpgrp */
        case 112: { proc_t *sp = proc_current(); if (sp) sp->pgid = sp->pid; ret = sp ? sp->pid : 0; break; }   /* setsid: a group of its own */
        case 109: {                                                            /* setpgid(pid, pgid): itself or a child, into a group */
            proc_t *sp = proc_current();
            proc_t *tp = a ? proc_by_pid((uint32_t)a) : sp;
            if (!sp || !tp || tp->done || (tp != sp && tp->ppid != sp->pid)) { ret = (uint64_t)-ESRCH; break; }
            tp->pgid = b ? (uint32_t)b : tp->pid;
            ret = 0;
            break;
        }
        case 121: { proc_t *tp = a ? proc_by_pid((uint32_t)a) : proc_current(); ret = tp ? (uint64_t)proc_pgid_of(tp) : (uint64_t)-ESRCH; break; }   /* getpgid */
        case 124: ret = call32(20, 0, 0, 0, 0, 0, 0, r); break;                /* getsid: the session is the program */
        case 115: ret = 0; break;                                              /* getgroups: none */
        case 1000: {                                                           /* tOS: is this the account's password? (root only: sshd's monitor) */
            uint32_t u, g;
            task_get_cred(&u, &g);
            char user[AUTH_NAME_MAX], pw[128];
            int ok = u == 0;
            for (int k = 0; ok && k < 2; k++) {
                uint64_t ptr = k == 0 ? a : b;
                char *dst = k == 0 ? user : pw;
                int cap = k == 0 ? (int)sizeof(user) : (int)sizeof(pw), i = 0;
                for (; i < cap; i++) {
                    if (!lx_user_range_ok(ptr + (uint64_t)i, 1)) { ok = 0; break; }
                    dst[i] = ((const char *)(uintptr_t)ptr)[i];
                    if (!dst[i]) break;
                }
                if (i == cap) ok = 0;
            }
            ret = !ok ? (uint64_t)-EPERM : auth_check_password(user, pw) == 0 ? 0 : (uint64_t)-EACCES;
            memset(pw, 0, sizeof(pw));
            break;
        }
        case 105: case 106: case 113: case 114: case 117: case 119: {          /* setuid, setgid, setreuid, setregid, setresuid, setresgid */
            uint32_t uid, gid;
            task_get_cred(&uid, &gid);
            int is_gid = nr == 106 || nr == 114 || nr == 119;
            uint64_t want = (nr == 113 || nr == 114) ? b : (nr == 117 || nr == 119) ? b : a;   /* the effective one */
            if (want == (uint64_t)-1) want = a;
            if (want == (uint64_t)-1 || want > 0xFFFFFFFEull) { ret = 0; break; }
            uint32_t cur = is_gid ? gid : uid;
            if (uid != 0 && (uint32_t)want != cur) { ret = (uint64_t)-EPERM; break; }   /* only root becomes someone else */
            if (is_gid) task_set_cred(uid, (uint32_t)want); else task_set_cred((uint32_t)want, gid);
            ret = 0;
            break;
        }
        case 116: { uint32_t u, g; task_get_cred(&u, &g); ret = u == 0 ? 0 : (uint64_t)-EPERM; break; }   /* setgroups */
        case 118: case 120: {                                                  /* getresuid, getresgid */
            uint32_t u, g;
            task_get_cred(&u, &g);
            uint32_t v = nr == 118 ? u : g;
            ret = 0;
            for (int k = 0; k < 3; k++) {
                uint64_t ptr = k == 0 ? a : k == 1 ? b : c;
                if (!lx_user_range_ok(ptr, 4)) { ret = (uint64_t)-EFAULT; break; }
                memcpy((void *)(uintptr_t)ptr, &v, 4);
            }
            break;
        }
        case 122: case 123: { uint32_t u, g; task_get_cred(&u, &g); ret = nr == 122 ? u : g; break; }   /* setfsuid, setfsgid: the old value */
        case 161: { uint32_t u, g; task_get_cred(&u, &g); ret = u == 0 ? 0 : (uint64_t)-EPERM; break; }  /* chroot: tOS has one root */
        case 125: ret = (uint64_t)-EINVAL; break;                              /* capget */
        case 131: ret = sys_sigaltstack(a, b, r); break;                       /* sigaltstack */
        case 137: case 138: {                                                  /* statfs(path, buf), fstatfs(fd, buf) */
            /* none of tOS's filesystems can say how much is free: every one reports the same roomy 16 GB volume of 4 KB blocks, half of it free */
            uint64_t sf[15] = { 0xEF53, 4096, 4u << 20, 2u << 20, 2u << 20, 1u << 20, 1u << 19, 0, 255, 4096, 0, 0, 0, 0, 0 };
            if (!lx_user_wr_ok(b, sizeof sf)) { ret = (uint64_t)-EFAULT; break; }
            if (nr == 137) {
                if (!lx_user_cstr_ok(a)) { ret = (uint64_t)-EFAULT; break; }
                ret = call32(33, a, 0, 0, 0, 0, 0, r);                       /* access(path, F_OK): is it there */
            } else {
                linux_stat64_t fs_;
                int fr = lx_fd_stat((int)a, &fs_);
                ret = fr < 0 ? (uint64_t)(int64_t)fr : 0;
            }
            if (ret == 0) memcpy((void *)(uintptr_t)b, sf, sizeof sf);
            break;
        }
        case 140: ret = 20; break;                                             /* getpriority: nice 0 is 20 here, as the kernel reports it */
        case 141: ret = 0; break;                                              /* setpriority */
        case 251: case 252: ret = 0; break;                                    /* ioprio_set, ioprio_get */
        case 143: case 145: ret = 0; break;                                    /* sched_getparam, sched_getscheduler */
        case 157: ret = call32(172, a, b, c, d, e, 0, r); break;               /* prctl */
        case 158: ret = sys_arch_prctl((uint32_t)a, b); break;
        case 160: ret = 0; break;                                              /* setrlimit */
        case 186: ret = call32(224, 0, 0, 0, 0, 0, 0, r); break;               /* gettid */
        case 200: ret = sx(sys_tgkill((int)b, 238, a, b, 0, r)); break;        /* tkill */
        case 201: {                                                            /* time */
            int64_t sec = 0;
            int32_t nsec = 0;
            lx_clock_now(0, &sec, &nsec);
            uint64_t k = (uint64_t)sec;
            if (a && lx_user_wr_ok(a, 8)) *(uint64_t *)(uintptr_t)a = k;
            ret = k;
            break;
        }
        case 202: ret = call32(422, a, b, c, d, e, f, r); break;               /* futex (64-bit timespec) */
        case 203: ret = 0; break;                                              /* sched_setaffinity */
        case 204: ret = call32(242, a, b, c, 0, 0, 0, r); break;               /* sched_getaffinity */
        case 217: ret = call32(220, a, b, c, 0, 0, 0, r); break;               /* getdents64 */
        case 218: ret = call32(258, a, 0, 0, 0, 0, 0, r); break;               /* set_tid_address */
        case 228: ret = sys_clock_gettime((uint32_t)a, b); break;
        case 229: ret = call32(406, a, b, 0, 0, 0, 0, r); break;               /* clock_getres (64-bit) */
        case 230: ret = call32(407, a, b, c, d, 0, 0, r); break;               /* clock_nanosleep */
        case 231: ret = call32(252, a, 0, 0, 0, 0, 0, r); break;               /* exit_group */
        case 232: ret = call32(256, a, b, c, d, 0, 0, r); break;               /* epoll_wait */
        case 233: ret = call32(255, a, b, c, d, 0, 0, r); break;               /* epoll_ctl */
        case 234: ret = sx(sys_tgkill((int)c, 270, a, b, c, r)); break;        /* tgkill */
        case 257: ret = call32(295, a, b, c, d, 0, 0, r); break;               /* openat */
        case 258: ret = at_call((int)a, b, 39, b, c, 0, 0, r); break;          /* mkdirat */
        case 262: ret = sys_stat_at((int)a, b, c, (uint32_t)d); break;         /* newfstatat */
        case 263: ret = at_call((int)a, b, (c & 0x200) ? 40 : 10, b, 0, 0, 0, r); break;   /* unlinkat(dirfd, path, flags) */
        case 264: case 316: {                                                  /* renameat, renameat2 */
            const char *np = lx_user_cstr_ok(d) ? (const char *)(uintptr_t)d : "";
            if ((int)a != (int)c && np[0] != '/' && (int)c != -100) { ret = (uint64_t)-18; break; }   /* two different directories: not here */
            ret = at_call((int)a, b, 38, b, d, 0, 0, r);
            break;
        }
        case 267: ret = at_call((int)a, b, 85, b, c, d, 0, r); break;          /* readlinkat(dirfd, path, buf, size): readlink in that folder */
        case 269: case 439: ret = at_call((int)a, b, 33, b, c, 0, 0, r); break;   /* faccessat, faccessat2 */
        case 268: ret = at_call((int)a, b, 15, b, c, 0, 0, r); break;          /* fchmodat */
        case 265: ret = at_call((int)a, b, 9, b, d, 0, 0, r); break;           /* linkat(olddirfd, old, newdirfd, new, flags): in /dev/shm only (see link) */
        case 23: case 270: {                                                   /* select, pselect6 */
            int64_t ms = -1;
            if (e) {
                int64_t tv[2];
                if (!lx_user_range_ok(e, 16)) { ret = (uint64_t)-EFAULT; break; }
                memcpy(tv, (const void *)(uintptr_t)e, 16);
                if (tv[0] < 0 || tv[1] < 0) { ret = (uint64_t)-EINVAL; break; }
                int64_t frac = nr == 23 ? (tv[1] + 999) / 1000 : (tv[1] + 999999) / 1000000;   /* microseconds / nanoseconds -> ms */
                ms = tv[0] > 2000000 ? 2000000000 : tv[0] * 1000 + frac;
            }
            ret = sx(call32(142, a, b, c, d, (uint64_t)(int64_t)(ms > 2000000000 ? 2000000000 : ms), 0, r));
            break;
        }
        case 271: {                                                            /* ppoll */
            int64_t ms = -1;
            if (c) {
                int64_t ts[2];
                if (!lx_user_range_ok(c, 16)) { ret = (uint64_t)-EFAULT; break; }
                memcpy(ts, (const void *)(uintptr_t)c, 16);
                if (ts[0] < 0 || ts[1] < 0) { ret = (uint64_t)-EINVAL; break; }
                ms = ts[0] > 2000000 ? 2000000000 : ts[0] * 1000 + (ts[1] + 999999) / 1000000;
            }
            ret = call32(168, a, b, (uint64_t)(int64_t)(ms > 2000000000 ? 2000000000 : ms), 0, 0, 0, r);
            break;
        }
        case 273: ret = 0; break;                                              /* set_robust_list */
        case 280: ret = at_call((int)a, b, 412, a, b, c, d, r); break;         /* utimensat */
        case 281: ret = call32(319, a, b, c, d, e, f, r); break;               /* epoll_pwait */
        case 290: ret = call32(328, a, b, 0, 0, 0, 0, r); break;               /* eventfd2 */
        case 319: ret = sx(lx_memfd_create(a, (uint32_t)b)); break;            /* memfd_create */
        case 283: ret = sx(lx_timerfd_create((uint32_t)a, (uint32_t)b)); break; /* timerfd_create */
        case 286: ret = lx_timerfd_settime((int)a, (uint32_t)b, c, d); break;  /* timerfd_settime */
        case 287: ret = lx_timerfd_gettime((int)a, b); break;                  /* timerfd_gettime */
        case 253: ret = sx(lx_inotify_init(0)); break;                         /* inotify_init */
        case 294: ret = sx(lx_inotify_init((uint32_t)a)); break;               /* inotify_init1 */
        case 254: { static int wd; ret = (uint64_t)(++wd); break; }            /* inotify_add_watch: a watch that never fires */
        case 255: ret = 0; break;                                              /* inotify_rm_watch */
        case 291: ret = call32(329, a, 0, 0, 0, 0, 0, r); break;               /* epoll_create1 */
        case 213: ret = call32(329, 0, 0, 0, 0, 0, 0, r); break;               /* epoll_create (the size is ignored) */
        case 191: case 192: case 193: ret = (uint64_t)-95; break;              /* getxattr, lgetxattr, fgetxattr: no extended attributes (EOPNOTSUPP; Wine asks for DOS attributes) */
        case 292: ret = call32(330, a, b, c, 0, 0, 0, r); break;               /* dup3 */
        case 293: ret = call32(331, a, b, 0, 0, 0, 0, r); break;               /* pipe2 */
        case 295: case 296: {                                                  /* preadv, pwritev */
            if (c > 1024 || !lx_user_range_ok(b, c * 16)) { ret = (uint64_t)-EFAULT; break; }
            const uint64_t *v = (const uint64_t *)(uintptr_t)b;
            uint64_t total = 0, off = d;
            ret = 0;
            for (uint64_t i = 0; i < c; i++) {
                if (!v[2 * i + 1]) continue;
                uint64_t n = call32(nr == 295 ? 180 : 181, a, v[2 * i], v[2 * i + 1], off & 0xFFFFFFFFu, off >> 32, 0, r);
                if ((int64_t)n < 0) { ret = total ? total : n; goto done; }
                total += n; off += n;
                if (n < v[2 * i + 1]) break;
            }
            ret = total;
            break;
        }
        case 302: ret = call32(340, a, b, c, d, 0, 0, r); break;               /* prlimit64 */
        case 318: ret = call32(355, a, b, c, 0, 0, 0, r); break;               /* getrandom */
        case 334: ret = (uint64_t)-ENOSYS; break;                              /* rseq */
        case 332: ret = (uint64_t)-ENOSYS; break;                              /* statx: glibc and libuv fall back */
        case 425: case 426: case 427: ret = (uint64_t)-ENOSYS; break;          /* io_uring */
        case 435: ret = (uint64_t)-ENOSYS; break;                              /* clone3: glibc uses clone */
        case 434: ret = (uint64_t)-ENOSYS; break;                              /* pidfd_open: wait4 instead */
        default: {
            static uint8_t seen[512];
            if (nr < 512 && seen[nr]++ < 3) {
                char line[64] = "linux64: no syscall ", h[12];
                sprintf_u32(h, (uint32_t)nr);
                strcat(line, h);
                strcat(line, "\n");
                serial_write(line);
            }
            ret = (uint64_t)-ENOSYS;
        }
    }
done:
    if (linux64_trace) {
        char line[160], h[24];
        static const char hx[] = "0123456789abcdef";
        strcpy(line, "S64 ");
        sprintf_u32(h, (uint32_t)nr); strcat(line, h);
        uint64_t vals[4] = { a, b, c, ret };
        for (int k = 0; k < 4; k++) {
            strcat(line, k == 3 ? " = " : " ");
            int o = 0; h[o++] = '0'; h[o++] = 'x';
            for (int sh = 60; sh >= 0; sh -= 4) if ((vals[k] >> sh) || sh == 0) { for (int t = sh; t >= 0; t -= 4) h[o++] = hx[(vals[k] >> t) & 15]; break; }
            h[o] = 0;
            strcat(line, h);
        }
        strcat(line, "\n");
        serial_write(line);
    }
    r->rax = ret;
    if (ptp && ptp->tracer) {                                          /* ptrace: stopped at the end of the call; a signal the tracer queued stops it now */
        if (ptp->pt_mode == 2) ptrace_syscall_stop(ptp, r, 2);
        ptrace_async_stop(ptp, r);
    }
    deliver_signal(r);
}
