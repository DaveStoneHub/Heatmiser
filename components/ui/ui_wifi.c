/* SPDX-License-Identifier: Apache-2.0 */
/* Wi-Fi: the network the bridge is on at the left, the networks a scan found
 * at the right, and a keyboard screen for a password or a hidden network's
 * name. */
#include <stdio.h>
#include <string.h>

#include "ui_internal.h"

#define LEFT_W     300
#define SSID_MAX   32
#define PASS_MIN   8
#define PASS_MAX   63

/* ---- the Wi-Fi screen ------------------------------------------------------------------- */

static lv_obj_t *s_scr, *s_state, *s_ssid, *s_note, *s_spin, *s_facts, *s_fact[3], *s_act, *s_ok, *s_forget;
static lv_obj_t *s_cap, *s_list, *s_empty, *s_empty_spin, *s_empty_title, *s_empty_note, *s_scan_btn;
static ui_wifi_info_t s_now, s_listed;  /* read last, and what the list was built from */
static bool s_built;                    /* s_listed is on the screen */

/* The last join from the screen, for Try again. The password is kept only
 * until the bridge connects or the page is opened again. */
static struct {
    char ssid[SSID_MAX + 1], pass[PASS_MAX + 1];
    bool hidden, open;
} s_try;

static void keys_open(const char *ssid, bool naming, bool hidden);

static void refresh_async(void *arg)
{
    (void)arg;
    ui_refresh(0);
}

static void busy_toast(bool started)
{
    if (!started) {
        ui_toast("Wi-Fi is busy. Try again in a moment.");
    }
}

static void back_event(lv_event_t *e)
{
    (void)e;
    ui_show_settings();
}

static void scan_event(lv_event_t *e)
{
    (void)e;
    busy_toast(ui_platform_wifi_scan());
    ui_refresh(0);
}

static void other_event(lv_event_t *e)
{
    (void)e;
    keys_open("", true, true);
}

static void join(const char *ssid, const char *pass, bool hidden, bool open)
{
    if (ssid != s_try.ssid) {
        snprintf(s_try.ssid, sizeof s_try.ssid, "%s", ssid);
    }
    if (pass != s_try.pass) {
        snprintf(s_try.pass, sizeof s_try.pass, "%s", pass);
    }
    s_try.hidden = hidden;
    s_try.open = open;
    busy_toast(ui_platform_wifi_join(s_try.ssid, s_try.pass));
}

static void do_forget(void *arg)
{
    (void)arg;
    busy_toast(ui_platform_wifi_forget());
    ui_refresh(0);
}

static void forget_event(lv_event_t *e)
{
    (void)e;
    ui_matter_info_t m;
    ui_platform_matter_info(&m);
    char t[64], msg[320];
    snprintf(t, sizeof t, "Forget %s?", s_now.saved);
    snprintf(msg, sizeof msg,
             "The bridge drops off Wi-Fi and forgets the password. Heating keeps running, but clock sync "
             "and update checks stop.%s",
             m.fabric_count ? "\n\nThis bridge is paired with Matter. Your controller will show every zone "
                              "as offline until the bridge is back on the same home network. The pairing is kept."
                            : "");
    ui_confirm(t, msg, "Forget", do_forget, NULL);
}

/* Cancel while joining; Try again after a failure. */
static void act_event(lv_event_t *e)
{
    (void)e;
    if (s_now.state == UI_WIFI_JOINING) {
        ui_platform_wifi_cancel();
    } else if (strcmp(s_try.ssid, s_now.ssid) != 0) {
        keys_open(s_now.ssid, false, false); /* joined from the console, so ask for the password */
    } else if (s_try.open && !s_try.hidden) {
        join(s_try.ssid, "", false, true); /* nothing to type */
    } else if (s_now.fail == UI_WIFI_FAIL_NOT_FOUND && s_try.hidden) {
        keys_open(s_try.ssid, true, true); /* most likely the name */
    } else {
        keys_open(s_try.ssid, false, s_try.hidden);
    }
    ui_refresh(0);
}

static void ok_event(lv_event_t *e)
{
    (void)e;
    ui_platform_wifi_clear_fail();
    ui_refresh(0);
}

static bool is_current(const char *ssid)
{
    return s_now.up && !strcmp(ssid, s_now.saved);
}

