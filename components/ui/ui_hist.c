/* SPDX-License-Identifier: Apache-2.0 */
/* Room temperature history for one zone: the last 24 hours, 7 days or 30
 * days as a graph, with the setpoint, the times the stat called for heat
 * and the low, high and heating time over the span.
 *
 * The graph is drawn once into a canvas (in PSRAM, made the first time the
 * screen opens) when the data or the span changes, not on every frame, so
 * the rest of the UI redraws as fast as before. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ui_internal.h"

#define GRAPH_H   (BODY_H - TOUCH_MIN - GAP)
#define CANVAS_W  (SCR_W - 2 * PAD - 2 * PAD - 2)
#define CANVAS_H  (GRAPH_H - 2 * PAD - 2)
/* The plot inside the canvas: room for the °C labels on the left, the
 * legend above and the time labels below. */
#define PLOT_X0   40
#define PLOT_X1   (CANVAS_W - 8)
#define PLOT_Y0   30
#define PLOT_Y1   (CANVAS_H - 26)
/* Draw tasks queued before the canvas layer is flushed, so a month of
 * points does not hold hundreds of tasks at once. */
#define BATCH     96

typedef enum { SPAN_DAY = 0, SPAN_WEEK, SPAN_MONTH, SPAN_COUNT } span_t;
static const char *const s_span_txt[SPAN_COUNT] = { "24 h", "7 days", "30 days" };
static const uint16_t s_span_n[SPAN_COUNT] = { ZH_DAY_N, 7 * 24, ZH_HOUR_N };

/* One point of either series. */
typedef struct {
    int16_t avg, lo, hi;        /* x10; avg ZH_ABSENT for none */
    uint8_t heat;               /* percent of the bucket calling for heat */
    uint8_t set;                /* target, 0 = none */
    bool    data;               /* the stat answered */
} pt_t;

static lv_obj_t *s_scr, *s_title, *s_chip[SPAN_COUNT], *s_canvas, *s_val[4];
static lv_draw_buf_t *s_buf;
static span_t s_span;
static bool s_redraw = true;
static uint32_t s_drawn_ver;

static pt_t *s_pt;              /* ZH_HOUR_N points, PSRAM */
static zh_sample_t *s_day;
static zh_hour_t *s_hours;
static size_t s_n;
static uint32_t s_t0, s_bucket; /* start of the first point, seconds per point */
static bool s_wall;
static zh_summary_t s_sum;

/* ---- the layer --------------------------------------------------------------------------- */

static lv_layer_t s_layer;
static int s_queued;

static void layer_begin(void)
{
    lv_canvas_init_layer(s_canvas, &s_layer);
    s_queued = 0;
}

static void queued(void)
{
    if (++s_queued >= BATCH) {
        lv_canvas_finish_layer(s_canvas, &s_layer);
        layer_begin();
    }
}

static void rect(int x0, int y0, int x1, int y1, lv_color_t c, lv_opa_t opa, int radius)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.bg_opa = opa;
    d.radius = radius;
    lv_area_t a = { x0, y0, x1, y1 };
    lv_draw_rect(&s_layer, &d, &a);
    queued();
}

static void line(int x0, int y0, int x1, int y1, lv_color_t c, lv_opa_t opa, int w, int dash)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = c;
    d.opa = opa;
    d.width = w;
    d.round_start = d.round_end = !dash && w > 1;
    d.dash_width = dash;
    d.dash_gap = dash ? dash * 2 / 3 : 0;
    d.p1.x = x0;
    d.p1.y = y0;
    d.p2.x = x1;
    d.p2.y = y1;
    lv_draw_line(&s_layer, &d);
    queued();
}

/* Text with its top at y; align left, centre or right of x. */
static void text(int x, int y, lv_text_align_t align, const lv_font_t *f, lv_color_t c, const char *s)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = f;
    d.color = c;
    d.text = s;
    d.text_local = 1;
    d.align = align;
    const int w = 240;
    const int x0 = align == LV_TEXT_ALIGN_LEFT ? x : align == LV_TEXT_ALIGN_RIGHT ? x - w : x - w / 2;
    lv_area_t a = { x0, y, x0 + w - 1, y + lv_font_get_line_height(f) };
    lv_draw_label(&s_layer, &d, &a);
    queued();
}

