#include "filecache.h"
#include "vfs.h"
#include "ramfs.h"
#include "string.h"
#include "scheduler.h"
#include "memory.h"
#include "terminal.h"
#include "serial.h"
#include "auth.h"
#include "perm.h"

int proc_std_bin_alias(const char *abs, char *out, int cap);
int pty_exists(int n);                                        /* pty.c */
#include "procfs.h"

/* /dev/ptmx and /dev/pts/N: device nodes that exist while the pair does (0 = not one) */
static int pty_node(const char *abs, vfs_entry_t *e)
{
    int n = -1;
    if (!strcmp(abs, "/dev/ptmx")) n = 0;
    else if (!strncmp(abs, "/dev/pts/", 9) && abs[9]) {
        n = 0;
        const char *d = abs + 9;
        for (; *d >= '0' && *d <= '9'; d++) n = n * 10 + (*d - '0');
        if (*d || !pty_exists(n)) return 0;
    }
    if (n < 0) return 0;
    if (e) { memset(e, 0, sizeof(*e)); strcpy(e->name, abs); e->mode = 0x2000u | 0620u; e->inode = 400u + (uint32_t)n; e->size = n ? ((136u << 8) | (uint32_t)n) : ((136u << 8)); if (!strcmp(abs, "/dev/ptmx")) { e->size = (5u << 8) | 2u; e->inode = 400u; } }
    return 1;
}   /* proc.c: /usr/bin/ls -> where the ls command is */

typedef struct {
    int used;
    char path[VFS_NAME_LEN];
    int path_len;
    vfs_ops_t *ops;
    void *private_data;
    int is_bind;                       /* another name for the tree at bind_target */
    char bind_target[VFS_NAME_LEN];
    int synth;                         /* the file system keeps no owners: the mounting user owns everything */
    uint32_t s_uid, s_gid;
} mount_t;

typedef struct {
    int used;
    int fd;
    int mount_idx;
    char path[VFS_NAME_LEN];
    uint32_t offset;
    int flags;
    uint32_t holder;                   /* the task that is using the file's place now (vfs_fd_hold), and how many times over */
    int depth;
} fd_entry_t;

static mount_t mounts[VFS_MAX_MOUNTS];
int *vfs_nofollow(void);
static fd_entry_t fd_table[VFS_GLOBAL_FDS];
static int mount_count = 0;
static int next_fd = 3;

static char cwd[VFS_NAME_LEN] = "/";      /* the shell's; a Linux process has its own (proc_cwd_ptr) */
extern char *proc_cwd_ptr(void);
static char *cur_cwd(void) { char *c = proc_cwd_ptr(); return c ? c : cwd; }
static int denied_flag;                /* the last refusal was a permission refusal */

int vfs_denied(void) { return denied_flag; }

static void abspath_into(const char *path, char *out);
static void squeeze_slashes(char *b);
static char *vfs_abspath_raw(const char *path, char *buf);

int vfs_init(void)
{
    memset(mounts, 0, sizeof(mounts));
    memset(fd_table, 0, sizeof(fd_table));
    mount_count = 0;
    next_fd = 3;
    serial_write("vfs: initialized\n");
    return 0;
}

int vfs_mount(const char *path, vfs_ops_t *ops, void *private_data)
{
    int slot = -1;
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (!mounts[i].used) { slot = i; break; }
    }
    if (slot < 0) return -1;

    mount_t *m = &mounts[slot];
    memset(m, 0, sizeof(*m));
    int i = 0;
    while (path[i] && i < VFS_NAME_LEN - 1) { m->path[i] = path[i]; i++; }
    m->path[i] = 0;
    m->path_len = i;
    m->ops = ops;
    m->private_data = private_data;
    if (m->path_len > 1 && ops && !ops->setattr) {
        m->synth = 1;
        auth_session(&m->s_uid, &m->s_gid);
    }
    m->used = 1;
    if (slot >= mount_count) mount_count = slot + 1;
    return 0;
}

int vfs_bind(const char *path, const char *target)
{
    int slot = -1;
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (!mounts[i].used) { slot = i; break; }
    }
    if (slot < 0 || path[0] != '/' || target[0] != '/') return -1;
    mount_t *m = &mounts[slot];
    memset(m, 0, sizeof(*m));
    strncpy(m->path, path, VFS_NAME_LEN - 1);
    m->path_len = (int)strlen(m->path);
    strncpy(m->bind_target, target, VFS_NAME_LEN - 1);
    m->is_bind = 1;
    m->used = 1;
    if (slot >= mount_count) mount_count = slot + 1;
    return 0;
}

