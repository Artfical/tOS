#ifndef UIAPP_H
#define UIAPP_H

#include <stdint.h>
#include "gfx.h"

/*
 * Native desktop apps: drawn in pixels, driven by events.
 *
 * An app is a class (what it is called, how big it starts, its callbacks) and instances of it,
 * one per window. The desktop calls draw() when the window needs painting and hands it the
 * pointer, the keyboard, the wheel and the clock. Nothing here knows which desktop it runs in:
 * tOS's (wm_gfx.c) and ArmtOS's (desktop.c) both implement uihost.h and run the same apps.
 * Apps use integer arithmetic only, because the ARM kernel is built without floating point.
 */

/* keys besides ASCII */
#define UI_KEY_UP     0x11
#define UI_KEY_DOWN   0x12
#define UI_KEY_LEFT   0x13
#define UI_KEY_RIGHT  0x14
#define UI_KEY_DEL    127
#define UI_KEY_ESC    0x1B

typedef struct uiapp uiapp_t;

typedef struct {
    const char *id;          /* what uihost_open() and the launcher call it */
    const char *title;
    const char *icon;        /* key of its icon in the assets */
    int w, h;                /* starting content size */
    int resizable;
    int state_size;          /* bytes of per-window state, zeroed */
    void (*init)(uiapp_t *a, const char *arg);       /* arg: a file to open, or NULL */
    void (*draw)(uiapp_t *a, gfx_surface_t *s, int x, int y, int w, int h);
    void (*press)(uiapp_t *a, int x, int y, int button);   /* content coordinates */
    void (*drag)(uiapp_t *a, int x, int y);                 /* moved with the button held */
    void (*release)(uiapp_t *a, int x, int y);
    void (*key)(uiapp_t *a, int key);
    void (*wheel)(uiapp_t *a, int delta);
    int  (*tick)(uiapp_t *a);                       /* 1 = needs repainting */
    void (*close)(uiapp_t *a);
    /* the app's own menus in the top bar, in place of File (Window is always added after them):
     * titles ends with NULL; menu_items fills the labels of one menu ("-" draws a separator) and
     * whether each can be chosen, returning how many; menu_pick is called with the choice */
    const char *const *menus;
    int  (*menu_items)(uiapp_t *a, int menu, const char **labels, int *enabled, int max);
    void (*menu_pick)(uiapp_t *a, int menu, int item);
    void (*hover)(uiapp_t *a, int x, int y);        /* the pointer moved over it, no button held (-1, -1: it left) */
    /* files dragged over it (uihost_drag_files): paths one per line. op 0: they are over (x, y) -- 1 if it
     * would take them there (it may show where); op 1: they were dropped there (copy: Alt/Option was held);
     * op -1: they went away. 0 / NULL = it takes no files */
    int  (*drop)(uiapp_t *a, int x, int y, const char *paths, int op, int copy);
    /* told something while it is open (a link from the web: show this app's page): it is brought to the front, not opened again. NULL = opened anew */
    void (*show)(uiapp_t *a, const char *arg);
    /* the person closes the window (red button, menu): 1 = the app sees to it itself (it may ask first) and the window stays until then. NULL = closed at once */
    int  (*ask_close)(uiapp_t *a);
} uiapp_class_t;

struct uiapp {
    const uiapp_class_t *cls;
    void *st;                /* the app's own state */
    int w, h;                /* current content size */
    int dirty;
    char title[48];          /* shown in the title bar; starts as the class title */
    char icon[24];           /* an app of the desktop's list (wm_gfx.c apps) this window stands for, when it is not its class's own: a Linux program's */
};

/* the desktop's wallpaper (sharp) copied into s at the same screen position: what a window's translucent part is made from */
void uihost_wallpaper(gfx_surface_t *s, int x, int y, int w, int h);

/* every native app, in launcher order */
extern const uiapp_class_t *const uiapp_classes[];
extern const int uiapp_class_count;
const uiapp_class_t *uiapp_find(const char *id);

/* The desktop's look, in one place: light or dark, switched in Settings. */
typedef struct {
    int dark;
    uint32_t bg;          /* window content */
    uint32_t card, card2; /* grouped boxes, buttons */
    uint32_t line;        /* separators */
    uint32_t text, dim;
    uint32_t sidebar, toolbar, status;
    uint32_t field;       /* text fields, list backgrounds */
    uint32_t select;      /* selected item background */
    uint32_t title_on, title_off, title_text;
    uint32_t menu;
    uint32_t bar_tint; int bar_alpha;   /* the top bar's glass */
    uint32_t bar_text;
} ui_theme_t;
extern ui_theme_t ui_theme;
void ui_set_dark(int dark);

