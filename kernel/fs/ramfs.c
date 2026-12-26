#include "paging.h"
#include "ramfs.h"
#include "vfs.h"
#include "string.h"
#include "memory.h"
#include "serial.h"
#include "terminal.h"
#include "auth.h"
#include "scheduler.h"

/* how many files and folders the root file system holds: more on a machine with the memory (a big install is tens of thousands of files) */
static uint32_t ramfs_max_inodes = 32768;

/* on the heap, not in the kernel image: Software Update cannot start a kernel that grows */
static ramfs_inode_t *inodes;
typedef struct {
    uint32_t ino;
    uint32_t offset;
    int flags;
    int used;
} ramfs_fd_t;

static ramfs_fd_t fds[RAMFS_MAX_FDS];
static int ramfs_next_fd = 3;

static int ino_has_open_fd(uint32_t ino)
{
    for (int i = 0; i < RAMFS_MAX_FDS; i++)
        if (fds[i].used && fds[i].ino == ino) return 1;
    return 0;
}

static uint32_t alloc_ino(void)
{
    for (uint32_t ino = 1; ino < ramfs_max_inodes; ino++) {
        if (inodes[ino].ino || ino_has_open_fd(ino)) continue;
        inodes[ino].ino = ino;
        inodes[ino].atime = inodes[ino].mtime = fs_unix_time();
        return ino;
    }
    return 0;
}

static ramfs_inode_t *iget(uint32_t ino)
{
    if (ino >= ramfs_max_inodes || !inodes[ino].ino) return 0;
    return &inodes[ino];
}

