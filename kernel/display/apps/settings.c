#include "../uiapp.h"
#include "../uihost.h"
#include "string.h"
#include "memory.h"
#include "update.h"
#include "../ds.h"
#include "../ds_demo.h"
#include "../ds_glass.h"

/*
 * System Settings, laid out like macOS's: the account at the top of a sidebar, sections with
 * coloured icons below, and on the right grouped rows with switches and segmented controls.
 */

enum { S_NETWORK, S_APPEARANCE, S_ANIMATIONS, S_DESKTOP, S_DISPLAYS, S_MOUSE, S_USERS, S_GENERAL, S_SERVICES, S_UPDATE, S_PRIVACY, S_COUNT };
static const char *const sec_name[S_COUNT] = { "Network", "Appearance", "Animations", "Desktop & Dock", "Displays", "Mouse", "Users & Groups", "General", "Services", "Software Update", "Privacy" };
static const char *const sec_glyph[S_COUNT] = { "glyph_ethernet-port", "glyph_sun", "glyph_move", "glyph_layout-panel-top", "glyph_monitor",
                                                "glyph_mouse-pointer", "glyph_users", "glyph_info", "glyph_cpu", "glyph_refresh-ccw", "glyph_lock" };
static const uint32_t sec_color[S_COUNT] = { 0x2F80ED, 0x1F1F24, 0xF59E0B, 0x14B8A6, 0x3B82F6, 0x8E8E93, 0x8E8E93, 0x8E8E93, 0x8E8E93, 0x8E8E93, 0x3B82F6 };

#define SIDE 230

/* the terms of the update and package services (and of tOS itself): the texts are in the image, so they read offline */
static const char *const legal_label[3] = { "Terms", "Privacy", "EULA" };
static const char *const legal_full[3] = { "Terms of Service", "Privacy Policy", "End User Licence Agreement (EULA)" };
static const char *const legal_path[3] = { "/assets/legal/tos-terms.txt", "/assets/legal/tos-privacy.txt", "/assets/legal/tos-eula.txt" };

typedef struct {
    int sec;
    uihost_user_t users[12];
    int nusers;
    /* the add-user form */
    int adding, field, admin;
    char new_name[24], new_full[40], new_pw[32];
    int pending;                  /* waiting for the password dialog: 1 add user, 2 switch a service */
    char svc_name[24]; int svc_on;
    char msg[80];
    uint32_t last_sec;
    int scroll;                   /* Software Update's notes */
    int asked;                    /* checked for updates since the pane opened */
    char search[24];              /* typed into the sidebar's search field */
    int searching;
    int ahover, aprev;            /* Animations: the option the pointer is over, and the one it just left (id = animation * 8 + variant, or -1) */
    uint32_t ahover_ms, aprev_ms;
    uint32_t *pa, *pb;            /* two pictures a preview is drawn into, to fade between them */
} set_t;

/* ---- controls ---- */

static void sw(gfx_surface_t *s, int x, int y, int on)
{
    gfx_rrect(s, x, y, 40, 24, 12, on ? 0x34C759 : (ui_theme.dark ? 0x4A4B54 : 0xD9D9DE), 255);
    gfx_circle(s, on ? x + 28 : x + 12, y + 12, 10, 0xFFFFFF, 255);
}

static void segmented(gfx_surface_t *s, int x, int y, int w, const char *const *labels, int n, int sel)
{
    gfx_rrect(s, x, y, w, 28, 7, UI_CARD2, 255);
    int bw = w / n;
    gfx_rrect(s, x + 2 + sel * bw, y + 2, bw - 4, 24, 6, ui_theme.dark ? 0x5A5C66 : 0xFFFFFF, 255);
    for (int i = 0; i < n; i++) gfx_text_center(s, &ui_font_regular, x + i * bw, y + 5, bw, labels[i], UI_TEXT, 255);
}

static int group_top;             /* where the current grouped box began */

static void group(gfx_surface_t *s, int x, int y, int w, int rows)
{
    gfx_rrect(s, x, y, w, rows * 44, 10, UI_CARD, 255);
    for (int i = 1; i < rows; i++) gfx_hline(s, x + 14, y + i * 44, w - 28, UI_LINE, 255);
    group_top = y;
}

static void row_label(gfx_surface_t *s, int x, int y, int i, const char *label, const char *unused)
{
    (void)unused;
    gfx_text(s, &ui_font_regular, x + 14, y + i * 44 + 13, label, UI_TEXT, 255);
}

static void row_value(gfx_surface_t *s, int x, int w, int y, int i, const char *value)
{
    gfx_text(s, &ui_font_regular, x + w - 14 - gfx_text_width(&ui_font_regular, value), y + i * 44 + 13, value, UI_DIM, 255);
}

static const uint32_t accents[7] = { 0x3B82F6, 0xA855F7, 0xEC4899, 0xEF4444, 0xF97316, 0xEAB308, 0x22C55E };

/* does a section's name contain what was typed into the search field (any case) */
static int matches(const char *name, const char *q)
{
    if (!q[0]) return 1;
    for (const char *p = name; *p; p++) {
        int k = 0;
        while (q[k]) {
            char a = p[k], b = q[k];
            if (!a) return 0;
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
            k++;
        }
        if (!q[k]) return 1;
    }
    return 0;
}

static void put_ip(char *o, uint32_t ip) { for (int i = 0; i < 4; i++) { ui_num(o, (ip >> (8 * i)) & 255); if (i < 3) strcat(o, "."); } }

static void avatar(gfx_surface_t *s, int cx, int cy, int r, const char *name)
{
    gfx_circle(s, cx, cy, r, 0x8E8E93, 255);
    char in[2] = { name[0] >= 'a' && name[0] <= 'z' ? (char)(name[0] - 32) : name[0], 0 };
    const ui_font_t *f = r > 20 ? &ui_font_title : &ui_font_medium;
    gfx_text_center(s, f, cx - r, cy - f->line_h / 2 + 1, r * 2, in, 0xFFFFFF, 255);
}


/* ---- Animations ---- */

#define ANIM_TOP 148
#define ANIM_BLOCK 212
#define CARD_H 128
#define PREV_H 96
#define ANIM_CONTENT (ANIM_TOP + DS_ANIMS * ANIM_BLOCK + 20)
static const char *const anim_key[DS_ANIMS] = { "anim_page", "anim_select", "anim_card", "anim_get" };

