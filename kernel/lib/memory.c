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
static uintptr_t heap_current;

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
    struct heap_header *next;
    uint64_t pad;               /* 32 bytes, so every payload is 16-byte aligned like malloc's */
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

static heap_header_t *heap_list = NULL;
static int heap_corrupt_reported = 0;

int memory_ready(void) { return heap_start != 0; }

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
    heap_current = heap_start;
    heap_end = heap_start + KERNEL_HEAP_INITIAL_SIZE;

    heap_list = (heap_header_t *)heap_start;
    heap_list->magic = HEAP_MAGIC;
    heap_list->size = KERNEL_HEAP_INITIAL_SIZE - sizeof(heap_header_t);
    heap_list->req_size = 0;
    heap_list->used = 0;
    heap_list->next = NULL;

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

uint32_t alloc_physical_page(void)
{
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

int page_ref_inc(uint32_t addr)
{
    uint32_t page = addr / PAGE_SIZE;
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

int page_is_shared(uint32_t addr)
{
    uint32_t page = addr / PAGE_SIZE;
    return page_extra_refs && page < total_pages && page_extra_refs[page];
}

void free_physical_page(uint32_t addr)
{
    uint32_t page = addr / PAGE_SIZE;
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

uint32_t get_total_pages(void) { return total_pages; }
uint32_t get_used_pages(void)  { return used_pages; }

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

static void *heap_alloc(uint32_t size)
{
    if (size == 0 || size > heap_max_size) return NULL;
    size = (size + 15) & ~15u;

    uint64_t flags = heap_irq_save();

    heap_header_t *curr = heap_list;
    while (curr) {
        if (!heap_ptr_ok(curr) || curr->magic != HEAP_MAGIC) {
            if (!heap_corrupt_reported) {
                heap_report("corrupted free-list node found during malloc, list walk aborted");
                heap_corrupt_reported = 1;
            }
            break;
        }
        if (!curr->used && curr->size >= size + HEAP_CANARY_SLOT) {
            if (curr->size > size + HEAP_SLOT(0) + 16) {
                heap_header_t *new_hdr = (heap_header_t *)((uintptr_t)curr + HEAP_SLOT(size));
                new_hdr->magic = HEAP_MAGIC;
                new_hdr->size = curr->size - size - HEAP_SLOT(0);
                new_hdr->req_size = 0;
                new_hdr->used = 0;
                new_hdr->next = curr->next;
                curr->size = size + HEAP_CANARY_SLOT;
                curr->next = new_hdr;
            }
            curr->req_size = size;
            curr->used = 1;
            *(uint32_t *)((uint8_t *)curr + sizeof(heap_header_t) + curr->size - 4) = HEAP_CANARY;
            heap_irq_restore(flags);
            return (void *)((uintptr_t)curr + sizeof(heap_header_t));
        }
        curr = curr->next;
    }

    /* Grow by whole 1MB steps, but always by *enough* steps to fit
     * this request in one go -- growing by a fixed single 0x100000
     * regardless of how big `size` is meant any single allocation
     * bigger than about 1MB could never succeed no matter how high
     * KERNEL_HEAP_MAX_SIZE is raised (the very next check below would
     * always fail it). Found via DOOM's zone allocator, which wants a
     * single 5-6MB block up front. */
    uintptr_t old_heap_end = heap_end;
    uint32_t needed = HEAP_SLOT(size);
    uint32_t grow = ((needed + 0xFFFFF) / 0x100000) * 0x100000;
    if (grow < 0x100000) grow = 0x100000;
    heap_end += grow;
    /* Clamp against the heap's *actual* dynamic start, not the fixed
     * KERNEL_HEAP_START constant -- heap_start is computed at runtime
     * in memory_init() and can sit far above that constant (e.g. once
     * a large static BSS array pushes kernel_end up), and clamping
     * against the stale constant here would slam heap_end down BELOW
     * heap_start, permanently inverting the heap's valid range and
     * making every later heap_ptr_ok() check on heap_list itself fail
     * -- which is exactly what used to happen. */
    if (heap_end > heap_start + heap_max_size)
        heap_end = heap_start + heap_max_size;

    if (old_heap_end + HEAP_SLOT(size) > heap_end) {
        heap_irq_restore(flags);
        return NULL;
    }

    /* The page_bitmap only ever protects the heap's *initial* region
     * (marked once at memory_init() time) -- every later growth here
     * extends heap_end without telling alloc_physical_page() about it,
     * so it could freely hand out a page that heap growth had already
     * (or was about to) claim as heap memory, to a completely
     * unrelated caller (a page table, a user stack page, ...). Both
     * sides would then write through the same physical page thinking
     * they alone own it. Mark every newly claimed page used here so
     * that can't happen. */
    if (page_bitmap) {
        /* the pages the heap grows into must be free (allocations come from the top of memory;
         * when the two meet, memory is full): claim them, or give up */
        uint32_t first_page = (uint32_t)((V2P((void *)old_heap_end) + PAGE_SIZE - 1) / PAGE_SIZE);
        uint32_t last_page = (uint32_t)((V2P((void *)heap_end) + PAGE_SIZE - 1) / PAGE_SIZE);
        int clear = last_page <= total_pages;
        for (uint32_t pg = first_page; clear && pg < last_page; pg++)
            if (page_bitmap[pg / 32] & (1u << (pg % 32))) clear = 0;
        if (!clear) {
            static int said;
            heap_end = old_heap_end;
            heap_irq_restore(flags);
            if (said < 8) { said++; serial_write("memory: the heap has no room to grow\n"); }
            return NULL;
        }
        for (uint32_t pg = first_page; pg < last_page; pg++) {
            page_bitmap[pg / 32] |= (1u << (pg % 32));
            used_pages++;
        }
    }

    heap_header_t *new_hdr = (heap_header_t *)old_heap_end;
    new_hdr->magic = HEAP_MAGIC;
    new_hdr->size = heap_end - old_heap_end - sizeof(heap_header_t);
    new_hdr->req_size = 0;
    new_hdr->used = 0;
    new_hdr->next = NULL;

    heap_header_t *last = heap_list;
    int hops = 0;
    while (last->next) {
        if (!heap_ptr_ok(last->next) || last->next->magic != HEAP_MAGIC) {
            if (!heap_corrupt_reported) {
                heap_report("corrupted free-list node found while appending new heap region");
                heap_corrupt_reported = 1;
            }
            last->next = NULL;
            break;
        }
        last = last->next;
        if (++hops > 1000000) { heap_irq_restore(flags); return NULL; }
    }
    last->next = new_hdr;

    if (new_hdr->size >= size + HEAP_CANARY_SLOT) {
        if (new_hdr->size > size + HEAP_SLOT(0) + 16) {
            heap_header_t *split = (heap_header_t *)((uintptr_t)new_hdr + HEAP_SLOT(size));
            split->magic = HEAP_MAGIC;
            split->size = new_hdr->size - size - HEAP_SLOT(0);
            split->req_size = 0;
            split->used = 0;
            split->next = NULL;
            new_hdr->size = size + HEAP_CANARY_SLOT;
            new_hdr->next = split;
        }
        new_hdr->req_size = size;
        new_hdr->used = 1;
        *(uint32_t *)((uint8_t *)new_hdr + sizeof(heap_header_t) + new_hdr->size - 4) = HEAP_CANARY;
        heap_irq_restore(flags);
        return (void *)((uintptr_t)new_hdr + sizeof(heap_header_t));
    }

    heap_irq_restore(flags);
    return NULL;
}

void *malloc(size_t size)
{
    return heap_alloc((uint32_t)size);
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
        curr = curr->next;
        i++;
        if (i > 100000) { terminal_writestring(" (giving up after 100000 nodes)\n"); return; }
    }
    terminal_writestring(" OK\n");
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

    uint32_t canary = *(uint32_t *)((uint8_t *)hdr + sizeof(heap_header_t) + hdr->size - 4);
    int overflowed = (canary != HEAP_CANARY);

    /* Still marks it free either way -- refusing to free would leak
     * forever, and the offending write already happened; the goal
     * here is a loud diagnostic instead of a silent, much-later crash
     * somewhere unrelated when a future malloc() walks into whatever
     * this overflow clobbered. */
    hdr->used = 0;
    heap_irq_restore(flags);

    if (overflowed) heap_report("buffer overflow detected: block wrote past its own end");
}

void *krealloc(void *ptr, size_t size)
{
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    heap_header_t *hdr = (heap_header_t *)((uintptr_t)ptr - sizeof(heap_header_t));
    if (!heap_ptr_ok(hdr) || hdr->magic != HEAP_MAGIC) return NULL;
    if (hdr->size >= size + HEAP_CANARY_SLOT) {
        /* it fits where it is: the block now holds `size` bytes of data (a later move copies that many;
         * left at the old request, bytes appended into the spare room were lost when it moved, and a
         * TCP receive buffer that grew this way came out damaged: TLS "bad record mac") */
        hdr->req_size = size;
        return ptr;
    }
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

void memory_get_usage(uint32_t *total_kb, uint32_t *used_kb)
{
    *total_kb = total_pages * 4;
    extern char end[];
    uint32_t used_bytes = (uint32_t)V2P(end);

    uint64_t flags = heap_irq_save();
    heap_header_t *curr = heap_list;
    int hops = 0;
    while (curr && heap_ptr_ok(curr) && curr->magic == HEAP_MAGIC && hops++ < 1000000) {
        if (curr->used) used_bytes += sizeof(heap_header_t) + curr->size;
        curr = curr->next;
    }
    heap_irq_restore(flags);

    *used_kb = used_bytes / 1024;
    if (*used_kb > *total_kb) *used_kb = *total_kb;
}
