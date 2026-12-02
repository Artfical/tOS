#ifndef TPKG_GUI_H
#define TPKG_GUI_H

#include <stdint.h>

/*
 * What the App Store (kernel/display/apps/appstore.c) takes from tpkg. The server's store list
 * (/pkg/api/store) says which packages are apps and what to show for them; the package list says
 * the version and size. Everything slow runs on a task of its own: the app asks, then looks at
 * tpkg_gui_job() and tpkg_gui_apps() every frame.
 */

#define TPKG_GUI_MAX 32
#define TPKG_GUI_SHOTS 3

typedef struct {
    char name[40], title[48], category[24], icon[24], version[32], inst_version[32];
    char desc[120], text[400], shots[TPKG_GUI_SHOTS][96], command[32];
    uint32_t size;
    int installed, update, nshots;
} tpkg_app_t;

enum { TPKG_IDLE, TPKG_WORKING, TPKG_DONE, TPKG_FAILED };
enum { TPKG_OP_REFRESH = 1, TPKG_OP_INSTALL, TPKG_OP_REMOVE };

typedef struct {
    int state, op, pct;
    char name[40], what[96];
} tpkg_job_t;

int  tpkg_gui_apps(const tpkg_app_t **list);    /* how many; the list changes only when tpkg_gui_gen() does */
unsigned tpkg_gui_gen(void);
const tpkg_job_t *tpkg_gui_job(void);
int  tpkg_gui_start(int op, const char *name);   /* 0 = started, -1 = busy; install and remove need root: the caller has been authorised */

#endif