#define UI_BG       (ui_theme.bg)
#define UI_CARD     (ui_theme.card)
#define UI_CARD2    (ui_theme.card2)
#define UI_LINE     (ui_theme.line)
#define UI_TEXT     (ui_theme.text)
#define UI_DIM      (ui_theme.dim)
#define UI_SIDEBAR  (ui_theme.sidebar)
#define UI_TOOLBAR  (ui_theme.toolbar)
#define UI_STATUS   (ui_theme.status)
#define UI_FIELD    (ui_theme.field)
#define UI_SELECT   (ui_theme.select)
/* whole-desktop presets: light or dark, accent, wallpaper and icon pack in one choice */
typedef struct { const char *name; int dark, accent, wallpaper, icons; } ui_preset_t;
extern const ui_preset_t ui_presets[];
extern const int ui_preset_count;
extern uint32_t ui_accent;          /* chosen in Settings > Appearance */
#define UI_ACCENT   (ui_accent)
#define UI_GREEN    0x22C55E
#define UI_RED      0xEF4444
#define UI_ORANGE   0xFF9F0A

void ui_button(gfx_surface_t *s, int x, int y, int w, int h, const char *label, uint32_t bg, uint32_t fg, int hot);
int  ui_hit(int px, int py, int x, int y, int w, int h);
void ui_text_fit(gfx_surface_t *s, const ui_font_t *f, int x, int y, int maxw, const char *t, uint32_t c);   /* ends in "…" if too long */
/* A scroll bar along the right edge of an area of height `view` showing `content` pixels from
 * `scroll` on (drawn only when the content is longer). ui_scroll_drag turns a press or drag at
 * height py on the bar into the new scroll position; ui_scroll_clamp keeps one in range. */
void ui_scrollbar(gfx_surface_t *s, int x, int y, int view, int content, int scroll);
int  ui_scroll_drag(int py, int y, int view, int content);
int  ui_scroll_clamp(int scroll, int view, int content);
void ui_num(char *out, int64_t v);            /* appends a decimal number */
void ui_size(char *out, uint64_t bytes);      /* appends "12 KB" style */

/* A file chooser drawn over an app: a folder listing, a name field, Open/Save and Cancel. */
#include "uihost.h"
typedef struct {
    int active, saving;
    char dir[160];
    char name[64];
    uihost_entry_t ents[96];
    int n, scroll, sel;
    uint32_t last_click_ms;
    char result[224];          /* the chosen full path, once ui_filedlg_* returned 1 */
} ui_filedlg_t;
void ui_filedlg_open(ui_filedlg_t *d, int saving, const char *start_dir, const char *name);
void ui_filedlg_draw(ui_filedlg_t *d, gfx_surface_t *s, int x, int y, int w, int h);
int  ui_filedlg_press(ui_filedlg_t *d, int px, int py, int w, int h);   /* 1 chosen, -1 cancelled, 0 still open */
int  ui_filedlg_key(ui_filedlg_t *d, int key);                          /* same */
void ui_path_join(char *out, const char *dir, const char *name);
const char *ui_basename(const char *path);

/* Files as the desktop handles them (uifiles.c): kinds ("folder", "image", "pdf", "audio", "app", "web",
 * "text", "generic"), their icons (doc64_* / doc20_*), opening one in its app, moving or copying into a
 * folder (a free name is found: "name 2"; made gets where it went; 0 = done), deleting a folder with what
 * is in it, and the Trash (~/.Trash): deleting from the desktop moves things there. */
const char *ui_file_kind(const char *name, int is_dir);
const gfx_image_t *ui_file_icon(const char *name, int is_dir, int big);
void ui_file_open(const char *path, int is_dir);
int  ui_file_move(const char *src, const char *dir, int copy, char *made, int cap);
int  ui_file_delete(const char *path);
int  ui_file_trash(const char *path);
void ui_trash_dir(char *out);
int  ui_trash_items(void);
int  ui_trash_empty(void);
int  ui_trash_restore(const char *name);   /* Put Back: to the folder it came from */

#endif
