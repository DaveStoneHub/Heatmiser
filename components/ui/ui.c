/* SPDX-License-Identifier: Apache-2.0 */
/* Screens, shared widgets, popups, the refresh timers and blanking. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ui_internal.h"

static const ui_screen_ops_t *const s_ops[UI_SCREEN_COUNT] = {
    [UI_SCREEN_DASH] = &ui_dash_ops,         [UI_SCREEN_ZONE] = &ui_zone_ops,
    [UI_SCREEN_SCHEDULE] = &ui_sched_ops,    [UI_SCREEN_HOTWATER] = &ui_hw_ops,
    [UI_SCREEN_RENAME] = &ui_rename_ops,     [UI_SCREEN_SETTINGS] = &ui_settings_ops,
    [UI_SCREEN_ZONES] = &ui_zones_ops,       [UI_SCREEN_DIAG] = &ui_diag_ops,
    [UI_SCREEN_SYSTEM] = &ui_system_ops,     [UI_SCREEN_MATTER] = &ui_matter_ops,
    [UI_SCREEN_HISTORY] = &ui_hist_ops,     [UI_SCREEN_WIFI] = &ui_wifi_ops,
    [UI_SCREEN_WIFI_KEYS] = &ui_wifi_keys_ops,
};
static lv_obj_t *s_scr[UI_SCREEN_COUNT];
static ui_screen_t s_screen = UI_SCREEN_DASH;
uint8_t ui_cur_addr;

/* ---- accent colours ------------------------------------------------------------
 * Each preset's tints are the accent over the ground at about 13% (tint_bg),
 * 43% (tint_border) and 19% (dial_track), and on_accent is the accent at 9%
 * over black: dark text on a solid button reads at 7:1 or better, accent text
 * on its tint at 6:1 or better. None is near fault red. */
const ui_accent_t ui_accents[UI_ACCENT_COUNT] = {
    { "Copper", 0xE0975A, 0x1A1208, 0x2B1E14, 0x6B4524, 0x3A2D24 },
    { "Amber",  0xE6B04A, 0x151007, 0x2A2317, 0x6B5428, 0x372D1A },
    { "Teal",   0x4FC2B2, 0x071110, 0x162524, 0x2A5B55, 0x1A302E },
    { "Blue",   0x6EA8F2, 0x0A0F16, 0x1A222D, 0x375071, 0x202B3A },
    { "Green",  0x8DC66B, 0x0D120A, 0x1F261B, 0x455D37, 0x263120 },
    { "Violet", 0xAA8CEE, 0x0F0D15, 0x221E2C, 0x51446F, 0x2C2639 },
    { "Rose",   0xE68BC0, 0x150D11, 0x2A1E26, 0x6B445B, 0x372631 },
};
const ui_accent_t *ui_acc = &ui_accents[0];

int ui_accent(void)
{
    return (int)(ui_acc - ui_accents);
}

const char *ui_accent_name(int i)
{
    return i >= 0 && i < UI_ACCENT_COUNT ? ui_accents[i].name : NULL;
}

/* ---- formatting ------------------------------------------------------------- */

void ui_fmt_temp(char *buf, size_t cap, int16_t t10)
{
    if (t10 == ZONE_T_ABSENT) {
        snprintf(buf, cap, "--");
        return;
    }
    char t[12];
    zone_fmt_t10(t10, t, sizeof t);
    snprintf(buf, cap, "%s" DEG, t);
}

void ui_fmt_age(char *buf, size_t cap, uint32_t s)
{
    if (s < 60) {
        snprintf(buf, cap, "%u s ago", (unsigned)s);
    } else if (s < 3600) {
        snprintf(buf, cap, "%u min ago", (unsigned)(s / 60));
    } else if (s < 172800) {
        snprintf(buf, cap, "%u h ago", (unsigned)(s / 3600));
    } else {
        snprintf(buf, cap, "%u days ago", (unsigned)(s / 86400));
    }
}

