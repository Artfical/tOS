/* Symbolic links, "..", times and many files in a folder, on whatever file system DIR is on, with links to OTHER and back (another file system):
 *   gcc -O1 -static linktest.c -o linktest; ./linktest DIR OTHER */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("linktest: FAIL %s (errno %d)\n", what, errno); bad++; } }
static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void put(const char *p, const char *s) { int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (fd < 0 || write(fd, s, strlen(s)) != (ssize_t)strlen(s)) { printf("linktest: FAIL writing %s\n", p); bad++; } close(fd); }
static int has(const char *p, const char *s) { char b[200]; int fd = open(p, O_RDONLY); if (fd < 0) return 0; ssize_t n = read(fd, b, sizeof b); close(fd); return n == (ssize_t)strlen(s) && !memcmp(b, s, n); }

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    char d[200], o[200], b[4096], r[PATH_MAX];
    struct stat st, sl;
    snprintf(d, sizeof d, "%s/lt%d", argv[1], getpid());
    snprintf(o, sizeof o, "%s/lo%d", argv[2], getpid());
    check(!mkdir(d, 0755) && !mkdir(o, 0755) && !chdir(d), "making the folders");
    put("file", "one"); mkdir("sub", 0755); mkdir("sub/deep", 0755); put("sub/deep/x", "deep");
    snprintf(b, sizeof b, "%s/there", o); put(b, "other");

    check(!symlink("file", "l1") && has("l1", "one"), "a link beside its file");
    check(symlink("other", "l1") && errno == EEXIST && has("l1", "one"), "a link over a link");
    check(!lstat("l1", &sl) && S_ISLNK(sl.st_mode) && sl.st_size == 4, "lstat");
    check(!stat("l1", &st) && S_ISREG(st.st_mode) && st.st_size == 3 && !stat("file", &sl) && sl.st_ino == st.st_ino, "stat");
    ssize_t n = readlink("l1", b, sizeof b); check(n == 4 && !memcmp(b, "file", 4), "readlink");
    check(readlink("file", b, sizeof b) == -1 && errno == EINVAL, "readlink of a file");
    snprintf(b, sizeof b, "%s/sub", d); check(!symlink(b, "ldir") && has("ldir/deep/x", "deep"), "a link to a folder, with its whole path");
    check(!symlink("../../file", "sub/deep/up") && has("sub/deep/up", "one") && has("ldir/deep/up", "one"), "a link that goes up");
    check(!symlink("sub/deep", "short") && has("short/../../file", "one") && !has("short/../file", "one"), "\"..\" after a link: from where it leads");
    snprintf(b, sizeof b, "%s", o); check(!symlink(b, "far") && has("far/there", "other"), "a link to the other file system");
    snprintf(b, sizeof b, "%s/back", o); check(!symlink(d, b) && has("far/back/file", "one") && has("far/back/far/there", "other"), "and back, twice");
    put("far/made", "new"); snprintf(b, sizeof b, "%s/made", o); check(has(b, "new"), "a file made through the link");
    check(!mkdir("far/dir", 0755) && !rename("far/made", "far/dir/moved") && has("far/dir/moved", "new"), "mkdir and rename through it");
    check(!symlink("not-yet", "dangling") && access("dangling", F_OK) && !lstat("dangling", &sl), "a link to nothing");
    put("dangling", "born"); check(has("not-yet", "born") && !lstat("dangling", &sl) && S_ISLNK(sl.st_mode), "writing through it makes the file");
    check(!symlink("loop2", "loop1") && !symlink("loop1", "loop2") && open("loop1", O_RDONLY) < 0 && open("loop1/x", O_RDONLY) < 0, "links that go round");
    check(!rename("l1", "l1b") && has("l1b", "one") && lstat("l1", &sl), "a link gets another name");
    check(!symlink("file", "l3") && !rename("sub/deep/x", "l3") && !lstat("l3", &sl) && S_ISREG(sl.st_mode) && has("file", "one"), "a file takes a link's place");
    check(!unlink("l1b") && has("file", "one"), "removing a link leaves the file");
    check(!unlink("ldir") && !access("sub/deep", F_OK), "removing a link to a folder");
    check(!symlink("a target with a space, longer than what fits beside the inode itself: 0123456789 0123456789", "long") && readlink("long", b, sizeof b) == 91, "a long target");
    check(realpath("short/../deep/up", r) && strlen(r) > 5 && !strcmp(r + strlen(r) - 5, "/file"), "realpath");
    int links = 0, seen = 0; DIR *dp = opendir("."); for (struct dirent *e; dp && (e = readdir(dp));) { seen++; links += e->d_type == DT_LNK; } if (dp) closedir(dp);
    check(links == 6 && seen == 12, "readdir"); if (links != 6 || seen != 12) printf("  links %d of %d entries\n", links, seen);
    chmod("file", 0600); check(!symlink("file", "lm") && !chmod("lm", 0640) && !stat("file", &st) && (st.st_mode & 0777) == 0640, "chmod through a link");
    time_t now = time(0); put("fresh", "x"); check(!stat("fresh", &st) && st.st_mtime >= now - 3 && st.st_mtime <= now + 3, "a new file's time");
    struct timespec tv[2] = { { 1500000000, 0 }, { 1500000000, 0 } }; check(!utimensat(AT_FDCWD, "fresh", tv, 0) && !stat("fresh", &st) && st.st_mtime == 1500000000, "a time that is set");

    int a1 = open("len", O_RDWR | O_CREAT, 0644), a2 = open("len", O_RDWR); char z[9000]; memset(z, 1, sizeof z);
    check(!ftruncate(a1, 1536) && !fstat(a2, &st) && st.st_size == 1536 && pwrite(a2, "abc", 3, 512) == 3 && pread(a1, z, 512, 1024) == 512 && !z[0] && !z[511] && pread(a1, z, 9, 510) == 9 && !memcmp(z, "\0\0abc\0\0\0", 9), "a file is made longer");
    check(!ftruncate(a1, 20) && !ftruncate(a1, 5000) && pread(a2, z, 9000, 0) == 5000 && !z[512] && !z[4999], "shorter and longer again: zeros");
    check(pwrite(a1, "end", 3, 300000) == 3 && !fstat(a2, &st) && st.st_size == 300003 && pread(a2, z, 9000, 291003) == 9000 && !z[0] && !memcmp(z + 8997, "end", 3), "a write behind the end lands where it should");
    check(lseek(a1, 400000, SEEK_SET) == 400000 && read(a1, z, 5) == 0 && write(a1, "x", 1) == 1 && !fstat(a1, &st) && st.st_size == 400001, "seek behind the end, then write");
    put("len", "new"); check(!fstat(a1, &st) && st.st_size == 3 && pread(a1, z, 9, 0) == 3 && !memcmp(z, "new", 3), "O_TRUNC empties the file that others have open");
    close(a1); close(a2); a1 = open("len", O_RDONLY); check(ftruncate(a1, 0) == -1 && errno == EINVAL && has("len", "new"), "a file open for reading keeps its length"); close(a1);

    double t0 = ms(); mkdir("many", 0755); int m = 900, lost = 0;
    for (int i = 0; i < m; i++) { snprintf(b, sizeof b, "many/a_long_enough_name_%d.dll", i); if (symlink("../file", b)) lost++; }
    double t1 = ms(); for (int k = 0; k < 2; k++) for (int i = 0; i < m; i++) { snprintf(b, sizeof b, "many/a_long_enough_name_%d.dll", i); if (stat(b, &st) || st.st_size != 3) lost++; }
    double t2 = ms(); check(!lost, "900 links in a folder");
    int fd = open("big", O_RDWR | O_CREAT, 0644); unsigned *w = malloc(1 << 20); long wrong = 0; const int MB = 24;
    for (int k = 0; k < MB; k++) { for (int i = 0; i < 1 << 18; i++) w[i] = (unsigned)(k * 7919 + i * 31); if (write(fd, w, 1 << 20) != 1 << 20) wrong++; }
    double t3 = ms(); lseek(fd, 0, SEEK_SET);
    for (int k = 0; k < MB; k++) { if (read(fd, w, 1 << 20) != 1 << 20) wrong++; for (int i = 0; i < 1 << 18; i++) if (w[i] != (unsigned)(k * 7919 + i * 31)) wrong++; }
    double t4 = ms(); unsigned *p = mmap(0, MB << 20, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) wrong++; else for (int k = 0; k < MB; k++) for (int i = 0; i < 1 << 18; i += 777) if (p[(k << 18) + i] != (unsigned)(k * 7919 + i * 31)) wrong++;
    double t5 = ms(); check(!wrong, "a file of 24 MB written, read and mapped");
    printf("linktest: %s: 900 links %.0f ms, 1800 looks %.0f ms, 24 MB written %.0f ms, read %.0f ms, mapped %.0f ms\n", argv[1], t1 - t0, t2 - t1, t3 - t2, t4 - t3, t5 - t4);
    if (argc < 4) { chdir("/"); char c[500]; snprintf(c, sizeof c, "rm -rf %s %s", d, o); if (system(c)) {} check(access(d, F_OK) && access(o, F_OK), "everything can be removed"); }
    printf(bad ? "linktest: %d FAILED\n" : "linktest: all passed\n", bad);
    return bad != 0;
}