int vfs_unmount(const char *path)
{
    char abs[VFS_NAME_LEN];
    abspath_into(path, abs);
    for (int i = 0; i < mount_count; i++) {
        if (!mounts[i].used) continue;
        if (mounts[i].path_len == 0) continue;
        if (strcmp(mounts[i].path, abs) == 0) {
            for (int f = 0; f < VFS_GLOBAL_FDS; f++) {
                if (fd_table[f].used && fd_table[f].mount_idx == i) return -1;
            }
            filecache_changed(mounts[i].path, 1);
            mounts[i].used = 0;
            mounts[i].ops = 0;
            mounts[i].private_data = 0;
            return 0;
        }
    }
    return -1;
}

/* the device under the mount is gone: drop it even with files open (they read as closed) */
int vfs_unmount_force(const char *path)
{
    char abs[VFS_NAME_LEN];
    abspath_into(path, abs);
    for (int i = 0; i < mount_count; i++) {
        if (!mounts[i].used || mounts[i].path_len == 0 || strcmp(mounts[i].path, abs)) continue;
        for (int f = 0; f < VFS_GLOBAL_FDS; f++)
            if (fd_table[f].used && fd_table[f].mount_idx == i) fd_table[f].used = 0;
        filecache_changed(mounts[i].path, 1);
        mounts[i].used = 0;
        mounts[i].ops = 0;
        mounts[i].private_data = 0;
        return 0;
    }
    return -1;
}

static mount_t *find_mount(const char *path)
{
    mount_t *best = 0;
    int best_len = -1;
    for (int i = 0; i < mount_count; i++) {
        if (!mounts[i].used) continue;
        int match = 1;
        for (int j = 0; j < mounts[i].path_len; j++) {
            if (mounts[i].path[j] != path[j]) { match = 0; break; }
        }
        if (match && mounts[i].path_len > best_len) {
            int plen = mounts[i].path_len;
            int ends_with_slash = plen > 0 && mounts[i].path[plen - 1] == '/';
            if (ends_with_slash || path[plen] == '/' || path[plen] == 0) {
                best = &mounts[i];
                best_len = plen;
            }
        }
    }
    return best;
}

/* A disk's file system does one thing at a time. The drivers have locks of their own for a sector or a command, but taking a free block is reading the
 * map, marking it and writing it back, and two programs doing that at once (one waits for the disk, the other goes on) got the same block. One lock for
 * all of them: they share the controllers and the sector cache too. The file system in memory needs none (ramfs.c); it is the one without private data. */
static uint32_t fs_holder;
static int fs_depth;

static void fs_lock(mount_t *m)
{
    if (!m->private_data || !task_current()) return;
    uint32_t me = task_get_pid();
    for (;;) {
        task_preempt_disable();
        task_t *h = fs_depth ? task_by_pid(fs_holder) : 0;
        int mine = !fs_depth || fs_holder == me || !h || h->state == TASK_STATE_ZOMBIE;
        if (mine) {
            if (fs_holder != me) fs_depth = 0;
            fs_holder = me;
            fs_depth++;
        }
        task_preempt_enable();
        if (mine) return;
        task_yield();
    }
}

static void fs_unlock(mount_t *m)
{
    if (!m->private_data || !task_current()) return;
    task_preempt_disable();
    if (fs_depth && fs_holder == task_get_pid()) fs_depth--;
    task_preempt_enable();
}

#define FS_CALL(m, call) ({ fs_lock(m); int rc_ = (call); fs_unlock(m); rc_; })

/* The mount that serves `abs`, following bind mounts: abs is rewritten to the
 * path inside the real mount. */
/* fn with the private data of the file system mounted at mount_point, and nobody else at work in it */
int vfs_fs_call(const char *mount_point, int (*fn)(void *ctx, void *arg), void *arg)
{
    mount_t *m = find_mount(mount_point);
    if (!m || !m->private_data) return -1;
    return FS_CALL(m, fn(m->private_data, arg));
}

static mount_t *resolve_mount(char *abs)
{
    for (int depth = 0; depth < 4; depth++) {
        mount_t *m = find_mount(abs);
        if (!m) return 0;
        if (!m->is_bind) return m;
        char tmp[VFS_NAME_LEN];
        const char *rest = abs + m->path_len;
        int k = 0;
        for (const char *t = m->bind_target; *t && k < VFS_NAME_LEN - 1; t++) tmp[k++] = *t;
        if (*rest && k > 0 && tmp[k - 1] == '/' && *rest == '/') rest++;
        while (*rest && k < VFS_NAME_LEN - 1) tmp[k++] = *rest++;
        tmp[k] = 0;
        strcpy(abs, tmp);
    }
    return 0;
}

static const char *strip_mount(const char *path, mount_t *m)
{
    if (m->path_len == 0) return path;
    const char *sub = path + m->path_len;
    if (*sub == '/') sub++;
    return sub;
}