/* the option under a point (content coordinates of the pane), or -1: animation * 8 + variant */
static int anim_card_at(set_t *st, int w, int lx, int ly)
{
    int px = SIDE + 1 + 28, pw = w - SIDE - 1 - 56;
    for (int an = 0; an < DS_ANIMS; an++) {
        int n = ds_anim_defs[an].n, cw = (pw - (n - 1) * 12) / n, cy = ANIM_TOP + an * ANIM_BLOCK + 46 - st->scroll;
        for (int v = 0; v < n; v++) if (ui_hit(lx, ly, px + v * (cw + 12), cy, cw, CARD_H)) return an * 8 + v;
    }
    return -1;
}

static int fade_of(set_t *st, int id, uint32_t now)
{
    if (id == st->ahover) { uint32_t d = now - st->ahover_ms; return d >= 150 ? 255 : (int)(d * 255 / 150); }
    if (id == st->aprev) { uint32_t d = now - st->aprev_ms; return d >= 110 ? 0 : 255 - (int)(d * 255 / 110); }
    return 0;
}

static void draw_anims(set_t *st, gfx_surface_t *s, int x, int y, int w)
{
    ds_prefs.mode = ui_theme.dark ? DS_DARK : DS_LIGHT;
    int px = x + 28, pw = w - 56;
    uint32_t now = uihost_ms();
    gfx_text(s, &ui_font_title, px, y + 18 - st->scroll, "Animations", UI_TEXT, 255);
    int gy = y + 64 - st->scroll;
    group(s, px, gy, pw, 1);
    row_label(s, px, gy, 0, "Reduce motion", 0);
    sw(s, px + pw - 54, gy + 10, ds_prefs.reduce_motion);
    gfx_text(s, &ui_font_small, px + 2, gy + 52, "Things stop moving and change with a quick fade instead.", UI_DIM, 255);
    if (!st->pa) { st->pa = malloc(260 * PREV_H * 4); st->pb = malloc(260 * PREV_H * 4); }
    if (!st->pa || !st->pb) return;
    for (int an = 0; an < DS_ANIMS; an++) {
        const ds_anim_def_t *df = &ds_anim_defs[an];
        int by = y + ANIM_TOP + an * ANIM_BLOCK - st->scroll;
        if (by > y + 700 || by + ANIM_BLOCK < y - 20) continue;
        gfx_text(s, &ui_font_medium, px, by, df->name, UI_TEXT, 255);
        gfx_text(s, &ui_font_small, px, by + 22, df->note, UI_DIM, 255);
        int n = df->n, cw = (pw - (n - 1) * 12) / n;
        if (cw > 260) cw = 260;
        for (int v = 0; v < n; v++) {
            int cx = px + v * (cw + 12), cy = by + 46, id = an * 8 + v;
            int sel = ds_anim_choice[an] == v, hot = id == st->ahover;
            gfx_rrect(s, cx, cy, cw, CARD_H, 12, UI_CARD, 255);
            if (sel) gfx_rrect_outline(s, cx - 1, cy - 1, cw + 2, CARD_H + 2, 13, UI_ACCENT, 255);
            else if (hot) gfx_rrect_outline(s, cx, cy, cw, CARD_H, 12, UI_DIM, 120);
            int pw2 = cw - 12;
            gfx_surface_t A, B;
            gfx_surface_init(&A, st->pa, pw2, PREV_H);
            gfx_fill(&A, 0, 0, pw2, PREV_H, ds_color(DS_C_SURFACE));
            ds_demo_draw(&A, an, v, 0, 0, pw2, PREV_H, ds_demo_poster_time(an));
            int fa = fade_of(st, id, now);
            if (fa > 0) {
                gfx_surface_init(&B, st->pb, pw2, PREV_H);
                gfx_fill(&B, 0, 0, pw2, PREV_H, ds_color(DS_C_SURFACE));
                uint32_t t0 = id == st->ahover ? st->ahover_ms : st->aprev_ms;
                ds_demo_draw(&B, an, v, 0, 0, pw2, PREV_H, (int)((now - t0 + (id == st->aprev ? 110 : 0)) % DS_DEMO_LOOP));
                for (int k = 0; k < pw2 * PREV_H; k++) {          /* the live demo fades in over the still picture */
                    uint32_t a1 = st->pa[k], b1 = st->pb[k];
                    uint32_t rb = (((a1 & 0xFF00FF) * (255 - fa) + (b1 & 0xFF00FF) * fa) / 255) & 0xFF00FF, gg = (((a1 & 0x00FF00) * (255 - fa) + (b1 & 0x00FF00) * fa) / 255) & 0x00FF00;
                    st->pa[k] = rb | gg;
                }
            }
            gfx_surface_t cl = *s;
            gfx_clip(&cl, cx + 6, cy + 6, pw2, PREV_H);
            ds_blit(&cl, &A, cx + 6, cy + 6);
            gfx_text_center(s, sel ? &ui_font_medium : &ui_font_regular, cx, cy + PREV_H + 14, cw, df->variant[v], sel ? UI_ACCENT : UI_TEXT, 255);
        }
    }
    gfx_text(s, &ui_font_small, px + 2, y + ANIM_TOP + DS_ANIMS * ANIM_BLOCK - 20 - st->scroll, "Point at an option to see it move. The previews are a little exaggerated.", UI_DIM, 255);
}

/* ---- sections ---- */

