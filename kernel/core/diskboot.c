#include "diskboot.h"
#include "build.h"
#include "klog.h"
#include "memory.h"
#include "paging.h"
#include "scheduler.h"
#include "string.h"
#include "tfsk.h"
#include "vfs.h"

/*
 * A disk that starts by itself. tFS never uses its first block; kernel/boot/diskboot.s goes there, with a record that says where on the disk the
 * kernel and the initrd are. The boot code knows no file system, so the record holds the numbers of their blocks (in a list of its own, a file too):
 * the files must stay where they are as long as the record names them. The record is one sector: writing it is the switch from one build to another.
 */

#define SECTORS 8
#define PAIRS   (TFSK_BLOCK_SIZE / 8)
#define MAXLIST 100

extern const uint8_t diskboot_code[], diskboot_code_end[];

typedef struct {
    char     magic[8];
    uint32_t load, initrd_size, kernel_size, blocks, sum, nlist, build;
    uint32_t list[MAXLIST];
    uint32_t pad[128 - 9 - MAXLIST - 1];
    uint32_t check;
} record_t;
_Static_assert(sizeof(record_t) == 512, "the boot record is one sector");

/* what is asked of the file system, with its lock held (vfs_fs_call) */
typedef struct {
    const char *path;
    uint32_t *blocks, n;        /* blocks_of */
    uint8_t *first;             /* read_first, write_first */
    record_t *rec;
    uint64_t total;
    uint32_t sum;
} job_t;

static int blocks_of(void *ctx, void *arg)
{
    job_t *j = arg;
    return tfsk_file_blocks((tfsk_t *)ctx, j->path, j->blocks, j->n);
}

static int read_first(void *ctx, void *arg)
{
    job_t *j = arg;
    tfsk_t *fs = ctx;
    j->total = fs->sb.total_blocks;
    return ata_read_sectors(fs->dev, 0, SECTORS, j->first);
}