static void abspath_into(const char *path, char *out)
{
    squeeze_slashes(vfs_abspath_raw(path, out));             /* (into the caller's own room: another task may be making a path at this moment) */
}

/* ---------- permissions ---------- */

static int has_perms(mount_t *m)
{
    return m && m->ops && (m->ops->setattr != 0 || m->synth);
}

/* owner and mode of an entry on a file system without ownership (like mounting vfat with uid=, umask=022) */
static void synth_owner(mount_t *m, vfs_entry_t *e)
{
    if (!m->synth) return;
    e->uid = m->s_uid;
    e->gid = m->s_gid;
    e->mode = e->is_dir ? 0755u : 0644u;
}

static int stat_abs(mount_t *m, const char *abs, vfs_entry_t *e)
{
    if (!m->ops || !m->ops->stat) return -1;
    memset(e, 0, sizeof(*e));
    int rc = FS_CALL(m, m->ops->stat(m->private_data, strip_mount(abs, m), e));
    if (rc == 0) synth_owner(m, e);
    return rc;
}

/* ---------- the way to a file ---------- */

#define LINKS_MAX 40

/* Follows the first symbolic link on the way to path (absolute), rewriting it: the target may be on another file system. abs gets the path inside the
 * mount that serves it. 1 = one was followed, 0 = there is none: *m is the mount (0 = none), -1 = the path became too long */
static int follow_one(char *path, char *abs, int follow_last, mount_t **m)
{
    char target[VFS_NAME_LEN], tail[VFS_NAME_LEN];
    int rest = 0;
    strcpy(abs, path);
    *m = resolve_mount(abs);
    if (!*m || !(*m)->ops || !(*m)->ops->link) return 0;
    if (FS_CALL(*m, (*m)->ops->link((*m)->private_data, strip_mount(abs, *m), follow_last, target, (int)sizeof(target), &rest)) != 1) return 0;
    int len = (int)strlen(path);
    if (rest > len) return 0;
    strcpy(tail, path + len - rest);
    int k = 0;                                               /* what is kept of path: the folder the link is in */
    const char *t = target;
    if (target[0] != '/') {
        k = len - rest;
        while (k > 0 && path[k - 1] != '/') k--;
        while (k > 0 && path[k - 1] == '/') k--;
        while (t[0] == '.' && (t[1] == '/' || !t[1] || (t[1] == '.' && (t[2] == '/' || !t[2])))) {     /* "../": there are no links in what is kept */
            if (t[1] == '.') { while (k > 0 && path[k - 1] != '/') k--; while (k > 0 && path[k - 1] == '/') k--; t++; }
            t++;
            while (*t == '/') t++;
        }
    }
    if (k + 1 + (int)strlen(t) + (int)strlen(tail) >= VFS_NAME_LEN) return -1;
    path[k] = '/'; path[k + 1] = 0;
    strcat(path, t);
    strcat(path, tail);
    squeeze_slashes(path);
    return 1;
}

/* path (absolute) becomes the same place without symbolic links and without "..", abs its path inside the mount returned. follow_last = 0: a link as the
 * last part is itself. 0 = there is no such place (links that go round, a path too long) */
static mount_t *locate(char *path, char *abs, int follow_last)
{
    mount_t *m = 0;
    for (int left = LINKS_MAX; left > 0;) {
        int i = 0;
        while (path[i] && !(path[i] == '/' && path[i + 1] == '.' && path[i + 2] == '.' && (path[i + 3] == '/' || !path[i + 3]))) i++;
        if (!path[i]) {
            int f = follow_one(path, abs, follow_last, &m);
            if (f <= 0) return f < 0 ? 0 : m;
            left--;
            continue;
        }
        /* "..": the parent of the folder that is really there */
        char head[VFS_NAME_LEN], tail[VFS_NAME_LEN];
        strcpy(tail, path + i + 3);
        memcpy(head, path, (size_t)i);
        head[i] = 0;
        int f = 0;
        while (i && left > 0 && (f = follow_one(head, abs, 1, &m)) == 1) left--;
        if (f) return 0;
        int k = (int)strlen(head);
        while (k > 0 && head[k - 1] != '/') k--;
        while (k > 0 && head[k - 1] == '/') k--;
        head[k] = 0;
        if (k + (int)strlen(tail) + 2 > VFS_NAME_LEN) return 0;
        strcpy(path, head);
        strcat(path, tail);
        if (!path[0]) strcpy(path, "/");
    }
    return 0;
}