static int name_eq(const char *a, const char *b)
{
    int i = 0;
    while (a[i] && b[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}


static int find_child(uint32_t dir_ino, const char *name)
{
    ramfs_inode_t *d = iget(dir_ino);
    if (!d || !(d->mode & S_IFDIR)) return 0;
    ramfs_dir_entry_t *de = (ramfs_dir_entry_t *)d->data;
    int n = d->size / sizeof(ramfs_dir_entry_t);
    for (int i = 0; i < n; i++)
        if (name_eq(de[i].name, name)) return de[i].ino;
    return 0;
}

static int add_child(uint32_t dir_ino, uint32_t child_ino, const char *name)
{
    ramfs_inode_t *d = iget(dir_ino);
    if (!d) return -1;
    int n = d->size / sizeof(ramfs_dir_entry_t);
    ramfs_dir_entry_t *de = (ramfs_dir_entry_t *)d->data;
    for (int i = 0; i < n; i++)
        if (name_eq(de[i].name, name)) return -1;
    ramfs_dir_entry_t *new_de = malloc((n + 1) * sizeof(ramfs_dir_entry_t));
    if (!new_de) return -1;
    for (int i = 0; i < n; i++) new_de[i] = de[i];
    int k = 0;
    while (name[k] && k < RAMFS_NAME_LEN - 1) { new_de[n].name[k] = name[k]; k++; }
    new_de[n].name[k] = 0;
    new_de[n].ino = child_ino;
    if (d->data) free(d->data);
    d->data = (uint8_t *)new_de;
    d->size = (n + 1) * sizeof(ramfs_dir_entry_t);
    return 0;
}

static void del_child(uint32_t dir_ino, const char *name)
{
    ramfs_inode_t *d = iget(dir_ino);
    if (!d) return;
    int n = d->size / sizeof(ramfs_dir_entry_t);
    ramfs_dir_entry_t *de = (ramfs_dir_entry_t *)d->data;
    int found = 0;
    for (int i = 0; i < n; i++) {
        if (name_eq(de[i].name, name)) found = 1;
        if (found && i + 1 < n) de[i] = de[i + 1];
    }
    if (found) {
        d->size -= sizeof(ramfs_dir_entry_t);
        if (d->size == 0) {
            free(d->data);
            d->data = 0;
        }
    }
}

static int follow_link(uint32_t ino, char *out, int out_sz)
{
    ramfs_inode_t *n = iget(ino);
    if (!n || (n->mode & S_IFMT) != S_IFLNK || !n->data) return -1;
    int i = 0;
    while ((uint32_t)i < n->size - 1 && i < out_sz - 1) { out[i] = n->data[i]; i++; }
    out[i] = 0;
    return 0;
}

#define RAMFS_MAX_SYMLINK_DEPTH 40

static int resolve_path_depth(const char *path, int follow_final, int depth)
{
    if (depth > RAMFS_MAX_SYMLINK_DEPTH) return 0;
    if (!path || !path[0]) return 1;
    uint32_t cur = 1;
    char cur_path[VFS_NAME_LEN];             /* the folder we are in, from the root ("" is the root) */
    cur_path[0] = 0;
    int i = 0;
    while (path[i] == '/') i++;
    while (path[i]) {
        int start = i;
        while (path[i] && path[i] != '/') i++;
        int len = i - start;
        char comp[RAMFS_NAME_LEN];
        int clen = len < RAMFS_NAME_LEN - 1 ? len : RAMFS_NAME_LEN - 1;
        for (int j = 0; j < clen; j++) comp[j] = path[start + j];
        comp[clen] = 0;

        if (name_eq(comp, ".")) { while (path[i] == '/') i++; continue; }
        if (name_eq(comp, "..")) {
            ramfs_inode_t *d = iget(cur);
            if (d) {
                uint32_t parent = find_child(cur, "..");
                if (parent) cur = parent;
            }
            int e = (int)strlen(cur_path);
            while (e > 0 && cur_path[e - 1] != '/') e--;
            if (e > 0) e--;
            cur_path[e] = 0;
            while (path[i] == '/') i++;
            continue;
        }

        uint32_t next = find_child(cur, comp);
        if (!next) return 0;

        ramfs_inode_t *n = iget(next);
        int rest = i;
        while (path[rest] == '/') rest++;
        if (n && (n->mode & S_IFMT) == S_IFLNK && (follow_final || path[rest] != 0 || path[i] == '/')) {
            char target[512];
            if (follow_link(next, target, sizeof(target)) == 0) {
                /* the link's text, from the folder the link is in (or from the root), then what was left of the path */
                char full[VFS_NAME_LEN];
                int k = 0;
                if (target[0] != '/') {
                    for (int c = 0; cur_path[c] && k < VFS_NAME_LEN - 2; c++) full[k++] = cur_path[c];
                    full[k++] = '/';
                }
                for (int t = 0; target[t] && k < VFS_NAME_LEN - 2; t++) full[k++] = target[t];
                if (path[rest]) {
                    full[k++] = '/';
                    for (int t = rest; path[t] && k < VFS_NAME_LEN - 1; t++) full[k++] = path[t];
                }
                full[k] = 0;
                return resolve_path_depth(full, follow_final, depth + 1);
            }
        }

        cur = next;
        int e = (int)strlen(cur_path);
        if (e + 1 + clen < VFS_NAME_LEN) {
            cur_path[e] = '/';
            for (int j = 0; j < clen; j++) cur_path[e + 1 + j] = comp[j];
            cur_path[e + 1 + clen] = 0;
        }
        while (path[i] == '/') i++;
    }
    return cur;
}

/* the first symbolic link on the way (vfs_ops_t.link); following links inside of this file system is resolve_path's work too, for the kernel's own use */
static int ramfs_link(const char *path, int follow_last, char *target, int cap, int *rest)
{
    uint32_t cur = 1;
    int at = 0;
    while (path[at] == '/') at++;
    while (path[at]) {
        char comp[RAMFS_NAME_LEN];
        int n = 0;
        while (path[at] && path[at] != '/') { if (n < RAMFS_NAME_LEN - 1) comp[n++] = path[at]; at++; }
        comp[n] = 0;
        int end = at;
        while (path[at] == '/') at++;
        if (name_eq(comp, ".")) continue;
        cur = (uint32_t)find_child(cur, comp);
        ramfs_inode_t *in = cur ? iget(cur) : 0;
        if (!in) return 0;
        if ((in->mode & S_IFMT) != S_IFLNK) continue;
        if (!path[at] && !follow_last) return 0;
        if (in->size < 2 || (int)in->size > cap || follow_link(cur, target, cap) != 0) return 0;
        *rest = (int)strlen(path + end);
        return 1;
    }
    return 0;
}
static int ramfs_link_stub(void *ctx, const char *path, int follow_last, char *target, int cap, int *rest) { (void)ctx; task_preempt_disable(); int rc = ramfs_link(path, follow_last, target, cap, rest); task_preempt_enable(); return rc; }
static int ramfs_mtime_stub(void *ctx, const char *path, uint32_t t) { (void)ctx; return ramfs_set_mtime(path, t); }

static int resolve_path(const char *path, int follow_final)
{
    return resolve_path_depth(path, follow_final, 0);
}

void ramfs_init(void)
{
    if (!inodes) {
        uint64_t mem = (uint64_t)get_total_pages() * 4096u;
        ramfs_max_inodes = mem >= (1536ull << 20) ? 131072u : mem >= (768ull << 20) ? 65536u : 32768u;
        inodes = malloc(sizeof(ramfs_inode_t) * ramfs_max_inodes);
        if (!inodes && ramfs_max_inodes > 32768u) { ramfs_max_inodes = 32768u; inodes = malloc(sizeof(ramfs_inode_t) * ramfs_max_inodes); }
    }
    if (!inodes) { serial_write("ramfs: no memory for the inode table\n"); return; }
    memset(inodes, 0, sizeof(ramfs_inode_t) * ramfs_max_inodes);
    memset(fds, 0, sizeof(fds));
    ramfs_next_fd = 3;

    uint32_t root = alloc_ino();
    ramfs_inode_t *r = iget(root);
    r->ino = root;
    r->mode = S_IFDIR | 0755;
    r->name[0] = '/'; r->name[1] = 0;
    r->uid = 0; r->gid = 0;
    add_child(root, root, ".");
    serial_write("ramfs: init\n");
}

/* Tasks are switched in the middle of kernel code too. Two of them in here at once took the same free slot of fds (or inode), or one read a
 * folder's entries the other had just freed: a file could not be written, now and then. So each operation runs to its end: none of them waits. */
#define LOCKED(call) do { task_preempt_disable(); int rc_ = (call); task_preempt_enable(); return rc_; } while (0)

int ramfs_vfs_open(const char *path, int flags);
int ramfs_vfs_close(int fd);
int ramfs_vfs_read(int fd, void *buf, uint32_t size);
int ramfs_vfs_write(int fd, const void *buf, uint32_t size);
int ramfs_vfs_lseek(int fd, uint32_t offset, int whence);
int ramfs_vfs_readdir(const char *path, vfs_entry_t *entries, int max);
int ramfs_mkdir_mode(const char *path, uint32_t mode);
int ramfs_vfs_unlink(const char *path);
int ramfs_vfs_stat(const char *path, vfs_entry_t *entry);
int ramfs_vfs_symlink(const char *target, const char *path);
int ramfs_vfs_readlink(const char *path, char *buf, uint32_t size);
static int ramfs_setattr(void *ctx, const char *path, uint32_t mode, uint32_t uid, uint32_t gid);
static int ramfs_setattr_stub(void *ctx, const char *path, uint32_t mode, uint32_t uid, uint32_t gid) { LOCKED(ramfs_setattr(ctx, path, mode, uid, gid)); }

static int ramfs_open_stub(void *ctx, const char *path, int flags) { (void)ctx; LOCKED(ramfs_vfs_open(path, flags)); }
static int ramfs_close_stub(void *ctx, int fd) { (void)ctx; LOCKED(ramfs_vfs_close(fd)); }
static int ramfs_read_stub(void *ctx, int fd, void *buf, uint32_t size)
{
    (void)ctx;
    uint32_t got = 0;
    do {                                                     /* a piece at a time, so a big file does not hold the desktop up */
        uint32_t part = size - got > (1u << 20) ? 1u << 20 : size - got;
        task_preempt_disable();
        int n = ramfs_vfs_read(fd, (uint8_t *)buf + got, part);
        task_preempt_enable();
        if (n < 0) return got ? (int)got : n;
        got += (uint32_t)n;
        if ((uint32_t)n < part) break;
    } while (got < size);
    return (int)got;
}
static int ramfs_write_stub(void *ctx, int fd, const void *buf, uint32_t size) { (void)ctx; LOCKED(ramfs_vfs_write(fd, buf, size)); }
static int ramfs_truncate(int fd, uint32_t size);
static int ramfs_truncate_stub(void *ctx, int fd, uint32_t size) { (void)ctx; LOCKED(ramfs_truncate(fd, size)); }
static int ramfs_lseek_stub(void *ctx, int fd, uint32_t offset, int whence) { (void)ctx; LOCKED(ramfs_vfs_lseek(fd, offset, whence)); }
static int ramfs_readdir_stub(void *ctx, const char *path, vfs_entry_t *entries, int max) { (void)ctx; LOCKED(ramfs_vfs_readdir(path, entries, max)); }
static int ramfs_mkdir_stub(void *ctx, const char *path, uint32_t mode) { (void)ctx; LOCKED(ramfs_mkdir_mode(path, mode)); }
static int ramfs_unlink_stub(void *ctx, const char *path) { (void)ctx; LOCKED(ramfs_vfs_unlink(path)); }
static int ramfs_stat_stub(void *ctx, const char *path, vfs_entry_t *entry) { (void)ctx; LOCKED(ramfs_vfs_stat(path, entry)); }
static int ramfs_rename_stub(void *ctx, const char *old, const char *new_path) { (void)ctx; LOCKED(ramfs_rename(old, new_path)); }
static int ramfs_symlink_stub(void *ctx, const char *target, const char *path) { (void)ctx; LOCKED(ramfs_vfs_symlink(target, path)); }
static int ramfs_readlink_stub(void *ctx, const char *path, char *buf, uint32_t size) { (void)ctx; LOCKED(ramfs_vfs_readlink(path, buf, size)); }

void ramfs_mount_vfs(void)
{
    static vfs_ops_t ops;
    ops.open    = ramfs_open_stub;
    ops.close   = ramfs_close_stub;
    ops.read    = ramfs_read_stub;
    ops.write   = ramfs_write_stub;
    ops.lseek   = ramfs_lseek_stub;
    ops.truncate = ramfs_truncate_stub;
    ops.readdir = ramfs_readdir_stub;
    ops.mkdir   = ramfs_mkdir_stub;
    ops.unlink  = ramfs_unlink_stub;
    ops.stat    = ramfs_stat_stub;
    ops.rename  = ramfs_rename_stub;
    ops.symlink = ramfs_symlink_stub;
    ops.setattr = ramfs_setattr_stub;
    ops.readlink = ramfs_readlink_stub;
    ops.link     = ramfs_link_stub;
    ops.set_mtime = ramfs_mtime_stub;
    vfs_mount("/", &ops, 0);
}

static uint32_t make_inode(const char *name, uint32_t mode, uint32_t parent_ino)
{
    uint32_t ino = alloc_ino();
    if (!ino) return 0;
    ramfs_inode_t *n = iget(ino);
    n->ino = ino;
    n->mode = mode;
    n->socket = 0;
    n->uid = 0; n->gid = 0;
    n->data = 0;
    n->size = 0;
    n->blocks = 0;
    int k = 0;
    while (name[k] && k < RAMFS_NAME_LEN - 1) { n->name[k] = name[k]; k++; }
    n->name[k] = 0;
    if (parent_ino && add_child(parent_ino, ino, name) < 0) {
        n->ino = 0;
        return 0;
    }
    if (mode & S_IFDIR) {
        add_child(ino, ino, ".");
        add_child(ino, parent_ino ? parent_ino : ino, "..");
    }
    return ino;
}

int ramfs_vfs_open(const char *path, int flags)
{
    if (!path || !path[0]) return -1;
    uint32_t ino = resolve_path(path, 1);
    if (!ino) {
        /* ramfs_create() calls this with the literal flag value 2 (an
         * ad-hoc "creation allowed" convention predating VFS_CREAT) —
         * but real VFS_CREAT (0x100) callers, i.e. anything going
         * through vfs_open(path, VFS_CREAT|...) for an *absolute* path
         * that has a registered mount (vfs_path_has_mount() is true for
         * "/", since its mount path_len is 1, not 0), never set bit
         * value 2, so they always got rejected here — every absolute-
         * path file creation silently failed while the exact same
         * relative path (which skips vfs_path_has_mount() and goes
         * straight to ramfs_create()'s literal-2 call) worked fine. */
        if (!(flags & 2) && !(flags & VFS_CREAT)) return -1;
        char parent_path[VFS_NAME_LEN];
        char name_buf[RAMFS_NAME_LEN];
        int i = 0;
        while (path[i]) i++;
        int last_sep = -1;
        for (int j = i - 1; j >= 0; j--) { if (path[j] == '/') { last_sep = j; break; } }
        int k = 0;
        /* last_sep == 0 means the *only* slash is the leading one on an
         * absolute root-level path ("/name") — that's the same "parent
         * is root" case as last_sep < 0 ("name", no slash at all), not
         * the general "a/b" case below. Treating it as the latter left
         * parent_path[0] uninitialized (the j < last_sep copy loop
         * never runs when last_sep is 0), so creating any file via an
         * absolute path directly under root always failed. */
        if (last_sep <= 0) {
            parent_path[0] = '/';
            parent_path[1] = 0;
            int start = (last_sep == 0) ? 1 : 0;
            for (int j = start; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        } else {
            for (int j = 0; j < last_sep && j < VFS_NAME_LEN - 1; j++) parent_path[j] = path[j];
            parent_path[last_sep] = 0;
            for (int j = last_sep + 1; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        }
        name_buf[k] = 0;
        uint32_t p_ino = resolve_path(parent_path, 1);
        if (!p_ino) return -1;
        ino = make_inode(name_buf, S_IFREG | 0644, p_ino);
        if (!ino) return -1;
    }
    if (flags & VFS_TRUNC) {
        ramfs_inode_t *tn = iget(ino);
        if (tn && !(tn->mode & S_IFDIR)) {
            if (tn->data) free(tn->data);
            tn->data = 0;
            tn->size = 0;
        }
    }
    for (int i = 0; i < RAMFS_MAX_FDS; i++) {
        if (!fds[i].used) {
            fds[i].used = 1;
            fds[i].ino = ino;
            ramfs_inode_t *an = iget(ino);
            fds[i].offset = ((flags & VFS_APPEND) && an) ? an->size : 0;
            fds[i].flags = flags;
            return i;
        }
    }
    return -1;
}

int ramfs_vfs_close(int fd)
{
    if (fd < 0 || fd >= RAMFS_MAX_FDS || !fds[fd].used) return -1;
    fds[fd].used = 0;
    ramfs_inode_t *o = iget(fds[fd].ino);
    if (o && o->orphan && !ino_has_open_fd(fds[fd].ino)) {     /* unlinked while open, and this was the last one */
        if (o->data) free(o->data);
        memset(o, 0, sizeof(*o));
    }
    return 0;
}

int ramfs_vfs_read(int fd, void *buf, uint32_t size)
{
    if (fd < 0 || fd >= RAMFS_MAX_FDS || !fds[fd].used) return -1;
    ramfs_inode_t *n = iget(fds[fd].ino);
    if (!n || (n->mode & S_IFDIR)) return -1;
    uint32_t avail = n->size > fds[fd].offset ? n->size - fds[fd].offset : 0;
    if (size > avail) size = avail;
    if (size == 0) return 0;
    memcpy(buf, n->data + fds[fd].offset, size);
    fds[fd].offset += size;
    return size;
}

int ramfs_vfs_write(int fd, const void *buf, uint32_t size)
{
    if (fd < 0 || fd >= RAMFS_MAX_FDS || !fds[fd].used) return -1;
    ramfs_inode_t *n = iget(fds[fd].ino);
    if (!n || (n->mode & S_IFDIR)) return -1;
    uint32_t new_size = fds[fd].offset + size;
    uint32_t old_size = n->size;
    if (new_size > n->size) {
        /* `blocks` is how many bytes the data has room for. Big files grow by doubling (a 15 MB pack
         * written in 64 KB pieces was copied whole 230 times, and a copy needs the room twice);
         * small ones by exactly what they need, as there are tens of thousands of them. */
        uint32_t cap = n->data ? (n->blocks > n->size ? n->blocks : n->size) : 0;
        if (new_size > cap) {
            uint32_t newcap = new_size;
            if (new_size >= 65536 && cap * 2 > newcap) newcap = cap * 2;
            uint8_t *new_data = krealloc(n->data, newcap);              /* (in place where there is room behind it) */
            if (!new_data && newcap > new_size) { newcap = new_size; new_data = krealloc(n->data, newcap); }
            if (!new_data) {
                serial_write("ramfs: no memory for a file of that size\n");
                return -1;
            }
            n->data = new_data;
            n->blocks = newcap;
        }
        n->size = new_size;
    }
    if (fds[fd].offset > old_size) memset(n->data + old_size, 0, fds[fd].offset - old_size);   /* a seek past the end leaves zeros */
    memcpy(n->data + fds[fd].offset, buf, size);
    fds[fd].offset += size;
    n->mtime = fs_unix_time();
    return size;
}

static int ramfs_truncate(int fd, uint32_t size)
{
    if (fd < 0 || fd >= RAMFS_MAX_FDS || !fds[fd].used) return -1;
    ramfs_inode_t *n = iget(fds[fd].ino);
    if (!n || (n->mode & S_IFDIR)) return -1;
    if (size > n->size) {
        uint32_t cap = n->data ? (n->blocks > n->size ? n->blocks : n->size) : 0;
        if (size > cap) {
            uint8_t *nd = krealloc(n->data, size);
            if (!nd) return -1;
            n->data = nd;
            n->blocks = size;
        }
        memset(n->data + n->size, 0, size - n->size);
    }
    n->size = size;
    n->mtime = fs_unix_time();
    return 0;
}

int ramfs_vfs_lseek(int fd, uint32_t offset, int whence)
{
    if (fd < 0 || fd >= RAMFS_MAX_FDS || !fds[fd].used) return -1;
    ramfs_inode_t *n = iget(fds[fd].ino);
    if (!n) return -1;
    if (whence == 0) fds[fd].offset = offset;
    else if (whence == 1) fds[fd].offset += offset;
    else if (whence == 2) fds[fd].offset = n->size + offset;
    return fds[fd].offset;
}

int ramfs_vfs_readdir(const char *path, vfs_entry_t *entries, int max)
{
    uint32_t ino = resolve_path(path, 1);
    if (!ino) return -1;
    ramfs_inode_t *d = iget(ino);
    if (!d || !(d->mode & S_IFDIR)) return -1;

    ramfs_dir_entry_t *de = (ramfs_dir_entry_t *)d->data;
    int n = d->size / sizeof(ramfs_dir_entry_t);
    if (n > max) n = max;

    for (int i = 0; i < n; i++) {
        ramfs_inode_t *c = iget(de[i].ino);
        if (!c) continue;
        /* Use the directory *entry's* own name (de[i].name), not the
         * target inode's name (c->name). For "." and ".." those
         * differ on purpose — "." points back at the directory
         * itself, so c->name is the directory's own name (e.g.
         * "t1"), not the literal string ".". Reading c->name here
         * made every directory's listing report a bogus extra child
         * literally named after the directory itself instead of ".",
         * which any name_eq(entry, ".") skip-check (used by `find`
         * and by tar/zip's recursive archiver) could never match —
         * so it was silently treated as a real subdirectory and
         * recursed into forever. */
        int j = 0;
        while (de[i].name[j] && j < VFS_NAME_LEN - 1) { entries[i].name[j] = de[i].name[j]; j++; }
        entries[i].name[j] = 0;
        entries[i].size = c->size;
        entries[i].is_dir = (c->mode & S_IFDIR) ? 1 : 0;
        entries[i].inode = c->ino;
        entries[i].mode = c->mode;
        entries[i].uid = c->uid;
        entries[i].gid = c->gid;
    }
    return n;
}

int ramfs_mkdir_mode(const char *path, uint32_t mode)
{
    char parent_path[VFS_NAME_LEN];
    char name_buf[RAMFS_NAME_LEN];
    int i = 0;
    while (path[i]) i++;
    int last_sep = -1;
    for (int j = i - 1; j >= 0; j--) { if (path[j] == '/') { last_sep = j; break; } }
    if (last_sep <= 0) {
        /* No '/' in path, or just the leading one on an absolute
         * root-level path ("name" or "/name") — parent is root either
         * way. Routing last_sep == 0 into the multi-component branch
         * below left parent_path[0] uninitialized (its copy loop never
         * runs when last_sep is 0), so mkdir on an absolute root-level
         * path always failed to resolve its parent. */
        parent_path[0] = 0;
        int k = 0;
        int start = (last_sep == 0) ? 1 : 0;
        for (int j = start; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    } else {
        for (int j = 0; j < last_sep && j < VFS_NAME_LEN - 1; j++) parent_path[j] = path[j];
        parent_path[last_sep] = 0;
        int k = 0;
        for (int j = last_sep + 1; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    }
    uint32_t p_ino = resolve_path(parent_path, 1);
    if (!p_ino) return -1;
    if (find_child(p_ino, name_buf)) return -1;
    uint32_t ino = make_inode(name_buf, S_IFDIR | (mode & 0777), p_ino);
    return ino ? 0 : -1;
}

int ramfs_vfs_unlink(const char *path)
{
    uint32_t ino = resolve_path(path, 0);
    if (!ino) return -1;
    ramfs_inode_t *n = iget(ino);
    if (!n) return -1;
    if (n->mode & S_IFDIR) return -1;

    char parent_path[VFS_NAME_LEN];
    char name_buf[RAMFS_NAME_LEN];
    int i = 0;
    while (path[i]) i++;
    int last_sep = -1;
    for (int j = i - 1; j >= 0; j--) { if (path[j] == '/') { last_sep = j; break; } }
    if (last_sep <= 0) {
        /* last_sep == 0 ("/name", a single component at root) must be
         * treated the same as last_sep < 0 ("name", no slash at all) —
         * both have root as the parent. Routing last_sep == 0 into the
         * multi-component branch below left parent_path[0] uninitialized
         * (its copy loop never runs when last_sep is 0), so absolute
         * root-level paths always failed to resolve their parent. */
        parent_path[0] = 0;
        int k = 0;
        int start = (last_sep == 0) ? 1 : 0;
        for (int j = start; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    } else {
        for (int j = 0; j < last_sep && j < VFS_NAME_LEN - 1; j++) parent_path[j] = path[j];
        parent_path[last_sep] = 0;
        int k = 0;
        for (int j = last_sep + 1; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    }

    uint32_t p_ino = resolve_path(parent_path, 1);
    if (!p_ino) return -1;
    del_child(p_ino, name_buf);
    if (ino_has_open_fd(ino)) { n->orphan = 1; return 0; }     /* still open: the data stays until the last close */
    if (n->data) free(n->data);
    n->data = 0;
    n->size = 0;
    n->ino = 0;
    return 0;
}

/* Removes an empty directory. Unlike ramfs_vfs_unlink() (which
 * refuses any S_IFDIR inode outright), this is the directory-only
 * counterpart -- added for tpkg's `remove` subcommand, which deletes
 * every file in a package's directory first, then the now-empty
 * directory itself. Rejects non-empty directories rather than
 * silently orphaning their contents. */
static int rmdir_now(const char *path);
int ramfs_rmdir(const char *path) { LOCKED(rmdir_now(path)); }

static int rmdir_now(const char *path)
{
    if (vfs_check_remove(path) != 0) return -1;
    uint32_t ino = resolve_path(path, 0);
    if (!ino) return -1;
    ramfs_inode_t *n = iget(ino);
    if (!n || !(n->mode & S_IFDIR)) return -1;

    /* readdir()'s entry count includes synthetic "." and ".." (see
     * ramfs_vfs_readdir()'s comment on why those are real directory
     * entries here, not just a listing-time convenience) -- an
     * actually-empty directory still has exactly those two. */
    if (n->size > 2 * sizeof(ramfs_dir_entry_t)) return -1; /* not empty */

    char parent_path[VFS_NAME_LEN];
    char name_buf[RAMFS_NAME_LEN];
    int i = 0;
    while (path[i]) i++;
    int last_sep = -1;
    for (int j = i - 1; j >= 0; j--) { if (path[j] == '/') { last_sep = j; break; } }
    if (last_sep <= 0) {
        parent_path[0] = 0;
        int k = 0;
        int start = (last_sep == 0) ? 1 : 0;
        for (int j = start; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    } else {
        for (int j = 0; j < last_sep && j < VFS_NAME_LEN - 1; j++) parent_path[j] = path[j];
        parent_path[last_sep] = 0;
        int k = 0;
        for (int j = last_sep + 1; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    }

    uint32_t p_ino = resolve_path(parent_path, 1);
    if (!p_ino) return -1;
    if (n->data) free(n->data);
    n->data = 0;
    n->size = 0;
    n->ino = 0;
    del_child(p_ino, name_buf);
    return 0;
}

extern int *vfs_nofollow(void);
int ramfs_vfs_stat(const char *path, vfs_entry_t *entry)
{
    uint32_t ino = resolve_path(path, *vfs_nofollow() ? 0 : 1);
    if (!ino) return -1;
    ramfs_inode_t *n = iget(ino);
    if (!n) return -1;
    int j = 0;
    while (n->name[j] && j < VFS_NAME_LEN - 1) { entry->name[j] = n->name[j]; j++; }
    entry->name[j] = 0;
    entry->size = (n->mode & S_IFMT) == S_IFLNK && n->size ? n->size - 1u : n->size;      /* (a link's text is kept with its end) */
    entry->is_dir = (n->mode & S_IFDIR) ? 1 : 0;
    entry->inode = n->ino;
    entry->mode = n->socket ? 0xC000u | (n->mode & 07777u) : n->mode;
    entry->uid = n->uid;
    entry->gid = n->gid;
    entry->mtime = n->mtime;
    return 0;
}

int ramfs_mark_socket(const char *abs_path)
{
    task_preempt_disable();
    int ino = resolve_path(abs_path, 0);
    ramfs_inode_t *n = ino > 0 ? iget((uint32_t)ino) : 0;
    int ok = n && !(n->mode & S_IFDIR);
    if (ok) n->socket = 1;
    task_preempt_enable();
    return ok ? 0 : -1;
}

int ramfs_set_mtime(const char *abs_path, uint32_t t)
{
    task_preempt_disable();
    uint32_t ino = resolve_path(abs_path, 1);
    ramfs_inode_t *n = ino ? iget(ino) : 0;
    if (n) n->mtime = t;
    task_preempt_enable();
    return n ? 0 : -1;
}

/* permission bits and/or owner (VFS_KEEP leaves a field alone) */
static int ramfs_setattr(void *ctx, const char *path, uint32_t mode, uint32_t uid, uint32_t gid)
{
    (void)ctx;
    uint32_t ino = resolve_path(path, 1);
    if (!ino) return -1;
    ramfs_inode_t *n = iget(ino);
    if (!n) return -1;
    if (mode != VFS_KEEP) n->mode = (n->mode & ~07777u) | (mode & 07777u);
    if (uid != VFS_KEEP) n->uid = uid;
    if (gid != VFS_KEEP) n->gid = gid;
    return 0;
}

static int rename_now(const char *old_path, const char *new_path);
int ramfs_rename(const char *old_path, const char *new_path) { LOCKED(rename_now(old_path, new_path)); }

static int rename_now(const char *old_path, const char *new_path)
{
    uint32_t old_ino = resolve_path(old_path, 0);
    if (!old_ino) return -1;
    ramfs_inode_t *n = iget(old_ino);
    if (!n) return -1;

    char old_parent[VFS_NAME_LEN], old_name[RAMFS_NAME_LEN];
    char new_parent[VFS_NAME_LEN], new_name[RAMFS_NAME_LEN];
    int i;
    int k;

    i = 0; while (old_path[i]) i++;
    int os = -1; for (int j = i-1; j >= 0; j--) { if (old_path[j]=='/') { os=j; break; } }
    if (os < 0) {
        old_parent[0] = 0;
        k = 0; for (int j = 0; old_path[j] && k < RAMFS_NAME_LEN-1; j++) old_name[k++] = old_path[j];
        old_name[k] = 0;
    } else {
        for (int j = 0; j < (os<1?1:os) && j < VFS_NAME_LEN-1; j++) old_parent[j] = old_path[j];
        old_parent[os<1?1:os] = 0;
        k = 0; for (int j = os+1; old_path[j] && k < RAMFS_NAME_LEN-1; j++) old_name[k++] = old_path[j];
        old_name[k] = 0;
    }

    i = 0; while (new_path[i]) i++;
    int ns = -1; for (int j = i-1; j >= 0; j--) { if (new_path[j]=='/') { ns=j; break; } }
    if (ns < 0) {
        new_parent[0] = 0;
        k = 0; for (int j = 0; new_path[j] && k < RAMFS_NAME_LEN-1; j++) new_name[k++] = new_path[j];
        new_name[k] = 0;
    } else {
        for (int j = 0; j < (ns<1?1:ns) && j < VFS_NAME_LEN-1; j++) new_parent[j] = new_path[j];
        new_parent[ns<1?1:ns] = 0;
        k = 0; for (int j = ns+1; new_path[j] && k < RAMFS_NAME_LEN-1; j++) new_name[k++] = new_path[j];
        new_name[k] = 0;
    }

    uint32_t op_ino = resolve_path(old_parent, 1);
    uint32_t np_ino = resolve_path(new_parent, 1);
    if (!op_ino || !np_ino) return -1;

    uint32_t existing = find_child(np_ino, new_name);
    if (existing == old_ino) return 0;
    if (existing) {
        /* the way rename(2) does it: a file in the way is replaced (npm writes every file
         * beside its final name and renames it over), a folder is not */
        ramfs_inode_t *ex = iget(existing);
        if (!ex || (ex->mode & S_IFDIR) || (n->mode & S_IFDIR)) return -1;
        if (ramfs_vfs_unlink(new_path) != 0) return -1;
    }
    if (n->mode & S_IFDIR) {
        /* a folder can't go inside itself */
        for (uint32_t up = np_ino, guard = 0; up && guard < 256; guard++) {
            if (up == old_ino) return -1;
            uint32_t pp = find_child(up, "..");
            if (!pp || pp == up) break;
            up = pp;
        }
    }
    del_child(op_ino, old_name);
    if (add_child(np_ino, old_ino, new_name) < 0) {
        add_child(op_ino, old_ino, old_name);
        return -1;
    }
    if ((n->mode & S_IFDIR) && op_ino != np_ino) {     /* its ".." follows it */
        del_child(old_ino, "..");
        add_child(old_ino, np_ino, "..");
    }
    k = 0; while (new_name[k] && k < RAMFS_NAME_LEN - 1) { n->name[k] = new_name[k]; k++; }
    n->name[k] = 0;
    return 0;
}

int ramfs_vfs_symlink(const char *target, const char *path)
{
    char parent_path[VFS_NAME_LEN];
    char name_buf[RAMFS_NAME_LEN];
    int i = 0;
    while (path[i]) i++;
    int last_sep = -1;
    for (int j = i - 1; j >= 0; j--) { if (path[j] == '/') { last_sep = j; break; } }
    if (last_sep <= 0) {
        /* last_sep == 0 ("/name", a single component at root) must be
         * treated the same as last_sep < 0 ("name", no slash at all) —
         * both have root as the parent. Routing last_sep == 0 into the
         * multi-component branch below left parent_path[0] uninitialized
         * (its copy loop never runs when last_sep is 0), so absolute
         * root-level paths always failed to resolve their parent. */
        parent_path[0] = 0;
        int k = 0;
        int start = (last_sep == 0) ? 1 : 0;
        for (int j = start; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    } else {
        for (int j = 0; j < last_sep && j < VFS_NAME_LEN - 1; j++) parent_path[j] = path[j];
        parent_path[last_sep] = 0;
        int k = 0;
        for (int j = last_sep + 1; path[j] && k < RAMFS_NAME_LEN - 1; j++) name_buf[k++] = path[j];
        name_buf[k] = 0;
    }

    uint32_t p_ino = resolve_path(parent_path, 1);
    if (!p_ino) return -1;

    uint32_t ino = make_inode(name_buf, S_IFLNK | 0777, p_ino);
    if (!ino) return -1;

    ramfs_inode_t *n = iget(ino);
    n->uid = auth_uid(); n->gid = auth_gid();          /* the link is the creator's (vfs_symlink sets no owner: a chmod there would follow the link) */
    int tlen = 0;
    while (target[tlen]) tlen++;
    n->data = malloc(tlen + 1);
    if (!n->data) return -1;
    for (int j = 0; j < tlen; j++) n->data[j] = target[j];
    n->data[tlen] = 0;
    n->size = tlen + 1;
    return 0;
}

int ramfs_vfs_readlink(const char *path, char *buf, uint32_t size)
{
    if (!path || (!buf && size)) return -1;
    uint32_t ino = (uint32_t)resolve_path(path, 0);
    ramfs_inode_t *n = iget(ino);
    if (!n || (n->mode & S_IFMT) != S_IFLNK) return -1;
    uint32_t target_size = n->size ? n->size - 1u : 0;
    uint32_t count = target_size < size ? target_size : size;
    if (count) memcpy(buf, n->data, count);
    return (int)count;
}

/* every folder on the way to `path` (relative to /), made if missing */
static void import_parents(const char *path, int including_last)
{
    char dir_path[VFS_NAME_LEN];
    int k = 0;
    while (path[k] && k < VFS_NAME_LEN - 1) { dir_path[k] = path[k]; k++; }
    dir_path[k] = 0;
    for (int j = 0; j <= k; j++) {
        if (dir_path[j] != '/' && !(including_last && j == k)) continue;
        char c = dir_path[j];
        dir_path[j] = 0;
        if (dir_path[0] && !resolve_path(dir_path, 0)) ramfs_mkdir_mode(dir_path, 0755);
        dir_path[j] = c;
    }
}

/* The initrd is a ustar archive: files, folders and symbolic links (npm has some), with long
 * paths split between the prefix field and the name. */
void ramfs_import_initrd(uint32_t addr, uint32_t size)
{
    uint8_t *p = (uint8_t *)P2V(addr);
    uint8_t *end = p + size;
    serial_write("ramfs: importing initrd\n");

    while (p + 512 <= end) {
        if (p[0] == 0) break;
        char name[VFS_NAME_LEN];
        int n = 0;
        if (p[257] == 'u' && p[258] == 's' && p[259] == 't' && p[260] == 'a' && p[261] == 'r' && p[345]) {
            for (int i = 0; i < 155 && p[345 + i] && n < VFS_NAME_LEN - 2; i++) name[n++] = (char)p[345 + i];
            name[n++] = '/';
        }
        for (int i = 0; i < 100 && p[i] && n < VFS_NAME_LEN - 1; i++) name[n++] = (char)p[i];
        name[n] = 0;
        char *nm = name;
        while (nm[0] == '.' && nm[1] == '/') nm += 2;
        int len = (int)strlen(nm);
        while (len > 0 && nm[len - 1] == '/') nm[--len] = 0;          /* "dir/" */

        uint32_t fsize = 0;
        for (int i = 0; i < 12; i++) {
            char c = (char)p[124 + i];
            if (c >= '0' && c <= '7') fsize = (fsize << 3) | (uint32_t)(c - '0');
        }
        char type = (char)p[156];

        if (!len) {
            /* "./" itself */
        } else if (type == '5') {
            import_parents(nm, 1);
        } else if (type == '2') {
            char target[101];
            int t = 0;
            for (; t < 100 && p[157 + t]; t++) target[t] = (char)p[157 + t];
            target[t] = 0;
            import_parents(nm, 0);
            char abs[VFS_NAME_LEN];
            abs[0] = '/';
            strncpy(abs + 1, nm, VFS_NAME_LEN - 2);
            abs[VFS_NAME_LEN - 1] = 0;
            if (!resolve_path(nm, 0)) ramfs_vfs_symlink(target, abs);
        } else if ((type == '0' || type == 0) && !resolve_path(nm, 0)) {
            import_parents(nm, 0);
            const char *slash = 0;
            for (const char *c = nm; *c; c++) if (*c == '/') slash = c;
            char dir_path[VFS_NAME_LEN];
            const char *base = nm;
            dir_path[0] = 0;
            if (slash) {
                int d = (int)(slash - nm);
                memcpy(dir_path, nm, (size_t)d);
                dir_path[d] = 0;
                base = slash + 1;
            }
            /* the mode the archive gives it (a program has its execute bits: git checks them) */
            uint32_t hm = 0;
            for (int m = 100; m < 107; m++) if (p[m] >= '0' && p[m] <= '7') hm = hm * 8 + (uint32_t)(p[m] - '0');
            hm &= 0777u;
            uint32_t f_ino = make_inode(base, S_IFREG | (hm ? hm : 0644u), resolve_path(dir_path, 1));
            if (f_ino && fsize > 0) {
                ramfs_inode_t *fn = iget(f_ino);
                fn->data = malloc(fsize);
                if (fn->data) {
                    memcpy(fn->data, p + 512, fsize);
                    fn->size = fsize;
                }
            }
        }
        p += 512 * ((fsize + 511) / 512 + 1);
    }
    serial_write("ramfs: initrd imported\n");
}

static char ramfs_cwd[VFS_NAME_LEN] = "/";

const char *ramfs_getcwd(void) { return ramfs_cwd; }

int ramfs_chdir(const char *path)
{
    vfs_entry_t e;
    char *abs = vfs_abspath(path);
    if (vfs_stat(abs, &e) < 0 || !e.is_dir) return -1;
    int i = 0;
    while (abs[i] && i < VFS_NAME_LEN - 1) { ramfs_cwd[i] = abs[i]; i++; }
    ramfs_cwd[i] = 0;
    /* vfs_abspath() resolves relative paths against vfs.c's own cwd,
     * which is only advanced by vfs_chdir() -- without this it never
     * moves past "/", so any cd two levels deep resolved against the
     * wrong base. */
    vfs_chdir(ramfs_cwd);
    return 0;
}

int ramfs_list(const char *path, vfs_entry_t *entries, int max)
{
    return vfs_readdir(path, entries, max);
}

int ramfs_create(const char *path)
{
    int fd = vfs_open(path, 2);
    if (fd >= 0) vfs_close(fd);
    return (fd >= 0) ? 0 : -1;
}

int ramfs_delete(const char *path)
{
    return vfs_unlink(path);
}

int ramfs_exists(const char *path)
{
    return vfs_exists(path);
}

int ramfs_is_dir(const char *path)
{
    vfs_entry_t e;
    if (vfs_stat(path, &e) < 0) return 0;
    return e.is_dir;
}

uint32_t ramfs_size(const char *path)
{
    vfs_entry_t e;
    if (vfs_stat(path, &e) < 0) return 0;
    return e.size;
}

int ramfs_read(const char *path, void *buf, uint32_t size, uint32_t offset)
{
    int fd = vfs_open(path, 0);
    if (fd < 0) return -1;
    vfs_lseek(fd, offset, 0);
    int n = vfs_read(fd, buf, size);
    vfs_close(fd);
    return n;
}

int ramfs_write(const char *path, const void *buf, uint32_t size, uint32_t offset)
{
    int fd = vfs_open(path, 2);
    if (fd < 0) return -1;
    vfs_lseek(fd, offset, 0);
    int n = vfs_write(fd, buf, size);
    vfs_close(fd);
    return n;
}

int ramfs_mkdir(const char *path)
{
    return ramfs_mkdir_mode(path, 0755);
}

int ramfs_chmod(const char *path, uint32_t mode)
{
    return vfs_chmod(path, mode);
}

void ramfs_get_usage(uint32_t *used_inodes, uint32_t *total_inodes, uint32_t *used_size, uint32_t *total_size)
{
    *total_inodes = ramfs_max_inodes;
    *total_size = ramfs_max_inodes * RAMFS_BLOCK_SZ;
    *used_inodes = 0;
    *used_size = 0;
    for (uint32_t i = 1; i < ramfs_max_inodes; i++) {
        if (inodes[i].ino) {
            (*used_inodes)++;
            *used_size += inodes[i].size;
        }
    }
}