static void draw_section(uiapp_t *a, set_t *st, gfx_surface_t *s, int x, int y, int w)
{
    int px = x + 28, pw = w - 56;
    gfx_text(s, &ui_font_title, px, y + 18, sec_name[st->sec], UI_TEXT, 255);
    int gy = y + 64;
    char v[64];
    switch (st->sec) {
    case S_NETWORK: {
        uihost_net_t n;
        uihost_net(&n);
        group(s, px, gy, pw, 1);
        gfx_circle(s, px + 26, gy + 22, 12, 0x2F80ED, 255);
        gfx_blit(s, gfx_image("glyph_ethernet-port"), px + 18, gy + 14, 255);
        gfx_text(s, &ui_font_medium, px + 48, gy + 6, "Ethernet", UI_TEXT, 255);
        gfx_circle(s, px + 52, gy + 32, 4, n.up && n.ip ? 0x34C759 : 0x8E8E93, 255);
        gfx_text(s, &ui_font_small, px + 62, gy + 25, n.up && n.ip ? "Connected" : n.up ? "No address" : "Not connected", UI_DIM, 255);
        ui_button(s, px + pw - 110, gy + 8, 96, 28, "Details...", UI_CARD2, UI_TEXT, 0);
        gy += 64;
        group(s, px, gy, pw, 5);
        const char *lab[5] = { "IP Address", "Subnet Mask", "Router", "DNS Server", "MAC Address" };
        uint32_t vals[4] = { n.ip, n.netmask, n.gateway, n.dns };
        for (int i = 0; i < 5; i++) {
            row_label(s, px, gy, i, lab[i], 0);
            v[0] = 0;
            if (i < 4) { if (n.up) put_ip(v, vals[i]); else strcpy(v, "-"); }
            else for (int k = 0; k < 6; k++) { char c[4] = { "0123456789ABCDEF"[n.mac[k] >> 4], "0123456789ABCDEF"[n.mac[k] & 15], k < 5 ? ':' : 0, 0 }; strcat(v, c); }
            row_value(s, px, pw, gy, i, v);
        }
        break;
    }
    case S_APPEARANCE: {
        /* the themes: each one sets light or dark, accent, wallpaper and icons together */
        int cur = uihost_get("theme");
        gfx_text(s, &ui_font_small, px, gy - 4, "THEME", UI_DIM, 255);
        for (int k = 0; k < ui_preset_count; k++) {
            const ui_preset_t *t = &ui_presets[k];
            int bx = px + k * 128, by = gy + 16;
            uint32_t wa[3][2] = { { 0x302468, 0xE07A6E }, { 0x0B3A66, 0x2BB3C9 }, { 0x2A2C33, 0x5A5F6B } };
            gfx_rrect(s, bx - 3, by - 3, 118, 72, 11, cur == k ? UI_ACCENT : UI_BG, 255);
            gfx_surface_t cl = *s;
            gfx_clip(&cl, bx, by, 112, 66);
            gfx_gradient_v(&cl, bx, by, 112, 66, wa[t->wallpaper % 3][0], wa[t->wallpaper % 3][1]);
            gfx_rrect(s, bx + 14, by + 12, 84, 40, 6, t->dark ? 0x2C2E37 : 0xFFFFFF, 255);
            gfx_rrect(s, bx + 14, by + 12, 84, 10, 6, t->dark ? 0x3A3C46 : 0xE3E3E8, 255);
            gfx_circle(s, bx + 22, by + 17, 2, accents[t->accent], 255);
            gfx_rrect(s, bx + 22, by + 30, 40, 5, 2, accents[t->accent], 255);
            int keep = gfx_icon_pack();
            gfx_set_icon_pack(t->icons);
            gfx_blit_scaled(s, gfx_image("icon48_files"), bx + 70, by + 28, 22, 22, 255);
            gfx_set_icon_pack(keep);
            gfx_text_center(s, &ui_font_small, bx, by + 74, 112, t->name, UI_TEXT, 255);
        }
        /* the user's own themes (~/.themes/NAME/theme.conf) */
        int un = uihost_user_themes(), ucur = uihost_get("usertheme");
        if (un > 0) {
            for (int k = 0; k < un; k++) ui_button(s, px + k * 118, gy + 112, 110, 26, uihost_user_theme_name(k), k == ucur ? UI_ACCENT : UI_CARD2, k == ucur ? 0xFFFFFF : UI_TEXT, 0);
        } else gfx_text(s, &ui_font_small, px, gy + 118, "Your own themes: a folder with a theme.conf in .themes in your home folder", UI_DIM, 255);
        gy += 150;
        group(s, px, gy, pw, 5);
        row_label(s, px, gy, 0, "Appearance", 0);
        int dark = uihost_get("dark");
        static const char *const ap[2] = { "Light", "Dark" };
        segmented(s, px + pw - 214, gy + 8, 200, ap, 2, dark);
        row_label(s, px, gy, 1, "Accent colour", 0);
        int ac = uihost_get("accent");
        for (int k = 0; k < 7; k++) gfx_circle(s, px + pw - 190 + k * 26, gy + 44 + 22, 8, accents[k], 255);
        if (ac >= 0 && ac < 7) gfx_rrect_outline(s, px + pw - 190 + ac * 26 - 11, gy + 44 + 11, 22, 22, 11, UI_TEXT, 200);
        row_label(s, px, gy, 2, "Icons", 0);
        static const char *const ic[2] = { "WhiteSur", "Classic" };
        segmented(s, px + pw - 214, gy + 88 + 8, 200, ic, 2, uihost_get("icons"));
        row_label(s, px, gy, 3, "Dark from 19:00 to 07:00", 0);
        sw(s, px + pw - 54, gy + 132 + 10, uihost_get("auto_dark"));
        row_label(s, px, gy, 4, "Window shadows", 0);
        sw(s, px + pw - 54, gy + 176 + 10, uihost_get("shadows"));
        break;
    }
    case S_DESKTOP: {
        int wp = uihost_get("wallpaper");
        static const char *wn[4] = { "Dusk", "Ocean", "Graphite", "Picture..." };
        static const uint32_t wa[3][2] = { { 0x302468, 0xE07A6E }, { 0x0B3A66, 0x2BB3C9 }, { 0x2A2C33, 0x5A5F6B } };
        gfx_text(s, &ui_font_small, px, gy - 4, "WALLPAPER OF THIS SPACE", UI_DIM, 255);
        for (int i = 0; i < 4; i++) {
            int bx = px + i * 128, by = gy + 16;
            gfx_rrect(s, bx - 3, by - 3, 118, 72, 11, wp == i ? UI_ACCENT : UI_BG, 255);
            gfx_surface_t t = *s;
            gfx_clip(&t, bx, by, 112, 66);
            if (i < 3) gfx_gradient_v(&t, bx, by, 112, 66, wa[i][0], wa[i][1]);
            else { gfx_fill(&t, bx, by, 112, 66, UI_CARD2); gfx_blit(s, gfx_image("doc64_image"), bx + 24, by + 1, 255); }
            gfx_text_center(s, &ui_font_small, bx, by + 74, 112, wn[i], UI_TEXT, 255);
        }
        gy += 120;
        group(s, px, gy, pw, 2);
        row_label(s, px, gy, 0, "Magnification", 0);
        sw(s, px + pw - 54, gy + 10, uihost_get("dock_magnify"));
        row_label(s, px, gy, 1, "Show indicators for open apps", 0);
        sw(s, px + pw - 54, gy + 44 + 10, uihost_get("indicators"));
        ui_button(s, px + pw - 130, gy + 2 * 44 + 18, 130, 30, "Reset Dock", UI_CARD2, UI_TEXT, 0);
        gfx_text(s, &ui_font_small, px + 2, gy + 2 * 44 + 26, "Drag icons to put them in another order or take them out.", UI_DIM, 255);
        break;
    }
    case S_DISPLAYS: {
        static const int rw[5] = { 1024, 1280, 1366, 1600, 1920 }, rh[5] = { 768, 720, 768, 900, 1080 };
        int cw = uihost_get("width"), ch = uihost_get("height");
        /* a picture of the display */
        gfx_rrect(s, px + pw / 2 - 90, gy, 180, 110, 8, 0x111114, 255);
        gfx_rrect(s, px + pw / 2 - 84, gy + 6, 168, 98, 5, 0x3B5BDB, 255);
        gfx_fill(s, px + pw / 2 - 12, gy + 110, 24, 14, 0x9A9AA0);
        gfx_rrect(s, px + pw / 2 - 40, gy + 124, 80, 6, 3, 0x9A9AA0, 255);
        v[0] = 0; ui_num(v, cw); strcat(v, " x "); ui_num(v, ch);
        gfx_text_center(s, &ui_font_medium, px, gy + 140, pw, v, UI_TEXT, 255);
        gy += 176;
        group(s, px, gy, pw, 5);
        for (int i = 0; i < 5; i++) {
            v[0] = 0; ui_num(v, rw[i]); strcat(v, " x "); ui_num(v, rh[i]);
            if (i == 1) strcat(v, "  (default)");
            row_label(s, px, gy, i, v, 0);
            if (cw == rw[i] && ch == rh[i]) gfx_text(s, &ui_font_medium, px + pw - 30, gy + i * 44 + 12, "\xE2\x9C\x93", UI_ACCENT, 255);
        }
        break;
    }
    case S_MOUSE: {
        group(s, px, gy, pw, 1);
        row_label(s, px, gy, 0, "Tracking speed", 0);
        static const char *const sp[3] = { "Slow", "Normal", "Fast" };
        segmented(s, px + pw - 254, gy + 8, 240, sp, 3, uihost_get("mouse_speed"));
        break;
    }
    case S_USERS: {
        st->nusers = uihost_users(st->users, 12);
        group(s, px, gy, pw, st->nusers ? st->nusers : 1);
        for (int i = 0; i < st->nusers; i++) {
            avatar(s, px + 30, gy + i * 44 + 22, 15, st->users[i].name);
            gfx_text(s, &ui_font_medium, px + 56, gy + i * 44 + 5, st->users[i].full, UI_TEXT, 255);
            gfx_text(s, &ui_font_small, px + 56, gy + i * 44 + 24, st->users[i].uid == 0 ? "System administrator" : st->users[i].admin ? "Admin" : "Standard", UI_DIM, 255);
            if (st->users[i].current) row_value(s, px, pw, gy, i, "You");
        }
        gy += (st->nusers ? st->nusers : 1) * 44 + 16;
        if (!st->adding) ui_button(s, px + pw - 130, gy, 130, 30, "Add User...", UI_CARD2, UI_TEXT, 0);
        else {
            group(s, px, gy, pw, 4);
            const char *lab[3] = { "Full name", "Account name", "Password" };
            char *val[3] = { st->new_full, st->new_name, st->new_pw };
            for (int i = 0; i < 3; i++) {
                row_label(s, px, gy, i, lab[i], 0);
                int fx = px + 160, fw = pw - 174;
                gfx_rrect(s, fx, gy + i * 44 + 8, fw, 28, 6, UI_FIELD, 255);
                if (st->field == i) gfx_rrect_outline(s, fx - 1, gy + i * 44 + 7, fw + 2, 30, 7, UI_ACCENT, 255);
                if (i == 2) { for (int k = 0; k < (int)strlen(val[i]) && k < 30; k++) gfx_circle(s, fx + 14 + k * 11, gy + i * 44 + 22, 3, UI_TEXT, 255); }
                else gfx_text(s, &ui_font_regular, fx + 10, gy + i * 44 + 13, val[i], UI_TEXT, 255);
            }
            row_label(s, px, gy, 3, "Allow this user to administer the computer", 0);
            sw(s, px + pw - 54, gy + 3 * 44 + 10, st->admin);
            gy += 4 * 44 + 12;
            ui_button(s, px + pw - 236, gy, 100, 30, "Cancel", UI_CARD2, UI_TEXT, 0);
            ui_button(s, px + pw - 126, gy, 126, 30, "Create User", UI_ACCENT, 0xFFFFFF, 0);
        }
        if (st->msg[0]) gfx_text(s, &ui_font_small, px, gy + 8, st->msg, UI_DIM, 255);
        break;
    }
    case S_SERVICES: {
        uihost_service_t sv[8];
        int n = uihost_services(sv, 8);
        if (!n) {
            gfx_text(s, &ui_font_regular, px, gy + 8, "No services are installed. Packages bring them (tpkg look).", UI_DIM, 255);
        } else {
            group(s, px, gy, pw, n);
            for (int i = 0; i < n; i++) {
                gfx_text(s, &ui_font_medium, px + 14, gy + i * 44 + 5, sv[i].name, UI_TEXT, 255);
                gfx_text(s, &ui_font_small, px + 14, gy + i * 44 + 24, sv[i].desc, UI_DIM, 255);
                row_value(s, px, pw - 56, gy, i, sv[i].running ? "Running" : "Stopped");
                sw(s, px + pw - 54, gy + i * 44 + 10, sv[i].running && sv[i].enabled);
            }
            gy += n * 44 + 12;
            gfx_text(s, &ui_font_small, px, gy, "On: starts now and whenever tOS starts. Off: stops it and keeps it from starting.", UI_DIM, 255);
        }
        if (st->msg[0]) gfx_text(s, &ui_font_small, px, gy + 24, st->msg, UI_DIM, 255);
        break;
    }
    case S_PRIVACY: {
        group(s, px, gy, pw, 3);
        for (int i = 0; i < 3; i++) {
            row_label(s, px, gy, i, legal_full[i], 0);
            ui_button(s, px + pw - 14 - 80, gy + i * 44 + 8, 80, 28, "Read", UI_CARD2, UI_TEXT, 0);
        }
        gy += 3 * 44 + 18;
        ui_text_fit(s, &ui_font_regular, px, gy, pw, "tOS needs no account and collects nothing beyond the", UI_DIM);
        ui_text_fit(s, &ui_font_regular, px, gy + 22, pw, "technical record of update and package requests.", UI_DIM);
        {
            uint8_t *rec = 0; uint32_t rl = 0;
            char line[80] = "Live environment: it is asked again each time.";
            if (uihost_read("/etc/tos-terms-accepted", &rec, &rl) == 0 && rec) {
                strcpy(line, "You accepted these when you installed tOS: ");
                int o = (int)strlen(line);
                for (uint32_t i = 0; i < rl && rec[i] != '\n' && o < 78; i++) line[o++] = (char)rec[i];
                line[o] = 0;
                free(rec);
            }
            ui_text_fit(s, &ui_font_regular, px, gy + 44, pw, line, UI_DIM);
        }
        ui_text_fit(s, &ui_font_regular, px, gy + 76, pw, "Online: artfical.com/legal/tos", UI_DIM);
        a->dirty = 0;
        break;
    }
    case S_GENERAL: {
        gfx_blit_scaled(s, gfx_image("icon48_launcher"), px + pw / 2 - 36, gy, 72, 72, 255);
        gfx_text_center(s, &ui_font_huge, px, gy + 76, pw, uihost_system_name(), UI_TEXT, 255);
        gy += 150;
        group(s, px, gy, pw, 4);
        uint32_t tot, used;
        uihost_memory(&tot, &used);
        row_label(s, px, gy, 0, "Name", 0);         row_value(s, px, pw, gy, 0, uihost_hostname());
        v[0] = 0; ui_size(v, (uint64_t)tot * 1024); strcat(v, " ("); ui_size(v, (uint64_t)used * 1024); strcat(v, " in use)");
        row_label(s, px, gy, 1, "Memory", 0);       row_value(s, px, pw, gy, 1, v);
        v[0] = 0; ui_num(v, uihost_get("width")); strcat(v, " x "); ui_num(v, uihost_get("height"));
        row_label(s, px, gy, 2, "Display", 0);      row_value(s, px, pw, gy, 2, v);
        uint32_t up = uihost_ms() / 1000;
        v[0] = 0; ui_num(v, up / 3600); strcat(v, " h "); ui_num(v, up / 60 % 60); strcat(v, " min");
        row_label(s, px, gy, 3, "Uptime", 0);       row_value(s, px, pw, gy, 3, v);
        a->dirty = 0;
        break;
    }
    }
}