static void parent_of(const char *abs, char *out)
{
    int n = (int)strlen(abs);
    while (n > 1 && abs[n - 1] == '/') n--;
    while (n > 1 && abs[n - 1] != '/') n--;
    if (n > 1) n--;
    memcpy(out, abs, (size_t)n);
    out[n] = 0;
    if (n == 0) { out[0] = '/'; out[1] = 0; }
}

/* x on every directory leading to abs (not on abs itself) */
static int walk_ok(mount_t *m, const char *abs)
{
    char prefix[VFS_NAME_LEN];
    int n = (int)strlen(abs);
    for (int i = 1; i < n; i++) {
        if (abs[i] != '/') continue;
        memcpy(prefix, abs, (size_t)i);
        prefix[i] = 0;
        if (m->path_len > 1 && i <= m->path_len) continue;
        vfs_entry_t e;
        if (stat_abs(m, prefix, &e) != 0) return 1;           /* missing: the real operation reports it */
        if (e.is_dir && !perm_mode_allows(e.mode, e.uid, e.gid, VFS_ACC_X)) { denied_flag = 1; return 0; }
    }
    return 1;
}

/* may the current user do `want` to the existing object at abs? */
static int may_access(mount_t *m, const char *abs, int want)
{
    if (!has_perms(m) || auth_is_root()) return 1;
    if (!walk_ok(m, abs)) return 0;
    vfs_entry_t e;
    if (stat_abs(m, abs, &e) != 0) return 1;
    if (!perm_mode_allows(e.mode, e.uid, e.gid, want)) { denied_flag = 1; return 0; }
    return 1;
}

/* may entries be added to / removed from the directory holding abs? */
static int may_change_dir(mount_t *m, const char *abs)
{
    if (!has_perms(m) || auth_is_root()) return 1;
    if (!walk_ok(m, abs)) return 0;
    char parent[VFS_NAME_LEN];
    parent_of(abs, parent);
    vfs_entry_t e;
    if (stat_abs(m, parent, &e) != 0) return 1;
    if (!perm_mode_allows(e.mode, e.uid, e.gid, VFS_ACC_W | VFS_ACC_X)) { denied_flag = 1; return 0; }
    return 1;
}

/* a sticky directory (like /tmp) lets only the owner of an entry or of the directory remove it */
static int sticky_ok(mount_t *m, const char *abs)
{
    if (!has_perms(m) || auth_is_root()) return 1;
    char parent[VFS_NAME_LEN];
    parent_of(abs, parent);
    vfs_entry_t pe, fe;
    if (stat_abs(m, parent, &pe) != 0 || !(pe.mode & PERM_STICKY)) return 1;
    if (stat_abs(m, abs, &fe) != 0) return 1;
    uint32_t uid = auth_uid();
    if (uid == fe.uid || uid == pe.uid) return 1;
    denied_flag = 1;
    return 0;
}

/* a new file or directory belongs to whoever made it */
static void own_new(mount_t *m, const char *abs, int is_dir)
{
    if (!has_perms(m) || !m->ops->setattr) return;
    uint32_t base = is_dir ? 0777u : 0666u;
    (void)FS_CALL(m, m->ops->setattr(m->private_data, strip_mount(abs, m), base & ~perm_umask(), auth_uid(), auth_gid()));
}

/* ---------- operations ---------- */

int vfs_open(const char *path, int flags)
{
    denied_flag = 0;
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);

    mount_t *m = locate(orig, abs, 1);
    if (!m || !m->ops || !m->ops->open) return -1;

    const char *sub = strip_mount(abs, m);
    int wants_write = (flags & (VFS_WRONLY | VFS_RDWR | VFS_TRUNC | VFS_APPEND)) != 0;
    int created = 0;
    if (has_perms(m)) {
        vfs_entry_t e;
        int exists = stat_abs(m, abs, &e) == 0;
        if (exists) {
            if (!may_access(m, abs, wants_write ? VFS_ACC_W : VFS_ACC_R)) return -1;
            if (wants_write && perm_is_system_path(orig) && !e.is_dir && !auth_is_root()) { denied_flag = 1; return -1; }
        } else if (flags & (VFS_CREAT | 2)) {
            if (!may_change_dir(m, abs)) return -1;
            created = 1;
        }
    }
    int fd = FS_CALL(m, m->ops->open(m->private_data, sub, flags));
    if (fd < 0) return -1;
    if (created) own_new(m, abs, 0);
    if (flags & VFS_TRUNC) filecache_changed(abs, 0);

    for (int i = 0; i < VFS_GLOBAL_FDS; i++) {
        task_preempt_disable();                       /* (looking and taking in one go: another task may open a file at this moment) */
        int mine = !fd_table[i].used;
        if (mine) { fd_table[i].used = 1; fd_table[i].depth = 0; }
        task_preempt_enable();
        if (mine) {
            fd_table[i].fd = fd;
            fd_table[i].mount_idx = (int)(m - mounts);
            int j = 0;
            while (abs[j] && j < VFS_NAME_LEN - 1) { fd_table[i].path[j] = abs[j]; j++; }
            fd_table[i].path[j] = 0;
            fd_table[i].offset = 0;
            fd_table[i].flags = flags;
            return i;
        }
    }
    if (m->ops->close) (void)FS_CALL(m, m->ops->close(m->private_data, fd));
    return -1;
}

