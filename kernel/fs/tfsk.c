#include "klog.h"
#include "tfsk.h"
#include "string.h"
#include "memory.h"
#include "serial.h"
#include "terminal.h"
#include "scheduler.h"
#include "auth.h"

void sprintf_u32(char *out, uint32_t v);

#define TFSK_DIR_CHUNK 31                   /* entries read at once */

static uint32_t tfsk_time(void)
{
    return fs_unix_time();
}

static uint32_t tfsk_checksum(const void *data, uint32_t len)
{
    uint32_t sum = 0xDEADBEEF;
    const uint8_t *p = (const uint8_t *)data;
    for (uint32_t i = 0; i < len; i++)
        sum = ((sum << 5) | (sum >> 27)) + p[i];
    return sum;
}

/* where the block is in the cache, or (with make) the place it may have: the one of its places that was used longest ago. -1 = it is not there */
static int cache_slot(tfsk_t *fs, uint32_t blk, int make)
{
    if (!fs->cache || !blk) return -1;
    uint32_t set = blk % (TFSK_CACHE_BLOCKS / TFSK_CACHE_WAYS) * TFSK_CACHE_WAYS, old = set;
    for (uint32_t i = set; i < set + TFSK_CACHE_WAYS; i++) {
        if (fs->cache_tag[i] == blk) { fs->cache_used[i] = ++fs->cache_clock; return (int)i; }
        if (fs->cache_used[i] < fs->cache_used[old]) old = i;
    }
    if (!make) return -1;
    fs->cache_used[old] = ++fs->cache_clock;
    return (int)old;
}

/* the block as it is in memory; 0 = it is not */
static uint8_t *cached(tfsk_t *fs, uint32_t blk)
{
    int i = cache_slot(fs, blk, 0);
    return i < 0 ? 0 : fs->cache + (size_t)i * TFSK_BLOCK_SIZE;
}

static void cache_put(tfsk_t *fs, uint32_t blk, const void *data)
{
    int i = cache_slot(fs, blk, 1);
    if (i < 0) return;
    memcpy(fs->cache + (size_t)i * TFSK_BLOCK_SIZE, data, TFSK_BLOCK_SIZE);
    fs->cache_tag[i] = blk;
    fs->cache_gen++;
}

/* the block in memory, read in if it is not there; good until the next block is asked for. 0 = it could not be read, or there is no cache */
static const uint8_t *block_ref(tfsk_t *fs, uint32_t blk)
{
    const uint8_t *c = cached(fs, blk);
    if (c || !fs->cache || !blk || blk >= fs->sb.total_blocks) return c;
    int i = cache_slot(fs, blk, 1);
    uint8_t *to = fs->cache + (size_t)i * TFSK_BLOCK_SIZE;
    fs->cache_tag[i] = 0;
    fs->cache_gen++;
    if (ata_read_sectors(fs->dev, (uint64_t)blk * 8, 8, to) < 0) return 0;
    fs->cache_tag[i] = blk;
    return to;
}

static int tfsk_block_read(tfsk_t *fs, uint32_t blk, void *buf)
{
    if (blk >= fs->sb.total_blocks) return -1;
    const uint8_t *c = cached(fs, blk);
    if (c) { memcpy(buf, c, TFSK_BLOCK_SIZE); return 0; }
    if (ata_read_sectors(fs->dev, (uint64_t)blk * 8, 8, buf) < 0) return -1;
    cache_put(fs, blk, buf);
    return 0;
}

static int tfsk_block_write(tfsk_t *fs, uint32_t blk, void *buf)
{
    if (blk >= fs->sb.total_blocks) return -1;
    uint8_t *c = cached(fs, blk);
    if (ata_write_sectors(fs->dev, (uint64_t)blk * 8, 8, buf) < 0) {
        if (c) fs->cache_tag[(size_t)(c - fs->cache) / TFSK_BLOCK_SIZE] = 0;               /* what is on the disk now is not known */
        return -1;
    }
    if (c) { memcpy(c, buf, TFSK_BLOCK_SIZE); fs->cache_gen++; }
    return 0;
}

/* one number out of a table of block numbers */
static int table_get(tfsk_t *fs, uint32_t blk, uint32_t idx, uint32_t *out)
{
    const uint8_t *c = block_ref(fs, blk);
    uint32_t t[TFSK_BLOCK_SIZE / 4];
    if (!c) {
        if (tfsk_block_read(fs, blk, t) < 0) return -1;
        c = (const uint8_t *)t;
    }
    memcpy(out, c + idx * 4, 4);
    return 0;
}

static void cache_open(tfsk_t *fs)
{
    fs->cache = malloc((size_t)(TFSK_CACHE_BLOCKS + TFSK_RUN_BLOCKS) * TFSK_BLOCK_SIZE + TFSK_DIR_CHUNK * sizeof(tfsk_dentry_t));
    if (!fs->cache) return;
    fs->run = fs->cache + (size_t)TFSK_CACHE_BLOCKS * TFSK_BLOCK_SIZE;
    fs->dir_buf = fs->run + (size_t)TFSK_RUN_BLOCKS * TFSK_BLOCK_SIZE;
    memset(fs->cache_tag, 0, sizeof(fs->cache_tag));
    memset(fs->cache_used, 0, sizeof(fs->cache_used));
}

static void cache_close(tfsk_t *fs)
{
    if (fs->cache) free(fs->cache);
    fs->cache = fs->run = fs->dir_buf = 0;
}

static int tfsk_block_zero(tfsk_t *fs, uint32_t blk)
{
    uint8_t zero[TFSK_BLOCK_SIZE];
    memset(zero, 0, TFSK_BLOCK_SIZE);
    return tfsk_block_write(fs, blk, zero);
}

static int sb_sync(tfsk_t *fs)
{
    fs->sb.checksum = tfsk_checksum(&fs->sb, TFSK_SB_CKSUM_SIZE);
    return tfsk_block_write(fs, TFSK_SB_BLK, &fs->sb);
}

static int tfsk_inode_read(tfsk_t *fs, uint32_t ino, tfsk_inode_t *inode);
static int tfsk_block_read(tfsk_t *fs, uint32_t blk, void *buf);
static int tfsk_block_write(tfsk_t *fs, uint32_t blk, void *buf);
static int tfsk_inode_write(tfsk_t *fs, uint32_t ino, tfsk_inode_t *inode);
static int tfsk_inode_free(tfsk_t *fs, uint32_t ino);
static int tfsk_read_data(tfsk_t *fs, tfsk_inode_t *inode, void *buf, uint32_t size, uint32_t offset);

/* Volumes formatted before the format code marked the root directory's block as used would
 * hand that block out again for the next file or directory: repair the bitmap on mount. */
static void tfsk_heal_root_block(tfsk_t *fs)
{
    tfsk_inode_t root;
    if (tfsk_inode_read(fs, TFSK_ROOT_INODE, &root) < 0) return;
    if (root.size <= TFSK_INLINE_MAX) return;
    uint32_t blk = root.u.ptr.direct[0];
    if (blk == 0 || blk >= fs->sb.total_blocks) return;
    uint32_t bmp_blk = fs->sb.block_bmp_blk + blk / (TFSK_BLOCK_SIZE * 8);
    uint32_t bit = blk % (TFSK_BLOCK_SIZE * 8);
    uint8_t map[TFSK_BLOCK_SIZE];
    if (tfsk_block_read(fs, bmp_blk, map) < 0) return;
    if (map[bit / 8] & (1 << (bit % 8))) return;
    map[bit / 8] |= (uint8_t)(1 << (bit % 8));
    if (tfsk_block_write(fs, bmp_blk, map) < 0) return;
    if (fs->sb.free_blocks > 0) fs->sb.free_blocks--;
}

int tfsk_mount(tfsk_t *fs, ata_device_t *dev)
{
    memset(fs, 0, sizeof(tfsk_t));
    fs->dev = dev;

    if (ata_read_sectors(fs->dev, (uint64_t)TFSK_SB_BLK * 8, 8, &fs->sb) < 0)
        return -1;

    if (fs->sb.magic != TFSK_MAGIC)
        return -1;

    if (tfsk_checksum(&fs->sb, TFSK_SB_CKSUM_SIZE) != fs->sb.checksum)
        return -1;

    fs->mounted = 1;
    cache_open(fs);
    tfsk_heal_root_block(fs);
    fs->sb.mount_count++;
    fs->sb.state = TFSK_STATE_DIRTY;
    fs->dirty = 1;
    sb_sync(fs);
    if (fs->sb.version < TFSK_VERSION) tfsk_check(fs);
    return 0;
}

int tfsk_umount(tfsk_t *fs)
{
    if (!fs->mounted) return -1;
    fs->sb_pending = 0;
    if (fs->dirty) {
        fs->sb.state = TFSK_STATE_CLEAN;
        sb_sync(fs);
    }
    fs->dirty = 0;
    fs->mounted = 0;
    cache_close(fs);
    return 0;
}