void ui_clock_text(char *buf, size_t cap, bool with_secs)
{
    ui_sys_info_t si;
    ui_platform_sys_info(&si);
    if (!si.time_set) {
        snprintf(buf, cap, with_secs ? "--:--:--" : "--:--");
        return;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(buf, cap, with_secs ? "%H:%M:%S" : "%H:%M", &tm);
}

bool ui_now(const zone_view_t *v, int *wday, int *minute)
{
    ui_sys_info_t si;
    ui_platform_sys_info(&si);
    if (si.time_set) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        *wday = tm.tm_wday == 0 ? 7 : tm.tm_wday;
        *minute = tm.tm_hour * 60 + tm.tm_min;
        return true;
    }
    if (v && v->have && v->clk_wday >= 1 && v->clk_wday <= 7) {
        *wday = v->clk_wday;
        *minute = v->clk_hour * 60 + v->clk_min;
        return true;
    }
    return false;
}

bool ui_zone(uint8_t addr, zone_view_t *v)
{
    return zone_store_get(addr, v);
}

void ui_report(zone_err_t e, const char *what)
{
    if (e == ZONE_OK) {
        return;
    }
    char msg[96];
    snprintf(msg, sizeof msg, "%s: %s", what, zone_err_str(e));
    ui_toast(msg);
}

/* ---- shared widgets ------------------------------------------------------------ */

lv_obj_t *ui_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *flex(lv_obj_t *parent, lv_flex_flow_t flow, int gap)
{
    lv_obj_t *o = ui_box(parent);
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_style_pad_gap(o, gap, 0);
    return o;
}