/* The threads of a program (and a program and its children) share an open file and its place. What takes more than one step - reading at an
 * offset without moving the place, or reading and then moving it - is done by one task at a time; the others wait here. */
void vfs_fd_hold(int fd)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS) return;
    uint32_t me = task_get_pid();
    for (;;) {
        task_preempt_disable();
        fd_entry_t *f = &fd_table[fd];
        task_t *h = f->depth ? task_by_pid(f->holder) : 0;
        int mine = !f->depth || f->holder == me || !h || h->state == TASK_STATE_ZOMBIE;      /* (a task that was ended while it held it) */
        if (mine) {
            if (f->holder != me) f->depth = 0;
            f->holder = me;
            f->depth++;
        }
        task_preempt_enable();
        if (mine) return;
        task_yield();
    }
}

void vfs_fd_release(int fd)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS) return;
    task_preempt_disable();
    if (fd_table[fd].depth && fd_table[fd].holder == task_get_pid()) fd_table[fd].depth--;
    task_preempt_enable();
}

/* reads or writes at an offset, leaving the file's place where it was; -2 = nothing to seek in */
int vfs_pread(int fd, void *buf, uint32_t size, uint32_t offset)
{
    vfs_fd_hold(fd);
    int cur = vfs_lseek(fd, 0, 1);
    int n = cur < 0 || vfs_lseek(fd, offset, 0) < 0 ? -2 : vfs_read(fd, buf, size);
    if (cur >= 0) vfs_lseek(fd, (uint32_t)cur, 0);
    vfs_fd_release(fd);
    return n;
}

int vfs_pwrite(int fd, const void *buf, uint32_t size, uint32_t offset)
{
    vfs_fd_hold(fd);
    int cur = vfs_lseek(fd, 0, 1);
    int n = cur < 0 || vfs_lseek(fd, offset, 0) < 0 ? -2 : vfs_write(fd, buf, size);
    if (cur >= 0) vfs_lseek(fd, (uint32_t)cur, 0);
    vfs_fd_release(fd);
    return n;
}

int vfs_close(int fd)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS || !fd_table[fd].used) return -1;
    mount_t *m = &mounts[fd_table[fd].mount_idx];
    int ret = 0;
    if (m->ops && m->ops->close)
        ret = FS_CALL(m, m->ops->close(m->private_data, fd_table[fd].fd));
    fd_table[fd].used = 0;
    return ret;
}

int vfs_read(int fd, void *buf, uint32_t size)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS || !fd_table[fd].used) return -1;
    mount_t *m = &mounts[fd_table[fd].mount_idx];
    if (!m->ops || !m->ops->read) return -1;
    vfs_fd_hold(fd);
    int r = FS_CALL(m, m->ops->read(m->private_data, fd_table[fd].fd, buf, size));
    vfs_fd_release(fd);
    return r;
}

int vfs_write(int fd, const void *buf, uint32_t size)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS || !fd_table[fd].used) return -1;
    mount_t *m = &mounts[fd_table[fd].mount_idx];
    if (!m->ops || !m->ops->write) return -1;
    vfs_fd_hold(fd);
    if ((fd_table[fd].flags & VFS_APPEND) && m->ops->lseek) (void)FS_CALL(m, m->ops->lseek(m->private_data, fd_table[fd].fd, 0, VFS_SEEK_END));      /* O_APPEND: always at the end, also when another program wrote there since */
    int r = FS_CALL(m, m->ops->write(m->private_data, fd_table[fd].fd, buf, size));
    filecache_changed(fd_table[fd].path, 0);
    vfs_fd_release(fd);
    return r;
}

int vfs_lseek(int fd, uint32_t offset, int whence)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS || !fd_table[fd].used) return -1;
    mount_t *m = &mounts[fd_table[fd].mount_idx];
    if (!m->ops || !m->ops->lseek) return -1;
    vfs_fd_hold(fd);
    int r = FS_CALL(m, m->ops->lseek(m->private_data, fd_table[fd].fd, offset, whence));
    vfs_fd_release(fd);
    return r;
}