/* ---- Software Update ---- */

static void mb(char *o, uint32_t bytes)
{
    uint32_t tenths = bytes / 100000;
    ui_num(o, tenths / 10);
    char d[4] = { '.', (char)('0' + tenths % 10), 0 };
    strcat(o, d);
    strcat(o, " MB");
}

/* a speed: below a tenth of a megabyte a second it reads in KB, not as "0.0 MB/s" */
static void rate(char *o, uint32_t bps)
{
    if (bps >= 100000) { mb(o, bps); return; }
    ui_num(o, bps / 1000);
    strcat(o, " KB");
}

static void draw_update(uiapp_t *a, set_t *st, gfx_surface_t *s, int px, int gy, int pw, int ph)
{
    const update_info_t *u = uihost_update_status();
    if (!st->asked) { st->asked = 1; if (u->state == UPD_IDLE || u->state == UPD_ERROR) uihost_update_check(); }
    char v[160];
    /* the card at the top: what this computer runs and what there is (one block, no rule:
     * the build line under the title would sit on it) */
    gfx_rrect(s, px, gy, pw, 88, 10, UI_CARD, 255);
    gfx_blit(s, gfx_image("rec_install"), px + 16, gy + 12, 255);
    int tx = px + 96, ty = gy + 18;
    if (u->state == UPD_AVAILABLE || u->state == UPD_DOWNLOADING || u->state == UPD_READY) {
        ui_text_fit(s, &ui_font_medium, tx, ty, pw - 96 - 16, u->title[0] ? u->title : "A tOS update is available", UI_TEXT);
        v[0] = 0; strcat(v, "Build "); ui_num(v, u->latest); strcat(v, " \xC2\xB7 "); strcat(v, u->date);
        strcat(v, " \xC2\xB7 "); mb(v, u->ksize + u->isize);
        if (u->behind > 1) { strcat(v, " \xC2\xB7 "); ui_num(v, u->behind); strcat(v, " updates"); }
        ui_text_fit(s, &ui_font_small, tx, ty + 22, pw - 96 - 16, v, UI_DIM);
    } else {
        v[0] = 0; strcat(v, "tOS "); strcat(v, uihost_version()); strcat(v, " (build "); ui_num(v, uihost_build()); strcat(v, ")");
        ui_text_fit(s, &ui_font_medium, tx, ty, pw - 96 - 16, v, UI_TEXT);
    }
    int by = gy + 54, bx = px + pw - 150;
    switch (u->state) {
    case UPD_CHECKING: case UPD_IDLE: {
        int ph2 = (int)(uihost_ms() / 90 % 12);
        for (int k = 0; k < 12; k++) {
            int ang = k * 30, al = 40 + ((k - ph2 + 12) % 12) * 18;
            gfx_circle(s, tx + 8 + gfx_sin(ang) * 7 / 4096, by + 10 - gfx_cos(ang) * 7 / 4096, 2, UI_DIM, al > 255 ? 255 : al);
        }
        gfx_text(s, &ui_font_regular, tx + 24, by + 2, "Checking for updates\xE2\x80\xA6", UI_DIM, 255);
        break;
    }
    case UPD_UPTODATE:
        gfx_text(s, &ui_font_regular, tx, by + 2, "tOS is up to date.", UI_DIM, 255);
        ui_button(s, bx, by - 4, 136, 28, "Check Now", UI_CARD2, UI_TEXT, 0);
        break;
    case UPD_AVAILABLE:
        ui_text_fit(s, &ui_font_regular, tx, by + 2, bx - tx - 12, u->far ? "This computer is far behind: update it." : "Installs while restarting.", u->far ? UI_ORANGE : UI_DIM);
        ui_button(s, bx, by - 4, 136, 28, "Update Now", UI_ACCENT, 0xFFFFFF, 0);
        break;
    case UPD_DOWNLOADING: {
        int bw = pw - 96 - 24;
        gfx_rrect(s, tx, by, bw, 6, 3, UI_LINE, 255);
        int fw = u->total ? (int)((uint64_t)bw * u->got / u->total) : 0;
        if (fw > 6) gfx_rrect(s, tx, by, fw, 6, 3, UI_ACCENT, 255);
        v[0] = 0; mb(v, u->got); strcat(v, " of "); mb(v, u->total);
        if (u->speed) {
            strcat(v, " \xE2\x80\x94 "); rate(v, u->speed); strcat(v, "/s \xE2\x80\x94 about ");
            uint32_t left = (u->total - u->got) / (u->speed ? u->speed : 1);
            if (left < 60) { ui_num(v, left); strcat(v, " seconds"); } else { ui_num(v, left / 60 + 1); strcat(v, " minutes"); }
        }
        ui_text_fit(s, &ui_font_small, tx, by + 12, pw - 96 - 24, v, UI_DIM);
        break;
    }
    case UPD_READY:
        ui_text_fit(s, &ui_font_regular, tx, by + 2, bx - tx - 12, "Restart to finish installing the update.", UI_DIM);
        ui_button(s, bx, by - 4, 136, 28, "Restart Now", UI_ACCENT, 0xFFFFFF, 0);
        break;
    case UPD_ERROR:
        ui_text_fit(s, &ui_font_regular, tx, by + 2, bx - tx - 12, u->err[0] ? u->err : "Software Update failed.", UI_RED);
        ui_button(s, bx, by - 4, 136, 28, "Try Again", UI_CARD2, UI_TEXT, 0);
        break;
    case UPD_LIVE:
        ui_text_fit(s, &ui_font_regular, tx, by + 2, pw - 96 - 16, "Software Update works once tOS is installed, not in the live environment.", UI_DIM);
        break;
    }
    /* the terms of the update and package services: the texts in the image (offline), and where they are online */
    {
        int ly = gy + ph - 34;
        gfx_text(s, &ui_font_small, px, ly + 5, "Legal", UI_DIM, 255);
        for (int i = 0; i < 3; i++) ui_button(s, px + 56 + i * 96, ly, 88, 24, legal_label[i], UI_CARD2, UI_TEXT, 0);
        int uw = gfx_text_width(&ui_font_small, "artfical.com/legal");
        if (px + 56 + 3 * 96 + uw + 8 < px + pw) gfx_text(s, &ui_font_small, px + pw - uw, ly + 5, "artfical.com/legal", UI_DIM, 255);
    }
    /* what is new: one line per app here, the full notes in a window of their own */
    if (u->state != UPD_AVAILABLE && u->state != UPD_DOWNLOADING && u->state != UPD_READY) return;
    int top = gy + 104;
    gfx_text(s, &ui_font_medium, px, top, "What\xE2\x80\x99s New", UI_TEXT, 255);
    ui_button(s, px + pw - 190, top - 6, 190, 28, "Show Release Notes\xE2\x80\xA6", UI_CARD2, UI_TEXT, 0);
    int y = top + 34, rows = 0;
    for (int i = 0; i < u->nnotes && y < gy + ph - 40; i++) {
        const update_note_t *n = &u->notes[i];
        if (i && !strcmp(u->notes[i - 1].app, n->app) && u->notes[i - 1].build == n->build) continue;
        char key[32] = "icon48_";
        strcat(key, n->icon);
        const gfx_image_t *ic = gfx_image(key);
        if (!ic) ic = gfx_image("icon48_settings");
        gfx_blit_scaled(s, ic, px, y, 26, 26, 255);
        gfx_text(s, &ui_font_medium, px + 36, y + 1, n->app, UI_TEXT, 255);
        ui_text_fit(s, &ui_font_small, px + 36, y + 20, pw - 36, n->text, UI_DIM);
        y += 46;
        rows++;
    }
    (void)rows;
    (void)a;
}