int tfsk_format(ata_device_t *dev, uint64_t blocks, const char *volume)
{
    uint32_t bmp_blocks = (blocks + TFSK_BLOCK_SIZE * 8 - 1) / (TFSK_BLOCK_SIZE * 8);
    uint32_t inode_blocks = (TFSK_MAX_INODES + TFSK_INODES_PER_BLK - 1) / TFSK_INODES_PER_BLK;
    uint32_t inode_table_blk = TFSK_BLOCK_BMP_BLK + bmp_blocks;
    uint32_t data_start = inode_table_blk + inode_blocks;

    /* only the metadata is cleared (superblock, bitmaps, inode table, the root directory's
     * block): the data blocks are zeroed when they are allocated, so writing the whole disk,
     * which took minutes, is not needed */
    uint8_t *zero = kcalloc(1, TFSK_BLOCK_SIZE);
    if (!zero) return -1;
    for (uint64_t i = 0; i <= data_start && i < blocks; i++) {
        if (ata_write_sectors(dev, i * 8, 8, zero) < 0) {
            klog_write("tfsk_format: failed at step 1\n"); free(zero);
            { klog_write("tfsk_format: failed (plain)\n"); return -1; }
        }
    }
    free(zero);

    tfsk_superblock_t sb;
    memset(&sb, 0, sizeof(sb));
    sb.magic = TFSK_MAGIC;
    sb.version = TFSK_VERSION;
    sb.total_blocks = blocks;
    sb.free_blocks = blocks - data_start - 1;
    sb.total_inodes = TFSK_USABLE_INODES;
    sb.free_inodes = TFSK_USABLE_INODES - 3;
    sb.inode_bmp_blk = TFSK_INODE_BMP_BLK;
    sb.block_bmp_blk = TFSK_BLOCK_BMP_BLK;
    sb.inode_table_blk = inode_table_blk;
    sb.root_inode = TFSK_ROOT_INODE;
    sb.state = TFSK_STATE_CLEAN;
    sb.mount_count = 0;
    sb.mount_time = 0;

    if (volume) {
        size_t vlen = strlen(volume);
        if (vlen >= TFSK_MAX_VOLUME) vlen = TFSK_MAX_VOLUME - 1;
        memcpy(sb.volume, volume, vlen);
    }

    sb.checksum = tfsk_checksum(&sb, TFSK_SB_CKSUM_SIZE);
    if (ata_write_sectors(dev, TFSK_SB_BLK * 8, 8, &sb) < 0)
        { klog_write("tfsk_format: failed (plain)\n"); return -1; }

    uint8_t *imap = kcalloc(1, TFSK_BLOCK_SIZE);
    if (!imap) return -1;
    for (uint32_t i = 0; i < 3; i++)
        imap[i / 8] |= (1 << (i % 8));
    if (ata_write_sectors(dev, TFSK_INODE_BMP_BLK * 8, 8, imap) < 0) {
        klog_write("tfsk_format: failed at step 2\n"); free(imap); return -1;
    }
    free(imap);

    uint8_t *bmap = kcalloc(bmp_blocks * TFSK_BLOCK_SIZE, 1);
    if (!bmap) return -1;
    for (uint32_t i = 0; i <= data_start; i++)         /* data_start itself holds the root directory */
        bmap[i / 8] |= (1 << (i % 8));
    for (uint32_t i = 0; i < bmp_blocks; i++) {
        if (ata_write_sectors(dev, (TFSK_BLOCK_BMP_BLK + i) * 8, 8, bmap + i * TFSK_BLOCK_SIZE) < 0) {
            klog_write("tfsk_format: failed at step 3\n"); free(bmap); return -1;
        }
    }
    free(bmap);

    tfsk_inode_t root;
    memset(&root, 0, sizeof(root));
    root.mode = (TFSK_FT_DIR << 12) | 0755;
    root.flags = TFSK_INODE_PERM;
    root.uid = 0;
    root.gid = 0;
    root.link_count = 2;
    root.size = 0;
    root.blocks = 0;
    root.ctime = root.mtime = root.atime = 0;

    uint32_t root_data_blk = data_start;

    uint32_t inode_blk = inode_table_blk + (TFSK_ROOT_INODE - 1) / TFSK_INODES_PER_BLK;
    uint32_t inode_off = ((TFSK_ROOT_INODE - 1) % TFSK_INODES_PER_BLK) * TFSK_INODE_SIZE;

    uint8_t *ibuf = kcalloc(1, TFSK_BLOCK_SIZE);
    if (!ibuf) return -1;
    memcpy(ibuf + inode_off, &root, sizeof(root));
    if (ata_write_sectors(dev, inode_blk * 8, 8, ibuf) < 0) {
        klog_write("tfsk_format: failed at step 4\n"); free(ibuf);
        { klog_write("tfsk_format: failed (plain)\n"); return -1; }
    }

    tfsk_dentry_t dot;
    memset(&dot, 0, sizeof(dot));
    dot.inode = TFSK_ROOT_INODE;
    dot.entry_len = sizeof(tfsk_dentry_t);
    dot.name_len = 1;
    dot.file_type = TFSK_FT_DIR;
    dot.name[0] = '.';

    tfsk_dentry_t dotdot;
    memset(&dotdot, 0, sizeof(dotdot));
    dotdot.inode = TFSK_ROOT_INODE;
    dotdot.entry_len = sizeof(tfsk_dentry_t);
    dotdot.name_len = 2;
    dotdot.file_type = TFSK_FT_DIR;
    dotdot.name[0] = '.'; dotdot.name[1] = '.';

    uint8_t *dir_block = kcalloc(1, TFSK_BLOCK_SIZE);
    if (!dir_block) { klog_write("tfsk_format: failed at step 5\n"); free(ibuf); return -1; }
    memcpy(dir_block, &dot, sizeof(tfsk_dentry_t));
    memcpy(dir_block + sizeof(tfsk_dentry_t), &dotdot, sizeof(tfsk_dentry_t));

    if (ata_write_sectors(dev, root_data_blk * 8, 8, dir_block) < 0) {
        klog_write("tfsk_format: failed at step 6\n"); free(dir_block);
        free(ibuf);
        { klog_write("tfsk_format: failed (plain)\n"); return -1; }
    }
    free(dir_block);

    root.size = sizeof(tfsk_dentry_t) * 2;
    root.blocks = 1;
    root.u.ptr.direct[0] = root_data_blk;

    memset(ibuf, 0, TFSK_BLOCK_SIZE);
    memcpy(ibuf + inode_off, &root, sizeof(root));
    if (ata_write_sectors(dev, inode_blk * 8, 8, ibuf) < 0) {
        klog_write("tfsk_format: failed at step 7\n"); free(ibuf);
        { klog_write("tfsk_format: failed (plain)\n"); return -1; }
    }
    free(ibuf);

    sb.free_blocks = blocks - data_start - 1;
    sb.free_inodes = TFSK_USABLE_INODES - 3;
    sb.checksum = tfsk_checksum(&sb, TFSK_SB_CKSUM_SIZE);
    if (ata_write_sectors(dev, TFSK_SB_BLK * 8, 8, &sb) < 0)
        { klog_write("tfsk_format: failed (plain)\n"); return -1; }

    return 0;
}

static int tfsk_inode_read(tfsk_t *fs, uint32_t ino, tfsk_inode_t *inode)
{
    if (ino < 1 || ino > fs->sb.total_inodes) return -1;
    uint32_t blk = fs->sb.inode_table_blk + (ino - 1) / TFSK_INODES_PER_BLK;
    uint32_t off = ((ino - 1) % TFSK_INODES_PER_BLK) * TFSK_INODE_SIZE;
    const uint8_t *c = block_ref(fs, blk);
    if (c) { memcpy(inode, c + off, TFSK_INODE_SIZE); return 0; }
    uint8_t buf[TFSK_BLOCK_SIZE];
    if (tfsk_block_read(fs, blk, buf) < 0) return -1;
    memcpy(inode, buf + off, TFSK_INODE_SIZE);
    return 0;
}

static int tfsk_inode_write(tfsk_t *fs, uint32_t ino, tfsk_inode_t *inode)
{
    if (ino < 1 || ino > fs->sb.total_inodes) return -1;
    uint32_t blk = fs->sb.inode_table_blk + (ino - 1) / TFSK_INODES_PER_BLK;
    uint32_t off = ((ino - 1) % TFSK_INODES_PER_BLK) * TFSK_INODE_SIZE;
    uint8_t buf[TFSK_BLOCK_SIZE];
    if (tfsk_block_read(fs, blk, buf) < 0) return -1;
    memcpy(buf + off, inode, TFSK_INODE_SIZE);
    return tfsk_block_write(fs, blk, buf);
}

/* Takes the first free block from where the last one was found, reading one bitmap block at a
 * time (kept between calls) and writing back only the one it changed. It used to read and write
 * the whole bitmap for every block, which made writing a 4 MB file take minutes. */
static int tfsk_block_alloc(tfsk_t *fs)
{
    uint32_t total = (uint32_t)fs->sb.total_blocks, per = TFSK_BLOCK_SIZE * 8;
    uint32_t start = fs->alloc_hint < total ? fs->alloc_hint : 0;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t blk = pass ? 0 : start, limit = pass ? start : total;
        while (blk < limit) {
            uint32_t bi = blk / per;
            if (!fs->bmp_valid || fs->bmp_idx != bi) {
                if (tfsk_block_read(fs, fs->sb.block_bmp_blk + bi, fs->bmp_cache) < 0) return -1;
                fs->bmp_idx = bi;
                fs->bmp_valid = 1;
            }
            uint32_t end = (bi + 1) * per < limit ? (bi + 1) * per : limit;
            for (; blk < end; blk++) {
                uint32_t o = blk % per;
                if ((o & 7) == 0 && blk + 8 <= end && fs->bmp_cache[o / 8] == 0xFF) { blk += 7; continue; }   /* a full byte */
                if (fs->bmp_cache[o / 8] & (1 << (o % 8))) continue;
                fs->bmp_cache[o / 8] |= (uint8_t)(1 << (o % 8));
                if (tfsk_block_write(fs, fs->sb.block_bmp_blk + bi, fs->bmp_cache) < 0) { fs->bmp_valid = 0; return -1; }
                if (!fs->alloc_nozero && tfsk_block_zero(fs, blk) < 0) return -1;
                fs->sb.free_blocks--;
                /* the free count reaches the disk every 64 blocks and when a file is closed */
                if (++fs->sb_pending >= 64) { sb_sync(fs); fs->sb_pending = 0; }
                fs->alloc_hint = blk + 1;
                return (int)blk;
            }
        }
    }
    return -1;
}

/* Blocks given back, one block of the bitmap at a time: a file of 20 MB is 5000 blocks, and most are neighbours. */
typedef struct { uint8_t map[TFSK_BLOCK_SIZE]; uint32_t idx, n; int loaded, changed; } release_t;

static void release_flush(tfsk_t *fs, release_t *r)
{
    if (r->loaded && r->changed) tfsk_block_write(fs, fs->sb.block_bmp_blk + r->idx, r->map);
    r->loaded = r->changed = 0;
}

static void release(tfsk_t *fs, release_t *r, uint32_t blk)
{
    if (blk < fs->sb.inode_table_blk + TFSK_MAX_INODES / TFSK_INODES_PER_BLK || blk >= fs->sb.total_blocks) return;
    uint32_t idx = blk / (TFSK_BLOCK_SIZE * 8), off = blk % (TFSK_BLOCK_SIZE * 8);
    if (!r->loaded || r->idx != idx) {
        release_flush(fs, r);
        if (tfsk_block_read(fs, fs->sb.block_bmp_blk + idx, r->map) < 0) return;
        r->idx = idx; r->loaded = 1;
    }
    if (!(r->map[off / 8] & (1 << (off % 8)))) return;
    r->map[off / 8] &= (uint8_t)~(1 << (off % 8));
    r->changed = 1;
    r->n++;
    if (blk < fs->alloc_hint) fs->alloc_hint = blk;
}

static int tfsk_is_open(tfsk_t *fs, uint32_t ino)
{
    for (int i = 0; i < TFSK_MAX_FDS; i++) if (fs->fds[i].used && fs->fds[i].ino == ino) return 1;
    return 0;
}

/* Gives back what the table names from the `from`-th block it reaches on (level 2: a table of tables), and with from = 0 the table itself. A table that
 * stays is written without them first. t: room for level + 1 blocks */
static void cut_table(tfsk_t *fs, release_t *r, uint32_t blk, int level, uint32_t from, uint32_t *t)
{
    const uint32_t per = TFSK_BLOCK_SIZE / 4, each = level == 2 ? per : 1;
    uint32_t first = from / each;
    if (!blk || first >= per || tfsk_block_read(fs, blk, t) != 0) return;
    if (first * each < from) {                           /* this one of its tables stays, in part */
        if (t[first]) cut_table(fs, r, t[first], 1, from - first * each, t + per);
        first++;
    }
    if (from) {
        uint32_t *left = t + per, any = 0;
        memcpy(left, t, TFSK_BLOCK_SIZE);
        for (uint32_t i = first; i < per; i++) { any |= left[i]; left[i] = 0; }
        if (!any || tfsk_block_write(fs, blk, left) != 0) return;
    }
    for (uint32_t i = first; i < per; i++) {
        if (!t[i]) continue;
        if (level == 2) cut_table(fs, r, t[i], 1, 0, t + per);
        else release(fs, r, t[i]);
    }
    if (!from) release(fs, r, blk);
}