int vfs_ftruncate(int fd, uint32_t size)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS || !fd_table[fd].used) return -1;
    mount_t *m = &mounts[fd_table[fd].mount_idx];
    if (!m->ops || !m->ops->truncate || (fd_table[fd].flags & 3) == VFS_RDONLY) return -2;
    int r = FS_CALL(m, m->ops->truncate(m->private_data, fd_table[fd].fd, size));
    filecache_changed(fd_table[fd].path, 0);
    return r;
}

int vfs_fd_get_path(int fd, char *buf, uint32_t size)
{
    if (fd < 0 || fd >= VFS_GLOBAL_FDS || !fd_table[fd].used || !buf || size == 0)
        return -1;
    uint32_t i = 0;
    while (i + 1 < size && fd_table[fd].path[i]) {
        buf[i] = fd_table[fd].path[i];
        i++;
    }
    buf[i] = 0;
    return fd_table[fd].path[i] ? -1 : (int)i;
}

int vfs_getcwd(char *buf, uint32_t size)
{
    if (!buf || size == 0) return -1;
    uint32_t i = 0;
    const char *cw = cur_cwd();
    while (i + 1 < size && cw[i]) {
        buf[i] = cw[i];
        i++;
    }
    buf[i] = 0;
    return cw[i] ? -1 : (int)i;
}

int vfs_readdir(const char *path, vfs_entry_t *entries, int max)
{
    denied_flag = 0;
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 1);
    if (!m || !m->ops || !m->ops->readdir) return -1;
    if (!may_access(m, abs, VFS_ACC_R)) return -1;
    if (procfs_is(abs)) { int pn = procfs_readdir(abs, entries, max); if (pn >= 0) return pn; }
    int n = FS_CALL(m, m->ops->readdir(m->private_data, strip_mount(abs, m), entries, max));
    if (n > 0 && m->synth) for (int i = 0; i < n; i++) synth_owner(m, &entries[i]);
    return n;
}

int vfs_mkdir(const char *path, uint32_t mode)
{
    denied_flag = 0;
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 0);
    if (!m || !m->ops || !m->ops->mkdir) return -1;
    if (!may_change_dir(m, abs)) return -1;
    int rc = FS_CALL(m, m->ops->mkdir(m->private_data, strip_mount(abs, m), mode));
    if (rc == 0) own_new(m, abs, 1);
    return rc;
}

/* may the current user remove this entry (directory write access, sticky bit, the system's password)? */
int vfs_check_remove(const char *path)
{
    denied_flag = 0;
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 0);
    if (!m) return -1;
    if (!may_change_dir(m, abs) || !sticky_ok(m, abs)) return -1;
    if (perm_guard_system(orig, "delete") != 0) { denied_flag = 1; return -1; }
    return 0;
}

int vfs_unlink(const char *path)
{
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 0);
    if (!m || !m->ops || !m->ops->unlink) return -1;
    if (vfs_check_remove(path) != 0) return -1;
    filecache_changed(abs, 0);
    return FS_CALL(m, m->ops->unlink(m->private_data, strip_mount(abs, m)));
}

static int vfs_stat_abs(char *abs, vfs_entry_t *entry)
{
    char orig[VFS_NAME_LEN];
    strcpy(orig, abs);
    mount_t *m = locate(orig, abs, !*vfs_nofollow());
    if (!m || !m->ops || !m->ops->stat) return -1;
    if (has_perms(m) && !auth_is_root() && !walk_ok(m, abs)) return -1;
    int rc = FS_CALL(m, m->ops->stat(m->private_data, strip_mount(abs, m), entry));
    if (rc == 0) synth_owner(m, entry);
    return rc;
}

int vfs_real(const char *path, char *abs, vfs_entry_t *entry)
{
    char orig[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 1);
    memset(entry, 0, sizeof(*entry));
    if (!m || !m->ops || !m->ops->stat || (has_perms(m) && !auth_is_root() && !walk_ok(m, abs))) return -1;
    return FS_CALL(m, m->ops->stat(m->private_data, strip_mount(abs, m), entry));
}

/* is there a file here itself (not a command a /usr/bin name stands for) */
int vfs_exists_raw(const char *path)
{
    char abs[VFS_NAME_LEN];
    vfs_entry_t e;
    abspath_into(path, abs);
    return vfs_stat_abs(abs, &e) == 0;
}

/* set by vfs_lstat: a symbolic link as the last part of the path is itself, not what it points to (each task has its own: another may stat at
 * the same time) */
int *vfs_nofollow(void)
{
    static int early;
    task_t *t = task_current();
    return t ? &t->nofollow : &early;
}

