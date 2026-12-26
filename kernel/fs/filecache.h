#ifndef FILECACHE_H
#define FILECACHE_H

#include <stdint.h>

/* The pages of files that programs map (their own segments, libraries, fonts, Windows DLLs), kept once: every program maps the same page, and one that
 * writes to it gets a copy (copy-on-write, as after a fork). */
int      filecache_get(const char *path);                                   /* the file, held until filecache_put; -1 = not one to keep */
uint32_t filecache_fill(int f, uint32_t first, uint32_t count);             /* reads pages in; how many from `first` on are there */
uint64_t filecache_page(int f, uint32_t idx);                               /* its address; whoever maps it takes page_ref_inc. 0 = not there */
void     filecache_put(int f);

void     filecache_changed(const char *abs, int below);                     /* the file (and with below: all under it) is not what it was; abs as vfs.c knows it */
uint32_t filecache_reclaim(uint32_t pages);                                 /* memory is short: lets go of pages no program maps; how many */
uint32_t filecache_unused(void);                                            /* how many it could let go */

#endif