/* The blocks of the file as `in` has it, from the keep-th on, are free; the inode on the disk does not point at them any more. On a volume whose check
 * found something odd (version 1) they stay taken: one of them might be another file's too. */
static void free_blocks(tfsk_t *fs, const tfsk_inode_t *in, uint32_t keep)
{
    const uint32_t per = TFSK_BLOCK_SIZE / 4, one = TFSK_DIRECT_BLOCKS, two = one + per;
    release_t *r = fs->sb.version >= TFSK_VERSION ? kcalloc(1, sizeof(*r)) : 0;
    uint32_t *t = r ? kcalloc(3, TFSK_BLOCK_SIZE) : 0;
    if (t) {
        if (in->size > TFSK_INLINE_MAX) for (uint32_t i = keep; i < TFSK_DIRECT_BLOCKS; i++) release(fs, r, in->u.ptr.direct[i]);
        cut_table(fs, r, in->indirect, 1, keep > one ? keep - one : 0, t);
        cut_table(fs, r, in->double_indirect, 2, keep > two ? keep - two : 0, t);
        release_flush(fs, r);
        fs->bmp_valid = 0;                               /* the allocator reads it afresh */
        fs->sb.free_blocks += r->n;
        free(t);
    }
    if (r) free(r);
}

/* the inode, which no folder names any more, and its blocks are free */
static void tfsk_drop(tfsk_t *fs, uint32_t ino)
{
    tfsk_inode_t in;
    if (ino <= 3 || tfsk_inode_read(fs, ino, &in) < 0) return;
    tfsk_inode_t gone = in;
    gone.link_count = 0; gone.size = 0; gone.blocks = 0; gone.indirect = 0; gone.double_indirect = 0;
    memset(&gone.u, 0, sizeof(gone.u));
    if (tfsk_inode_write(fs, ino, &gone) < 0) return;    /* it points at nothing before what it pointed at is free */
    free_blocks(fs, &in, 0);
    tfsk_inode_free(fs, ino);
}

static int tfsk_inode_alloc(tfsk_t *fs)
{
    uint8_t imap[TFSK_BLOCK_SIZE];
    if (tfsk_block_read(fs, fs->sb.inode_bmp_blk, imap) < 0) return -1;

    for (uint32_t ino = 1; ino <= TFSK_USABLE_INODES; ino++) {
        if (!(imap[(ino - 1) / 8] & (1 << ((ino - 1) % 8)))) {
            imap[(ino - 1) / 8] |= (1 << ((ino - 1) % 8));
            if (tfsk_block_write(fs, fs->sb.inode_bmp_blk, imap) < 0) return -1;

            tfsk_inode_t inode;
            memset(&inode, 0, sizeof(inode));
            inode.atime = inode.mtime = inode.ctime = tfsk_time();
            if (tfsk_inode_write(fs, ino, &inode) < 0) return -1;

            fs->sb.free_inodes--;
            sb_sync(fs);
            return ino;
        }
    }
    return -1;
}

static int tfsk_inode_free(tfsk_t *fs, uint32_t ino)
{
    if (ino < 3) return -1;
    uint8_t imap[TFSK_BLOCK_SIZE];
    if (tfsk_block_read(fs, fs->sb.inode_bmp_blk, imap) < 0) return -1;
    imap[(ino - 1) / 8] &= ~(1 << ((ino - 1) % 8));
    tfsk_block_write(fs, fs->sb.inode_bmp_blk, imap);
    fs->sb.free_inodes++;
    sb_sync(fs);
    return 0;
}

static int find_block(tfsk_t *fs, const tfsk_inode_t *inode, uint32_t idx, uint32_t *phys)
{
    const uint32_t per = TFSK_BLOCK_SIZE / 4;
    *phys = 0;
    if (idx < TFSK_DIRECT_BLOCKS) { *phys = inode->u.ptr.direct[idx]; return 0; }
    idx -= TFSK_DIRECT_BLOCKS;
    if (idx < per) return inode->indirect ? table_get(fs, inode->indirect, idx, phys) : 0;
    idx -= per;
    uint32_t t = 0;
    if (!inode->double_indirect || idx / per >= per) return 0;
    if (table_get(fs, inode->double_indirect, idx / per, &t) < 0) return -1;
    return t ? table_get(fs, t, idx % per, phys) : 0;
}

/* how many of the file's blocks from idx on (the first is at phys) lie one behind the other: at most max */
static uint32_t run_length(tfsk_t *fs, const tfsk_inode_t *inode, uint32_t idx, uint32_t phys, uint32_t max)
{
    uint32_t n = 1, p;
    while (n < max && phys + n < fs->sb.total_blocks && find_block(fs, inode, idx + n, &p) == 0 && p == phys + n) n++;
    return n;
}

static int resolve_block_ptr(tfsk_t *fs, tfsk_inode_t *inode, uint32_t block_idx, uint32_t *phys_blk, int alloc)
{
    if (!alloc) return find_block(fs, inode, block_idx, phys_blk);
    if (block_idx < TFSK_DIRECT_BLOCKS) {
        if (inode->u.ptr.direct[block_idx] == 0) {
            if (!alloc) { *phys_blk = 0; return 0; }
            int blk = tfsk_block_alloc(fs);
            if (blk < 0) return -1;
            inode->u.ptr.direct[block_idx] = blk;
        }
        *phys_blk = inode->u.ptr.direct[block_idx];
        return 0;
    }

    block_idx -= TFSK_DIRECT_BLOCKS;
    uint32_t per_indirect = TFSK_BLOCK_SIZE / 4;

    if (block_idx < per_indirect) {
        if (inode->indirect == 0) {
            if (!alloc) { *phys_blk = 0; return 0; }
            int blk = tfsk_block_alloc(fs);
            if (blk < 0) return -1;
            if (tfsk_block_zero(fs, blk) < 0) return -1;     /* (a table is empty before anything points at it) */
            inode->indirect = blk;
        }
        uint32_t table[TFSK_BLOCK_SIZE / 4];
        if (tfsk_block_read(fs, inode->indirect, table) < 0) return -1;
        if (table[block_idx] == 0) {
            if (!alloc) { *phys_blk = 0; return 0; }
            int blk = tfsk_block_alloc(fs);
            if (blk < 0) return -1;
            table[block_idx] = blk;
            if (tfsk_block_write(fs, inode->indirect, table) < 0) return -1;
        }
        *phys_blk = table[block_idx];
        return 0;
    }

    block_idx -= per_indirect;
    if (inode->double_indirect == 0) {
        if (!alloc) { *phys_blk = 0; return 0; }
        int blk = tfsk_block_alloc(fs);
        if (blk < 0) return -1;
        if (tfsk_block_zero(fs, blk) < 0) return -1;
        inode->double_indirect = blk;
    }

    uint32_t l1_idx = block_idx / per_indirect;
    uint32_t l2_idx = block_idx % per_indirect;

    uint32_t table[TFSK_BLOCK_SIZE / 4];
    if (tfsk_block_read(fs, inode->double_indirect, table) < 0) return -1;
    if (table[l1_idx] == 0) {
        if (!alloc) { *phys_blk = 0; return 0; }
        int blk = tfsk_block_alloc(fs);
        if (blk < 0) return -1;
        if (tfsk_block_zero(fs, blk) < 0) return -1;
        table[l1_idx] = blk;
        if (tfsk_block_write(fs, inode->double_indirect, table) < 0) return -1;
    }

    uint32_t l2_table[TFSK_BLOCK_SIZE / 4];
    if (tfsk_block_read(fs, table[l1_idx], l2_table) < 0) return -1;
    if (l2_table[l2_idx] == 0) {
        if (!alloc) { *phys_blk = 0; return 0; }
        int blk = tfsk_block_alloc(fs);
        if (blk < 0) return -1;
        l2_table[l2_idx] = blk;
        if (tfsk_block_write(fs, table[l1_idx], l2_table) < 0) return -1;
    }
    *phys_blk = l2_table[l2_idx];
    return 0;
}

static int tfsk_read_data(tfsk_t *fs, tfsk_inode_t *inode, void *buf, uint32_t size, uint32_t offset)
{
    if (offset >= inode->size) return 0;
    if (offset + size > inode->size) size = inode->size - offset;

    if (inode->size <= TFSK_INLINE_MAX) {
        uint32_t copy = size;
        if (offset + copy > TFSK_INLINE_MAX) copy = TFSK_INLINE_MAX - offset;
        memcpy(buf, inode->u.inline_data + offset, copy);
        return copy;
    }

    uint32_t done = 0;
    while (done < size) {
        uint32_t blk_idx = (offset + done) / TFSK_BLOCK_SIZE;
        uint32_t blk_off = (offset + done) % TFSK_BLOCK_SIZE;
        uint32_t phys;

        if (find_block(fs, inode, blk_idx, &phys) < 0) break;
        if (phys >= fs->sb.total_blocks || (phys == 0 && (inode->mode & (TFSK_FT_DIR << 12)))) break;
        uint32_t chunk = TFSK_BLOCK_SIZE - blk_off, whole = (size - done) / TFSK_BLOCK_SIZE;
        if (chunk > size - done) chunk = size - done;
        if (phys == 0) { memset((char *)buf + done, 0, chunk); done += chunk; continue; }       /* never written: zeros */

        /* Neighbours are read at once, into memory of our own: buf may be a program's, and writing there may bring in a page of another file (run_busy). */
        if (fs->run && !fs->run_busy && blk_off == 0 && whole > 1) {
            uint32_t n = run_length(fs, inode, blk_idx, phys, whole < TFSK_RUN_BLOCKS ? whole : TFSK_RUN_BLOCKS);
            if (n > 1 && ata_read_sectors(fs->dev, (uint64_t)phys * 8, n * 8, fs->run) == 0) {
                fs->run_busy = 1;
                memcpy((char *)buf + done, fs->run, (size_t)n * TFSK_BLOCK_SIZE);
                fs->run_busy = 0;
                done += n * TFSK_BLOCK_SIZE;
                continue;
            }
        }
        /* a block alone: the next ones are likely to be asked for soon (a program's pages as it touches them) */
        if (fs->run && !fs->run_busy && !cached(fs, phys)) {
            uint32_t left = (inode->size - 1) / TFSK_BLOCK_SIZE - blk_idx + 1;
            uint32_t n = run_length(fs, inode, blk_idx, phys, left < TFSK_AHEAD_BLOCKS ? left : TFSK_AHEAD_BLOCKS);
            if (n > 1 && ata_read_sectors(fs->dev, (uint64_t)phys * 8, n * 8, fs->run) == 0)
                for (uint32_t i = n; i-- > 0;) cache_put(fs, phys + i, fs->run + (size_t)i * TFSK_BLOCK_SIZE);
        }
        const uint8_t *c = block_ref(fs, phys);
        if (c) {
            uint32_t gen = fs->cache_gen;
            memcpy((char *)buf + done, c + blk_off, chunk);
            if (gen == fs->cache_gen) { done += chunk; continue; }       /* (else another block took its place while a page of buf was brought in) */
        }
        char block[TFSK_BLOCK_SIZE];
        if (tfsk_block_read(fs, phys, block) < 0) break;
        memcpy((char *)buf + done, block + blk_off, chunk);
        done += chunk;
    }
    return done;
}