lv_obj_t *ui_row(lv_obj_t *parent, int gap)
{
    lv_obj_t *o = flex(parent, LV_FLEX_FLOW_ROW, gap);
    lv_obj_set_size(o, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return o;
}

lv_obj_t *ui_col(lv_obj_t *parent, int gap)
{
    lv_obj_t *o = flex(parent, LV_FLEX_FLOW_COLUMN, gap);
    lv_obj_set_size(o, LV_PCT(100), LV_SIZE_CONTENT);
    return o;
}

lv_obj_t *ui_panel(lv_obj_t *parent)
{
    lv_obj_t *o = ui_box(parent);
    lv_obj_set_style_bg_color(o, C_TILE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(o, C_BORDER, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_radius(o, RADIUS, 0);
    lv_obj_set_style_pad_all(o, PAD, 0);
    return o;
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *f, lv_color_t c, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_label_set_text(l, text ? text : "");
    return l;
}

lv_obj_t *ui_caption(lv_obj_t *parent, const char *text)
{
    return ui_label(parent, F_CAP, C_MUTED, text);
}

void ui_label_marquee(lv_obj_t *l)
{
    /* Two seconds still at each end, then a slow slide; a name that fits
     * does not move. */
    static lv_anim_t tmpl;
    static bool init;
    if (!init) {
        lv_anim_init(&tmpl);
        lv_anim_set_repeat_count(&tmpl, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_reverse_delay(&tmpl, 2000);
        lv_anim_set_repeat_delay(&tmpl, 2000);
        tmpl.act_time = -2000;
        init = true;
    }
    lv_label_set_long_mode(l, LV_LABEL_LONG_SCROLL);
    lv_obj_set_style_anim(l, &tmpl, 0);
    lv_obj_set_style_anim_duration(l, lv_anim_speed_clamped(25, 600, 10000), 0);
}

void ui_marquee_text(lv_obj_t *l, const char *text)
{
    /* Setting the same text again would restart the slide from its pause. */
    if (strcmp(lv_label_get_text(l), text) != 0) {
        lv_label_set_text(l, text);
    }
}

void ui_label_dots(lv_obj_t *l)
{
    /* Dots only stop wrapping when the height is one line. */
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_height(l, lv_font_get_line_height(lv_obj_get_style_text_font(l, 0)));
}

lv_obj_t *ui_screen_new(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, C_GROUND, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, C_TEXT, 0);
    lv_obj_set_style_text_font(scr, F_LABEL, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    return scr;
}

lv_obj_t *ui_btn_label(lv_obj_t *b)
{
    return lv_obj_get_child(b, 0);
}

void ui_btn_kind(lv_obj_t *b, ui_btn_kind_t k)
{
    lv_color_t bg = C_TILE, border = C_BORDER, text = C_TEXT;
    switch (k) {
    case UI_BTN_SOLID:  bg = C_ACCENT; border = C_ACCENT; text = C_ON_ACCENT; break;
    case UI_BTN_TINT:   bg = C_TINT_BG; border = C_ACCENT; text = C_ACCENT; break;
    case UI_BTN_DANGER: bg = C_FAULT_BG; border = C_FAULT; text = C_FAULT; break;
    default: break;
    }
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_border_color(b, border, 0);
    lv_obj_set_style_text_color(b, text, 0);
}

lv_obj_t *ui_btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_height(b, TOUCH_MIN);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_radius(b, RADIUS, 0);
    lv_obj_set_style_pad_hor(b, 16, 0);
    lv_obj_set_style_text_font(b, F_LABEL, 0);
    lv_obj_set_style_bg_color(b, C_PRESSED, LV_STATE_PRESSED);
    lv_obj_set_style_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    ui_btn_kind(b, UI_BTN_PLAIN);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    }
    return b;
}

lv_obj_t *ui_icon_btn(lv_obj_t *parent, const char *icon, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = ui_btn(parent, icon, cb, user);
    lv_obj_set_size(b, 64, 44);
    lv_obj_set_style_pad_hor(b, 0, 0);
    lv_obj_set_style_text_font(ui_btn_label(b), &hm_icon_22, 0);
    lv_obj_set_ext_click_area(b, 4);
    return b;
}

void ui_enable(lv_obj_t *o, bool on)
{
    if (on) {
        lv_obj_remove_state(o, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(o, LV_STATE_DISABLED);
    }
}

void ui_hide(lv_obj_t *o, bool hide)
{
    if (hide) {
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

lv_obj_t *ui_keyboard(lv_obj_t *parent, lv_event_cb_t cb)
{
    lv_obj_t *k = lv_buttonmatrix_create(parent);
    lv_obj_set_size(k, LV_PCT(100), 3 * TOUCH_MIN + 2 * 8);
    lv_obj_set_style_bg_opa(k, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(k, 0, 0);
    lv_obj_set_style_pad_all(k, 0, 0);
    lv_obj_set_style_pad_gap(k, 8, 0);
    lv_obj_set_style_radius(k, 0, 0);
    lv_obj_set_style_bg_color(k, C_TILE, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_border_color(k, C_BORDER, LV_PART_ITEMS);
    lv_obj_set_style_border_width(k, 1, LV_PART_ITEMS);
    lv_obj_set_style_radius(k, RADIUS, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(k, 0, LV_PART_ITEMS);
    lv_obj_set_style_text_font(k, F_TITLE, LV_PART_ITEMS);
    lv_obj_set_style_text_color(k, C_TEXT, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(k, C_PRESSED, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(k, C_TINT_BG, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_color(k, C_ACCENT, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(k, C_ACCENT, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_add_event_cb(k, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return k;
}

static void dashed_draw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex((uint32_t)(uintptr_t)lv_event_get_user_data(e));
    d.width = 1;
    d.dash_width = 5;
    d.dash_gap = 4;
    const lv_value_precise_t x1 = a.x1, y1 = a.y1, x2 = a.x2, y2 = a.y2;
    const lv_value_precise_t pts[4][4] = {
        { x1 + RADIUS, y1, x2 - RADIUS, y1 }, { x1 + RADIUS, y2, x2 - RADIUS, y2 },
        { x1, y1 + RADIUS, x1, y2 - RADIUS }, { x2, y1 + RADIUS, x2, y2 - RADIUS },
    };
    for (int i = 0; i < 4; i++) {
        d.p1.x = pts[i][0];
        d.p1.y = pts[i][1];
        d.p2.x = pts[i][2];
        d.p2.y = pts[i][3];
        lv_draw_line(layer, &d);
    }
}

void ui_dashed(lv_obj_t *o, bool on, lv_color_t c)
{
    lv_obj_remove_event_cb(o, dashed_draw);
    if (on) {
        lv_obj_set_style_border_width(o, 0, 0);
        lv_obj_add_event_cb(o, dashed_draw, LV_EVENT_DRAW_POST, (void *)(uintptr_t)lv_color_to_u32(c));
    } else {
        lv_obj_set_style_border_width(o, 1, 0);
    }
    lv_obj_invalidate(o);
}

ui_hdr_t ui_header(lv_obj_t *scr, const char *title, lv_event_cb_t back)
{
    ui_hdr_t h;
    h.bar = ui_box(scr);
    lv_obj_set_size(h.bar, SCR_W, HEADER_H);
    lv_obj_set_style_pad_hor(h.bar, PAD, 0);
    lv_obj_t *left = ui_box(h.bar);
    lv_obj_set_size(left, LV_SIZE_CONTENT, HEADER_H);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, PAD, 0);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, 0, 0);
    if (back) {
        ui_icon_btn(left, HM_ICON_BACK, back, NULL);
    }
    h.title = ui_label(left, F_TITLE, C_TEXT, title);
    lv_obj_set_user_data(h.bar, left);
    h.right = ui_box(h.bar);
    lv_obj_set_size(h.right, LV_SIZE_CONTENT, HEADER_H);
    lv_obj_set_flex_flow(h.right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(h.right, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(h.right, 14, 0);
    lv_obj_align(h.right, LV_ALIGN_RIGHT_MID, 0, 0);
    return h;
}

lv_obj_t *ui_body(lv_obj_t *scr)
{
    lv_obj_t *b = ui_box(scr);
    lv_obj_set_pos(b, PAD, HEADER_H);
    lv_obj_set_size(b, SCR_W - 2 * PAD, BODY_H);
    return b;
}

/* ---- toast ---------------------------------------------------------------------- */

static lv_obj_t *s_toast;
static lv_timer_t *s_toast_timer;

static void toast_hide(lv_timer_t *t)
{
    (void)t;
    if (s_toast) {
        lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    }
    lv_timer_pause(s_toast_timer);
}

void ui_toast(const char *msg)
{
    if (!s_toast) {
        s_toast = lv_label_create(lv_layer_top());
        lv_obj_set_style_bg_color(s_toast, C_TILE, 0);
        lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_toast, 1, 0);
        lv_obj_set_style_radius(s_toast, RADIUS, 0);
        lv_obj_set_style_pad_hor(s_toast, 20, 0);
        lv_obj_set_style_pad_ver(s_toast, 14, 0);
        lv_obj_set_style_text_color(s_toast, C_TEXT, 0);
        lv_obj_set_style_text_font(s_toast, F_LABEL, 0);
        lv_obj_set_style_max_width(s_toast, 720, 0);
        lv_label_set_long_mode(s_toast, LV_LABEL_LONG_WRAP);
        s_toast_timer = lv_timer_create(toast_hide, 4500, NULL);
    }
    lv_label_set_text(s_toast, msg);
    lv_obj_set_style_border_color(s_toast, C_ACCENT, 0);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -16);
    lv_obj_move_foreground(s_toast);
    lv_timer_reset(s_toast_timer);
    lv_timer_resume(s_toast_timer);
}

/* ---- popups ---------------------------------------------------------------------- */

static lv_obj_t *s_popup;

static void popup_bd_event(lv_event_t *e)
{
    if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
        ui_popup_close(); /* a tap outside the box */
    }
}

lv_obj_t *ui_popup(const char *title, int w, int h, bool closable)
{
    ui_popup_close();
    lv_obj_t *bd = ui_box(lv_layer_top());
    lv_obj_set_size(bd, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(bd, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(bd, LV_OPA_70, 0);
    lv_obj_add_flag(bd, LV_OBJ_FLAG_CLICKABLE);
    if (closable) {
        lv_obj_add_event_cb(bd, popup_bd_event, LV_EVENT_CLICKED, NULL);
    }
    s_popup = bd;
    lv_obj_t *box = ui_panel(bd);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE); /* taps inside stay inside */
    lv_obj_set_size(box, w, h);
    lv_obj_center(box);
    lv_obj_set_style_pad_all(box, 16, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(box, GAP, 0);
    if (title) {
        ui_label(box, F_TITLE, C_TEXT, title);
    }
    return box;
}

void ui_popup_close(void)
{
    if (s_popup) {
        lv_obj_delete_async(s_popup);
        s_popup = NULL;
    }
}

bool ui_popup_open(void)
{
    return s_popup != NULL;
}

/* Confirm: a message with Cancel and one action. */
static struct {
    void (*on_ok)(void *);
    void *arg;
} s_confirm;

static void confirm_event(lv_event_t *e)
{
    bool ok = (uintptr_t)lv_event_get_user_data(e) == 1;
    ui_popup_close();
    if (ok && s_confirm.on_ok) {
        s_confirm.on_ok(s_confirm.arg);
    }
}

void ui_confirm(const char *title, const char *text, const char *ok, void (*on_ok)(void *), void *arg)
{
    s_confirm.on_ok = on_ok;
    s_confirm.arg = arg;
    lv_obj_t *box = ui_popup(title, 540, LV_SIZE_CONTENT, true);
    lv_obj_t *m = ui_label(box, F_BODY, C_MUTED, text);
    lv_label_set_long_mode(m, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(m, LV_PCT(100));
    lv_obj_t *row = ui_row(box, GAP);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(row, 6, 0);
    lv_obj_t *c = ui_btn(row, "Cancel", confirm_event, (void *)0);
    lv_obj_set_width(c, 140);
    lv_obj_t *b = ui_btn(row, ok, confirm_event, (void *)1);
    lv_obj_set_width(b, 160);
    ui_btn_kind(b, UI_BTN_DANGER);
}

/* Choose: a column of options. */
static void (*s_pick)(int);

static void choose_event(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    void (*pick)(int) = s_pick;
    ui_popup_close();
    if (pick) {
        pick(i);
    }
}

void ui_choose(const char *title, const char *const *opts, int n, int selected, void (*on_pick)(int))
{
    s_pick = on_pick;
    const int cols = n > 5 ? 2 : 1;
    const int rows = (n + cols - 1) / cols;
    lv_obj_t *box = ui_popup(title, cols == 2 ? 600 : 400, 16 * 2 + 30 + rows * (TOUCH_MIN + GAP), true);
    lv_obj_t *grid = ui_box(box);
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(grid, GAP, 0);
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = ui_btn(grid, opts[i], choose_event, (void *)(intptr_t)i);
        lv_obj_set_width(b, cols == 2 ? 279 : LV_PCT(100));
        if (i == selected) {
            ui_btn_kind(b, UI_BTN_TINT);
        }
    }
}

/* ---- setpoint dial ------------------------------------------------------------------- */

static struct {
    bool active;
    bool frost;       /* the frost temperature, not the setpoint */
    uint8_t addr;
    int value;
    lv_timer_t *timer;
} s_dial;

static void dial_send(lv_timer_t *t)
{
    (void)t;
    ui_dial_flush();
}

static int dial_shown(const zone_view_t *v, bool frost)
{
    return frost ? zone_view_shown_frost(v) : zone_view_shown_set(v);
}

void ui_dial_flush(void)
{
    if (s_dial.timer) {
        lv_timer_pause(s_dial.timer);
    }
    if (!s_dial.active) {
        return;
    }
    s_dial.active = false;
    zone_view_t v;
    if (ui_zone(s_dial.addr, &v) && dial_shown(&v, s_dial.frost) == s_dial.value) {
        return; /* back where it was */
    }
    if (s_dial.frost) {
        ui_report(zone_store_set_frost(s_dial.addr, s_dial.value), "Frost temperature");
    } else {
        ui_report(zone_store_set_temp(s_dial.addr, s_dial.value), "Setpoint");
    }
    ui_refresh(1u << (s_dial.addr - 1));
}

void ui_dial_set(uint8_t addr, bool frost, int c)
{
    if (s_dial.active && (s_dial.addr != addr || s_dial.frost != frost)) {
        ui_dial_flush();
    }
    const int lo = frost ? HM_FROST_TEMP_MIN : HM_SET_TEMP_MIN;
    const int hi = frost ? HM_FROST_TEMP_MAX : HM_SET_TEMP_MAX;
    s_dial.active = true;
    s_dial.frost = frost;
    s_dial.addr = addr;
    s_dial.value = c < lo ? lo : c > hi ? hi : c;
    if (!s_dial.timer) {
        s_dial.timer = lv_timer_create(dial_send, DIAL_SETTLE_MS, NULL);
    }
    lv_timer_reset(s_dial.timer);
    lv_timer_resume(s_dial.timer);
}

void ui_dial_nudge(uint8_t addr, bool frost, int delta)
{
    int cur;
    if (!ui_dial_value(addr, frost, &cur)) {
        zone_view_t v;
        if (!ui_zone(addr, &v) || !v.have) {
            return;
        }
        cur = dial_shown(&v, frost);
    }
    ui_dial_set(addr, frost, cur + delta);
}

bool ui_dial_value(uint8_t addr, bool frost, int *c)
{
    if (s_dial.active && s_dial.addr == addr && s_dial.frost == frost) {
        *c = s_dial.value;
        return true;
    }
    return false;
}

/* ---- identify: toggle the key lock so the padlock blinks on the stat -------------------- */

static struct {
    uint8_t addr;
    int step;          /* 4 changes, ending where it started */
    bool start;
    lv_timer_t *timer;
} s_ident;

static void ident_tick(lv_timer_t *t)
{
    (void)t;
    zone_view_t v;
    if (!s_ident.addr || !ui_zone(s_ident.addr, &v)) {
        lv_timer_pause(s_ident.timer);
        s_ident.addr = 0;
        return;
    }
    if (v.pend.lock) {
        return; /* wait for the last change to be confirmed */
    }
    if (s_ident.step >= 4) {
        lv_timer_pause(s_ident.timer);
        s_ident.addr = 0;
        return;
    }
    bool want = (s_ident.step % 2 == 0) ? !s_ident.start : s_ident.start;
    zone_err_t e = zone_store_set_lock(s_ident.addr, want);
    if (e != ZONE_OK) {
        ui_report(e, "Identify");
        lv_timer_pause(s_ident.timer);
        s_ident.addr = 0;
        return;
    }
    s_ident.step++;
}

void ui_identify(uint8_t addr)
{
    zone_view_t v;
    if (!ui_zone(addr, &v) || !v.have || v.link == HM_LINK_OFFLINE) {
        ui_toast("That stat is not answering");
        return;
    }
    if (s_ident.addr) {
        ui_toast("Already identifying a stat");
        return;
    }
    s_ident.addr = addr;
    s_ident.step = 0;
    s_ident.start = v.locked;
    if (!s_ident.timer) {
        s_ident.timer = lv_timer_create(ident_tick, 2500, NULL);
    }
    lv_timer_resume(s_ident.timer);
    ident_tick(s_ident.timer);
    char msg[64];
    snprintf(msg, sizeof msg, "Watch for the padlock blinking on %s", v.cfg.name);
    ui_toast(msg);
}

/* ---- blanking ------------------------------------------------------------------------ */

static uint32_t s_blank_s = 600;
static bool s_blanked;
static lv_obj_t *s_wake;

static void wake_event(lv_event_t *e)
{
    (void)e;
    ui_platform_backlight(true);
    s_blanked = false;
    lv_obj_delete_async(s_wake);
    s_wake = NULL;
}

static void blank_check(void)
{
    if (s_blanked || s_blank_s == 0) {
        return;
    }
    if (lv_display_get_inactive_time(NULL) < s_blank_s * 1000u) {
        return;
    }
    ui_dial_flush();
    ui_popup_close();
    /* Something to catch the waking touch, so it does not press a button. */
    s_wake = ui_box(lv_layer_top());
    lv_obj_set_size(s_wake, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_wake, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_wake, wake_event, LV_EVENT_PRESSED, NULL);
    s_blanked = true;
    ui_platform_backlight(false);
    if (s_screen != UI_SCREEN_DASH) {
        ui_show_dash(); /* wake up to the overview */
    }
}

void ui_set_blank_timeout(uint32_t s)
{
    s_blank_s = s;
}

uint32_t ui_blank_timeout(void)
{
    return s_blank_s;
}

/* ---- screens and timers ------------------------------------------------------------------ */

ui_screen_t ui_screen(void)
{
    return s_screen;
}

void ui_refresh(uint32_t dirty)
{
    const ui_screen_ops_t *ops = s_ops[s_screen];
    if (ops->refresh) {
        ops->refresh(dirty);
    }
}

static void show(ui_screen_t s)
{
    ui_dial_flush();
    ui_popup_close();
    s_screen = s;
    ui_refresh(0xFFFFFFFFu);
    if (s_ops[s]->tick) {
        s_ops[s]->tick();
    }
    lv_screen_load(s_scr[s]);
}

void ui_show_dash(void)
{
    ui_pin_lock(); /* settings ask for the PIN again */
    show(UI_SCREEN_DASH);
}

static bool zone_exists(uint8_t addr)
{
    zone_view_t v;
    return ui_zone(addr, &v);
}

void ui_show_zone(uint8_t addr)
{
    if (zone_exists(addr)) {
        zone_scr_open(addr);
        show(UI_SCREEN_ZONE);
    }
}

void ui_show_schedule(uint8_t addr, bool hot_water)
{
    if (zone_exists(addr)) {
        sched_open(addr, hot_water);
        show(UI_SCREEN_SCHEDULE);
    }
}

void ui_show_history(uint8_t addr)
{
    if (zone_exists(addr)) {
        hist_open(addr);
        show(UI_SCREEN_HISTORY);
    }
}

void ui_show_hotwater(uint8_t addr)
{
    if (zone_exists(addr)) {
        hw_open(addr);
        show(UI_SCREEN_HOTWATER);
    }
}

void ui_show_rename(uint8_t addr)
{
    if (zone_exists(addr)) {
        rename_open(addr, s_screen == UI_SCREEN_ZONES ? UI_SCREEN_ZONES : UI_SCREEN_ZONE);
        show(UI_SCREEN_RENAME);
    }
}

static void show_settings(void)
{
    show(UI_SCREEN_SETTINGS);
}

void ui_show_settings(void)
{
    ui_with_pin(show_settings);
}

static void show_zones(void)
{
    show(UI_SCREEN_ZONES);
}

void ui_show_zones(void)
{
    ui_with_pin(show_zones);
}

void ui_show_diag(void)
{
    show(UI_SCREEN_DIAG);
}

void ui_show_system(void)
{
    show(UI_SCREEN_SYSTEM);
}

void ui_show_matter(void)
{
    show(UI_SCREEN_MATTER);
}

static void show_wifi(void)
{
    ui_wifi_open();
    show(UI_SCREEN_WIFI);
}

void ui_show_wifi(void)
{
    ui_with_pin(show_wifi);
}

void ui_wifi_back(void)
{
    show(UI_SCREEN_WIFI);
}

void ui_wifi_keys_show(void)
{
    show(UI_SCREEN_WIFI_KEYS);
}

static void refresh_timer(lv_timer_t *t)
{
    (void)t;
    uint32_t dirty = zone_store_take_dirty();
    if (dirty) {
        ui_refresh(dirty);
        /* A zone screen whose zone was removed goes back to the dashboard. */
        if ((dirty & ZONE_DIRTY_LIST) &&
            (s_screen == UI_SCREEN_ZONE || s_screen == UI_SCREEN_SCHEDULE || s_screen == UI_SCREEN_HISTORY ||
             s_screen == UI_SCREEN_HOTWATER || s_screen == UI_SCREEN_RENAME) &&
            !zone_exists(ui_cur_addr)) {
            ui_show_dash();
        }
    }
    char msg[96];
    if (zone_store_pop_notice(msg, sizeof msg)) {
        ui_toast(msg);
    }
}

static void second_timer(lv_timer_t *t)
{
    (void)t;
    if (s_ops[s_screen]->tick) {
        s_ops[s_screen]->tick();
    }
    blank_check();
}

static void set_theme(void)
{
    lv_display_t *d = lv_display_get_default();
    lv_display_set_theme(d, lv_theme_default_init(d, C_ACCENT, C_MUTED, true, F_LABEL));
}

void ui_set_accent(int i)
{
    const ui_accent_t *a = &ui_accents[i >= 0 && i < UI_ACCENT_COUNT ? i : 0];
    if (a == ui_acc) {
        return;
    }
    ui_acc = a;
    if (!s_scr[0]) {
        return; /* before ui_init */
    }
    /* Colours are set when a screen is built, so build them all again. The
     * showing one is swapped last, so at most one extra screen is alive. */
    ui_dial_flush();
    ui_popup_close();
    set_theme();
    for (int k = 0; k < UI_SCREEN_COUNT; k++) {
        if (k != (int)s_screen) {
            lv_obj_delete(s_scr[k]);
            s_scr[k] = s_ops[k]->create();
        }
    }
    lv_obj_t *old = s_scr[s_screen];
    s_scr[s_screen] = s_ops[s_screen]->create();
    show(s_screen);
    lv_obj_delete(old);
}

void ui_init(void)
{
    set_theme();
    for (int i = 0; i < UI_SCREEN_COUNT; i++) {
        s_scr[i] = s_ops[i]->create();
    }
    lv_timer_create(refresh_timer, 200, NULL);
    lv_timer_create(second_timer, 1000, NULL);
    ui_show_dash();
}