/* ---- data ------------------------------------------------------------------------------------ */

static void load(void)
{
    zone_hist_info_t info = { 0 };
    s_n = s_span_n[s_span];
    if (!s_pt) {
        s_pt = lv_malloc(ZH_HOUR_N * sizeof *s_pt);
        s_day = lv_malloc(ZH_DAY_N * sizeof *s_day);
        s_hours = lv_malloc(ZH_HOUR_N * sizeof *s_hours);
    }
    if (!s_pt || !s_day || !s_hours) {
        s_n = 0;
        return;
    }
    if (s_span == SPAN_DAY) {
        if (!zone_store_hist_day(ui_cur_addr, s_day, s_n, &info)) {
            s_n = 0;
            return;
        }
        s_bucket = ZH_DAY_SLOT_S;
        for (size_t i = 0; i < s_n; i++) {
            const zh_sample_t *d = &s_day[i];
            pt_t *p = &s_pt[i];
            p->avg = p->lo = p->hi = d->t10;
            p->data = !(d->flags & ZH_F_NODATA);
            p->heat = (uint8_t)((d->flags & ZH_F_HEAT_MASK) * 100u / ZH_F_HEAT_FULL);
            p->set = p->data ? d->set : 0;
        }
        zh_day_summary(s_day, s_n, &s_sum);
    } else {
        if (!zone_store_hist_hours(ui_cur_addr, s_hours, s_n, &info)) {
            s_n = 0;
            return;
        }
        s_bucket = ZH_HOUR_S;
        for (size_t i = 0; i < s_n; i++) {
            const zh_hour_t *h = &s_hours[i];
            pt_t *p = &s_pt[i];
            p->avg = h->avg;
            p->lo = h->min;
            p->hi = h->max;
            p->heat = h->heat;
            p->set = h->set;
            p->data = h->avg != ZH_ABSENT || h->heat;
        }
        zh_hour_summary(s_hours, s_n, &s_sum);
    }
    s_wall = info.wall;
    s_t0 = (info.now / s_bucket - (uint32_t)(s_n - 1)) * s_bucket;
}

/* ---- drawing --------------------------------------------------------------------------------- */

static int s_lo, s_hi;          /* the y axis, whole degrees */

static int x_at(uint32_t t)
{
    const int64_t span = (int64_t)s_n * s_bucket;
    return PLOT_X0 + (int)(((int64_t)t - s_t0) * (PLOT_X1 - PLOT_X0) / span);
}

static int y_at(int t10)
{
    return PLOT_Y1 - (t10 - s_lo * 10) * (PLOT_Y1 - PLOT_Y0) / ((s_hi - s_lo) * 10);
}