/* The file is `to` bytes long from now on (longer than it was): what lies between reads as zeros. Blocks are taken when something is written to them. */
static int tfsk_grow(tfsk_t *fs, tfsk_inode_t *inode, uint32_t to)
{
    uint32_t at = inode->size;
    uint8_t b[TFSK_BLOCK_SIZE];
    if (to <= TFSK_INLINE_MAX) {
        memset(inode->u.inline_data + at, 0, to - at);
        inode->size = to;
        return 0;
    }
    if (at <= TFSK_INLINE_MAX) {                         /* it leaves the inode (see tfsk_write_data) */
        int blk = 0;
        memset(b, 0, sizeof(b));
        memcpy(b, inode->u.inline_data, at);
        if (at && ((blk = tfsk_block_alloc(fs)) < 0 || tfsk_block_write(fs, (uint32_t)blk, b) < 0)) return -1;
        memset(&inode->u, 0, sizeof(inode->u));
        inode->u.ptr.direct[0] = (uint32_t)blk;
        at = TFSK_BLOCK_SIZE;
    }
    while (at < to) {                                    /* blocks it has already behind its end hold what was there once */
        uint32_t idx = at / TFSK_BLOCK_SIZE, off = at % TFSK_BLOCK_SIZE, n = TFSK_BLOCK_SIZE - off, phys;
        if (idx >= TFSK_DIRECT_BLOCKS && !inode->indirect && !inode->double_indirect) break;
        if (n > to - at) n = to - at;
        if (find_block(fs, inode, idx, &phys) < 0) return -1;
        if (phys && phys < fs->sb.total_blocks) {
            if (tfsk_block_read(fs, phys, b) < 0) return -1;
            memset(b + off, 0, n);
            if (tfsk_block_write(fs, phys, b) < 0) return -1;
        }
        at += n;
    }
    inode->size = to;
    inode->blocks = (to + TFSK_BLOCK_SIZE - 1) / TFSK_BLOCK_SIZE;
    return 0;
}

/* the file is exactly `to` bytes long; 0 = ok, -1 = it is what it was */
static int tfsk_truncate(tfsk_t *fs, uint32_t ino, uint32_t to)
{
    tfsk_inode_t in, was;
    if (to > TFSK_FILE_MAX || tfsk_inode_read(fs, ino, &in) < 0 || (in.mode & (TFSK_FT_DIR << 12))) return -1;
    was = in;
    if (to > in.size && tfsk_grow(fs, &in, to) < 0) return -1;
    in.mtime = in.atime = tfsk_time();
    if (to >= was.size || was.size <= TFSK_INLINE_MAX) {
        in.size = to;
        return tfsk_inode_write(fs, ino, &in) < 0 ? -1 : 0;
    }
    uint32_t keep = (to + TFSK_BLOCK_SIZE - 1) / TFSK_BLOCK_SIZE;
    if (to <= TFSK_INLINE_MAX) {                         /* small enough for the inode */
        uint8_t small[TFSK_INLINE_MAX];
        memset(small, 0, sizeof(small));
        if (to && tfsk_read_data(fs, &was, small, to, 0) != (int)to) return -1;
        memset(&in.u, 0, sizeof(in.u));
        memcpy(in.u.inline_data, small, TFSK_INLINE_MAX);
        keep = 0;
    } else for (uint32_t i = keep; i < TFSK_DIRECT_BLOCKS; i++) in.u.ptr.direct[i] = 0;
    if (keep <= TFSK_DIRECT_BLOCKS) in.indirect = 0;
    if (keep <= TFSK_DIRECT_BLOCKS + TFSK_BLOCK_SIZE / 4) in.double_indirect = 0;
    in.size = to;
    in.blocks = keep;
    if (tfsk_inode_write(fs, ino, &in) < 0) return -1;   /* it is shorter before what lay behind is free */
    free_blocks(fs, &was, keep);
    fs->sb_pending++;                                    /* (the free count: when the file is closed) */
    return 0;
}

static int tfsk_write_data(tfsk_t *fs, tfsk_inode_t *inode, const void *buf, uint32_t size, uint32_t offset)
{
    if (offset > TFSK_FILE_MAX || size > TFSK_FILE_MAX - offset) return -1;
    if (size && offset > inode->size && tfsk_grow(fs, inode, offset) < 0) return -1;
    if (inode->size <= TFSK_INLINE_MAX && offset + size <= TFSK_INLINE_MAX) {
        memcpy(inode->u.inline_data + offset, buf, size);
        if (offset + size > inode->size) inode->size = offset + size;
        return size;
    }

    uint8_t small[TFSK_INLINE_MAX];
    int was_small = 0;
    if (inode->size <= TFSK_INLINE_MAX && offset + size > TFSK_INLINE_MAX) {
        /* leave inline storage: the old bytes become the start of the first block (the inline
         * area and the block pointers share memory, so clear it before pointing at the block) */
        uint8_t first[TFSK_BLOCK_SIZE];
        memcpy(small, inode->u.inline_data, TFSK_INLINE_MAX);
        memset(first, 0, sizeof(first));
        memcpy(first, inode->u.inline_data, inode->size);

        int blk = tfsk_block_alloc(fs);
        if (blk < 0 || tfsk_block_write(fs, blk, first) < 0) return -1;
        memset(inode->u.inline_data, 0, TFSK_INLINE_MAX);
        inode->u.ptr.direct[0] = blk;
        was_small = 1;
    }

    uint32_t done = 0;
    while (done < size) {
        uint32_t blk_idx = (offset + done) / TFSK_BLOCK_SIZE;
        uint32_t blk_off = (offset + done) % TFSK_BLOCK_SIZE;
        uint32_t phys;
        uint32_t chunk = TFSK_BLOCK_SIZE - blk_off;
        if (chunk > size - done) chunk = size - done;
        int whole = blk_off == 0 && chunk == TFSK_BLOCK_SIZE;

        /* a whole block is written straight: a new one is not cleared first, and nothing is
         * read back to be merged (three disk writes and a read per block before) */
        fs->alloc_nozero = whole;
        int r = resolve_block_ptr(fs, inode, blk_idx, &phys, 1);
        fs->alloc_nozero = 0;
        if (r < 0) break;

        if (whole) {
            if (tfsk_block_write(fs, phys, (void *)((const char *)buf + done)) < 0) break;
        } else {
            char block[TFSK_BLOCK_SIZE];
            if (tfsk_block_read(fs, phys, block) < 0) break;
            memcpy(block + blk_off, (const char *)buf + done, chunk);
            if (tfsk_block_write(fs, phys, block) < 0) break;
        }
        done += chunk;
    }

    if (done && offset + done > inode->size) inode->size = offset + done;
    if (was_small && inode->size <= TFSK_INLINE_MAX) {       /* too little of it was written: it is a small file still */
        if (done) memcpy(small + offset, buf, inode->size - offset < done ? inode->size - offset : done);
        memcpy(inode->u.inline_data, small, TFSK_INLINE_MAX);
        return (int)done;
    }
    uint32_t new_blocks = (inode->size + TFSK_BLOCK_SIZE - 1) / TFSK_BLOCK_SIZE;
    if (new_blocks > inode->blocks) inode->blocks = new_blocks;
    return done;
}

/* name = 0: the first free place. 0 = found, -1 = there is none, -2 = not known: it could not be read */
static int dir_find(tfsk_t *fs, tfsk_inode_t *dir, const char *name, tfsk_dentry_t *out, uint32_t *offset)
{
    tfsk_dentry_t one, *e = fs->dir_buf ? (tfsk_dentry_t *)(void *)fs->dir_buf : &one;
    const uint32_t size = sizeof(tfsk_dentry_t), many = fs->dir_buf ? TFSK_DIR_CHUNK : 1;
    size_t nlen = name ? strlen(name) : 0;
    uint32_t h = dir->u.ptr.direct[0] * 2654435761u;
    for (size_t i = 0; i < nlen; i++) h = (h ^ (uint8_t)name[i]) * 16777619u;
    uint16_t *hint = &fs->hint[(h >> 16) % 1024u];
    if (name && *hint) {
        uint32_t off = (*hint - 1u) * size;
        if (off + size <= dir->size && tfsk_read_data(fs, dir, e, size, off) == (int)size && e->inode && e->name_len == nlen && memcmp(e->name, name, nlen) == 0) {
            if (out) memcpy(out, e, size);
            if (offset) *offset = off;
            return 0;
        }
    }

    for (uint32_t off = 0; off < dir->size;) {
        uint32_t want = many * size;
        if (want > dir->size - off) want = dir->size - off;
        if (want < size || tfsk_read_data(fs, dir, e, want, off) != (int)want) return -2;
        for (uint32_t i = 0; i < want / size; i++) {
            if (name ? !(e[i].inode && e[i].name_len == nlen && memcmp(e[i].name, name, nlen) == 0) : e[i].inode != 0) continue;
            if (out) memcpy(out, &e[i], size);
            if (offset) *offset = off + i * size;
            if (name && off / size + i < 65535u) *hint = (uint16_t)(off / size + i + 1);
            return 0;
        }
        off += want / size * size;
    }
    return -1;
}

static int tfsk_lookup(tfsk_t *fs, uint32_t dir_ino, const char *name, uint32_t *ino)
{
    tfsk_inode_t dir;
    if (tfsk_inode_read(fs, dir_ino, &dir) < 0) return -1;
    if (!(dir.mode & (TFSK_FT_DIR << 12))) return -1;

    tfsk_dentry_t dent;
    if (dir_find(fs, &dir, name, &dent, NULL) < 0) return -1;
    if (ino) *ino = dent.inode;
    return 0;
}

static int tfsk_readdir(tfsk_t *fs, uint32_t dir_ino, uint32_t *offset, tfsk_dentry_t *dent)
{
    tfsk_inode_t dir;
    if (tfsk_inode_read(fs, dir_ino, &dir) < 0) return -1;

    uint32_t off = offset ? *offset : 0;
    while (off < dir.size) {
        int n = tfsk_read_data(fs, &dir, dent, sizeof(tfsk_dentry_t), off);
        if (n < (int)sizeof(tfsk_dentry_t)) break;

        if (dent->inode != 0) {
            if (offset) *offset = off + dent->entry_len;
            return 0;
        }
        off += dent->entry_len;
    }
    return -1;
}

/* Which inode an entry names: 4 bytes in one block, so it is written or it is not. The entry itself may lie in two blocks. */
static int entry_set(tfsk_t *fs, tfsk_inode_t *dir, uint32_t at, uint32_t ino)
{
    return tfsk_write_data(fs, dir, &ino, 4, at) == 4 ? 0 : -1;
}

