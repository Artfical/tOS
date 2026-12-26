#ifndef VFS_H
#define VFS_H

#include <stdint.h>

#define VFS_MAX_FDS      128                                    /* open files in one file system */
#define VFS_GLOBAL_FDS   768                                    /* open files in all of them: Firefox keeps hundreds (every shared memory is a file) */
#define RAMFS_MAX_FDS    768
#define VFS_MAX_MOUNTS   16
#define VFS_NAME_LEN     256

#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

#define VFS_RDONLY  0
#define VFS_WRONLY  1
#define VFS_RDWR    2
#define VFS_CREAT   0x100
#define VFS_TRUNC   0x200
#define VFS_APPEND  0x400

typedef struct vfs_entry {
    char name[VFS_NAME_LEN];
    uint32_t size;
    int is_dir;
    uint32_t inode;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t mtime;     /* seconds since 1970 (0: this file system keeps no times) */
} vfs_entry_t;

uint32_t fs_unix_time(void);      /* now, in seconds since 1970 (0 before the clock is known) */

typedef struct vfs_ops {
    int   (*open)(void *ctx, const char *path, int flags);
    int   (*close)(void *ctx, int fd);
    int   (*read)(void *ctx, int fd, void *buf, uint32_t size);
    int   (*write)(void *ctx, int fd, const void *buf, uint32_t size);
    int   (*lseek)(void *ctx, int fd, uint32_t offset, int whence);
    int   (*readdir)(void *ctx, const char *path, vfs_entry_t *entries, int max);
    int   (*mkdir)(void *ctx, const char *path, uint32_t mode);
    int   (*unlink)(void *ctx, const char *path);
    int   (*stat)(void *ctx, const char *path, vfs_entry_t *entry);
    int   (*rename)(void *ctx, const char *oldpath, const char *newpath);
    int   (*symlink)(void *ctx, const char *target, const char *path);
    /* change permission bits (mode != VFS_KEEP) and/or owner (uid/gid != VFS_KEEP); a file system that
     * stores no ownership leaves this NULL and is then not subject to permission checks */
    int   (*setattr)(void *ctx, const char *path, uint32_t mode, uint32_t uid, uint32_t gid);
    int   (*readlink)(void *ctx, const char *path, char *buf, uint32_t size);
    /* the first symbolic link on the way to path (its last part counts only with follow_last): 1 = target gets what it points to, *rest how many
     * characters of path come after it. A file system without this follows its links itself */
    int   (*link)(void *ctx, const char *path, int follow_last, char *target, int cap, int *rest);
    int   (*set_mtime)(void *ctx, const char *path, uint32_t t);
    int   (*truncate)(void *ctx, int fd, uint32_t size);      /* the file is exactly this long (zeros where it grows); NULL = not supported */
} vfs_ops_t;

#define VFS_KEEP 0xFFFFFFFFu

/* permission bits asked of vfs_access() */
#define VFS_ACC_R 4
#define VFS_ACC_W 2
#define VFS_ACC_X 1

int  vfs_init(void);
int  vfs_mount(const char *path, vfs_ops_t *ops, void *private_data);
int  vfs_unmount(const char *path);
int  vfs_unmount_force(const char *path);     /* also with files open: the device is gone */
int  vfs_open(const char *path, int flags);
int  vfs_close(int fd);
int  vfs_read(int fd, void *buf, uint32_t size);
int  vfs_write(int fd, const void *buf, uint32_t size);
void vfs_fd_hold(int fd);                /* several steps on an open file with no other task in between: hold, ..., release */
void vfs_fd_release(int fd);
int  vfs_pread(int fd, void *buf, uint32_t size, uint32_t offset);
int  vfs_pwrite(int fd, const void *buf, uint32_t size, uint32_t offset);
int  vfs_lseek(int fd, uint32_t offset, int whence);
int  vfs_ftruncate(int fd, uint32_t size);
int  vfs_readdir(const char *path, vfs_entry_t *entries, int max);
int  vfs_mkdir(const char *path, uint32_t mode);
int  vfs_unlink(const char *path);
int  vfs_stat(const char *path, vfs_entry_t *entry);
int  vfs_lstat(const char *path, vfs_entry_t *entry);   /* like vfs_stat, but a final symbolic link is not followed */
int  vfs_real(const char *path, char *abs, vfs_entry_t *entry);      /* abs (VFS_NAME_LEN): the path inside its mount, without links; 0 = it is there */
int  vfs_exists_raw(const char *path);    /* a real file, not a command standing in for a /usr/bin name */
int  vfs_rename(const char *oldpath, const char *newpath);
int  vfs_symlink(const char *target, const char *path);
int  vfs_readlink(const char *path, char *buf, uint32_t size);
int  vfs_fd_get_path(int fd, char *buf, uint32_t size);
int  vfs_getcwd(char *buf, uint32_t size);
int  vfs_denied(void);                       /* was the last refused call a permission refusal? */
int  vfs_chmod_supported(const char *path);  /* does the file system under path keep owners and modes? */
int  vfs_check_remove(const char *path);     /* 0 = the current user may remove this entry */
int  vfs_chmod(const char *path, uint32_t mode);
int  vfs_chown(const char *path, uint32_t uid, uint32_t gid);
int  vfs_set_mtime(const char *path, uint32_t t);
/* may the current user do `want` (VFS_ACC_*) to this file/directory? 0 = yes */
int  vfs_access(const char *path, int want);
/* makes `path` another name for the tree at `target` (a bind mount) */
int  vfs_bind(const char *path, const char *target);
int  vfs_exists(const char *path);
char *vfs_abspath(const char *path);
void vfs_chdir(const char *path);
int  vfs_path_has_mount(const char *path);
int  vfs_rmdir_root(const char *path);            /* rmdir of an empty folder of the root file system (through bind mounts too) */
int  vfs_get_mounts(char out[][VFS_NAME_LEN], int max);

int vfs_fs_call(const char *mount_point, int (*fn)(void *ctx, void *arg), void *arg);

#endif
