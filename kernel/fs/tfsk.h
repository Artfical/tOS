#ifndef TFSK_H
#define TFSK_H

#include <stdint.h>
#include <stddef.h>
#include "vfs.h"
#include "ata.h"

#define TFSK_BLOCK_SIZE     4096
#define TFSK_INODE_SIZE     256
#define TFSK_INODES_PER_BLK (TFSK_BLOCK_SIZE / TFSK_INODE_SIZE)
#define TFSK_DIRECT_BLOCKS  12
#define TFSK_INLINE_MAX     60
#define TFSK_MAX_INODES     65536      /* the inode table's room */
#define TFSK_USABLE_INODES  32768      /* what the one block of the inode bitmap can count */
#define TFSK_VERSION        2          /* 2: every block in use is known to belong to one file (tfsk_check), so a deleted file's can be given back */
#define TFSK_ROOT_INODE     2
#define TFSK_MAX_NAME       255
#define TFSK_MAX_FDS        512
#define TFSK_FILE_MAX       0x7FFFFFFFu
#define TFSK_CACHE_BLOCKS   1024       /* 4 MB */
#define TFSK_CACHE_WAYS     4          /* places a block may be in: with one, two blocks that are asked for in turn put each other out every time */
#define TFSK_RUN_BLOCKS     32         /* read at once, at most */
#define TFSK_AHEAD_BLOCKS   16         /* read together with a block that is asked for alone */
#define TFSK_MAX_VOLUME     64
#define TFSK_UUID_LEN       16
#define TFSK_SB_BLK         1
#define TFSK_INODE_BMP_BLK  2
#define TFSK_BLOCK_BMP_BLK  3
#define TFSK_SB_CKSUM_SIZE  144
#define TFSK_MAGIC          0x54465301

#define TFSK_FT_UNKNOWN  0
#define TFSK_FT_FILE     1
#define TFSK_FT_DIR      2
#define TFSK_FT_SYMLINK  4      /* (not 3, which was never written: folders are told by the bit of TFSK_FT_DIR). Its data is the target */

/* inode.flags: the low 12 bits of inode.mode are real permission bits (older volumes hold placeholder bits) */
#define TFSK_INODE_PERM 0x8000

#define TFSK_STATE_CLEAN 0
#define TFSK_STATE_DIRTY 1
#define TFSK_STATE_ERROR 2

typedef struct __attribute__((packed)) tfsk_superblock {
    uint32_t magic;
    uint32_t version;
    uint64_t total_blocks;
    uint64_t free_blocks;
    uint32_t total_inodes;
    uint32_t free_inodes;
    uint32_t inode_bmp_blk;
    uint32_t block_bmp_blk;
    uint32_t inode_table_blk;
    uint32_t root_inode;
    uint32_t state;
    uint32_t mount_count;
    uint32_t mount_time;
    uint32_t last_check;
    uint8_t  uuid[TFSK_UUID_LEN];
    char     volume[TFSK_MAX_VOLUME];
    uint32_t checksum;
    uint8_t  padding[3948];
} tfsk_superblock_t;

typedef struct __attribute__((packed)) tfsk_inode {
    uint16_t mode;
    uint16_t uid;
    uint16_t gid;
    uint16_t link_count;
    uint32_t size;
    uint32_t atime;
    uint32_t mtime;
    uint32_t ctime;
    uint16_t flags;
    uint16_t pad;
    uint32_t blocks;
    union {
        struct { uint32_t direct[TFSK_DIRECT_BLOCKS]; } ptr;
        uint8_t inline_data[TFSK_INLINE_MAX];
    } u;
    uint32_t indirect;
    uint32_t double_indirect;
    uint32_t cksum;
    uint8_t  padding[152];
} tfsk_inode_t;

typedef struct __attribute__((packed)) tfsk_dentry {
    uint32_t inode;
    uint16_t entry_len;
    uint16_t name_len;
    uint8_t  file_type;
    char     name[TFSK_MAX_NAME];
} tfsk_dentry_t;

