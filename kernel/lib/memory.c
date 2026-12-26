#include "filecache.h"
#include "memory.h"
#include "scheduler.h"
#include "serial.h"
#include "terminal.h"
#include "string.h"
#include "paging.h"

static uint32_t *page_bitmap = NULL;
static uint32_t total_pages = 0;
/* how far the heap may grow: KERNEL_HEAP_MAX_SIZE, or with plenty of memory most of it (tFire's pages and
 * scripts need more than 64 MB), always leaving 192 MB for page tables, user programs and the like */
static uint32_t heap_max_size = KERNEL_HEAP_MAX_SIZE;
static uint32_t used_pages = 0;

/* the heap lives in the direct map: these are virtual addresses (P2V of the physical pages) */
static uintptr_t heap_start;
static uintptr_t heap_end;

/* size is the payload capacity handed to the caller; a 4-byte canary
 * word immediately follows the payload (before the next block's own
 * header), so a caller that writes even one byte past what it asked
 * for corrupts a value the allocator itself checks on free() instead
 * of silently clobbering the next block's header -- which is what
 * used to happen, and free-list walks would eventually dereference
 * whatever garbage that overwrite left in a `next` pointer and
 * page-fault deep inside heap_alloc(), far from the actual bug. */
typedef struct heap_header {
    uint32_t magic;
    uint32_t size;
    uint32_t req_size;
    uint32_t used;
    uint32_t prev;              /* the block before it, and in a free one its neighbours in the list of its size: in 16 bytes from heap_start */
    uint32_t fnext, fprev;
    uint32_t pad;               /* 32 bytes, so every payload is 16-byte aligned like malloc's */
} heap_header_t;

#define HEAP_MAGIC   0xDEADBEEF
#define HEAP_CANARY  0xC0FFEEEE

/* Moved up here (was originally defined right before heap_report(),
 * further down the file) so alloc_physical_page()/free_physical_page()
 * -- which now need it too, see their own comment -- can use it
 * without a forward declaration. */