int vfs_stat(const char *path, vfs_entry_t *entry)
{
    denied_flag = 0;
    entry->mtime = 0;
    char abs[VFS_NAME_LEN];
    abspath_into(path, abs);
    int rc = vfs_stat_abs(abs, entry);
    if (rc == 0 && !strcmp(abs, "/dev/dri/renderD128")) { entry->mode = 0x2000u | (entry->mode & 07777u); entry->size = (226u << 8) | 128u; }   /* a character device, DRM's 226,128: GBM and libdrm check */
    if (rc != 0 && pty_node(abs, entry)) return 0;
    if (rc != 0 && procfs_is(abs) && procfs_stat(abs, entry) == 0) return 0;
    char alias[VFS_NAME_LEN];
    if (rc != 0 && !denied_flag && proc_std_bin_alias(abs, alias, sizeof(alias))) rc = vfs_stat_abs(alias, entry);   /* /usr/bin/ls: the ls command */
    return rc;
}

int vfs_lstat(const char *path, vfs_entry_t *entry)
{
    *vfs_nofollow() = 1;
    int rc = vfs_stat(path, entry);
    *vfs_nofollow() = 0;
    return rc;
}

int vfs_rename(const char *old, const char *new_path)
{
    denied_flag = 0;
    char orig_old[VFS_NAME_LEN], abs_old[VFS_NAME_LEN], abs_new[VFS_NAME_LEN];
    abspath_into(old, orig_old);
    char orig_new[VFS_NAME_LEN];
    abspath_into(new_path, orig_new);
    mount_t *m = locate(orig_old, abs_old, 0);
    if (!m || !m->ops || !m->ops->rename) return -1;
    mount_t *m2 = locate(orig_new, abs_new, 0);
    if (m != m2) return -1;
    if (!may_change_dir(m, abs_old) || !sticky_ok(m, abs_old) || !may_change_dir(m, abs_new)) return -1;
    if (perm_guard_system(orig_old, "move") != 0) return -1;
    if (vfs_exists(orig_new) && perm_guard_system(orig_new, "replace") != 0) return -1;
    filecache_changed(abs_old, 1);
    filecache_changed(abs_new, 1);
    return FS_CALL(m, m->ops->rename(m->private_data, strip_mount(abs_old, m), strip_mount(abs_new, m2)));
}

int vfs_symlink(const char *target, const char *path)
{
    denied_flag = 0;
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 0);
    if (!m || !m->ops || !m->ops->symlink) return -1;
    if (!may_change_dir(m, abs)) return -1;
    /* no own_new here: it chmods by path, and following the new link would chmod its target instead of the link */
    return FS_CALL(m, m->ops->symlink(m->private_data, target, strip_mount(abs, m)));
}

int vfs_readlink(const char *path, char *buf, uint32_t size)
{
    denied_flag = 0;
    if (!path || !buf) return -1;
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 0);
    if (!m || !m->ops || !m->ops->readlink || !may_access(m, abs, VFS_ACC_R)) return -1;
    return FS_CALL(m, m->ops->readlink(m->private_data, strip_mount(abs, m), buf, size));
}

int vfs_chmod(const char *path, uint32_t mode)
{
    denied_flag = 0;
    char abs[VFS_NAME_LEN];
    abspath_into(path, abs);
    if (pty_node(abs, 0)) return 0;                   /* a terminal's owner and mode: nothing to keep */
    char orig[VFS_NAME_LEN];
    strcpy(orig, abs);
    mount_t *m = locate(orig, abs, 1);
    if (!m || !m->ops || !m->ops->setattr) return -1;
    vfs_entry_t e;
    if (stat_abs(m, abs, &e) != 0) return -1;
    if (!auth_is_root() && auth_uid() != e.uid) { denied_flag = 1; return -1; }
    return FS_CALL(m, m->ops->setattr(m->private_data, strip_mount(abs, m), mode & 07777, VFS_KEEP, VFS_KEEP));
}

int vfs_chown(const char *path, uint32_t uid, uint32_t gid)
{
    denied_flag = 0;
    char abs[VFS_NAME_LEN];
    abspath_into(path, abs);
    if (pty_node(abs, 0)) return 0;
    char orig[VFS_NAME_LEN];
    strcpy(orig, abs);
    mount_t *m = locate(orig, abs, 1);
    if (!m || !m->ops || !m->ops->setattr) return -1;
    vfs_entry_t e;
    if (stat_abs(m, abs, &e) != 0) return -1;
    if (!auth_is_root()) {
        /* only the owner, and only to a group he belongs to; giving files away is for root */
        if (auth_uid() != e.uid || (uid != VFS_KEEP && uid != e.uid) ||
            (gid != VFS_KEEP && gid != auth_gid() && !auth_in_gid(auth_uid(), gid))) { denied_flag = 1; return -1; }
    }
    return FS_CALL(m, m->ops->setattr(m->private_data, strip_mount(abs, m), VFS_KEEP, uid, gid));
}