typedef struct {
    int used;
    uint32_t ino;
    uint32_t offset;
    int flags;
    int gone;                   /* deleted meanwhile: the last one to close it frees it */
} tfsk_file_t;

typedef struct {
    tfsk_superblock_t sb;
    ata_device_t *dev;
    int dirty;
    int mounted;
    tfsk_file_t fds[TFSK_MAX_FDS];
    /* the block allocator: where the next search starts, and the bitmap block it last read */
    uint32_t alloc_hint;
    int bmp_valid;
    uint32_t bmp_idx;
    uint8_t bmp_cache[TFSK_BLOCK_SIZE];
    int alloc_nozero;           /* the caller overwrites the whole block: no need to clear it */
    int sb_pending;             /* allocations since the superblock was last written */
    /* Blocks read before (all writes go to the disk and here): a folder's entries, the inode table and the tables of big files are asked for over and
     * over. 0 = no memory for it: everything is read from the disk then. */
    uint8_t *cache;             /* TFSK_CACHE_BLOCKS blocks, then run, then dir_buf */
    uint32_t cache_tag[TFSK_CACHE_BLOCKS];      /* which block is there (block 0 is never asked for: nothing) */
    uint32_t cache_used[TFSK_CACHE_BLOCKS], cache_clock;     /* when it was asked for last */
    uint8_t *run;               /* TFSK_RUN_BLOCKS blocks on their way */
    int run_busy;
    uint32_t cache_gen;         /* counts what changes in the cache */
    uint8_t *dir_buf;           /* TFSK_DIR_CHUNK entries of a folder */
    uint16_t hint[1024];        /* where in its folder a name was found last, + 1 (only a hint: the entry there is looked at) */
} tfsk_t;

int  tfsk_mount(tfsk_t *fs, ata_device_t *dev);
int  tfsk_umount(tfsk_t *fs);
int  tfsk_format(ata_device_t *dev, uint64_t blocks, const char *volume);
int  tfsk_probe_and_mount(tfsk_t *fs);
int  tfsk_check(tfsk_t *fs);                    /* makes the bitmaps what the files say; 0 = the volume is version 2 now */
int  tfsk_file_blocks(tfsk_t *fs, const char *path, uint32_t *blocks, uint32_t n);      /* where the file's n blocks are; it must have exactly that many */
int  tfsk_make_run(tfsk_t *fs, const char *path, uint32_t n, uint32_t *first);      /* a new file of n blocks which are neighbours, for a reader that knows no file system */
int  tfsk_probe(ata_device_t *dev);           /* 0 = a tFS is on it; read-only */
void tfsk_mount_vfs(tfsk_t *fs, const char *mount_point);

int tfsk_vfs_open(tfsk_t *fs, const char *path, int flags);
int tfsk_vfs_close(tfsk_t *fs, int fd);
int tfsk_vfs_read(tfsk_t *fs, int fd, void *buf, uint32_t size);
int tfsk_vfs_write(tfsk_t *fs, int fd, const void *buf, uint32_t size);
int tfsk_vfs_truncate(tfsk_t *fs, int fd, uint32_t size);
int tfsk_vfs_lseek(tfsk_t *fs, int fd, uint32_t offset, int whence);
int tfsk_vfs_readdir(tfsk_t *fs, const char *path, vfs_entry_t *entries, int max);
int tfsk_vfs_mkdir(tfsk_t *fs, const char *path, uint32_t mode);
int tfsk_vfs_unlink(tfsk_t *fs, const char *path);
int tfsk_vfs_stat(tfsk_t *fs, const char *path, vfs_entry_t *entry);
int tfsk_vfs_symlink(tfsk_t *fs, const char *target, const char *path);
int tfsk_vfs_readlink(tfsk_t *fs, const char *path, char *buf, uint32_t size);
int tfsk_vfs_link(tfsk_t *fs, const char *path, int follow_last, char *target, int cap, int *rest);     /* vfs_ops_t.link */
int tfsk_walk(tfsk_t *fs, const char *path, uint32_t *ino);
int tfsk_mkdir(tfsk_t *fs, uint32_t parent_ino, const char *name);

#endif