static int tfsk_link(tfsk_t *fs, uint32_t dir_ino, const char *name, uint32_t ino, int filetype)
{
    tfsk_inode_t dir;
    if (tfsk_inode_read(fs, dir_ino, &dir) < 0) return -1;

    if (dir_find(fs, &dir, name, NULL, NULL) != -1) return -1;       /* there already, or not known */

    size_t len = strlen(name);
    if (!len || len > TFSK_MAX_NAME) return -1;
    uint16_t nlen = (uint16_t)len;
    uint16_t elen = sizeof(tfsk_dentry_t);

    tfsk_dentry_t dent;
    memset(&dent, 0, sizeof(dent));
    dent.inode = 0;                                      /* it names the inode when all of it is there */
    dent.entry_len = elen;
    dent.name_len = nlen;
    dent.file_type = filetype;
    memcpy(dent.name, name, nlen);

    uint32_t was = dir.size, at = dir.size;              /* the place of a deleted entry, or the end */
    if (dir_find(fs, &dir, 0, 0, &at) == -2) return -1;
    int n = tfsk_write_data(fs, &dir, &dent, sizeof(tfsk_dentry_t), at);
    if (n != (int)sizeof(tfsk_dentry_t) || entry_set(fs, &dir, at, ino) < 0) {      /* the disk is full: the folder as it was (with a table it may have got) */
        dir.size = was;
        tfsk_inode_write(fs, dir_ino, &dir);
        return -1;
    }

    dir.atime = dir.mtime = tfsk_time();
    if (tfsk_inode_write(fs, dir_ino, &dir) < 0 && at == was) return -1;      /* (at the end: the folder is not longer, so the entry is not in it) */

    if (fs->sb_pending) { sb_sync(fs); fs->sb_pending = 0; }     /* (the folder may have got a block) */
    return 0;
}

static int tfsk_unlink(tfsk_t *fs, uint32_t dir_ino, const char *name)
{
    tfsk_inode_t dir;
    if (tfsk_inode_read(fs, dir_ino, &dir) < 0) return -1;

    tfsk_dentry_t dent;
    uint32_t off;
    if (dir_find(fs, &dir, name, &dent, &off) < 0) return -1;

    uint32_t ino = dent.inode;
    tfsk_inode_t target;
    if (tfsk_inode_read(fs, ino, &target) < 0) return -1;

    int is_dir = (target.mode & (TFSK_FT_DIR << 12)) != 0;
    if (is_dir) {                                        /* only an empty one goes (its link count is not looked at: volumes of before have it too high) */
        tfsk_dentry_t de;
        for (uint32_t d_off = 0; d_off < target.size; d_off += sizeof(de)) {
            if (tfsk_read_data(fs, &target, &de, sizeof(de), d_off) != (int)sizeof(de)) return -1;
            if (de.inode && !(de.name_len == 1 && de.name[0] == '.') &&
                !(de.name_len == 2 && de.name[0] == '.' && de.name[1] == '.')) {
                return -1;
            }
        }
    }

    if (entry_set(fs, &dir, off, 0) < 0) return -1;

    dir.atime = dir.mtime = tfsk_time();
    if (is_dir && dir.link_count) dir.link_count--;
    tfsk_inode_write(fs, dir_ino, &dir);

    /* there are no second names on a tFS: the file is gone, now or when the last program that has it open closes it */
    target.link_count = 0;
    tfsk_inode_write(fs, ino, &target);
    int open = 0;
    for (int i = 0; i < TFSK_MAX_FDS; i++) if (fs->fds[i].used && fs->fds[i].ino == ino) fs->fds[i].gone = open = 1;
    if (!open) tfsk_drop(fs, ino);
    return 0;
}

int tfsk_mkdir(tfsk_t *fs, uint32_t parent_ino, const char *name)
{
    int ino = tfsk_inode_alloc(fs);
    if (ino < 0) return -1;

    tfsk_inode_t inode;
    if (tfsk_inode_read(fs, ino, &inode) < 0) return -1;
    inode.mode = (TFSK_FT_DIR << 12) | 0755;
    inode.flags = TFSK_INODE_PERM;
    inode.uid = 0;
    inode.gid = 0;
    inode.link_count = 2;
    inode.ctime = inode.mtime = inode.atime = tfsk_time();
    tfsk_inode_write(fs, ino, &inode);

    tfsk_dentry_t dot;
    memset(&dot, 0, sizeof(dot));
    dot.inode = ino;
    dot.entry_len = sizeof(tfsk_dentry_t);
    dot.name_len = 1;
    dot.file_type = TFSK_FT_DIR;
    dot.name[0] = '.';
    int whole = tfsk_write_data(fs, &inode, &dot, sizeof(tfsk_dentry_t), 0) == (int)sizeof(tfsk_dentry_t);

    tfsk_dentry_t dotdot;
    memset(&dotdot, 0, sizeof(dotdot));
    dotdot.inode = parent_ino;
    dotdot.entry_len = sizeof(tfsk_dentry_t);
    dotdot.name_len = 2;
    dotdot.file_type = TFSK_FT_DIR;
    dotdot.name[0] = '.'; dotdot.name[1] = '.';
    if (whole) whole = tfsk_write_data(fs, &inode, &dotdot, sizeof(tfsk_dentry_t), sizeof(tfsk_dentry_t)) == (int)sizeof(tfsk_dentry_t);
    if (!whole) { tfsk_inode_write(fs, ino, &inode); tfsk_drop(fs, ino); return -1; }

    inode.size = sizeof(tfsk_dentry_t) * 2;
    tfsk_inode_write(fs, ino, &inode);

    if (tfsk_link(fs, parent_ino, name, ino, TFSK_FT_DIR) < 0) { tfsk_drop(fs, ino); return -1; }

    tfsk_inode_t parent;
    if (tfsk_inode_read(fs, parent_ino, &parent) == 0) { parent.link_count++; tfsk_inode_write(fs, parent_ino, &parent); }

    return 0;
}

static int tfsk_creat(tfsk_t *fs, uint32_t dir_ino, const char *name)
{
    int ino = tfsk_inode_alloc(fs);
    if (ino < 0) return -1;

    tfsk_inode_t inode;
    if (tfsk_inode_read(fs, ino, &inode) < 0) return -1;
    inode.mode = (TFSK_FT_FILE << 12) | 0644;
    inode.flags = TFSK_INODE_PERM;
    inode.uid = 0;
    inode.gid = 0;
    inode.link_count = 1;                                /* its one name (nothing goes by this number: a file has one name, or it is deleted) */
    inode.ctime = inode.mtime = inode.atime = tfsk_time();
    tfsk_inode_write(fs, ino, &inode);
    if (tfsk_link(fs, dir_ino, name, ino, TFSK_FT_FILE) < 0) { tfsk_drop(fs, ino); return -1; }
    return ino;
}

int tfsk_walk(tfsk_t *fs, const char *path, uint32_t *ino)
{
    if (!path) return -1;
    if (!path[0]) { *ino = TFSK_ROOT_INODE; return 0; }
    uint32_t cur = TFSK_ROOT_INODE;

    while (*path == '/') path++;
    if (!*path) { *ino = cur; return 0; }

    char comp[TFSK_MAX_NAME];
    while (*path) {
        int i = 0;
        while (*path && *path != '/' && i < TFSK_MAX_NAME - 1)
            comp[i++] = *path++;
        comp[i] = 0;
        while (*path == '/') path++;

        if (comp[0] == '.' && comp[1] == 0) continue;

        if (comp[0] == '.' && comp[1] == '.' && comp[2] == 0) {
            uint32_t parent;
            if (tfsk_lookup(fs, cur, "..", &parent) == 0)
                cur = parent;
            continue;
        }

        if (tfsk_lookup(fs, cur, comp, &cur) < 0)
            return -1;
    }
    *ino = cur;
    return 0;
}

/* "a/b/c" -> parent "a/b" (or "/" for a name directly at the root) and the last component */
static void tfsk_split_path(const char *path, char *parent, char *name)
{
    int i = 0, last_sep = -1;
    while (path[i]) i++;
    for (int j = i - 1; j >= 0; j--) {
        if (path[j] == '/') { last_sep = j; break; }
    }
    if (last_sep <= 0) {
        parent[0] = '/';
        parent[1] = 0;
    } else {
        for (int j = 0; j < last_sep && j < TFSK_MAX_NAME - 1; j++) parent[j] = path[j];
        parent[last_sep < TFSK_MAX_NAME - 1 ? last_sep : TFSK_MAX_NAME - 1] = 0;
    }
    int k = 0;
    for (int j = last_sep + 1; path[j] && k < TFSK_MAX_NAME - 1; j++) name[k++] = path[j];
    name[k] = 0;
}

int tfsk_vfs_open(tfsk_t *fs, const char *path, int flags)
{
    if (!fs->mounted) return -1;

    uint32_t ino;
    if (tfsk_walk(fs, path, &ino) < 0) {
        if (!(flags & 2) && !(flags & VFS_CREAT)) return -1;

        char parent_path[TFSK_MAX_NAME];
        char name_buf[TFSK_MAX_NAME];
        tfsk_split_path(path, parent_path, name_buf);

        uint32_t p_ino;
        if (tfsk_walk(fs, parent_path, &p_ino) < 0) { serial_write("tfsk: open: parent missing: "); serial_write(parent_path); serial_write("\n"); return -1; }
        ino = tfsk_creat(fs, p_ino, name_buf);
        if ((int)ino < 0) { serial_write("tfsk: open: creat failed\n"); return -1; }
    } else if (flags & VFS_TRUNC) {
        tfsk_inode_t old;
        if (tfsk_inode_read(fs, ino, &old) == 0 && !(old.mode & (TFSK_FT_DIR << 12)) && old.size > 0 && tfsk_truncate(fs, ino, 0) < 0) return -1;
    }

    for (int i = 0; i < TFSK_MAX_FDS; i++) {
        if (!fs->fds[i].used) {
            fs->fds[i].used = 1;
            fs->fds[i].ino = ino;
            fs->fds[i].offset = 0;
            fs->fds[i].flags = flags;
            fs->fds[i].gone = 0;
            return i;
        }
    }
    return -1;
}

int tfsk_vfs_close(tfsk_t *fs, int fd)
{
    if (fd < 0 || fd >= TFSK_MAX_FDS || !fs->fds[fd].used) return -1;
    uint32_t ino = fs->fds[fd].ino;
    fs->fds[fd].used = 0;
    if (fs->fds[fd].gone && !tfsk_is_open(fs, ino)) tfsk_drop(fs, ino);
    if (fs->sb_pending) { sb_sync(fs); fs->sb_pending = 0; }
    return 0;
}

int tfsk_vfs_read(tfsk_t *fs, int fd, void *buf, uint32_t size)
{
    if (fd < 0 || fd >= TFSK_MAX_FDS || !fs->fds[fd].used) return -1;
    tfsk_inode_t inode;
    if (tfsk_inode_read(fs, fs->fds[fd].ino, &inode) < 0) return -1;
    if (inode.mode & (TFSK_FT_DIR << 12)) return -1;

    int n = tfsk_read_data(fs, &inode, buf, size, fs->fds[fd].offset);
    if (n > 0) fs->fds[fd].offset += n;
    return n;
}

int tfsk_vfs_write(tfsk_t *fs, int fd, const void *buf, uint32_t size)
{
    if (fd < 0 || fd >= TFSK_MAX_FDS || !fs->fds[fd].used) return -1;
    tfsk_inode_t inode;
    if (tfsk_inode_read(fs, fs->fds[fd].ino, &inode) < 0) return -1;
    if (inode.mode & (TFSK_FT_DIR << 12)) return -1;

    int n = tfsk_write_data(fs, &inode, buf, size, fs->fds[fd].offset);
    if (n >= 0) {                                        /* (0, the disk is full: it may have got a table for its blocks) */
        fs->fds[fd].offset += n;
        inode.mtime = inode.atime = tfsk_time();
        if (tfsk_inode_write(fs, fs->fds[fd].ino, &inode) < 0) return -1;
    }
    return n;
}