static int floor_div(int a, int b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

/* A target further than this from every reading (a frost temperature of 7
 * in a warm room) stays off the graph rather than squash the room line. */
#define SET_REACH 50

/* The y axis: the readings (and in the day view the targets near them)
 * with half a degree each side, at least 4 degrees, on whole steps.
 * Returns the step. */
static int axis(void)
{
    int lo = INT16_MAX, hi = INT16_MIN;
    for (size_t i = 0; i < s_n; i++) {
        const pt_t *p = &s_pt[i];
        if (p->avg != ZH_ABSENT) {
            lo = p->lo < lo ? p->lo : lo;
            hi = p->hi > hi ? p->hi : hi;
        }
    }
    const int rlo = lo, rhi = hi;
    for (size_t i = 0; s_span == SPAN_DAY && i < s_n; i++) {
        const int set = s_pt[i].set * 10;
        if (set && set >= rlo - SET_REACH && set <= rhi + SET_REACH) {
            lo = set < lo ? set : lo;
            hi = set > hi ? set : hi;
        }
    }
    s_lo = floor_div(lo - 5, 10);
    s_hi = -floor_div(-(hi + 5), 10);
    while (s_hi - s_lo < 4) {
        s_hi++;
        if (s_hi - s_lo < 4) {
            s_lo--;
        }
    }
    const int step = s_hi - s_lo <= 8 ? 1 : s_hi - s_lo <= 16 ? 2 : 5;
    s_lo = floor_div(s_lo, step) * step;
    s_hi = -floor_div(-s_hi, step) * step;
    return step;
}

static void draw_y_grid(int step)
{
    char buf[12];
    for (int d = s_lo; d <= s_hi; d += step) {
        const int y = y_at(d * 10);
        line(PLOT_X0, y, PLOT_X1, y, C_BORDER, LV_OPA_COVER, 1, 0);
        snprintf(buf, sizeof buf, "%d" DEG, d);
        text(PLOT_X0 - 8, y - 9, LV_TEXT_ALIGN_RIGHT, F_BODY, C_MUTED, buf);
    }
}

static void local(uint32_t t, struct tm *tm)
{
    time_t tt = (time_t)t;
    localtime_r(&tt, tm);
}

/* Time lines and labels. With the wall clock: every 3 hours (day), each
 * midnight with the day's name at noon (week), each midnight with the date
 * on Mondays (month). Before the clock is set: hours or days back from now. */
static void draw_x_grid(void)
{
    static const char *const wd[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    const uint32_t t_end = s_t0 + (uint32_t)s_n * s_bucket;
    const int ylab = PLOT_Y1 + 6;
    char buf[16];
    if (!s_wall) {
        const uint32_t every = s_span == SPAN_DAY ? 3 * 3600u : s_span == SPAN_WEEK ? 86400u : 7 * 86400u;
        for (uint32_t back = 0; back < (uint32_t)s_n * s_bucket; back += every) {
            const int x = x_at(t_end - back);
            line(x, PLOT_Y0, x, PLOT_Y1, C_BORDER, LV_OPA_COVER, 1, 0);
            if (!back) {
                snprintf(buf, sizeof buf, "now");
            } else if (s_span == SPAN_DAY) {
                snprintf(buf, sizeof buf, "-%u h", (unsigned)(back / 3600));
            } else {
                snprintf(buf, sizeof buf, "-%u d", (unsigned)(back / 86400));
            }
            if (x - 30 >= PLOT_X0 - 10) {
                text(x, ylab, LV_TEXT_ALIGN_CENTER, F_BODY, C_MUTED, buf);
            }
        }
        return;
    }
    for (uint32_t t = (s_t0 + 3599) / 3600 * 3600; t <= t_end; t += 3600) {
        struct tm tm;
        local(t, &tm);
        const int x = x_at(t);
        bool tick = false;
        buf[0] = 0;
        if (s_span == SPAN_DAY) {
            tick = tm.tm_min == 0 && tm.tm_hour % 3 == 0;
            snprintf(buf, sizeof buf, "%02d:00", tm.tm_hour);
        } else if (s_span == SPAN_WEEK) {
            tick = tm.tm_hour == 0 && tm.tm_min == 0;
            if (tm.tm_hour == 12 && tm.tm_min == 0) {
                snprintf(buf, sizeof buf, "%s %d", wd[tm.tm_wday], tm.tm_mday);
                text(x, ylab, LV_TEXT_ALIGN_CENTER, F_BODY, C_MUTED, buf);
            }
            buf[0] = 0;
        } else {
            tick = tm.tm_hour == 0 && tm.tm_min == 0;
            if (tick && tm.tm_wday == 1) {
                snprintf(buf, sizeof buf, "%d %s", tm.tm_mday, mon[tm.tm_mon]);
            } else {
                buf[0] = 0;
            }
        }
        if (!tick) {
            continue;
        }
        const bool strong = s_span != SPAN_MONTH || buf[0];
        line(x, PLOT_Y0, x, PLOT_Y1, C_BORDER, strong ? LV_OPA_COVER : LV_OPA_50, 1, 0);
        if (buf[0] && x - 24 > PLOT_X0 - 4 && x + 24 < CANVAS_W) {
            text(x, ylab, LV_TEXT_ALIGN_CENTER, F_BODY, C_MUTED, buf);
        }
    }
}

/* Heating as accent shading, stronger the more of the time the stat called
 * for heat; runs of the same strength are one rectangle. The day view shades
 * the whole height, so overshoot lines up with it; a week or a month of
 * that is too busy, so there it is a strip along the bottom. */
#define HEAT_STRIP 12
#define HEAT_OPA   12       /* per quarter of the time heating */

static void draw_heat(void)
{
    const bool strip = s_span != SPAN_DAY;
    const int top = strip ? PLOT_Y1 - HEAT_STRIP : PLOT_Y0;
    size_t i = 0;
    while (i < s_n) {
        const int level = (s_pt[i].heat + 12) / 25; /* 0-4 */
        size_t j = i + 1;
        while (j < s_n && (s_pt[j].heat + 12) / 25 == level) {
            j++;
        }
        if (level) {
            const int x0 = x_at(s_t0 + (uint32_t)i * s_bucket);
            int x1 = x_at(s_t0 + (uint32_t)j * s_bucket) - 1;
            x1 = x1 < x0 ? x0 : x1;
            rect(x0, top, x1, PLOT_Y1, C_ACCENT, (lv_opa_t)(level * (strip ? 3 * HEAT_OPA : HEAT_OPA)), 0);
        }
        i = j;
    }
}

/* Week and month: the lowest to highest of each hour as a band. */
static void draw_band(void)
{
    for (size_t i = 0; i < s_n; i++) {
        const pt_t *p = &s_pt[i];
        if (p->avg == ZH_ABSENT || p->hi <= p->lo) {
            continue;
        }
        const int x0 = x_at(s_t0 + (uint32_t)i * s_bucket);
        int x1 = x_at(s_t0 + (uint32_t)(i + 1) * s_bucket) - 1;
        x1 = x1 < x0 ? x0 : x1;
        rect(x0, y_at(p->hi), x1, y_at(p->lo), C_TEXT, LV_OPA_20, 0);
    }
}

/* Day: the target as a dashed step line, broken where the stat was off or
 * not answering. */
static void draw_setpoint(void)
{
    int prev_y = -1;
    size_t i = 0;
    while (i < s_n) {
        const uint8_t set = s_pt[i].set;
        size_t j = i + 1;
        while (j < s_n && s_pt[j].set == set) {
            j++;
        }
        if (set && set >= s_lo && set <= s_hi) {
            const int y = y_at(set * 10);
            const int x0 = x_at(s_t0 + (uint32_t)i * s_bucket);
            const int x1 = x_at(s_t0 + (uint32_t)j * s_bucket);
            if (prev_y >= 0 && prev_y != y) {
                line(x0, prev_y, x0, y, C_MUTED, LV_OPA_70, 2, 0);
            }
            line(x0, y, x1, y, C_MUTED, LV_OPA_70, 2, 6);
            prev_y = y;
        } else {
            prev_y = -1;
        }
        i = j;
    }
}

/* The room temperature: a line through the readings, broken at gaps, with a
 * dot on the latest. */
static void draw_room(void)
{
    int px = 0, py = 0;
    bool have = false;
    for (size_t i = 0; i < s_n; i++) {
        const pt_t *p = &s_pt[i];
        if (p->avg == ZH_ABSENT) {
            have = false;
            continue;
        }
        const int x = x_at(s_t0 + (uint32_t)i * s_bucket + s_bucket / 2);
        const int y = y_at(p->avg);
        const bool alone = (i == 0 || s_pt[i - 1].avg == ZH_ABSENT) &&
                           (i + 1 == s_n || s_pt[i + 1].avg == ZH_ABSENT);
        if (have) {
            line(px, py, x, y, C_TEXT, LV_OPA_COVER, 2, 0);
        } else if (alone) {
            rect(x - 1, y - 1, x + 1, y + 1, C_TEXT, LV_OPA_COVER, 1);
        }
        px = x;
        py = y;
        have = true;
    }
    for (size_t i = s_n; i-- > 0;) {
        if (s_pt[i].avg != ZH_ABSENT) {
            const int x = x_at(s_t0 + (uint32_t)i * s_bucket + s_bucket / 2);
            const int y = y_at(s_pt[i].avg);
            rect(x - 5, y - 5, x + 5, y + 5, C_TEXT, LV_OPA_COVER, LV_RADIUS_CIRCLE);
            rect(x - 2, y - 2, x + 2, y + 2, C_TILE, LV_OPA_COVER, LV_RADIUS_CIRCLE);
            break;
        }
    }
}

static void draw_legend(void)
{
    int x = PLOT_X0;
    const int y = 4, mid = y + 10;
    line(x, mid, x + 22, mid, C_TEXT, LV_OPA_COVER, 2, 0);
    text(x + 30, y, LV_TEXT_ALIGN_LEFT, F_BODY, C_MUTED, s_span == SPAN_DAY ? "Room" : "Room, hourly average");
    x += s_span == SPAN_DAY ? 100 : 210;
    if (s_span == SPAN_DAY) {
        line(x, mid, x + 22, mid, C_MUTED, LV_OPA_70, 2, 6);
        text(x + 30, y, LV_TEXT_ALIGN_LEFT, F_BODY, C_MUTED, "Target");
        x += 104;
    } else {
        rect(x, mid - 7, x + 22, mid + 7, C_TEXT, LV_OPA_20, 2);
        text(x + 30, y, LV_TEXT_ALIGN_LEFT, F_BODY, C_MUTED, "Low to high");
        x += 136;
    }
    rect(x, mid - 7, x + 22, mid + 7, C_ACCENT, (lv_opa_t)(4 * (s_span == SPAN_DAY ? HEAT_OPA : 3 * HEAT_OPA)), 2);
    text(x + 30, y, LV_TEXT_ALIGN_LEFT, F_BODY, C_MUTED, "Heating");
}

static void draw(void)
{
    if (!s_buf) {
        s_buf = lv_draw_buf_create(CANVAS_W, CANVAS_H, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
        if (!s_buf) {
            return;
        }
        lv_canvas_set_draw_buf(s_canvas, s_buf);
    }
    lv_canvas_fill_bg(s_canvas, C_TILE, LV_OPA_COVER);
    layer_begin();
    if (!s_n || s_sum.min == ZH_ABSENT) {
        text(CANVAS_W / 2, CANVAS_H / 2 - 30, LV_TEXT_ALIGN_CENTER, F_LABEL, C_TEXT, "No readings yet");
        text(CANVAS_W / 2, CANVAS_H / 2 - 4, LV_TEXT_ALIGN_CENTER, F_BODY, C_MUTED,
             s_span == SPAN_DAY ? "A point every 5 minutes" : "A point every hour");
    } else {
        const int step = axis();
        draw_heat();
        draw_y_grid(step);
        draw_x_grid();
        if (s_span == SPAN_DAY) {
            draw_setpoint();
        } else {
            draw_band();
        }
        draw_room();
        draw_legend();
    }
    lv_canvas_finish_layer(s_canvas, &s_layer);
    lv_obj_invalidate(s_canvas);
}

/* ---- the numbers under the graph ------------------------------------------------------------- */

static void show_numbers(void)
{
    zone_view_t v;
    char buf[32];
    if (ui_zone(ui_cur_addr, &v) && v.have && v.link != HM_LINK_OFFLINE && v.room_t10 != ZONE_T_ABSENT) {
        ui_fmt_temp(buf, sizeof buf, v.room_t10);
    } else {
        snprintf(buf, sizeof buf, "--");
    }
    lv_label_set_text(s_val[0], buf);
    ui_fmt_temp(buf, sizeof buf, s_sum.min == ZH_ABSENT ? ZONE_T_ABSENT : s_sum.min);
    lv_label_set_text(s_val[1], buf);
    ui_fmt_temp(buf, sizeof buf, s_sum.max == ZH_ABSENT ? ZONE_T_ABSENT : s_sum.max);
    lv_label_set_text(s_val[2], buf);
    const unsigned h = (unsigned)(s_sum.heat_min / 60), m = (unsigned)(s_sum.heat_min % 60);
    if (!s_sum.data_min && !s_sum.heat_min) {
        snprintf(buf, sizeof buf, "--");
    } else if (h == 0) {
        snprintf(buf, sizeof buf, "%u min", m);
    } else if (h >= 24) {
        snprintf(buf, sizeof buf, "%u h", h + (m >= 30));
    } else {
        snprintf(buf, sizeof buf, "%u h %02u min", h, m);
    }
    lv_label_set_text(s_val[3], buf);
}

static void update(void)
{
    load();
    draw();
    show_numbers();
    s_drawn_ver = zone_store_hist_version();
    s_redraw = false;
}

/* ---- screen ------------------------------------------------------------------------------------ */

static void back_event(lv_event_t *e)
{
    (void)e;
    ui_show_zone(ui_cur_addr);
}

static void chips(void)
{
    for (int i = 0; i < SPAN_COUNT; i++) {
        ui_btn_kind(s_chip[i], i == (int)s_span ? UI_BTN_SOLID : UI_BTN_PLAIN);
    }
}

static void span_event(lv_event_t *e)
{
    s_span = (span_t)(intptr_t)lv_event_get_user_data(e);
    chips();
    update();
}

void hist_open(uint8_t addr)
{
    if (addr != ui_cur_addr) {
        s_span = SPAN_DAY;
    }
    ui_cur_addr = addr;
    s_redraw = true;
}

static void hist_refresh(uint32_t dirty)
{
    zone_view_t v;
    if (!ui_cur_addr || !(dirty & (1u << (ui_cur_addr - 1))) || !ui_zone(ui_cur_addr, &v)) {
        return;
    }
    ui_marquee_text(s_title, v.cfg.name);
    chips();
    if (s_redraw) {
        update();
    } else {
        show_numbers();
    }
}

static void hist_tick(void)
{
    if (s_redraw || zone_store_hist_version() != s_drawn_ver) {
        update();
    }
}

/* A canvas frees the buffer it draws into. When the accent changes, the new
 * screen is built (and drawn) before the old one goes, so each canvas frees
 * its own. */
static void canvas_deleted(lv_event_t *e)
{
    lv_draw_buf_t *b = lv_canvas_get_draw_buf(lv_event_get_target(e));
    if (b) {
        lv_draw_buf_destroy(b);
    }
    if (b == s_buf) {
        s_buf = NULL;
        s_redraw = true;
    }
}

static lv_obj_t *hist_create(void)
{
    s_scr = ui_screen_new();
    ui_hdr_t h = ui_header(s_scr, "", back_event);
    s_title = h.title;
    ui_label_marquee(s_title);
    lv_obj_set_style_max_width(s_title, 330, 0);
    lv_obj_set_style_pad_column(h.right, 8, 0);
    for (int i = 0; i < SPAN_COUNT; i++) {
        s_chip[i] = ui_btn(h.right, s_span_txt[i], span_event, (void *)(intptr_t)i);
        lv_obj_set_size(s_chip[i], 92, 44);
        lv_obj_set_style_pad_hor(s_chip[i], 4, 0);
    }

    lv_obj_t *body = ui_body(s_scr);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, GAP, 0);

    lv_obj_t *graph = ui_panel(body);
    lv_obj_set_size(graph, LV_PCT(100), GRAPH_H);
    s_canvas = lv_canvas_create(graph);
    lv_obj_set_size(s_canvas, CANVAS_W, CANVAS_H);
    lv_obj_add_event_cb(s_canvas, canvas_deleted, LV_EVENT_DELETE, NULL);
    s_buf = NULL;
    s_redraw = true;

    static const char *const caps[4] = { "NOW", "LOW", "HIGH", "HEATING" };
    lv_obj_t *row = ui_row(body, GAP);
    lv_obj_set_height(row, TOUCH_MIN);
    for (int i = 0; i < 4; i++) {
        lv_obj_t *p = ui_panel(row);
        lv_obj_set_height(p, LV_PCT(100));
        lv_obj_set_flex_grow(p, i == 3 ? 8 : 5); /* "11 h 09 min" needs the room */
        lv_obj_set_style_pad_hor(p, 14, 0);
        lv_obj_set_style_pad_ver(p, 0, 0);
        lv_obj_t *c = ui_caption(p, caps[i]);
        lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
        s_val[i] = ui_label(p, &hm_bc600_30, i == 3 ? C_ACCENT : C_TEXT, "--");
        lv_obj_align(s_val[i], LV_ALIGN_RIGHT_MID, 0, 0);
    }
    return s_scr;
}

const ui_screen_ops_t ui_hist_ops = { hist_create, hist_refresh, hist_tick };