static void s_draw(uiapp_t *a, gfx_surface_t *s, int x, int y, int w, int h)
{
    set_t *st = a->st;
    /* the sidebar */
    gfx_fill(s, x, y, SIDE, h, UI_SIDEBAR);
    gfx_rrect(s, x + 12, y + 12, SIDE - 24, 28, 7, ui_theme.dark ? 0x2E2F37 : 0xDEDEE3, 255);
    if (st->searching) gfx_rrect_outline(s, x + 11, y + 11, SIDE - 22, 30, 8, UI_ACCENT, 255);
    gfx_blit_tinted(s, gfx_image("glyph_search"), x + 20, y + 18, UI_DIM, 255);
    if (st->search[0] || st->searching) {
        int tw = gfx_text(s, &ui_font_regular, x + 42, y + 17, st->search, UI_TEXT, 255);
        if (st->searching && (uihost_ms() / 500) % 2 == 0) gfx_fill(s, x + 43 + tw, y + 17, 2, 18, UI_TEXT);
    } else gfx_text(s, &ui_font_regular, x + 42, y + 17, "Search", UI_DIM, 255);
    uihost_user_t me = { "user", "User", 0, 0, 1 };
    uihost_user_t us[12];
    int nu = uihost_users(us, 12);
    for (int i = 0; i < nu; i++) if (us[i].current) me = us[i];
    avatar(s, x + 36, y + 76, 22, me.name);
    gfx_text(s, &ui_font_medium, x + 68, y + 60, me.full, UI_TEXT, 255);
    gfx_text(s, &ui_font_small, x + 68, y + 80, "Local account", UI_DIM, 255);
    for (int i = 0; i < S_COUNT; i++) {
        int ry = y + 116 + i * 34;
        if (i == st->sec) gfx_rrect(s, x + 8, ry, SIDE - 16, 30, 7, UI_ACCENT, 255);
        gfx_rrect(s, x + 16, ry + 4, 22, 22, 6, sec_color[i], 255);
        const gfx_image_t *g = gfx_image(sec_glyph[i]);
        if (g) gfx_blit_scaled(s, g, x + 19, ry + 7, 16, 16, 255);
        int hit = matches(sec_name[i], st->search);
        gfx_text(s, &ui_font_regular, x + 48, ry + 6, sec_name[i], i == st->sec ? 0xFFFFFF : UI_TEXT, hit ? 255 : 90);
    }
    gfx_fill(s, x + SIDE, y, 1, h, UI_LINE);
    gfx_fill(s, x + SIDE + 1, y, w - SIDE - 1, h, UI_BG);
    gfx_surface_t c = *s;
    gfx_clip(&c, x + SIDE + 1, y, w - SIDE - 1, h);
    if (st->sec == S_UPDATE) draw_update(a, st, &c, x + SIDE + 1 + 28, y + 64, w - SIDE - 1 - 56, h - 64);
    else if (st->sec == S_ANIMATIONS) draw_anims(st, &c, x + SIDE + 1, y, w - SIDE - 1);
    else draw_section(a, st, &c, x + SIDE + 1, y, w - SIDE - 1);
}