static inline uint64_t heap_irq_save(void)
{
    uint64_t flags;
    asm volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void heap_irq_restore(uint64_t flags)
{
    asm volatile("pushq %0; popfq" : : "r"(flags) : "memory", "cc");
}

/* Total bytes a block with `size`-byte payload occupies, header
 * through canary, i.e. the distance from this block's header to the
 * next one -- every place that used to compute a "next block" address
 * as sizeof(heap_header_t) + size now goes through this instead, so
 * the canary reservation can't be forgotten in just one of the spots. */
#define HEAP_CANARY_SLOT 16      /* the canary's room, kept 16 so blocks stay 16-byte aligned */
#define HEAP_SLOT(size) (sizeof(heap_header_t) + (size) + HEAP_CANARY_SLOT)

static heap_header_t *heap_list = NULL, *heap_last = NULL;     /* the first block and the last */
static int heap_corrupt_reported = 0;

static void heap_report(const char *msg)
{
    terminal_writestring("[heap] ");
    terminal_writestring(msg);
    terminal_writestring("\n");
}

/* A header pointer is only trustworthy if it falls inside the heap's
 * current address range and is properly aligned -- every raw pointer
 * this file follows (a `next` link, or the header implied by a
 * pointer passed to free()) goes through this before being
 * dereferenced, so a corrupted link becomes a reported, contained
 * failure instead of an unchecked read that can fault anywhere. */
static int heap_ptr_ok(heap_header_t *h)
{
    uintptr_t addr = (uintptr_t)h;
    if (addr < heap_start || addr >= heap_end) return 0;
    if (addr % 16 != 0) return 0;
    return 1;
}

/* The heap is one run of blocks, each beginning where the one before it ends. The free ones are also in lists by size (8 for every power of two), and a
 * bitmap says which lists have any, so finding room takes the same few steps however many blocks there are: a search from the first block, with
 * interrupts off, came to most of a millisecond with a few Linux programs' files in memory. Neighbours that are both free become one block, and
 * what is free at the end goes back to the pages. */
#define HEAP_NIL     0xFFFFFFFFu
#define HEAP_BINS    256
#define HEAP_KEEP    0x200000u      /* free room left at the end when the heap shrinks */

static uint32_t heap_bin[HEAP_BINS];
static uint64_t heap_bin_map[HEAP_BINS / 64];

static uint32_t heap_off(heap_header_t *h) { return (uint32_t)(((uintptr_t)h - heap_start) / 16); }
static heap_header_t *heap_at(uint32_t off) { return off == HEAP_NIL ? NULL : (heap_header_t *)(heap_start + (uintptr_t)off * 16); }

static heap_header_t *heap_after(heap_header_t *h)
{
    uintptr_t n = (uintptr_t)h + sizeof(heap_header_t) + h->size;
    return n >= heap_end ? NULL : (heap_header_t *)n;
}

static uint32_t heap_bin_of(uint32_t size)
{
    uint32_t fl = 31u - (uint32_t)__builtin_clz(size);
    return fl * 8 + ((size >> (fl - 3)) & 7);
}

static void heap_bin_put(heap_header_t *h)
{
    uint32_t b = heap_bin_of(h->size), first = heap_bin[b];
    h->used = 0;
    h->fprev = HEAP_NIL;
    h->fnext = first;
    if (first != HEAP_NIL) heap_at(first)->fprev = heap_off(h);
    heap_bin[b] = heap_off(h);
    heap_bin_map[b / 64] |= 1ull << (b % 64);
}

static void heap_bin_take(heap_header_t *h)
{
    uint32_t b = heap_bin_of(h->size);
    if (h->fnext != HEAP_NIL) heap_at(h->fnext)->fprev = h->fprev;
    if (h->fprev != HEAP_NIL) heap_at(h->fprev)->fnext = h->fnext;
    else {
        heap_bin[b] = h->fnext;
        if (h->fnext == HEAP_NIL) heap_bin_map[b / 64] &= ~(1ull << (b % 64));
    }
}

/* may this free block be used, or has something written over its header? */
static int heap_free_ok(heap_header_t *h)
{
    return heap_ptr_ok(h) && h->magic == HEAP_MAGIC && !h->used && h->size >= 16 && (uintptr_t)h + sizeof(heap_header_t) + h->size <= heap_end;
}

int memory_ready(void) { return heap_start != 0; }

static struct { uint64_t base, len; } lo_ranges[128];
static int lo_nranges;

void memory_note_low(uint64_t base, uint64_t len)
{
    uint64_t end = base + len;
    if (end < base || base >= 0x100000000ull) return;
    if (end > 0x100000000ull) end = 0x100000000ull;
    base = (base + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    end &= ~(uint64_t)(PAGE_SIZE - 1);
    if (end <= base) return;
    if (lo_nranges && lo_ranges[lo_nranges - 1].base + lo_ranges[lo_nranges - 1].len == base) { lo_ranges[lo_nranges - 1].len += end - base; return; }
    if (lo_nranges >= 128) return;
    lo_ranges[lo_nranges].base = base;
    lo_ranges[lo_nranges++].len = end - base;
}

int memory_low_range(int i, uint64_t *base, uint64_t *len)
{
    if (i < 0 || i >= lo_nranges) return 0;
    *base = lo_ranges[i].base; *len = lo_ranges[i].len;
    return 1;
}

static struct { uint64_t base, len; } acpi_ranges[16];
static int acpi_nranges;

void memory_note_acpi(uint64_t base, uint64_t len)
{
    if (acpi_nranges >= 16 || !len || len > 0x2000000 || base + len > 0x100000000ull) return;
    acpi_ranges[acpi_nranges].base = base;
    acpi_ranges[acpi_nranges++].len = len;
}

int memory_acpi_range(int i, uint64_t *base, uint64_t *len)
{
    if (i < 0 || i >= acpi_nranges) return 0;
    *base = acpi_ranges[i].base; *len = acpi_ranges[i].len;
    return 1;
}

uint32_t memory_low_top(void)
{
    uint64_t top = 0;
    for (int i = 0; i < lo_nranges; i++) if (lo_ranges[i].base + lo_ranges[i].len > top) top = lo_ranges[i].base + lo_ranges[i].len;
    return (uint32_t)(top / 1024);
}

/* the first address from `at` on with len bytes of memory in one piece */
static uint32_t low_room(uint32_t at, uint32_t len)
{
    uint64_t best = 0;
    for (int i = 0; i < lo_nranges; i++) {
        uint64_t from = lo_ranges[i].base > at ? lo_ranges[i].base : at;
        if (from + len <= lo_ranges[i].base + lo_ranges[i].len && (!best || from < best)) best = from;
    }
    return best ? (uint32_t)best : at;
}

void memory_init(uint32_t mem_upper, uint32_t reserved_end)
{
    total_pages = (mem_upper * 1024) / PAGE_SIZE;
    if (total_pages > 0x100000) total_pages = 0x100000;
    {
        /* The heap grows up from the kernel and page allocations come down from the top of
         * memory, so they share it without reserving anything: the heap may grow until it meets
         * pages in use (it checks, see heap_alloc). 64 MB stay for page tables and programs. */
        uint32_t mem = total_pages * PAGE_SIZE;
        if (mem >= 0x8000000) heap_max_size = mem - 0x4000000;
    }

    uint32_t bitmap_size = total_pages / 8 + 1;

    /* physical addresses from here on, except heap_start/heap_end (virtual, in the direct map) */
    uint32_t kernel_end = 0;
    extern char end[];
    kernel_end = (uint32_t)V2P(end);
    if (reserved_end > kernel_end) kernel_end = reserved_end;

    /* page_bitmap used to sit at a fixed KERNEL_HEAP_START (0x1000000)
     * regardless of how big the kernel's own BSS turned out to be --
     * fine while BSS was tiny, but a large static array anywhere in the
     * kernel image (e.g. MicroPython's heap[]) can push kernel_end well
     * past that fixed address, so the bitmap would land ON TOP of
     * still-live BSS data and get corrupted the moment anything wrote
     * through it. Place it dynamically, right after kernel_end, like
     * heap_start already is below. */
    uint32_t bitmap_addr = (kernel_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (bitmap_addr < KERNEL_HEAP_START) bitmap_addr = KERNEL_HEAP_START;
    bitmap_addr = low_room(bitmap_addr, bitmap_size + 2 * PAGE_SIZE + KERNEL_HEAP_INITIAL_SIZE);
    if (bitmap_addr > kernel_end) kernel_end = bitmap_addr - 1;
    page_bitmap = (uint32_t *)P2V(bitmap_addr);
    memset(page_bitmap, 0, bitmap_size);

    for (uint32_t i = 0; i < kernel_end / PAGE_SIZE + 1; i++) {
        page_bitmap[i / 32] |= (1 << (i % 32));
        used_pages++;
    }

    /* page_bitmap itself lives at a fixed KERNEL_HEAP_START regardless
     * of how big kernel_end (kernel image + initrd) turns out to be --
     * the heap must start no earlier than wherever the bitmap array's
     * own bytes end, not just no earlier than kernel_end, or a
     * kernel_end that lands inside [KERNEL_HEAP_START, bitmap_end)
     * (entirely possible once the initrd is large enough to push
     * kernel_end just past KERNEL_HEAP_START by less than bitmap_size)
     * would place the heap's very first header on top of still-live
     * bitmap bytes -- corrupting bitmap state that then produces
     * unpredictable double-use ups the moment any of those pages get
     * allocated. */
    uint32_t bitmap_end = (bitmap_addr + bitmap_size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    uint32_t heap_align = (kernel_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (heap_align < bitmap_end)
        heap_align = bitmap_end;
    heap_start = (uintptr_t)P2V(heap_align);
    heap_end = heap_start + KERNEL_HEAP_INITIAL_SIZE;

    heap_list = (heap_header_t *)heap_start;
    heap_list->magic = HEAP_MAGIC;
    heap_list->size = KERNEL_HEAP_INITIAL_SIZE - sizeof(heap_header_t);
    heap_list->req_size = 0;
    heap_list->prev = HEAP_NIL;
    heap_last = heap_list;
    for (int i = 0; i < HEAP_BINS; i++) heap_bin[i] = HEAP_NIL;
    heap_bin_put(heap_list);

    for (uint32_t i = kernel_end / PAGE_SIZE + 1; i < bitmap_end / PAGE_SIZE; i++) {
        page_bitmap[i / 32] |= (1 << (i % 32));
        used_pages++;
    }

    /* the heap's initial region is the heap's; what it grows into later it claims page by page */
    {
        uint32_t init_end = (uint32_t)((V2P((void *)heap_end) + PAGE_SIZE - 1) / PAGE_SIZE);
        if (init_end > total_pages) init_end = total_pages;
        for (uint32_t i = bitmap_end / PAGE_SIZE; i < init_end; i++) {
            page_bitmap[i / 32] |= (1 << (i % 32));
            used_pages++;
        }
        /* what the firmware keeps between the pieces is nobody's */
        for (uint32_t i = init_end, r = 0; lo_nranges && i < total_pages; i++) {
            uint64_t a = (uint64_t)i * PAGE_SIZE;
            for (r = 0; r < (uint32_t)lo_nranges; r++) if (a >= lo_ranges[r].base && a < lo_ranges[r].base + lo_ranges[r].len) break;
            if (r < (uint32_t)lo_nranges) { i = (uint32_t)((lo_ranges[r].base + lo_ranges[r].len) / PAGE_SIZE) - 1; continue; }
            page_bitmap[i / 32] |= (1 << (i % 32));
            used_pages++;
        }
    }

    terminal_writestring("Memory init: ");
    char buf[32];
    int i = 0;
    uint32_t n = total_pages * 4;
    if (n >= 1024) {
        n /= 1024;
        while (n) { buf[i++] = '0' + n % 10; n /= 10; }
        for (int j = 0; j < i/2; j++) { char t = buf[j]; buf[j] = buf[i-1-j]; buf[i-1-j] = t; }
        buf[i] = '\0';
        terminal_writestring(buf);
        terminal_writestring(" MB\n");
    }
}

/* page_bitmap is shared, mutable kernel state with no lock of any
 * kind -- fine as long as exactly one task ever touches it at a time,
 * which was true for the entire project until GUI mode gave more than
 * "main" and "idle" a reason to actually run kernel-mode code
 * concurrently (a window/desktop task allocating memory of its own
 * while another task is mid-allocation). The find-a-free-bit-then-
 * set-it sequence below is a classic check-then-act race: a timer
 * tick landing between the read at the top of the loop and the write
 * that claims the bit lets two tasks walk away thinking they each own
 * the *same* physical page, and whatever each of them does with it
 * next corrupts the other's data -- a very plausible source of a
 * real, GUI-mode-only, real-hardware-only kernel data corruption bug
 * chased over several earlier commits without a conclusive cause
 * (a General Protection Fault in timer_handler() itself, reading a
 * completely unrelated global, immediately after loading a .t
 * program from the shell -- exactly the kind of "some *other* memory
 * got corrupted a moment earlier by an unrelated race" signature).
 * Disabling interrupts for this one bitmap read-modify-write is cheap
 * (a handful of instructions) and makes it atomic against exactly
 * this class of cross-task race. */
/* from the top of memory down (the heap grows up from the bottom), continuing where the last
 * search stopped */
static uint32_t alloc_cursor;

extern void sprintf_u32(char *out, uint32_t v);

/* memory is full: said in the serial log (the first times), because what follows looks like something else (SQLite's "disk I/O error") */
static void out_of_pages(void)
{
    static int said;
    if (said >= 8) return;
    said++;
    char n[12];
    serial_write("memory: full, ");
    sprintf_u32(n, used_pages / 256); serial_write(n);
    serial_write(" MB of ");
    sprintf_u32(n, total_pages / 256); serial_write(n);
    serial_write(" MB in use; ");
    task_t *t = task_current();
    serial_write(t ? t->name : "the kernel");
    serial_write(" asked for a page\n");
}

/* Memory above 4 GB. The heap, the page tables and what devices read and write (many take only 32-bit addresses) stay below; the pages of programs
 * come from here first (alloc_user_page). hi_bitmap: a bit for each page from 4 GB up, set where there is no memory or the page is taken. */
#define HI_BASE 0x100000000ull
#define HI_TOP  (64ull << 30)                                 /* (the direct map's upper half is for devices: paging_map_mmio) */
static struct { uint64_t base, len; } hi_ranges[8];
static int hi_nranges;
static uint32_t *hi_bitmap;
static uint8_t *hi_refs;
static uint32_t hi_span, hi_total, hi_used, hi_cursor;

void memory_note_high(uint64_t base, uint64_t len)
{
    uint64_t end = base + len;
    if (end < base) return;
    if (base < HI_BASE) base = HI_BASE;
    if (end > HI_TOP) end = HI_TOP;
    base = (base + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    end &= ~(uint64_t)(PAGE_SIZE - 1);
    if (end <= base || hi_nranges >= 8) return;
    hi_ranges[hi_nranges].base = base;
    hi_ranges[hi_nranges++].len = end - base;
}

int memory_high_range(int i, uint64_t *base, uint64_t *len)
{
    if (i < 0 || i >= hi_nranges) return 0;
    *base = hi_ranges[i].base; *len = hi_ranges[i].len;
    return 1;
}

uint64_t memory_top(void)
{
    uint64_t top = (uint64_t)total_pages * PAGE_SIZE;
    for (int i = 0; i < hi_nranges; i++) if (hi_ranges[i].base + hi_ranges[i].len > top) top = hi_ranges[i].base + hi_ranges[i].len;
    return top;
}

void memory_high_init(void)
{
    if (!hi_nranges) return;
    uint32_t span = (uint32_t)((memory_top() - HI_BASE) / PAGE_SIZE), words = span / 32 + 1;
    uint32_t *map = malloc(words * 4);
    uint8_t *refs = malloc(span);
    if (!map || !refs) { if (map) free(map); if (refs) free(refs); return; }
    memset(map, 0xFF, words * 4);
    memset(refs, 0, span);
    for (int i = 0; i < hi_nranges; i++) {
        uint32_t first = (uint32_t)((hi_ranges[i].base - HI_BASE) / PAGE_SIZE), n = (uint32_t)(hi_ranges[i].len / PAGE_SIZE);
        for (uint32_t pg = first; pg < first + n; pg++)
            if (map[pg / 32] & (1u << (pg % 32))) { map[pg / 32] &= ~(1u << (pg % 32)); hi_total++; }
    }
    hi_refs = refs;
    hi_span = hi_cursor = span;
    hi_bitmap = map;
    char n[12];
    serial_write("memory: ");
    sprintf_u32(n, hi_total / 256); serial_write(n);
    serial_write(" MB above 4 GB for programs\n");
}

/* a zeroed page for a program: above 4 GB while there is one, else below */
uint64_t alloc_user_page(void)
{
    uint64_t addr = 0;
    if (total_pages + hi_total - used_pages - hi_used < 512) filecache_reclaim(2048);
    if (hi_bitmap) {
        uint64_t flags = heap_irq_save();
        if (hi_used < hi_total)
            for (uint32_t i = hi_cursor; i-- > 0;) {          /* (above hi_cursor none is free) */
                if (i % 32 == 31 && hi_bitmap[i / 32] == 0xFFFFFFFFu) { i -= 31; continue; }
                if (hi_bitmap[i / 32] & (1u << (i % 32))) continue;
                hi_bitmap[i / 32] |= 1u << (i % 32);
                hi_used++;
                hi_cursor = i ? i : 1;
                addr = HI_BASE + (uint64_t)i * PAGE_SIZE;
                break;
            }
        heap_irq_restore(flags);
    }
    if (!addr) return alloc_physical_page();
    memset(P2V(addr), 0, PAGE_SIZE);
    return addr;
}

uint32_t alloc_physical_page(void)
{
    if (total_pages - used_pages < 512) filecache_reclaim(8192);         /* (some of them are above 4 GB: that helps less) */
    uint64_t flags = heap_irq_save();
    int found = 0;
    uint32_t addr = 0;
    /* the highest free page: the heap grows up from below, and a page taken just above it would stop it while there is room elsewhere. Above
     * alloc_cursor there is none free (free_physical_page moves it up) */
    if (!alloc_cursor || alloc_cursor > total_pages) alloc_cursor = total_pages;
    for (uint32_t i = alloc_cursor; i-- > 0;) {
        if (i % 32 == 31 && page_bitmap[i / 32] == 0xFFFFFFFFu) { i -= 31; continue; }        /* 32 at a time where all are taken */
        if (page_bitmap[i / 32] & (1u << (i % 32))) continue;
        page_bitmap[i / 32] |= 1u << (i % 32);
        used_pages++;
        addr = i * PAGE_SIZE;
        alloc_cursor = i ? i : 1;
        found = 1;
        break;
    }
    heap_irq_restore(flags);
    if (!found) { out_of_pages(); return 0; }
    memset(P2V(addr), 0, PAGE_SIZE);
    return addr;
}

/* pages that more than one address space has (fork shares them until one writes): how many
 * owners each has besides the first; made at the first fork */
static uint8_t *page_extra_refs;

int page_ref_inc(uint64_t addr)
{
    if (addr >= HI_BASE) {
        uint64_t hp = (addr - HI_BASE) / PAGE_SIZE;
        if (hp >= hi_span) return -1;
        uint64_t fl = heap_irq_save();
        int fits = hi_refs[hp] < 255;
        if (fits) hi_refs[hp]++;
        heap_irq_restore(fl);
        return fits ? 0 : -1;
    }
    uint32_t page = (uint32_t)(addr / PAGE_SIZE);
    if (page >= total_pages) return -1;
    if (!page_extra_refs) {
        uint8_t *r = malloc(total_pages);
        if (!r) return -1;
        memset(r, 0, total_pages);
        page_extra_refs = r;
    }
    uint64_t flags = heap_irq_save();
    int ok = page_extra_refs[page] < 255;
    if (ok) page_extra_refs[page]++;
    heap_irq_restore(flags);
    return ok ? 0 : -1;
}

int page_is_shared(uint64_t addr)
{
    if (addr >= HI_BASE) { uint64_t hp = (addr - HI_BASE) / PAGE_SIZE; return hp < hi_span && hi_refs[hp]; }
    uint32_t page = (uint32_t)(addr / PAGE_SIZE);
    return page_extra_refs && page < total_pages && page_extra_refs[page];
}

void free_physical_page(uint64_t addr)
{
    if (addr >= HI_BASE) {
        uint64_t hp = (addr - HI_BASE) / PAGE_SIZE;
        if (hp >= hi_span) return;
        uint64_t fl = heap_irq_save();
        if (hi_refs[hp]) hi_refs[hp]--;                      /* another owner keeps it */
        else {
            hi_bitmap[hp / 32] &= ~(1u << (hp % 32));
            hi_used--;
            if (hp >= hi_cursor) hi_cursor = (uint32_t)hp + 1;
        }
        heap_irq_restore(fl);
        return;
    }
    uint32_t page = (uint32_t)(addr / PAGE_SIZE);
    if (page >= total_pages) return;
    uint64_t flags = heap_irq_save();
    if (page_extra_refs && page_extra_refs[page]) {          /* another owner keeps it */
        page_extra_refs[page]--;
        heap_irq_restore(flags);
        return;
    }
    page_bitmap[page / 32] &= ~(1 << (page % 32));
    used_pages--;
    if (page >= alloc_cursor) alloc_cursor = page + 1;       /* the next page asked for is this one: the highest */
    heap_irq_restore(flags);
}

uint32_t get_total_pages(void) { return total_pages + hi_total; }
uint32_t get_used_pages(void)  { return used_pages + hi_used; }

static heap_header_t *heap_find(uint32_t want)
{
    uint32_t fl = 31u - (uint32_t)__builtin_clz(want);
    uint32_t b = heap_bin_of(want + (1u << (fl - 3)) - 1);           /* from this list on any block is big enough */
    for (uint32_t w = b / 64; w < HEAP_BINS / 64; w++) {
        uint64_t m = heap_bin_map[w];
        if (w == b / 64) m &= ~0ull << (b % 64);
        while (m) {
            uint32_t k = w * 64 + (uint32_t)__builtin_ctzll(m);
            heap_header_t *h = heap_at(heap_bin[k]);
            if (heap_free_ok(h) && h->size >= want) return h;
            if (!heap_corrupt_reported) { heap_corrupt_reported = 1; heap_report("corrupted free block found during malloc, its list is given up"); }
            heap_bin[k] = HEAP_NIL;
            heap_bin_map[w] &= ~(1ull << (k % 64));
            m &= m - 1;
        }
    }
    int tries = 0;                                                    /* in its own list some are */
    for (heap_header_t *h = heap_at(heap_bin[heap_bin_of(want)]); h && tries < 64 && heap_free_ok(h); h = heap_at(h->fnext), tries++)
        if (h->size >= want) return h;
    return NULL;
}

/* `h` is in no list: its first `want` bytes are the block, what is left over is a free one */
static void *heap_give(heap_header_t *h, uint32_t size, uint32_t want)
{
    if (h->size >= want + sizeof(heap_header_t) + 32) {
        heap_header_t *rest = (heap_header_t *)((uintptr_t)h + sizeof(heap_header_t) + want), *after = heap_after(h);
        rest->magic = HEAP_MAGIC;
        rest->size = h->size - want - (uint32_t)sizeof(heap_header_t);
        rest->req_size = 0;
        rest->prev = heap_off(h);
        h->size = want;
        if (after) after->prev = heap_off(rest);
        else heap_last = rest;
        heap_bin_put(rest);
    }
    h->req_size = size;
    h->used = 1;
    *(uint32_t *)((uint8_t *)h + sizeof(heap_header_t) + h->size - 4) = HEAP_CANARY;
    return (void *)((uintptr_t)h + sizeof(heap_header_t));
}

/* The heap's end moves up by `grow` bytes (whole pages), if the pages there are free: page allocations come down from the top of memory, and
 * where the two meet memory is full. */
static int heap_claim(uint32_t grow)
{
    if (heap_end + grow > heap_start + heap_max_size) return 0;
    uint32_t first = (uint32_t)((V2P((void *)heap_end) + PAGE_SIZE - 1) / PAGE_SIZE), last = (uint32_t)((V2P((void *)(heap_end + grow)) + PAGE_SIZE - 1) / PAGE_SIZE);
    if (last > total_pages) return 0;
    for (uint32_t pg = first; pg < last; pg++) if (page_bitmap[pg / 32] & (1u << (pg % 32))) return 0;
    for (uint32_t pg = first; pg < last; pg++) page_bitmap[pg / 32] |= 1u << (pg % 32);
    used_pages += last - first;
    heap_end += grow;
    return 1;
}

static void *heap_alloc(uint32_t size)
{
    if (size == 0 || size > heap_max_size) return NULL;
    size = (size + 15) & ~15u;
    uint32_t want = size + HEAP_CANARY_SLOT;
    int again = 0;
once_more:;

    uint64_t flags = heap_irq_save();
    heap_header_t *h = heap_find(want);
    if (h) heap_bin_take(h);
    else {
        /* grow by whole megabytes, or by just enough when there is no room for that */
        heap_header_t *last = heap_last;
        int joins = heap_free_ok(last);
        uint32_t need = joins ? want - last->size : want + (uint32_t)sizeof(heap_header_t);
        uint32_t big = (need + 0xFFFFFu) & ~0xFFFFFu, small = (need + PAGE_SIZE - 1) & ~(uint32_t)(PAGE_SIZE - 1);
        uintptr_t old_end = heap_end;
        if (!heap_claim(big) && !heap_claim(small)) {
            static int said;
            heap_irq_restore(flags);
            if (!again++ && filecache_reclaim(0xFFFFFFFFu)) goto once_more;
            if (said < 8) { said++; serial_write("memory: the heap has no room to grow\n"); }
            return NULL;
        }
        uint32_t grew = (uint32_t)(heap_end - old_end);
        if (joins) { heap_bin_take(last); last->size += grew; h = last; }
        else {
            h = (heap_header_t *)old_end;
            h->magic = HEAP_MAGIC;
            h->size = grew - (uint32_t)sizeof(heap_header_t);
            h->prev = heap_off(last);
            heap_last = h;
        }
    }
    void *p = heap_give(h, size, want);
    heap_irq_restore(flags);
    return p;
}

void *malloc(size_t size)
{
    return size > 0xFFFFFF00u ? NULL : heap_alloc((uint32_t)size);
}

void heap_check(const char *tag)
{
    terminal_writestring("[heap_check] ");
    terminal_writestring(tag);
    heap_header_t *curr = heap_list;
    int i = 0;
    while (curr) {
        if (!heap_ptr_ok(curr) || curr->magic != HEAP_MAGIC) {
            terminal_writestring(" CORRUPT at node ");
            char buf[12]; int n = 0;
            uint32_t v = (uint32_t)i;
            if (v == 0) buf[n++] = '0';
            while (v > 0) { buf[n++] = '0' + (v % 10); v /= 10; }
            for (int j = 0; j < n / 2; j++) { char t = buf[j]; buf[j] = buf[n-1-j]; buf[n-1-j] = t; }
            buf[n] = 0;
            terminal_writestring(buf);
            terminal_writestring("\n");
            return;
        }
        if (curr->used) {
            uint32_t canary = *(uint32_t *)((uint8_t *)curr + sizeof(heap_header_t) + curr->size - 4);
            if (canary != HEAP_CANARY) {
                char nb[12]; int nn = 0;
                terminal_writestring(" OVERFLOW at node ");
                uint32_t v = (uint32_t)i;
                if (v == 0) nb[nn++] = '0';
                while (v > 0) { nb[nn++] = '0' + (v % 10); v /= 10; }
                for (int j = 0; j < nn / 2; j++) { char t = nb[j]; nb[j] = nb[nn-1-j]; nb[nn-1-j] = t; }
                nb[nn] = 0;
                terminal_writestring(nb);
                terminal_writestring(" req_size=");
                nn = 0;
                v = curr->req_size;
                if (v == 0) nb[nn++] = '0';
                while (v > 0) { nb[nn++] = '0' + (v % 10); v /= 10; }
                for (int j = 0; j < nn / 2; j++) { char t = nb[j]; nb[j] = nb[nn-1-j]; nb[nn-1-j] = t; }
                nb[nn] = 0;
                terminal_writestring(nb);
                terminal_writestring(" addr=");
                char ab[9];
                uint32_t addr = (uint32_t)V2P(curr);
                for (int k = 7; k >= 0; k--) { ab[k] = "0123456789ABCDEF"[addr & 0xF]; addr >>= 4; }
                ab[8] = 0;
                terminal_writestring(ab);
                uint32_t canary_bytes = canary;
                terminal_writestring(" canary_read=");
                for (int k = 7; k >= 0; k--) { ab[k] = "0123456789ABCDEF"[canary_bytes & 0xF]; canary_bytes >>= 4; }
                ab[8] = 0;
                terminal_writestring(ab);
                terminal_writestring("\n");
                return;
            }
        }
        curr = heap_after(curr);
        i++;
    }
    terminal_writestring(" OK\n");
}

/* a block nobody uses any more: joined with its free neighbours, and put in its list */
static void heap_release(heap_header_t *hdr)
{
    heap_header_t *n = heap_after(hdr), *p = heap_at(hdr->prev);
    if (n && heap_free_ok(n)) { heap_bin_take(n); hdr->size += (uint32_t)sizeof(heap_header_t) + n->size; n->magic = 0; if (heap_last == n) heap_last = hdr; }
    if (p && heap_free_ok(p) && heap_after(p) == hdr) { heap_bin_take(p); p->size += (uint32_t)sizeof(heap_header_t) + hdr->size; hdr->magic = 0; if (heap_last == hdr) heap_last = p; hdr = p; }
    n = heap_after(hdr);
    if (n) n->prev = heap_off(hdr);
    else if (hdr->size > 4 * HEAP_KEEP) {                    /* a lot is free at the end: the pages can be used for something else */
        uintptr_t end = ((uintptr_t)hdr + sizeof(heap_header_t) + HEAP_KEEP + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1);
        uint32_t first = (uint32_t)((V2P((void *)end) + PAGE_SIZE - 1) / PAGE_SIZE), last = (uint32_t)((V2P((void *)heap_end) + PAGE_SIZE - 1) / PAGE_SIZE);
        for (uint32_t pg = first; pg < last; pg++) page_bitmap[pg / 32] &= ~(1u << (pg % 32));
        used_pages -= last - first;
        if (last > alloc_cursor) alloc_cursor = last;
        heap_end = end;
        hdr->size = (uint32_t)(end - (uintptr_t)hdr - sizeof(heap_header_t));
    }
    heap_bin_put(hdr);
}

void free(void *ptr)
{
    if (!ptr) return;
    heap_header_t *hdr = (heap_header_t *)((uintptr_t)ptr - sizeof(heap_header_t));

    uint64_t flags = heap_irq_save();

    if (!heap_ptr_ok(hdr) || hdr->magic != HEAP_MAGIC) {
        heap_irq_restore(flags);
        heap_report("free() called with an invalid/non-heap pointer, ignored");
        return;
    }
    if (!hdr->used) {
        heap_irq_restore(flags);
        heap_report("double free() detected, ignored");
        return;
    }

    /* freed either way: refusing would leak it for good, and the write past its end has already happened (it is reported) */
    int overflowed = *(uint32_t *)((uint8_t *)hdr + sizeof(heap_header_t) + hdr->size - 4) != HEAP_CANARY;
    heap_release(hdr);
    heap_irq_restore(flags);

    if (overflowed) heap_report("buffer overflow detected: block wrote past its own end");
}

void *krealloc(void *ptr, size_t size)
{
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    if (size > 0xFFFFFF00u) return NULL;
    heap_header_t *hdr = (heap_header_t *)((uintptr_t)ptr - sizeof(heap_header_t));
    if (!heap_ptr_ok(hdr) || hdr->magic != HEAP_MAGIC) return NULL;
    if (hdr->size >= size + HEAP_CANARY_SLOT) {
        /* it fits where it is: the block now holds `size` bytes of data (a later move copies that many;
         * left at the old request, bytes appended into the spare room were lost when it moved, and a
         * TCP receive buffer that grew this way came out damaged: TLS "bad record mac") */
        hdr->req_size = size;
        return ptr;
    }
    /* the block after it is free and big enough: it grows into that */
    uint32_t round = ((uint32_t)size + 15) & ~15u, want = round + HEAP_CANARY_SLOT;
    uint64_t flags = heap_irq_save();
    heap_header_t *n = heap_after(hdr);
    if (n && heap_free_ok(n) && (uint64_t)hdr->size + sizeof(heap_header_t) + n->size >= want) {
        heap_bin_take(n);
            hdr->size += (uint32_t)sizeof(heap_header_t) + n->size;
        n->magic = 0;
        if (heap_last == n) heap_last = hdr;
        else heap_after(hdr)->prev = heap_off(hdr);
        heap_give(hdr, (uint32_t)size, want);
        heap_irq_restore(flags);
        return ptr;
    }
    heap_irq_restore(flags);
    void *new_ptr = malloc(size);
    if (new_ptr) {
        uint32_t old_data = hdr->req_size;
        memcpy(new_ptr, ptr, old_data < size ? old_data : size);
        free(ptr);
    }
    return new_ptr;
}

void *kcalloc(size_t num, size_t size)
{
    void *ptr = malloc(num * size);
    if (ptr) memset(ptr, 0, num * size);
    return ptr;
}

/* all of the memory there is, and what the kernel, the programs and the files in memory take of it */
void memory_get_usage(uint32_t *total_kb, uint32_t *used_kb)
{
    *total_kb = get_total_pages() * 4;
    *used_kb = get_used_pages() * 4;
}