static void ap_event(lv_event_t *e)
{
    const ui_wifi_ap_t *a = &s_listed.ap[(int)(intptr_t)lv_event_get_user_data(e)];
    if (s_now.state == UI_WIFI_JOINING) {
        return;
    }
    if (a->secured) {
        keys_open(a->ssid, false, false);
    } else {
        join(a->ssid, "", false, true);
        lv_async_call(refresh_async, NULL); /* it rebuilds the list this row is in */
    }
}

static int bars(int rssi)
{
    return rssi >= -60 ? 4 : rssi >= -68 ? 3 : rssi >= -76 ? 2 : 1;
}

static const char *signal_word(int rssi)
{
    static const char *const w[] = { "weak", "fair", "good", "strong" };
    return w[bars(rssi) - 1];
}

static void bars_build(lv_obj_t *parent, int rssi, bool on)
{
    lv_obj_t *b = ui_box(parent);
    lv_obj_set_size(b, 26, 22);
    for (int i = 0; i < 4; i++) {
        lv_obj_t *o = ui_box(b);
        lv_obj_set_size(o, 5, 7 + i * 5);
        lv_obj_set_style_radius(o, 1, 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(o, i >= bars(rssi) ? lv_color_hex(0x3A3733) : on ? C_ACCENT : C_TEXT, 0);
        lv_obj_align(o, LV_ALIGN_BOTTOM_LEFT, i * 7, 0);
    }
}

static void ap_build(int i)
{
    const ui_wifi_ap_t *a = &s_listed.ap[i];
    const bool cur = is_current(a->ssid);
    lv_obj_t *o = ui_panel(s_list);
    lv_obj_set_size(o, LV_PCT(100), TOUCH_MIN);
    lv_obj_set_style_pad_hor(o, 16, 0);
    lv_obj_set_style_pad_ver(o, 0, 0);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(o, 14, 0);
    bars_build(o, a->rssi, cur);
    lv_obj_t *n = ui_label(o, F_LABEL, C_TEXT, a->ssid);
    lv_obj_set_flex_grow(n, 1);
    ui_label_dots(n);
    if (cur) {
        lv_obj_set_style_bg_color(o, C_TINT_BG, 0);
        lv_obj_set_style_border_color(o, C_TINT_BORDER, 0);
        ui_label(o, F_LABEL, C_ACCENT, HM_ICON_CHECK "  Connected");
        return;
    }
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(o, C_PRESSED, LV_STATE_PRESSED);
    lv_obj_add_event_cb(o, ap_event, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    if (a->secured) {
        ui_label(o, &hm_icon_22, C_MUTED, HM_ICON_LOCK);
    } else {
        ui_label(o, F_BODY, C_MUTED, "Open");
    }
    ui_label(o, &hm_icon_22, C_MUTED, HM_ICON_NEXT);
}

static const char *fail_text(ui_wifi_fail_t f)
{
    switch (f) {
    case UI_WIFI_FAIL_PASSWORD:
        return "Wrong password. Check it and try again. Capitals matter.";
    case UI_WIFI_FAIL_NOT_FOUND:
        return "Network not found. Check that the router is on and in range, and that it has 2.4 GHz "
               "Wi-Fi turned on.";
    case UI_WIFI_FAIL_SECURITY:
        return "The network's security doesn't match. Check whether it has a password. The bridge needs "
               "WPA2 or WPA3.";
    case UI_WIFI_FAIL_NO_IP:
        return "The password was right, but the router didn't give the bridge an address. Try again, or "
               "restart the router.";
    case UI_WIFI_FAIL_BUSY:
        return "A Matter controller is setting up the bridge. Try again in a minute.";
    default:
        return "The router didn't answer in time. Try again, or move the bridge closer to it.";
    }
}

static void show_left(const ui_wifi_info_t *w)
{
    const char *state = "";
    char note[300] = "";
    const bool failed = w->state == UI_WIFI_FAILED;
    switch (w->state) {
    case UI_WIFI_NONE:
        state = "Not set up";
        snprintf(note, sizeof note, "Pick a network for the bridge. It needs one for the clock, Matter and "
                                    "updates.\n\nHeating control works without it.");
        break;
    case UI_WIFI_JOINING:
        state = "Connecting" ELLIPSIS;
        snprintf(note, sizeof note, "This can take up to 15 seconds.");
        break;
    case UI_WIFI_CONNECTING:
        state = "Reconnecting" ELLIPSIS;
        snprintf(note, sizeof note, "The bridge keeps trying. If your Wi-Fi has changed, scan and pick the new "
                                    "network.");
        break;
    case UI_WIFI_CONNECTED:
        state = "Connected";
        break;
    case UI_WIFI_FAILED:
        state = "Couldn't connect";
        snprintf(note, sizeof note, "%s%s%s%s", fail_text(w->fail),
                 !w->saved[0] ? "" : w->up ? "\n\nThe bridge is back on " : "\n\nGoing back to ", w->saved,
                 !w->saved[0] ? "" : w->up ? "." : ELLIPSIS);
        break;
    }
    lv_label_set_text(s_state, state);
    lv_obj_set_style_text_color(s_state, failed ? C_FAULT : C_TEXT, 0);
    ui_marquee_text(s_ssid, w->ssid);
    ui_hide(s_ssid, w->state == UI_WIFI_NONE);
    lv_label_set_text(s_note, note);
    ui_hide(s_note, !note[0]);
    ui_hide(s_spin, w->state != UI_WIFI_JOINING && w->state != UI_WIFI_CONNECTING);
    ui_hide(s_facts, w->state != UI_WIFI_CONNECTED);
    lv_label_set_text(s_fact[0], w->ip);
    lv_label_set_text_fmt(s_fact[1], "%d dBm, %s", w->rssi, signal_word(w->rssi));
    lv_label_set_text_fmt(s_fact[2], "%u", w->disconnects);
    ui_hide(s_forget, w->state != UI_WIFI_CONNECTED && w->state != UI_WIFI_CONNECTING);
    ui_hide(s_act, w->state != UI_WIFI_JOINING && !failed);
    lv_label_set_text(ui_btn_label(s_act), failed ? "Try again" : "Cancel");
    ui_btn_kind(s_act, failed ? UI_BTN_SOLID : UI_BTN_PLAIN);
    ui_hide(s_ok, !failed);
}

static void show_right(const ui_wifi_info_t *w)
{
    lv_obj_clean(s_list);
    const bool scanning = w->scan == UI_WIFI_SCAN_RUNNING;
    const bool any = w->scan == UI_WIFI_SCAN_DONE && w->ap_count > 0;
    for (int i = 0; any && i < w->ap_count; i++) {
        ap_build(i);
    }
    ui_hide(s_list, !any);
    ui_hide(s_empty, any);
    ui_hide(s_empty_spin, !scanning);
    if (any) {
        lv_label_set_text_fmt(s_cap, "NETWORKS  %d found, strongest first", w->ap_count);
    } else {
        lv_label_set_text(s_cap, "NETWORKS");
    }
    if (scanning) {
        lv_label_set_text(s_empty_title, "Looking for networks" ELLIPSIS);
        lv_label_set_text(s_empty_note, "This takes a few seconds.");
    } else if (w->scan == UI_WIFI_SCAN_DONE) {
        lv_label_set_text(s_empty_title, "No networks found");
        lv_label_set_text(s_empty_note, "Check that the router is on and in range. The bridge only "
                                        "sees 2.4 GHz networks, not 5 GHz.");
    } else if (w->scan == UI_WIFI_SCAN_FAILED) {
        lv_label_set_text(s_empty_title, "The scan didn't work");
        lv_label_set_text(s_empty_note, "Wi-Fi was busy. Try again in a moment.");
    } else {
        lv_label_set_text(s_empty_title, w->saved[0] ? "Changing network?" : "Find your network");
        lv_label_set_text(s_empty_note, w->up ? "Tap Scan to list the networks nearby. Matter may "
                                                "pause for a few seconds while it scans."
                                              : "Tap Scan to list the networks nearby.");
    }
    lv_label_set_text(ui_btn_label(s_scan_btn), scanning ? "Scanning" ELLIPSIS
                      : w->scan == UI_WIFI_SCAN_IDLE ? HM_ICON_REFRESH "  Scan" : HM_ICON_REFRESH "  Scan again");
    ui_enable(s_scan_btn, !scanning && w->state != UI_WIFI_JOINING);
    ui_btn_kind(s_scan_btn, any || scanning || w->state == UI_WIFI_JOINING || w->state == UI_WIFI_FAILED
                                ? UI_BTN_PLAIN : UI_BTN_SOLID);
}

/* The list is built again only when it would look different: not every second
 * for the signal strength, which would lose its scroll position and taps. */
static bool list_changed(void)
{
    return !s_built || s_now.scan != s_listed.scan || s_now.state != s_listed.state || s_now.up != s_listed.up ||
           strcmp(s_now.saved, s_listed.saved) != 0 || s_now.ap_count != s_listed.ap_count ||
           memcmp(s_now.ap, s_listed.ap, sizeof s_now.ap) != 0;
}

static void wifi_refresh(uint32_t dirty)
{
    (void)dirty;
    ui_platform_wifi_info(&s_now);
    if (s_now.state == UI_WIFI_CONNECTED) {
        memset(s_try.pass, 0, sizeof s_try.pass);
    }
    show_left(&s_now);
    if (list_changed()) {
        memcpy(&s_listed, &s_now, sizeof s_listed);
        s_built = true;
        show_right(&s_now);
    }
}

static void wifi_tick(void)
{
    wifi_refresh(0);
}

/* Opened from Settings: start clean. Off Wi-Fi there is nothing for a scan to
 * interrupt, so start one. */
void ui_wifi_open(void)
{
    memset(&s_try, 0, sizeof s_try);
    ui_platform_wifi_clear_fail();
    ui_platform_wifi_clear_scan();
    ui_platform_wifi_info(&s_now);
    if (s_now.state == UI_WIFI_NONE) {
        ui_platform_wifi_scan();
    }
}

static lv_obj_t *spinner(lv_obj_t *parent, int size)
{
    lv_obj_t *s = lv_spinner_create(parent);
    lv_spinner_set_anim_params(s, 1000, 200);
    lv_obj_set_size(s, size, size);
    lv_obj_set_style_arc_width(s, 5, 0);
    lv_obj_set_style_arc_width(s, 5, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s, C_DIAL_TRACK, 0);
    lv_obj_set_style_arc_color(s, C_ACCENT, LV_PART_INDICATOR);
    return s;
}

static lv_obj_t *wifi_create(void)
{
    s_built = false;
    s_scr = ui_screen_new();
    ui_header(s_scr, "Wi-Fi", back_event);
    lv_obj_t *body = ui_body(s_scr);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(body, GAP, 0);

    lv_obj_t *left = ui_panel(body);
    lv_obj_set_size(left, LEFT_W, LV_PCT(100));
    lv_obj_set_style_pad_all(left, 14, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(left, 8, 0);
    ui_caption(left, "THIS BRIDGE");
    s_state = ui_label(left, &hm_bc600_30, C_TEXT, "");
    s_ssid = ui_label(left, F_TITLE, C_ACCENT, "");
    lv_obj_set_width(s_ssid, LV_PCT(100));
    ui_label_marquee(s_ssid);
    s_note = ui_label(left, F_BODY, C_MUTED, "");
    lv_obj_set_width(s_note, LV_PCT(100));
    lv_label_set_long_mode(s_note, LV_LABEL_LONG_WRAP);
    s_facts = ui_col(left, 10);
    lv_obj_set_style_pad_top(s_facts, 8, 0);
    static const char *const names[3] = { "IP address", "Signal", "Dropouts since restart" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *c = ui_col(s_facts, 0);
        ui_label(c, F_BODY, C_MUTED, names[i]);
        s_fact[i] = ui_label(c, F_LABEL, C_TEXT, "");
    }
    lv_obj_t *fill = ui_box(left);
    lv_obj_set_width(fill, LV_PCT(100));
    lv_obj_set_flex_grow(fill, 1);
    s_spin = spinner(fill, 72);
    lv_obj_center(s_spin);
    lv_obj_t *acts = ui_row(left, GAP);
    s_act = ui_btn(acts, "", act_event, NULL);
    lv_obj_set_flex_grow(s_act, 2);
    s_ok = ui_btn(acts, "OK", ok_event, NULL);
    lv_obj_set_flex_grow(s_ok, 1);
    s_forget = ui_btn(left, HM_ICON_TRASH "  Forget network", forget_event, NULL);
    lv_obj_set_width(s_forget, LV_PCT(100));
    lv_obj_set_style_text_color(s_forget, C_FAULT, 0);

    lv_obj_t *right = ui_col(body, 8);
    lv_obj_set_height(right, LV_PCT(100));
    lv_obj_set_flex_grow(right, 1);
    s_cap = ui_caption(right, "NETWORKS");
    s_list = ui_col(right, 8);
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    s_empty = ui_panel(right);
    lv_obj_set_width(s_empty, LV_PCT(100));
    lv_obj_set_flex_grow(s_empty, 1);
    lv_obj_set_style_pad_hor(s_empty, 40, 0);
    lv_obj_set_flex_flow(s_empty, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_empty, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_empty, 10, 0);
    s_empty_spin = spinner(s_empty, 56);
    s_empty_title = ui_label(s_empty, F_TITLE, C_TEXT, "");
    s_empty_note = ui_label(s_empty, F_BODY, C_MUTED, "");
    lv_obj_set_width(s_empty_note, LV_PCT(100));
    lv_obj_set_style_text_align(s_empty_note, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_empty_note, LV_LABEL_LONG_WRAP);

    lv_obj_t *row = ui_row(right, GAP);
    s_scan_btn = ui_btn(row, "", scan_event, NULL);
    lv_obj_set_flex_grow(s_scan_btn, 1);
    lv_obj_t *o = ui_btn(row, HM_ICON_PLUS "  Other network" ELLIPSIS, other_event, NULL);
    lv_obj_set_flex_grow(o, 1);
    return s_scr;
}

const ui_screen_ops_t ui_wifi_ops = { wifi_create, wifi_refresh, wifi_tick };

/* ---- the keyboard screen ------------------------------------------------------------------ */

static lv_obj_t *k_title, *k_sub, *k_field, *k_clip, *k_text, *k_cursor, *k_count, *k_eye, *k_hint, *k_keys,
    *k_layer, *k_ok;
static char k_buf[PASS_MAX + 1];
static char k_ssid[SSID_MAX + 1];
static bool k_hidden, k_naming, k_reveal;
static int k_shift;             /* 0 lower case, 1 one capital, 2 caps lock */
static uint32_t k_shift_ms;     /* when shift was last tapped, for a double tap */
static int k_sym;               /* 0 letters, 1 digits, 2 the other symbols */
static lv_timer_t *k_blink;

#define KEY_SHIFT 20
#define KEY_BKSP  28
#define DOUBLE_TAP_MS 400

/* Between them the layers have every printable ASCII character. */
enum { MAP_LOWER, MAP_UPPER, MAP_CAPS, MAP_DIGITS, MAP_SYMBOLS, MAP_COUNT };
static const char *k_maps[MAP_COUNT][32] = {
    { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
      "a", "s", "d", "f", "g", "h", "j", "k", "l", "'", "\n",
      HM_ICON_SHIFT, "z", "x", "c", "v", "b", "n", "m", HM_ICON_BKSP, "" },
    { "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
      "A", "S", "D", "F", "G", "H", "J", "K", "L", "'", "\n",
      HM_ICON_SHIFT, "Z", "X", "C", "V", "B", "N", "M", HM_ICON_BKSP, "" },
    { "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
      "A", "S", "D", "F", "G", "H", "J", "K", "L", "'", "\n",
      "CAPS", "Z", "X", "C", "V", "B", "N", "M", HM_ICON_BKSP, "" },
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "-", "_", ".", ",", "@", "#", "&", "!", "?", "'", "\n",
      "#+=", "+", "=", "*", "/", ":", ";", "\"", HM_ICON_BKSP, "" },
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "[", "]", "{", "}", "(", ")", "<", ">", "^", "~", "\n",
      "123", "$", "%", "`", "|", "\\", "_", "@", HM_ICON_BKSP, "" },
};

static bool k_ready(void)
{
    const size_t n = strlen(k_buf);
    return k_naming ? n > 0 : n >= PASS_MIN || (k_hidden && n == 0);
}

static void k_show(void)
{
    const size_t n = strlen(k_buf);
    char dots[3 * PASS_MAX + 1];
    if (k_naming || k_reveal) {
        lv_label_set_text(k_text, k_buf);
    } else {
        dots[0] = 0;
        for (size_t i = 0; i < n; i++) {
            strcat(dots, "\xE2\x80\xA2");
        }
        lv_label_set_text(k_text, dots);
    }
    lv_label_set_text_fmt(k_count, "%u / %u", (unsigned)n, k_naming ? SSID_MAX : PASS_MAX);
    /* A long entry slides left so its end stays in view. */
    lv_obj_update_layout(k_field);
    const int over = lv_obj_get_width(k_text) + 8 - lv_obj_get_width(k_clip);
    lv_obj_align(k_text, LV_ALIGN_LEFT_MID, over > 0 ? -over : 0, 0);
    lv_obj_align_to(k_cursor, k_text, LV_ALIGN_OUT_RIGHT_MID, 3, 0);
    ui_enable(k_ok, k_ready());
    ui_btn_kind(k_ok, k_ready() ? UI_BTN_SOLID : UI_BTN_PLAIN);
}

static void k_set_map(void)
{
    lv_buttonmatrix_set_map(k_keys, k_maps[k_sym ? MAP_DIGITS + k_sym - 1 : MAP_LOWER + k_shift]);
    for (uint32_t i = 0; i <= KEY_BKSP; i++) {
        lv_buttonmatrix_set_button_width(k_keys, i, i == KEY_SHIFT || i == KEY_BKSP ? 3 : 2);
    }
    if (k_shift && !k_sym) {
        lv_buttonmatrix_set_button_ctrl(k_keys, KEY_SHIFT, LV_BUTTONMATRIX_CTRL_CHECKED);
    } else {
        lv_buttonmatrix_clear_button_ctrl(k_keys, KEY_SHIFT, LV_BUTTONMATRIX_CTRL_CHECKED);
    }
    lv_label_set_text(ui_btn_label(k_layer), k_sym ? "ABC" : "123");
}

static void k_type(const char *s)
{
    const size_t n = strlen(k_buf), max = k_naming ? SSID_MAX : PASS_MAX;
    if (n >= max) {
        ui_toast(k_naming ? "Network names are 32 characters at most" : "Passwords are 63 characters at most");
        return;
    }
    strcat(k_buf, s);
    if (k_shift == 1 && !k_sym) {
        k_shift = 0;
        k_set_map();
    }
    k_show();
}

static void k_key_event(lv_event_t *e)
{
    lv_obj_t *m = lv_event_get_target(e);
    const uint32_t id = lv_buttonmatrix_get_selected_button(m);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) {
        return;
    }
    if (id == KEY_SHIFT) {
        if (k_sym) {
            k_sym = 3 - k_sym;
        } else {
            const bool twice = k_shift == 1 && lv_tick_elaps(k_shift_ms) < DOUBLE_TAP_MS;
            k_shift = twice ? 2 : k_shift ? 0 : 1;
            k_shift_ms = lv_tick_get();
        }
        k_set_map();
    } else if (id == KEY_BKSP) {
        const size_t n = strlen(k_buf);
        if (n) {
            k_buf[n - 1] = 0;
        }
        k_show();
    } else {
        k_type(lv_buttonmatrix_get_button_text(m, id));
    }
}