int tfsk_vfs_lseek(tfsk_t *fs, int fd, uint32_t offset, int whence)
{
    if (fd < 0 || fd >= TFSK_MAX_FDS || !fs->fds[fd].used) return -1;
    tfsk_inode_t inode;
    if (tfsk_inode_read(fs, fs->fds[fd].ino, &inode) < 0) return -1;

    if (whence == 1) offset += fs->fds[fd].offset;
    else if (whence == 2) offset += inode.size;
    if (offset > TFSK_FILE_MAX) return -1;               /* (also: before the start) */
    fs->fds[fd].offset = offset;                         /* may be behind the end: a write there leaves a hole */
    return (int)offset;
}

int tfsk_vfs_truncate(tfsk_t *fs, int fd, uint32_t size)
{
    if (fd < 0 || fd >= TFSK_MAX_FDS || !fs->fds[fd].used) return -1;
    return tfsk_truncate(fs, fs->fds[fd].ino, size);
}

static uint32_t tfsk_posix_mode(const tfsk_inode_t *in)
{
    uint32_t type = (in->mode >> 12) & 0xF;
    uint32_t perm = (in->flags & TFSK_INODE_PERM) ? (in->mode & 07777u) : (type == TFSK_FT_DIR ? 0755u : 0644u);
    uint32_t t = type & TFSK_FT_DIR ? 0040000u : type == TFSK_FT_SYMLINK ? 0120000u : 0100000u;
    return t | perm;
}

int tfsk_vfs_readdir(tfsk_t *fs, const char *path, vfs_entry_t *entries, int max)
{
    if (!fs->mounted) return -1;

    uint32_t ino;
    if (tfsk_walk(fs, path, &ino) < 0) return -1;

    tfsk_inode_t dir;
    if (tfsk_inode_read(fs, ino, &dir) < 0) return -1;

    uint32_t off = 0;
    int count = 0;
    tfsk_dentry_t dent;

    while (count < max && tfsk_readdir(fs, ino, &off, &dent) == 0) {
        uint32_t child_ino = dent.inode;
        tfsk_inode_t child;
        if (tfsk_inode_read(fs, child_ino, &child) < 0) continue;

        int k = 0;
        while (dent.name[k] && k < VFS_NAME_LEN - 1) {
            entries[count].name[k] = dent.name[k];
            k++;
        }
        entries[count].name[k] = 0;
        entries[count].size = child.size;
        entries[count].is_dir = (child.mode & (TFSK_FT_DIR << 12)) ? 1 : 0;
        entries[count].inode = child_ino;
        entries[count].mode = tfsk_posix_mode(&child);
        entries[count].uid = child.uid;
        entries[count].gid = child.gid;
        entries[count].mtime = child.mtime > 1000000000u ? child.mtime : 0;
        count++;
    }
    return count;
}

int tfsk_vfs_mkdir(tfsk_t *fs, const char *path, uint32_t mode)
{
    (void)mode;
    if (!fs->mounted) return -1;

    char parent_path[TFSK_MAX_NAME];
    char name_buf[TFSK_MAX_NAME];
    tfsk_split_path(path, parent_path, name_buf);

    uint32_t p_ino;
    if (tfsk_walk(fs, parent_path, &p_ino) < 0) return -1;
    return tfsk_mkdir(fs, p_ino, name_buf);
}

int tfsk_vfs_unlink(tfsk_t *fs, const char *path)
{
    if (!fs->mounted) return -1;

    char parent_path[TFSK_MAX_NAME];
    char name_buf[TFSK_MAX_NAME];
    tfsk_split_path(path, parent_path, name_buf);

    uint32_t p_ino;
    if (tfsk_walk(fs, parent_path, &p_ino) < 0) return -1;
    return tfsk_unlink(fs, p_ino, name_buf);
}

int tfsk_vfs_stat(tfsk_t *fs, const char *path, vfs_entry_t *entry)
{
    if (!fs->mounted) return -1;

    uint32_t ino;
    if (tfsk_walk(fs, path, &ino) < 0) return -1;

    tfsk_inode_t inode;
    if (tfsk_inode_read(fs, ino, &inode) < 0) return -1;

    int i = 0;
    const char *p = path;
    while (*p) p++;
    while (p > path && *(p-1) != '/') p--;
    while (*p && i < VFS_NAME_LEN - 1) { entry->name[i++] = *p++; }
    entry->name[i] = 0;

    entry->size = inode.size;
    entry->is_dir = (inode.mode & (TFSK_FT_DIR << 12)) ? 1 : 0;
    entry->inode = ino;
    entry->mode = tfsk_posix_mode(&inode);
    entry->uid = inode.uid;
    entry->gid = inode.gid;
    entry->mtime = inode.mtime > 1000000000u ? inode.mtime : 0;      /* (before 0.9.188 it was not a time) */
    return 0;
}

/* rename(2): the entry moves to its new folder and name; a file already there is replaced, a
 * folder is not; a folder can't go inside itself, and its ".." follows it */
static int tfsk_vfs_rename(tfsk_t *fs, const char *old_path, const char *new_path)
{
    if (!fs->mounted) return -1;
    char op[TFSK_MAX_NAME], on[TFSK_MAX_NAME], np[TFSK_MAX_NAME], nn[TFSK_MAX_NAME];
    tfsk_split_path(old_path, op, on);
    tfsk_split_path(new_path, np, nn);
    uint32_t op_ino, np_ino;
    if (!on[0] || !nn[0] || tfsk_walk(fs, op, &op_ino) < 0 || tfsk_walk(fs, np, &np_ino) < 0) return -1;

    tfsk_inode_t odir;
    tfsk_dentry_t dent;
    uint32_t off;
    if (tfsk_inode_read(fs, op_ino, &odir) < 0 || dir_find(fs, &odir, on, &dent, &off) < 0) return -1;
    uint32_t ino = dent.inode;
    int is_dir = dent.file_type == TFSK_FT_DIR;

    uint32_t existing;
    if (tfsk_lookup(fs, np_ino, nn, &existing) == 0) {
        if (existing == ino) return 0;
        tfsk_inode_t ex;
        if (tfsk_inode_read(fs, existing, &ex) < 0) return -1;
        if (is_dir || (ex.mode & (TFSK_FT_DIR << 12))) return -1;
        if (tfsk_unlink(fs, np_ino, nn) < 0) return -1;
    }
    if (is_dir) {
        for (uint32_t up = np_ino, guard = 0; guard < 256; guard++) {
            if (up == ino) return -1;
            uint32_t pp;
            if (up == TFSK_ROOT_INODE || tfsk_lookup(fs, up, "..", &pp) < 0 || pp == up) break;
            up = pp;
        }
    }

    if (tfsk_link(fs, np_ino, nn, ino, dent.file_type) < 0) return -1;
    /* the old entry goes; the inode stays */
    if (tfsk_inode_read(fs, op_ino, &odir) < 0 || entry_set(fs, &odir, off, 0) < 0) {       /* it has both names now: the new one goes again */
        tfsk_inode_t nd;
        tfsk_dentry_t x;
        uint32_t noff;
        for (int k = 0; k < 3; k++)
            if (tfsk_inode_read(fs, np_ino, &nd) == 0 && dir_find(fs, &nd, nn, &x, &noff) == 0 && entry_set(fs, &nd, noff, 0) == 0) break;
        return -1;
    }
    odir.atime = odir.mtime = tfsk_time();
    tfsk_inode_write(fs, op_ino, &odir);
    tfsk_inode_t target;
    if (tfsk_inode_read(fs, ino, &target) < 0) return -1;

    if (is_dir && op_ino != np_ino) {
        tfsk_dentry_t dd;
        uint32_t dd_off;
        if (dir_find(fs, &target, "..", &dd, &dd_off) == 0) {
            dd.inode = np_ino;
            tfsk_write_data(fs, &target, &dd, sizeof(tfsk_dentry_t), dd_off);
            tfsk_inode_write(fs, ino, &target);
        }
        tfsk_inode_t d;
        if (tfsk_inode_read(fs, op_ino, &d) == 0 && d.link_count) { d.link_count--; tfsk_inode_write(fs, op_ino, &d); }
        if (tfsk_inode_read(fs, np_ino, &d) == 0) { d.link_count++; tfsk_inode_write(fs, np_ino, &d); }
    }
    return 0;
}

/* A symbolic link is a file whose data is the target. This file system does not follow it: vfs.c does, as the target may be on another one. */
int tfsk_vfs_symlink(tfsk_t *fs, const char *target, const char *path)
{
    if (!fs->mounted) return -1;
    char parent_path[TFSK_MAX_NAME], name[TFSK_MAX_NAME];
    uint32_t p_ino, len = (uint32_t)strlen(target);
    tfsk_split_path(path, parent_path, name);
    tfsk_inode_t dir, in;
    if (!len || len >= TFSK_BLOCK_SIZE || tfsk_walk(fs, parent_path, &p_ino) < 0 || tfsk_inode_read(fs, p_ino, &dir) < 0 || !(dir.mode & (TFSK_FT_DIR << 12))) return -1;
    if (dir_find(fs, &dir, name, 0, 0) != -1) return -1;
    int ino = tfsk_inode_alloc(fs);
    if (ino < 0 || tfsk_inode_read(fs, (uint32_t)ino, &in) < 0) return -1;
    in.mode = (TFSK_FT_SYMLINK << 12) | 0777;
    in.flags = TFSK_INODE_PERM;
    in.uid = (uint16_t)auth_uid();
    in.gid = (uint16_t)auth_gid();
    in.link_count = 1;
    in.ctime = in.mtime = in.atime = tfsk_time();
    int ok = tfsk_write_data(fs, &in, target, len, 0) == (int)len;
    if (tfsk_inode_write(fs, (uint32_t)ino, &in) < 0) return -1;
    if (!ok || tfsk_link(fs, p_ino, name, (uint32_t)ino, TFSK_FT_SYMLINK) < 0) { tfsk_drop(fs, (uint32_t)ino); return -1; }
    return 0;
}

static int is_link(const tfsk_inode_t *in) { return (in->mode >> 12) == TFSK_FT_SYMLINK; }

int tfsk_vfs_readlink(tfsk_t *fs, const char *path, char *buf, uint32_t size)
{
    uint32_t ino;
    tfsk_inode_t in;
    if (!fs->mounted || tfsk_walk(fs, path, &ino) < 0 || tfsk_inode_read(fs, ino, &in) < 0 || !is_link(&in)) return -1;
    return tfsk_read_data(fs, &in, buf, size, 0);
}