static void s_init(uiapp_t *a, const char *arg)
{
    set_t *st = a->st;
    st->ahover = st->aprev = -1;
    st->sec = arg && !strcmp(arg, "animations") ? S_ANIMATIONS : arg && !strcmp(arg, "network") ? S_NETWORK : arg && !strcmp(arg, "update") ? S_UPDATE : arg && !strcmp(arg, "privacy") ? S_PRIVACY : S_APPEARANCE;
}

static void s_press(uiapp_t *a, int lx, int ly, int b)
{
    (void)b;
    set_t *st = a->st;
    a->dirty = 1;
    if (lx < SIDE) {
        if (ui_hit(lx, ly, 12, 12, SIDE - 24, 28)) { st->searching = 1; return; }
        st->searching = 0;
        int i = (ly - 116) / 34;
        if (ly >= 116 && i >= 0 && i < S_COUNT) { st->sec = i; st->search[0] = 0; st->adding = 0; st->msg[0] = 0; st->asked = 0; st->scroll = 0; }
        return;
    }
    st->searching = 0;
    int px = SIDE + 1 + 28, pw = a->w - SIDE - 1 - 56, gy = 64;
    switch (st->sec) {
    case S_UPDATE: {
        const update_info_t *u = uihost_update_status();
        if (ui_hit(lx, ly, px + pw - 190, gy + 98, 190, 28) && (u->state == UPD_AVAILABLE || u->state == UPD_DOWNLOADING || u->state == UPD_READY))
            uihost_open("updatenotes", 0);
        for (int i = 0; i < 3; i++) if (ui_hit(lx, ly, px + 56 + i * 96, a->h - 34, 88, 24)) uihost_open("notepad", legal_path[i]);
        if (ui_hit(lx, ly, px + pw - 150, gy + 50, 136, 28)) {
            if (u->state == UPD_AVAILABLE) uihost_update_download();
            else if (u->state == UPD_READY) uihost_update_restart();
            else if (u->state == UPD_UPTODATE || u->state == UPD_ERROR) uihost_update_check();
        }
        break;
    }
    case S_PRIVACY:
        for (int i = 0; i < 3; i++) if (ui_hit(lx, ly, px + pw - 14 - 80, gy + i * 44 + 8, 80, 28)) uihost_open("notepad", legal_path[i]);
        break;
    case S_NETWORK:
        if (ui_hit(lx, ly, px + pw - 110, gy + 8, 96, 28)) uihost_open("netmon", 0);
        break;
    case S_ANIMATIONS: {
        if (ui_hit(lx, ly, px + pw - 54, gy + 10 - st->scroll, 40, 24)) uihost_set("reduce_motion", !uihost_get("reduce_motion"));
        int id = anim_card_at(st, a->w, lx, ly);
        if (id >= 0) uihost_set(anim_key[id / 8], id % 8);
        break;
    }
    case S_APPEARANCE:
        for (int k = 0; k < ui_preset_count; k++) if (ui_hit(lx, ly, px + k * 128, gy + 16, 112, 66)) uihost_set("theme", k);
        for (int k = 0; k < uihost_user_themes(); k++) if (ui_hit(lx, ly, px + k * 118, gy + 112, 110, 26)) uihost_set("usertheme", k);
        gy += 150;
        if (ui_hit(lx, ly, px + pw - 214, gy + 8, 200, 28)) uihost_set("dark", lx >= px + pw - 114);
        for (int k = 0; k < 7; k++) if (ui_hit(lx, ly, px + pw - 190 + k * 26 - 11, gy + 44 + 11, 22, 22)) uihost_set("accent", k);
        if (ui_hit(lx, ly, px + pw - 214, gy + 88 + 8, 200, 28)) uihost_set("icons", lx >= px + pw - 114);
        if (ui_hit(lx, ly, px + pw - 54, gy + 132 + 10, 40, 24)) uihost_set("auto_dark", !uihost_get("auto_dark"));
        if (ui_hit(lx, ly, px + pw - 54, gy + 176 + 10, 40, 24)) uihost_set("shadows", !uihost_get("shadows"));
        break;
    case S_DESKTOP:
        for (int i = 0; i < 4; i++)
            if (ui_hit(lx, ly, px + i * 128, gy + 16, 112, 66)) {
                if (i < 3) uihost_set("wallpaper", i);
                else uihost_open("files", 0);              /* pick a picture there: "Wallpaper" */
            }
        if (ui_hit(lx, ly, px + pw - 54, gy + 120 + 10, 40, 24)) uihost_set("dock_magnify", !uihost_get("dock_magnify"));
        if (ui_hit(lx, ly, px + pw - 54, gy + 120 + 44 + 10, 40, 24)) uihost_set("indicators", !uihost_get("indicators"));
        if (ui_hit(lx, ly, px + pw - 130, gy + 120 + 2 * 44 + 18, 130, 30)) uihost_set("dock_reset", 1);
        break;
    case S_DISPLAYS: {
        int row = (ly - (gy + 176)) / 44;
        if (ly >= gy + 176 && row >= 0 && row < 5) uihost_set("resolution", row);
        break;
    }
    case S_MOUSE:
        if (ui_hit(lx, ly, px + pw - 254, gy + 8, 240, 28)) uihost_set("mouse_speed", (lx - (px + pw - 254)) / 80);
        break;
    case S_SERVICES: {
        uihost_service_t sv[8];
        int n = uihost_services(sv, 8);
        for (int i = 0; i < n; i++)
            if (ui_hit(lx, ly, px + pw - 54, gy + i * 44 + 10, 40, 24)) {
                strcpy(st->svc_name, sv[i].name);
                st->svc_on = !(sv[i].running && sv[i].enabled);
                st->pending = 2; st->msg[0] = 0;
                uihost_authorize(st->svc_on ? "start a service" : "stop a service");
            }
        break;
    }
    case S_USERS: {
        int top = gy + (st->nusers ? st->nusers : 1) * 44 + 16;
        if (!st->adding) {
            if (ui_hit(lx, ly, px + pw - 130, top, 130, 30)) {
                st->adding = 1; st->field = 0; st->admin = 0;
                st->new_name[0] = st->new_full[0] = st->new_pw[0] = 0; st->msg[0] = 0;
            }
        } else {
            for (int i = 0; i < 3; i++) if (ui_hit(lx, ly, px + 160, top + i * 44 + 8, pw - 174, 28)) st->field = i;
            if (ui_hit(lx, ly, px + pw - 54, top + 3 * 44 + 10, 40, 24)) st->admin = !st->admin;
            int by = top + 4 * 44 + 12;
            if (ui_hit(lx, ly, px + pw - 236, by, 100, 30)) st->adding = 0;
            else if (ui_hit(lx, ly, px + pw - 126, by, 126, 30)) {
                if (!st->new_name[0] || !st->new_pw[0]) strcpy(st->msg, "An account name and a password are needed.");
                else { st->pending = 1; uihost_authorize("add a user"); }
            }
        }
        break;
    }
    }
}