/* the code first, the record last and by itself: until then the disk starts as it did */
static int write_first(void *ctx, void *arg)
{
    job_t *j = arg;
    tfsk_t *fs = ctx;
    if (j->first && ata_write_sectors(fs->dev, 0, SECTORS - 1, j->first) != 0) return -1;
    if (ata_flush(fs->dev) != 0) return -1;
    if (ata_write_sectors(fs->dev, SECTORS - 1, 1, j->rec) != 0) return -1;
    return ata_flush(fs->dev);
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

/* where the kernel in this ELF file ends in memory; 0 = not one the boot code can start */
static uint32_t kernel_end(const uint8_t *elf, uint32_t len)
{
    if (len < 4096 || rd32(elf) != 0x464C457F || elf[4] != 1) return 0;
    uint32_t phoff = rd32(elf + 28), end = 0;
    uint16_t size = rd16(elf + 42), n = rd16(elf + 44);
    if (size < 32 || phoff > len || (uint32_t)n * size > len - phoff) return 0;
    for (int i = 0; i < n; i++) {
        const uint8_t *p = elf + phoff + (uint32_t)i * size;
        if (rd32(p) != 1) continue;
        uint32_t off = rd32(p + 4), addr = rd32(p + 12), filesz = rd32(p + 16), memsz = rd32(p + 20);
        if (off > len || filesz > len - off || memsz < filesz || addr < 0x100000 || memsz > 0x80000000u || addr > 0x80000000u) return 0;
        if (addr + memsz > end) end = addr + memsz;
    }
    return end;
}

static uint32_t sum_of(const uint8_t *d, uint32_t len)
{
    uint32_t s = 0, i = 0;
    for (; i + 4 <= len; i += 4) s += rd32(d + i);
    if (i < len) { uint32_t last = 0; memcpy(&last, d + i, len - i); s += last; }      /* the rest of a file's last block is zeros */
    return s;
}

static int is_record(const uint8_t *sector)
{
    uint32_t s = 0;
    if (memcmp(sector, "tOSBOOT1", 8)) return 0;
    for (int i = 0; i < 128; i++) s += rd32(sector + i * 4);
    return s == 0;
}

/* the build the disk at /mnt starts by itself: 0 = none, -1 = something of somebody else's is in its first block */
int diskboot_build(void)
{
    uint8_t *b = malloc(TFSK_BLOCK_SIZE);
    if (!b) return -1;
    job_t j = { .first = b };
    int r = -1;
    if (vfs_fs_call("/mnt", read_first, &j) == 0) {
        const uint8_t *rec = b + (SECTORS - 1) * 512;
        if (is_record(rec)) r = (int)((const record_t *)rec)->build;
        else if (!memcmp(rec, "tOSBOOT1", 8)) r = 0;
        else {
            r = 0;
            for (int i = 0; i < TFSK_BLOCK_SIZE; i++) if (b[i]) r = -1;
        }
    }
    free(b);
    return r;
}

/* The bytes on the disk are what they should be: the files are read back through their block numbers, as the boot code will read them. */
static int add_up(void *ctx, void *arg)
{
    job_t *j = arg;
    tfsk_t *fs = ctx;
    for (uint32_t i = 0; i < j->n; i++) {
        if (ata_read_sectors(fs->dev, (uint64_t)j->blocks[i] * 8, 8, j->first) != 0) return -1;
        j->sum += sum_of(j->first, TFSK_BLOCK_SIZE);
    }
    return 0;
}

static int write_whole(const char *path, const void *data, uint32_t len)
{
    int fd = vfs_open(path, VFS_WRONLY | VFS_CREAT | VFS_TRUNC);
    if (fd < 0) return -1;
    uint32_t done = 0;
    while (done < len) {
        int w = vfs_write(fd, (const uint8_t *)data + done, len - done);
        if (w <= 0) break;
        done += (uint32_t)w;
    }
    vfs_close(fd);
    return done == len ? 0 : -1;
}

/* From now on the disk at /mnt starts `build`, whose files are there already: kernel and initrd are their paths in the file system (without /mnt), k and
 * in what is in them. 0 = done. */
int diskboot_set(unsigned build, const char *kernel, const uint8_t *k, uint32_t klen, const char *initrd, const uint8_t *in, uint32_t ilen)
{
    if (diskboot_build() < 0) { klog_write("diskboot: the disk's first block is not tOS's: left as it is\n"); return -1; }
    uint32_t end = kernel_end(k, klen);
    if (!end || !ilen) { klog_write("diskboot: not a kernel the disk can start\n"); return -1; }

    uint32_t in_blocks = (ilen + TFSK_BLOCK_SIZE - 1) / TFSK_BLOCK_SIZE, k_blocks = (klen + TFSK_BLOCK_SIZE - 1) / TFSK_BLOCK_SIZE, n = in_blocks + k_blocks;
    uint32_t *blk = malloc(n * 4), *pairs = kcalloc(MAXLIST, TFSK_BLOCK_SIZE);
    record_t *rec = kcalloc(1, sizeof(*rec));
    uint8_t *first = kcalloc(1, TFSK_BLOCK_SIZE);
    int ok = blk && pairs && rec && first;
    const char *why = "no memory";

    job_t j = { .rec = rec };
    if (ok) {
        why = "the files' blocks are not known";
        j.path = initrd; j.blocks = blk; j.n = in_blocks;
        ok = vfs_fs_call("/mnt", blocks_of, &j) == 0;
        j.path = kernel; j.blocks = blk + in_blocks; j.n = k_blocks;
        if (ok) ok = vfs_fs_call("/mnt", blocks_of, &j) == 0;
    }
    uint32_t np = 0;
    uint64_t total = 0;
    if (ok) {
        for (uint32_t i = 0; i < n && ok; i++) {
            if (np && pairs[2 * np - 2] + pairs[2 * np - 1] == blk[i]) { pairs[2 * np - 1]++; continue; }
            if (np >= MAXLIST * PAIRS) { ok = 0; why = "the files are in too many pieces"; break; }
            pairs[2 * np] = blk[i]; pairs[2 * np + 1] = 1; np++;
        }
    }
    if (ok) {
        memcpy(rec->magic, "tOSBOOT1", 8);
        rec->load = (end + 0xFFFFFu) & ~0xFFFFFu;
        rec->initrd_size = ilen;
        rec->kernel_size = klen;
        rec->blocks = n;
        rec->sum = sum_of(in, ilen) + sum_of(k, klen);
        rec->nlist = (np + PAIRS - 1) / PAIRS;
        rec->build = build;
        why = "what is on the disk is not what was written";
        j.first = first;
        for (uint32_t i = 0; i < n && ok; i += 64) {         /* (a piece at a time: other programs want the disk too) */
            j.blocks = blk + i; j.n = n - i < 64 ? n - i : 64;
            ok = vfs_fs_call("/mnt", add_up, &j) == 0;
            task_yield();
        }
        if (ok) ok = j.sum == rec->sum;
    }
    if (ok) {                                                /* the list goes in the file the present record does not use */
        static const char *const names[2] = { "/system/boot/blocks.a", "/system/boot/blocks.b" };
        uint32_t cur0 = 0, curn = 0, other[MAXLIST];
        why = "the list could not be written";
        job_t r = { .first = first };
        if (vfs_fs_call("/mnt", read_first, &r) != 0) ok = 0;
        total = r.total;
        if (ok && is_record(first + (SECTORS - 1) * 512)) { cur0 = ((const record_t *)(first + (SECTORS - 1) * 512))->list[0]; curn = ((const record_t *)(first + (SECTORS - 1) * 512))->nlist; }
        int use = 0;
        job_t q = { .path = names[0], .blocks = other, .n = curn };
        if (cur0 && curn <= MAXLIST && vfs_exists("/mnt/system/boot/blocks.a") && vfs_fs_call("/mnt", blocks_of, &q) == 0 && other[0] == cur0) use = 1;
        char path[64] = "/mnt";
        strcat(path, names[use]);
        if (ok) ok = write_whole(path, pairs, rec->nlist * TFSK_BLOCK_SIZE) == 0;
        q.path = names[use]; q.blocks = rec->list; q.n = rec->nlist;
        if (ok) ok = vfs_fs_call("/mnt", blocks_of, &q) == 0;
    }
    if (ok) {
        uint32_t s = 0;
        for (int i = 0; i < 127; i++) s += ((uint32_t *)rec)[i];
        rec->check = 0u - s;
        memset(first, 0, TFSK_BLOCK_SIZE);
        memcpy(first, diskboot_code, (size_t)(diskboot_code_end - diskboot_code));
        /* one partition, the first that starts: some BIOSes look for one. Type DA: no file system of another system's */
        uint64_t rest = total * 8 - SECTORS;
        uint8_t *p = first + 446;
        p[0] = 0x80; p[1] = 0; p[2] = 9; p[3] = 0; p[4] = 0xDA; p[5] = 0xFE; p[6] = 0xFF; p[7] = 0xFF;
        uint32_t start = SECTORS, count = rest > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)rest;
        memcpy(p + 8, &start, 4); memcpy(p + 12, &count, 4);
        job_t w = { .first = first, .rec = rec };
        why = "the first block could not be written";
        ok = vfs_fs_call("/mnt", write_first, &w) == 0;
    }
    klog_write(ok ? "diskboot: the disk starts this build by itself\n" : "diskboot: ");
    if (!ok) { klog_write(why); klog_write("\n"); }
    if (blk) free(blk);
    if (pairs) free(pairs);
    if (rec) free(rec);
    if (first) free(first);
    return ok ? 0 : -1;
}