int vfs_set_mtime(const char *path, uint32_t t)
{
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 1);
    if (!m || !m->ops || !m->ops->set_mtime) return -1;
    return FS_CALL(m, m->ops->set_mtime(m->private_data, strip_mount(abs, m), t));
}

int vfs_chmod_supported(const char *path)
{
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 1);
    return m && m->ops && m->ops->setattr;
}

int vfs_access(const char *path, int want)
{
    char abs[VFS_NAME_LEN];
    abspath_into(path, abs);
    if (procfs_is(abs)) { vfs_entry_t pe; return procfs_stat(abs, &pe) == 0 && !(want & 2) ? 0 : -1; }   /* /proc: readable, not writable */
    {
        vfs_entry_t probe;
        char alias[VFS_NAME_LEN];
        char orig[VFS_NAME_LEN];
        strcpy(orig, abs);
        mount_t *m0 = locate(orig, abs, 1);
        if (m0 && stat_abs(m0, abs, &probe) != 0 && proc_std_bin_alias(abs, alias, sizeof(alias)))
            return vfs_access(alias, want);     /* /usr/bin/ls: the ls command */
    }
    mount_t *m = resolve_mount(abs);
    if (!m) return -1;
    vfs_entry_t e;
    if (stat_abs(m, abs, &e) != 0) return -1;
    if (!has_perms(m)) return 0;
    if (!walk_ok(m, abs)) return -1;
    return perm_mode_allows(e.mode, e.uid, e.gid, want) ? 0 : -1;
}

int vfs_exists(const char *path)
{
    vfs_entry_t e;
    return vfs_stat(path, &e) == 0;
}

/* rmdir on the root file system (ramfs), also when the path goes through a bind mount (/tmp is one) */
int vfs_rmdir_root(const char *path)
{
    char orig[VFS_NAME_LEN], abs[VFS_NAME_LEN];
    abspath_into(path, orig);
    mount_t *m = locate(orig, abs, 0);
    if (!m || m->path_len > 1) return -1;                  /* the root mount is "/" itself */
    return ramfs_rmdir(abs);
}

int vfs_path_has_mount(const char *path)
{
    if (!path || path[0] != '/') return 0;
    mount_t *m = find_mount(path);
    return (m != 0 && m->path_len > 0);
}

int vfs_get_mounts(char out[][VFS_NAME_LEN], int max)
{
    int n = 0;
    for (int i = 0; i < mount_count && n < max; i++) {
        if (!mounts[i].used || mounts[i].is_bind) continue;
        int j = 0;
        while (mounts[i].path[j] && j < VFS_NAME_LEN - 1) { out[n][j] = mounts[i].path[j]; j++; }
        out[n][j] = 0;
        n++;
    }
    return n;
}

void vfs_chdir(const char *path)
{
    abspath_into(path, cur_cwd());
}

/* "//", "/./" and a trailing "/" mean nothing (git asks for "dir/", "a//b", "./x"); ".." stays */
static void squeeze_slashes(char *b)
{
    int o = 0;
    for (int i = 0; b[i];) {
        while (b[i] == '/') i++;
        int st = i;
        while (b[i] && b[i] != '/') i++;
        int len = i - st;
        if (!len || (len == 1 && b[st] == '.')) continue;
        b[o++] = '/';
        for (int k = 0; k < len; k++) b[o++] = b[st + k];
    }
    if (!o) b[o++] = '/';
    b[o] = 0;
}

char *vfs_abspath(const char *path)
{
    /* a few in turn: with one, a task that was switched away from before it had read its path went on with the path of another task (an installation
     * stopped with "could not write", now and then) */
    static char bufs[16][VFS_NAME_LEN];
    static unsigned turn;
    task_preempt_disable();
    char *buf = bufs[turn++ % 16];
    task_preempt_enable();
    char *res = vfs_abspath_raw(path, buf);
    squeeze_slashes(res);
    return res;
}

static char *vfs_abspath_raw(const char *path, char *buf)
{
    if (path[0] == '/') {
        int i = 0;
        while (path[i] && i < VFS_NAME_LEN - 1) { buf[i] = path[i]; i++; }
        buf[i] = 0;
    } else {
        int i = 0;
        const char *cw = cur_cwd();
        while (cw[i] && i < VFS_NAME_LEN - 1) { buf[i] = cw[i]; i++; }
        if (buf[i-1] != '/') { buf[i] = '/'; i++; }
        int j = 0;
        while (path[j] && i < VFS_NAME_LEN - 1) { buf[i] = path[j]; i++; j++; }
        buf[i] = 0;
    }
    return buf;
}