static void s_key(uiapp_t *a, int k)
{
    set_t *st = a->st;
    if (st->searching) {
        int n = (int)strlen(st->search);
        if (k == 27) { st->searching = 0; st->search[0] = 0; }
        else if (k == '\n') st->searching = 0;
        else if (k == '\b') { if (n) st->search[n - 1] = 0; }
        else if (k >= 32 && k < 127 && n < (int)sizeof(st->search) - 1) { st->search[n] = (char)k; st->search[n + 1] = 0; }
        /* the first section that matches opens as you type */
        for (int i = 0; i < S_COUNT; i++)
            if (st->search[0] && matches(sec_name[i], st->search)) { if (st->sec != i) { st->sec = i; st->adding = 0; st->msg[0] = 0; st->asked = 0; } break; }
        a->dirty = 1;
        return;
    }
    if (st->sec == S_USERS && st->adding) {
        char *f = st->field == 0 ? st->new_full : st->field == 1 ? st->new_name : st->new_pw;
        int cap = st->field == 0 ? 39 : st->field == 1 ? 23 : 31;
        int n = (int)strlen(f);
        if (k == '\t' || k == '\n') st->field = (st->field + 1) % 3;
        else if (k == '\b') { if (n) f[n - 1] = 0; }
        else if (k > 32 && k < 127 && n < cap) { f[n] = (char)(st->field == 1 && k >= 'A' && k <= 'Z' ? k + 32 : k); f[n + 1] = 0; }
        else if (k == ' ' && st->field == 0 && n < cap) { f[n] = ' '; f[n + 1] = 0; }
    } else if (k == UI_KEY_DOWN && st->sec + 1 < S_COUNT) st->sec++;
    else if (k == UI_KEY_UP && st->sec > 0) st->sec--;
    a->dirty = 1;
}