static void k_space_event(lv_event_t *e)
{
    (void)e;
    k_type(" ");
}

static void k_layer_event(lv_event_t *e)
{
    (void)e;
    k_sym = k_sym ? 0 : 1;
    k_shift = 0;
    k_set_map();
}

static void k_eye_event(lv_event_t *e)
{
    (void)e;
    k_reveal = !k_reveal;
    lv_label_set_text(ui_btn_label(k_eye), k_reveal ? HM_ICON_EYE "  Hide" : HM_ICON_EYE "  Show");
    k_show();
}

static void k_step(void)
{
    /* Trying the same network again: start from what was typed. */
    const bool same = !strcmp(k_ssid, s_try.ssid);
    snprintf(k_buf, sizeof k_buf, "%s", k_naming ? k_ssid : same ? s_try.pass : "");
    k_reveal = false;
    k_shift = 0;
    k_sym = 0;
    if (k_naming) {
        lv_label_set_text(k_title, "Other network");
        lv_label_set_text(k_sub, "Step 1 of 2");
        lv_label_set_text(k_hint, "Type the network name exactly as the router has it. Capitals matter.");
    } else {
        lv_label_set_text_fmt(k_title, "Password for %s", k_ssid);
        lv_label_set_text(k_sub, k_hidden ? "Step 2 of 2" : "");
        if (k_hidden) {
            lv_label_set_text(k_hint, "8 to 63 characters. Leave it empty if the network has no password.");
        } else if (s_now.up) {
            lv_label_set_text_fmt(k_hint, "8 to 63 characters. The bridge will leave %s to join this network.",
                                  s_now.saved);
        } else {
            lv_label_set_text(k_hint, "8 to 63 characters. Capitals matter.");
        }
    }
    ui_hide(k_eye, k_naming);
    lv_label_set_text(ui_btn_label(k_eye), HM_ICON_EYE "  Show");
    lv_label_set_text(ui_btn_label(k_ok), k_naming ? "Next" : "Join");
    k_set_map();
    k_show();
}