int tfsk_vfs_link(tfsk_t *fs, const char *path, int follow_last, char *target, int cap, int *rest)
{
    if (!fs->mounted) return 0;
    uint32_t cur = TFSK_ROOT_INODE, at = 0;
    char comp[TFSK_MAX_NAME + 1];
    while (path[at] == '/') at++;
    while (path[at]) {
        uint32_t n = 0;
        while (path[at] && path[at] != '/' && n < TFSK_MAX_NAME) comp[n++] = path[at++];
        comp[n] = 0;
        uint32_t end = at;
        while (path[at] == '/') at++;
        if (!strcmp(comp, ".")) continue;
        tfsk_inode_t in;
        if (tfsk_lookup(fs, cur, comp, &cur) < 0 || tfsk_inode_read(fs, cur, &in) < 0) return 0;
        if (is_link(&in)) {
            if (!path[at] && !follow_last) return 0;
            int len = tfsk_read_data(fs, &in, target, (uint32_t)cap, 0);
            if (len <= 0 || len >= cap) return 0;
            target[len] = 0;
            *rest = (int)strlen(path + end);
            return 1;
        }
        if (!path[at]) return 0;
    }
    return 0;
}

static int tfsk_symlink_stub(void *ctx, const char *target, const char *path) { return tfsk_vfs_symlink((tfsk_t *)ctx, target, path); }
static int tfsk_readlink_stub(void *ctx, const char *path, char *buf, uint32_t size) { return tfsk_vfs_readlink((tfsk_t *)ctx, path, buf, size); }
static int tfsk_vfs_link_stub(void *ctx, const char *path, int follow_last, char *target, int cap, int *rest) { return tfsk_vfs_link((tfsk_t *)ctx, path, follow_last, target, cap, rest); }

static int tfsk_mtime_stub(void *ctx, const char *path, uint32_t t)
{
    tfsk_t *fs = ctx;
    uint32_t ino;
    tfsk_inode_t in;
    if (!fs->mounted || tfsk_walk(fs, path, &ino) < 0 || tfsk_inode_read(fs, ino, &in) < 0) return -1;
    in.mtime = t;
    return tfsk_inode_write(fs, ino, &in);
}

static int tfsk_rename_stub(void *ctx, const char *old_path, const char *new_path)
{
    return tfsk_vfs_rename((tfsk_t *)ctx, old_path, new_path);
}

static int tfsk_vfs_setattr(tfsk_t *fs, const char *path, uint32_t mode, uint32_t uid, uint32_t gid)
{
    if (!fs->mounted) return -1;
    uint32_t ino;
    if (tfsk_walk(fs, path, &ino) < 0) return -1;
    tfsk_inode_t inode;
    if (tfsk_inode_read(fs, ino, &inode) < 0) return -1;
    if (mode != VFS_KEEP) {
        inode.mode = (uint16_t)((inode.mode & 0xF000) | (mode & 07777u));
        inode.flags |= TFSK_INODE_PERM;
    }
    if (uid != VFS_KEEP) inode.uid = (uint16_t)uid;
    if (gid != VFS_KEEP) inode.gid = (uint16_t)gid;
    return tfsk_inode_write(fs, ino, &inode);
}

/* is there a tFS on this device? reads the superblock and changes nothing */
int tfsk_file_blocks(tfsk_t *fs, const char *path, uint32_t *blocks, uint32_t n)
{
    uint32_t ino;
    tfsk_inode_t in;
    if (!fs->mounted || tfsk_walk(fs, path, &ino) != 0 || tfsk_inode_read(fs, ino, &in) != 0) return -1;
    if (((uint64_t)in.size + TFSK_BLOCK_SIZE - 1) / TFSK_BLOCK_SIZE != n) return -1;
    if (in.size <= TFSK_INLINE_MAX) return -1;               /* (kept in the inode itself) */
    for (uint32_t i = 0; i < n; i++) if (resolve_block_ptr(fs, &in, i, &blocks[i], 0) != 0 || !blocks[i]) return -1;
    return 0;
}

/* the first place with n free blocks in a row; 0 = none */
static uint32_t find_run(tfsk_t *fs, uint32_t n, uint8_t *map)
{
    uint32_t total = (uint32_t)fs->sb.total_blocks, per = TFSK_BLOCK_SIZE * 8, from = 0, len = 0;
    for (uint32_t blk = 0; blk < total; blk++) {
        if (blk % per == 0 && tfsk_block_read(fs, fs->sb.block_bmp_blk + blk / per, map) < 0) return 0;
        uint32_t o = blk % per;
        if (o % 8 == 0 && map[o / 8] == 0xFF) { len = 0; blk += 7; continue; }
        if (map[o / 8] & (1 << (o % 8))) { len = 0; continue; }
        if (!len++) from = blk;
        if (len == n) return from;
    }
    return 0;
}