static int s_tick(uiapp_t *a)
{
    set_t *st = a->st;
    if (st->pending) {
        int r = uihost_authorized();
        if (r == 0) return 0;
        if (r > 0 && st->pending == 2) {
            int rc = uihost_service_set(st->svc_name, st->svc_on);
            strcpy(st->msg, rc == 0 ? (st->svc_on ? "Service started." : "Service stopped.") : "That did not work (service log has details).");
        } else if (r > 0) {
            int rc = uihost_add_user(st->new_name, st->new_pw, st->new_full[0] ? st->new_full : st->new_name, st->admin);
            strcpy(st->msg, rc == 0 ? "User created." : "Could not create that user (is the name taken?).");
            if (rc == 0) st->adding = 0;
        } else strcpy(st->msg, "Not authorised.");
        memset(st->new_pw, 0, sizeof(st->new_pw));
        st->pending = 0;
        return 1;
    }
    if (st->sec == S_ANIMATIONS && (st->ahover >= 0 || (st->aprev >= 0 && uihost_ms() - st->aprev_ms < 130))) return 1;     /* a preview is playing or fading */
    if (st->searching) {
        uint32_t half = uihost_ms() / 500;
        if (half != st->last_sec) { st->last_sec = half; return 1; }
    }
    if (st->sec == S_UPDATE) {
        const update_info_t *u = uihost_update_status();
        if (u->state == UPD_CHECKING || u->state == UPD_DOWNLOADING || u->state == UPD_IDLE) return 1;
        static int was;
        if (u->state != was) { was = u->state; return 1; }
        return 0;
    }
    if (st->sec == S_GENERAL || st->sec == S_NETWORK || st->sec == S_SERVICES) {
        uint32_t sec = uihost_ms() / 1000;
        if (sec != st->last_sec) { st->last_sec = sec; return 1; }
    }
    return 0;
}

static void s_hover(uiapp_t *a, int x, int y)
{
    set_t *st = a->st;
    int id = (x < 0 || st->sec != S_ANIMATIONS) ? -1 : anim_card_at(st, a->w, x, y);
    if (id == st->ahover) return;
    st->aprev = st->ahover; st->aprev_ms = uihost_ms();
    st->ahover = id; st->ahover_ms = uihost_ms();
    a->dirty = 1;
}

static void s_wheel(uiapp_t *a, int d)
{
    set_t *st = a->st;
    if (st->sec == S_ANIMATIONS) {
        st->scroll -= d * 40;
        int max = ANIM_CONTENT - a->h;
        if (st->scroll > max) st->scroll = max;
        if (st->scroll < 0) st->scroll = 0;
        a->dirty = 1;
        return;
    }
    if (st->sec != S_UPDATE) return;
    st->scroll -= d * 40;
    int max = (int)st->last_sec - 300;
    if (st->scroll > max) st->scroll = max;
    if (st->scroll < 0) st->scroll = 0;
    a->dirty = 1;
}

const uiapp_class_t app_settings = {
    "settings", "System Settings", "settings", 820, 540, 0, sizeof(set_t),
    s_init, s_draw, s_press, 0, 0, s_key, s_wheel, s_tick, 0,
    0, 0, 0,
    s_hover,
    0, 0, 0,
};