static void keys_open(const char *ssid, bool naming, bool hidden)
{
    snprintf(k_ssid, sizeof k_ssid, "%s", ssid);
    k_naming = naming;
    k_hidden = hidden;
    k_step();
    ui_wifi_keys_show();
}

static void k_cancel_event(lv_event_t *e)
{
    (void)e;
    memset(k_buf, 0, sizeof k_buf);
    ui_wifi_back();
}

static void k_ok_event(lv_event_t *e)
{
    (void)e;
    if (k_naming) {
        snprintf(k_ssid, sizeof k_ssid, "%.32s", k_buf);
        k_naming = false;
        k_step();
        return;
    }
    join(k_ssid, k_buf, k_hidden, !k_buf[0]);
    memset(k_buf, 0, sizeof k_buf);
    ui_wifi_back();
}

static void k_blink_cb(lv_timer_t *t)
{
    (void)t;
    ui_hide(k_cursor, !lv_obj_has_flag(k_cursor, LV_OBJ_FLAG_HIDDEN));
}

static lv_obj_t *keys_create(void)
{
    lv_obj_t *scr = ui_screen_new();
    ui_hdr_t h = ui_header(scr, "", k_cancel_event);
    k_title = h.title;
    k_sub = ui_label(h.right, F_LABEL, C_MUTED, "");
    lv_obj_t *body = ui_body(scr);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, 8, 0);

    k_field = ui_panel(body);
    lv_obj_set_size(k_field, LV_PCT(100), 72);
    lv_obj_set_style_bg_color(k_field, C_TINT_BG, 0);
    lv_obj_set_style_border_color(k_field, C_TINT_BORDER, 0);
    lv_obj_set_style_pad_ver(k_field, 0, 0);
    lv_obj_set_style_pad_left(k_field, 16, 0);
    lv_obj_set_style_pad_right(k_field, 8, 0);
    lv_obj_set_flex_flow(k_field, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(k_field, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(k_field, 14, 0);
    k_clip = ui_box(k_field);
    lv_obj_set_height(k_clip, 48);
    lv_obj_set_flex_grow(k_clip, 1);
    k_text = ui_label(k_clip, &hm_bc600_30, C_TEXT, "");
    lv_obj_align(k_text, LV_ALIGN_LEFT_MID, 0, 0);
    k_cursor = ui_box(k_clip);
    lv_obj_set_size(k_cursor, 3, 34);
    lv_obj_set_style_bg_color(k_cursor, C_ACCENT, 0);
    lv_obj_set_style_bg_opa(k_cursor, LV_OPA_COVER, 0);
    k_count = ui_label(k_field, F_LABEL, C_ACCENT, "");
    k_eye = ui_btn(k_field, "", k_eye_event, NULL);
    lv_obj_set_size(k_eye, 120, 54);

    k_hint = ui_label(body, F_BODY, C_MUTED, "");

    k_keys = ui_keyboard(body, k_key_event);

    lv_obj_t *row = ui_row(body, 8);
    k_layer = ui_btn(row, "123", k_layer_event, NULL);
    lv_obj_set_width(k_layer, 108);
    lv_obj_t *sp = ui_btn(row, "space", k_space_event, NULL);
    lv_obj_set_flex_grow(sp, 1);
    lv_obj_set_style_text_color(sp, C_MUTED, 0);
    lv_obj_t *c = ui_btn(row, "Cancel", k_cancel_event, NULL);
    lv_obj_set_width(c, 110);
    k_ok = ui_btn(row, "Join", k_ok_event, NULL);
    lv_obj_set_width(k_ok, 140);
    ui_btn_kind(k_ok, UI_BTN_SOLID);
    if (!k_blink) {
        k_blink = lv_timer_create(k_blink_cb, 530, NULL);
    }
    k_set_map();
    return scr;
}

static void keys_refresh(uint32_t dirty)
{
    (void)dirty;
}

const ui_screen_ops_t ui_wifi_keys_ops = { keys_create, keys_refresh, NULL };