int tfsk_make_run(tfsk_t *fs, const char *path, uint32_t n, uint32_t *first)
{
    const uint32_t per = TFSK_BLOCK_SIZE / 4, bits = TFSK_BLOCK_SIZE * 8;
    uint32_t ino, at, nt = 0, tables[66];
    tfsk_inode_t in;
    if (!fs->mounted || fs->sb.version < TFSK_VERSION || n <= TFSK_DIRECT_BLOCKS + per || n > 64 * per) return -1;
    int fd = tfsk_walk(fs, path, &ino) == 0 ? -1 : tfsk_vfs_open(fs, path, VFS_WRONLY | VFS_CREAT);
    if (fd < 0) return -1;
    tfsk_vfs_close(fs, fd);
    /* (a disk that fails to read may have said that there is no such name: only what is a file, and empty, is touched) */
    if (tfsk_walk(fs, path, &ino) != 0 || tfsk_inode_read(fs, ino, &in) != 0 || in.size || in.indirect || in.double_indirect || (in.mode & (TFSK_FT_DIR << 12))) return -1;
    uint32_t *t = kcalloc(1, TFSK_BLOCK_SIZE), need = 2 + (n - TFSK_DIRECT_BLOCKS - per + per - 1) / per;
    int ok = t && (at = find_run(fs, n, (uint8_t *)t)) != 0;
    if (ok) {                                            /* its tables lie behind it */
        fs->alloc_hint = at + n;
        for (; nt < need && ok; nt++) {
            int b = tfsk_block_alloc(fs);
            if (b < 0) { ok = 0; break; }
            tables[nt] = (uint32_t)b;
            if (tables[nt] >= at && tables[nt] < at + n) ok = 0;
        }
    }
    uint32_t taken = 0;
    while (ok && taken < n) {                            /* the run itself, one block of the bitmap at a time */
        uint32_t bi = (at + taken) / bits;
        if (tfsk_block_read(fs, fs->sb.block_bmp_blk + bi, t) < 0) { ok = 0; break; }
        uint32_t k = taken;
        for (; k < n && (at + k) / bits == bi; k++) ((uint8_t *)t)[(at + k) % bits / 8] |= (uint8_t)(1 << ((at + k) % 8));
        if (tfsk_block_write(fs, fs->sb.block_bmp_blk + bi, t) < 0) { ok = 0; break; }
        taken = k;
    }
    fs->bmp_valid = 0;
    fs->sb.free_blocks -= taken;
    if (ok) {
        memset(&in.u, 0, sizeof(in.u));
        for (uint32_t i = 0; i < TFSK_DIRECT_BLOCKS; i++) in.u.ptr.direct[i] = at + i;
        uint32_t next = TFSK_DIRECT_BLOCKS;
        for (uint32_t k = 0; k < nt && ok; k++) {        /* 0: the first table, 1: the table of tables, 2..: the tables in it */
            if (k == 1) { memset(t, 0, TFSK_BLOCK_SIZE); memcpy(t, tables + 2, (nt - 2) * 4); }
            else for (uint32_t i = 0; i < per; i++, next++) t[i] = next < n ? at + next : 0;
            ok = tfsk_block_write(fs, tables[k], t) >= 0;
        }
        in.indirect = tables[0];
        in.double_indirect = tables[1];
        in.size = n * TFSK_BLOCK_SIZE;
        in.blocks = n;
        if (ok) ok = tfsk_inode_write(fs, ino, &in) >= 0;
    }
    if (!ok) {
        release_t *r = kcalloc(1, sizeof(*r));
        if (r) {
            for (uint32_t i = 0; i < nt; i++) release(fs, r, tables[i]);
            for (uint32_t i = 0; i < taken; i++) release(fs, r, at + i);
            release_flush(fs, r);
            fs->sb.free_blocks += r->n;
            free(r);
        }
        fs->bmp_valid = 0;
        tfsk_vfs_unlink(fs, path);
    }
    sb_sync(fs);
    if (t) free(t);
    if (ok) *first = at;
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------------ check
 * Goes through every folder from the root and makes the two bitmaps what is really in use. Volumes of version 1 need it once: a deleted file's blocks
 * were never given back on them, and before 0.9.182 two programs writing at once could be given the same block. Nothing is written before all of it
 * has been read and is in order; a volume with something in it that this does not understand stays as it is (version 1: deleting frees nothing). */
typedef struct {
    tfsk_t *fs;
    uint8_t *map, *seen;                                 /* blocks and inodes in use */
    uint32_t *queue, qn, first;
    struct { uint32_t ino, table, index, blk; } *twice;  /* a block that already belongs to another file: where it is named (table 0: in the inode) */
    uint32_t ntwice, used;
    const char *odd;
} check_t;
#define TWICE_MAX 1024

static int chk_block(check_t *c, uint32_t blk, uint32_t ino, uint32_t table, uint32_t index, int is_table)
{
    if (!blk) return 0;
    if (blk < c->first || blk >= c->fs->sb.total_blocks) { c->odd = "a block number outside the disk"; return -1; }
    if (c->map[blk / 8] & (1 << (blk % 8))) {
        if (is_table) { c->odd = "a table used twice"; return -1; }
        if (c->ntwice >= TWICE_MAX) { c->odd = "too many blocks used twice"; return -1; }
        c->twice[c->ntwice].ino = ino; c->twice[c->ntwice].table = table; c->twice[c->ntwice].index = index; c->twice[c->ntwice++].blk = blk;
        return 0;
    }
    c->map[blk / 8] |= (uint8_t)(1 << (blk % 8));
    c->used++;
    return 0;
}

static int chk_table(check_t *c, uint32_t ino, uint32_t blk)
{
    uint32_t *t = malloc(TFSK_BLOCK_SIZE);
    int r = t && tfsk_block_read(c->fs, blk, t) == 0 ? 0 : -1;
    if (r) c->odd = "a table could not be read";
    for (uint32_t i = 0; !r && i < TFSK_BLOCK_SIZE / 4; i++) r = chk_block(c, t[i], ino, blk, i, 0);
    if (t) free(t);
    return r;
}

static int chk_inode(check_t *c, uint32_t ino, const tfsk_inode_t *in)
{
    if (in->size > TFSK_INLINE_MAX) for (uint32_t i = 0; i < TFSK_DIRECT_BLOCKS; i++) if (chk_block(c, in->u.ptr.direct[i], ino, 0, i, 0) < 0) return -1;
    if (in->indirect && (chk_block(c, in->indirect, ino, 0, 0, 1) < 0 || chk_table(c, ino, in->indirect) < 0)) return -1;
    if (in->double_indirect) {
        uint32_t *t = malloc(TFSK_BLOCK_SIZE);
        int r = chk_block(c, in->double_indirect, ino, 0, 0, 1);
        if (!r && (!t || tfsk_block_read(c->fs, in->double_indirect, t) != 0)) { c->odd = "a table could not be read"; r = -1; }
        for (uint32_t i = 0; !r && i < TFSK_BLOCK_SIZE / 4; i++) if (t[i]) { r = chk_block(c, t[i], ino, 0, 0, 1); if (!r) r = chk_table(c, ino, t[i]); }
        if (t) free(t);
        return r;
    }
    return 0;
}

static int chk_folder(check_t *c, uint32_t ino)
{
    tfsk_inode_t dir, in;
    tfsk_dentry_t de;
    if (tfsk_inode_read(c->fs, ino, &dir) < 0) { c->odd = "a folder could not be read"; return -1; }
    for (uint32_t off = 0; off + sizeof(de) <= dir.size; off += sizeof(de)) {
        if (tfsk_read_data(c->fs, &dir, &de, sizeof(de), off) != (int)sizeof(de)) { c->odd = "a folder could not be read"; return -1; }
        if (!de.inode || (de.name_len == 1 && de.name[0] == '.') || (de.name_len == 2 && de.name[0] == '.' && de.name[1] == '.')) continue;
        if (de.inode > TFSK_USABLE_INODES || tfsk_inode_read(c->fs, de.inode, &in) < 0) { c->odd = "a name of no file"; return -1; }
        if (c->seen[de.inode / 8] & (1 << (de.inode % 8))) { c->odd = "a file with two names"; return -1; }
        c->seen[de.inode / 8] |= (uint8_t)(1 << (de.inode % 8));
        if (chk_inode(c, de.inode, &in) < 0) return -1;
        if (in.mode & (TFSK_FT_DIR << 12)) c->queue[c->qn++] = de.inode;
    }
    return 0;
}

/* the second file gets a copy of the block of its own */
static int chk_part(check_t *c, uint32_t *next)
{
    tfsk_t *fs = c->fs;
    uint32_t *b = malloc(TFSK_BLOCK_SIZE);
    int r = b ? 0 : -1;
    for (uint32_t k = 0; !r && k < c->ntwice; k++) {
        while (*next < fs->sb.total_blocks && (c->map[*next / 8] & (1 << (*next % 8)))) (*next)++;
        if (*next >= fs->sb.total_blocks) { r = -1; break; }
        uint32_t to = *next;
        c->map[to / 8] |= (uint8_t)(1 << (to % 8));
        c->used++;
        if (tfsk_block_read(fs, c->twice[k].blk, b) != 0 || tfsk_block_write(fs, to, b) != 0) { r = -1; break; }
        if (c->twice[k].table) {
            if (tfsk_block_read(fs, c->twice[k].table, b) != 0) { r = -1; break; }
            b[c->twice[k].index] = to;
            r = tfsk_block_write(fs, c->twice[k].table, b);
        } else {
            tfsk_inode_t in;
            if (tfsk_inode_read(fs, c->twice[k].ino, &in) < 0) { r = -1; break; }
            in.u.ptr.direct[c->twice[k].index] = to;
            r = tfsk_inode_write(fs, c->twice[k].ino, &in);
        }
    }
    if (b) free(b);
    return r;
}

int tfsk_check(tfsk_t *fs)
{
    uint64_t total = fs->sb.total_blocks;
    if (!total || total > 0x20000000u) return -1;        /* (2 TB: the map of more would be too large to hold) */
    uint32_t nmap = (uint32_t)((total + TFSK_BLOCK_SIZE * 8 - 1) / (TFSK_BLOCK_SIZE * 8));
    check_t c;
    memset(&c, 0, sizeof(c));
    c.fs = fs;
    c.first = fs->sb.inode_table_blk + TFSK_MAX_INODES / TFSK_INODES_PER_BLK;
    c.map = kcalloc(nmap, TFSK_BLOCK_SIZE);
    c.seen = kcalloc(1, TFSK_USABLE_INODES / 8 + 1);
    c.queue = malloc((TFSK_USABLE_INODES + 1) * 4);
    c.twice = malloc(TWICE_MAX * sizeof(*c.twice));
    uint8_t *old = malloc(TFSK_BLOCK_SIZE);
    int r = c.map && c.seen && c.queue && c.twice && old ? 0 : -1;
    if (r) c.odd = "no memory";
    klog_write("tfs: checking the disk once, for space of deleted files\n");
    uint32_t files = 0;
    if (!r) {
        for (uint32_t i = 0; i < c.first; i++) c.map[i / 8] |= (uint8_t)(1 << (i % 8));
        tfsk_inode_t root;
        c.seen[TFSK_ROOT_INODE / 8] |= 1 << (TFSK_ROOT_INODE % 8);
        r = tfsk_inode_read(fs, TFSK_ROOT_INODE, &root) < 0 ? -1 : chk_inode(&c, TFSK_ROOT_INODE, &root);
        c.queue[c.qn++] = TFSK_ROOT_INODE;
        for (uint32_t q = 0; !r && q < c.qn; q++) r = chk_folder(&c, c.queue[q]);
    }
    if (!r && c.ntwice) { uint32_t next = c.first; r = chk_part(&c, &next); if (r) c.odd = "a block used twice could not be copied"; }
    if (!r) {                                            /* all of it is in order: the maps */
        memset(old, 0, TFSK_BLOCK_SIZE);
        for (uint32_t ino = 1; ino <= TFSK_USABLE_INODES; ino++)
            if (ino <= 3 || (c.seen[ino / 8] & (1 << (ino % 8)))) { old[(ino - 1) / 8] |= (uint8_t)(1 << ((ino - 1) % 8)); files++; }
        r = tfsk_block_write(fs, fs->sb.inode_bmp_blk, old);
        for (uint32_t i = 0; !r && i < nmap; i++) {
            if (tfsk_block_read(fs, fs->sb.block_bmp_blk + i, old) != 0) { r = -1; break; }
            if (memcmp(old, c.map + (size_t)i * TFSK_BLOCK_SIZE, TFSK_BLOCK_SIZE)) r = tfsk_block_write(fs, fs->sb.block_bmp_blk + i, c.map + (size_t)i * TFSK_BLOCK_SIZE);
        }
        if (r) c.odd = "the maps could not be written";
    }
    fs->bmp_valid = 0;
    fs->alloc_hint = 0;
    if (!r) {
        uint64_t was = fs->sb.free_blocks;
        fs->sb.free_blocks = total - c.first - c.used;
        fs->sb.total_inodes = TFSK_USABLE_INODES;
        fs->sb.free_inodes = TFSK_USABLE_INODES - files;
        fs->sb.version = TFSK_VERSION;
        fs->sb.last_check = tfsk_time();
        sb_sync(fs);
        char line[96] = "tfs: checked, ", n[12];
        sprintf_u32(n, fs->sb.free_blocks > was ? (uint32_t)((fs->sb.free_blocks - was) / 256) : 0);
        strcat(line, n); strcat(line, " MB of deleted files are free again\n");
        klog_write(line);
    } else {
        klog_write("tfs: the check found "); klog_write(c.odd ? c.odd : "an error"); klog_write(": the disk is left as it is\n");
    }
    if (c.map) free(c.map);
    if (c.seen) free(c.seen);
    if (c.queue) free(c.queue);
    if (c.twice) free(c.twice);
    if (old) free(old);
    return r;
}

int tfsk_probe(ata_device_t *dev)
{
    static tfsk_superblock_t sb;
    if (!dev || ata_read_sectors(dev, (uint64_t)TFSK_SB_BLK * 8, 8, &sb) < 0) return -1;
    if (sb.magic != TFSK_MAGIC) return -1;
    return tfsk_checksum(&sb, TFSK_SB_CKSUM_SIZE) == sb.checksum ? 0 : -1;
}

int tfsk_probe_and_mount(tfsk_t *fs)
{
    for (int i = 0; i < ata_device_count; i++) {
        if (tfsk_mount(fs, &ata_devices[i]) == 0) {
            serial_write("tfsk: mounted from device ");
            serial_write(ata_devices[i].model);
            serial_write("\n");
            return 0;
        }
    }
    return -1;
}

static int tfsk_open_stub(void *ctx, const char *path, int flags)
{
    return tfsk_vfs_open((tfsk_t *)ctx, path, flags);
}

static int tfsk_close_stub(void *ctx, int fd)
{
    return tfsk_vfs_close((tfsk_t *)ctx, fd);
}

static int tfsk_read_stub(void *ctx, int fd, void *buf, uint32_t size)
{
    return tfsk_vfs_read((tfsk_t *)ctx, fd, buf, size);
}

static int tfsk_write_stub(void *ctx, int fd, const void *buf, uint32_t size)
{
    return tfsk_vfs_write((tfsk_t *)ctx, fd, buf, size);
}

static int tfsk_lseek_stub(void *ctx, int fd, uint32_t offset, int whence)
{
    return tfsk_vfs_lseek((tfsk_t *)ctx, fd, offset, whence);
}

static int tfsk_truncate_stub(void *ctx, int fd, uint32_t size)
{
    return tfsk_vfs_truncate((tfsk_t *)ctx, fd, size);
}

static int tfsk_readdir_stub(void *ctx, const char *path, vfs_entry_t *entries, int max)
{
    return tfsk_vfs_readdir((tfsk_t *)ctx, path, entries, max);
}

static int tfsk_mkdir_stub(void *ctx, const char *path, uint32_t mode)
{
    return tfsk_vfs_mkdir((tfsk_t *)ctx, path, mode);
}

static int tfsk_unlink_stub(void *ctx, const char *path)
{
    return tfsk_vfs_unlink((tfsk_t *)ctx, path);
}

static int tfsk_stat_stub(void *ctx, const char *path, vfs_entry_t *entry)
{
    return tfsk_vfs_stat((tfsk_t *)ctx, path, entry);
}

static int tfsk_setattr_stub(void *ctx, const char *path, uint32_t mode, uint32_t uid, uint32_t gid)
{
    return tfsk_vfs_setattr((tfsk_t *)ctx, path, mode, uid, gid);
}

void tfsk_mount_vfs(tfsk_t *fs, const char *mount_point)
{
    static vfs_ops_t tfsk_vfs_ops;
    tfsk_vfs_ops.open    = tfsk_open_stub;
    tfsk_vfs_ops.close   = tfsk_close_stub;
    tfsk_vfs_ops.read    = tfsk_read_stub;
    tfsk_vfs_ops.write   = tfsk_write_stub;
    tfsk_vfs_ops.lseek   = tfsk_lseek_stub;
    tfsk_vfs_ops.truncate = tfsk_truncate_stub;
    tfsk_vfs_ops.readdir = tfsk_readdir_stub;
    tfsk_vfs_ops.mkdir   = tfsk_mkdir_stub;
    tfsk_vfs_ops.unlink  = tfsk_unlink_stub;
    tfsk_vfs_ops.stat    = tfsk_stat_stub;
    tfsk_vfs_ops.rename  = tfsk_rename_stub;
    tfsk_vfs_ops.symlink = tfsk_symlink_stub;
    tfsk_vfs_ops.readlink = tfsk_readlink_stub;
    tfsk_vfs_ops.link    = tfsk_vfs_link_stub;
    tfsk_vfs_ops.set_mtime = tfsk_mtime_stub;
    tfsk_vfs_ops.setattr = tfsk_setattr_stub;
    vfs_mount(mount_point, &tfsk_vfs_ops, fs);
}
