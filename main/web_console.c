/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The web console (issue #48): a read-only debug page on the LAN, so a unit
 * in production can be looked at without a USB cable.
 *
 *   GET /             the page: the live log and the health line
 *   GET /log?from=N   log lines from offset N (text/plain). Headers:
 *                       X-Log-Next  offset to ask for next time
 *                       X-Log-More  1 if more is waiting now
 *                       X-Log-Lost  1 if N was no longer held (lines dropped,
 *                                   or the bridge restarted)
 *                       X-Log-Boot  changes at every restart
 *   GET /health       the HMBRIDGE-HEALTH line, a HMBRIDGE-HEAP line and how
 *                     much log history is kept (text/plain)
 *
 * Plain HTTP on port 80, no password, and nothing here can change the
 * bridge: no console commands. The address is the IP on the System screen.
 *
 * RAM: the server's task stack and every buffer are in PSRAM. Internal RAM
 * pays only for the task's control block, the server's small socket table
 * and lwIP's per-connection state (at most two browsers at once).
 */
#include "web_console.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "health.h"
#include "sdkconfig.h"
#include "weblog.h"

#if CONFIG_HM_WEB_CONSOLE

static const char *TAG = "web";

#define CHUNK 8192 /* log bytes in one reply */

/* Everything a request needs, in PSRAM. The server runs one request at a
 * time in its one task, so one set is enough. Header values must stay put
 * until the reply is sent. */
typedef struct {
    char out[CHUNK];
    char health[HEALTH_LINE_MAX * 2 + 128];
    char query[48];
    char from[24];
    char next[24];
    char boot[12];
} web_buf_t;

static web_buf_t *s_buf;
static httpd_handle_t s_server;

static const char PAGE[] =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<link rel=icon href='data:,'><title>Heatmiser bridge</title><style>"
    "body{margin:0;font:13px/1.45 ui-monospace,Menlo,Consolas,monospace;background:#1b1a18;color:#e8e4dc}"
    "header{position:sticky;top:0;background:#262421;padding:8px 12px;border-bottom:1px solid #3a3733}"
    "#h{white-space:pre-wrap;word-break:break-all;color:#b8b0a3;margin-top:6px}"
    "#log{white-space:pre-wrap;word-break:break-all;padding:8px 12px}"
    ".E{color:#ff7b6b}.W{color:#f0c060}.M{color:#8a847a;font-style:italic}"
    "button,label{font:inherit;color:inherit}"
    "button{background:#3a3733;border:0;padding:3px 10px;border-radius:4px;cursor:pointer}"
    "#st{color:#8a847a}"
    "</style></head><body><header><b>Heatmiser bridge</b> <span id=st></span><br>"
    "<label><input type=checkbox id=f checked> Follow</label> "
    "<button id=p>Pause</button> <button id=c>Clear</button> <button id=s>Save</button>"
    "<div id=h></div></header><div id=log></div><script>"
    "const $=i=>document.getElementById(i),L=$('log'),MAX=5000;"
    "let from='0',boot=null,paused=false,kept=[];"
    "function add(t,c){const d=document.createElement('div');d.textContent=t;"
    "if(c)d.className=c;L.appendChild(d);kept.push(t);"
    "while(kept.length>MAX){L.removeChild(L.firstChild);kept.shift()}}"
    "function kind(t){return t.startsWith('E ')?'E':t.startsWith('W ')?'W':''}"
    "async function poll(){if(!paused){try{for(let i=0;i<16;i++){"
    "const r=await fetch('/log?from='+from,{cache:'no-store'}),t=await r.text(),"
    "b=r.headers.get('X-Log-Boot'),lost=r.headers.get('X-Log-Lost')==='1';"
    "if(boot!==null&&b!==boot)add('--- the bridge restarted ---','M');"
    "else if(lost&&from!=='0')add('--- some lines were dropped before they could be shown ---','M');"
    "boot=b;from=r.headers.get('X-Log-Next')||from;"
    "for(const l of t.split('\\n'))if(l)add(l,kind(l));"
    "if($('f').checked)window.scrollTo(0,document.body.scrollHeight);"
    "if(r.headers.get('X-Log-More')!=='1')break;await new Promise(z=>setTimeout(z,150))}"
    "$('st').textContent='live'}catch(e){$('st').textContent='no reply from the bridge'}}"
    "setTimeout(poll,2000)}"
    "async function health(){try{const r=await fetch('/health',{cache:'no-store'});"
    "$('h').textContent=await r.text()}catch(e){}setTimeout(health,15000)}"
    "$('p').onclick=()=>{paused=!paused;$('p').textContent=paused?'Resume':'Pause';"
    "$('st').textContent=paused?'paused':''};"
    "$('c').onclick=()=>{L.textContent='';kept=[]};"
    "$('s').onclick=()=>{const a=document.createElement('a');"
    "a.href=URL.createObjectURL(new Blob([kept.join('\\n')+'\\n'],{type:'text/plain'}));"
    "a.download='heatmiser-bridge-'+new Date().toISOString().replace(/[:.]/g,'-')+'.log';a.click()};"
    "poll();health();"
    "</script></body></html>";

static void no_cache(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static esp_err_t get_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    no_cache(req);
    return httpd_resp_send(req, PAGE, sizeof PAGE - 1);
}

/* Browsers ask for an icon; answer "none" so the log doesn't get a 404
 * warning each time the page is opened. */
static esp_err_t get_favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t get_log(httpd_req_t *req)
{
    uint64_t from = 0;
    if (httpd_req_get_url_query_str(req, s_buf->query, sizeof s_buf->query) == ESP_OK &&
        httpd_query_key_value(s_buf->query, "from", s_buf->from, sizeof s_buf->from) == ESP_OK) {
        from = strtoull(s_buf->from, NULL, 10);
    }
    uint64_t next;
    bool lost;
    size_t n = weblog_read(from, s_buf->out, sizeof s_buf->out, &next, &lost);
    weblog_stats_t ws;
    weblog_stats(&ws);
    const bool more = next < ws.written; /* the page asks again at once */
    snprintf(s_buf->next, sizeof s_buf->next, "%" PRIu64, next);
    snprintf(s_buf->boot, sizeof s_buf->boot, "%08" PRIx32, weblog_boot_id());
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    no_cache(req);
    httpd_resp_set_hdr(req, "X-Log-Next", s_buf->next);
    httpd_resp_set_hdr(req, "X-Log-Boot", s_buf->boot);
    httpd_resp_set_hdr(req, "X-Log-Lost", lost ? "1" : "0");
    httpd_resp_set_hdr(req, "X-Log-More", more ? "1" : "0");
    return httpd_resp_send(req, s_buf->out, (ssize_t)n);
}

static esp_err_t get_health(httpd_req_t *req)
{
    char *p = s_buf->health;
    const size_t cap = sizeof s_buf->health;
    size_t n = health_format(p, cap - 2);
    p[n++] = '\n';
    n += health_heap_format(p + n, cap - n - 2);
    p[n++] = '\n';
    weblog_stats_t ws;
    weblog_stats(&ws);
    int k = snprintf(p + n, cap - n, "HMBRIDGE-WEBLOG kept=%u cap=%u written=%" PRIu64 " busy_dropped=%" PRIu32 "\n",
                     (unsigned)ws.used, (unsigned)ws.cap, ws.written, ws.dropped);
    if (k > 0) {
        n += (size_t)k < cap - n ? (size_t)k : cap - n - 1;
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    no_cache(req);
    return httpd_resp_send(req, p, (ssize_t)n);
}

esp_err_t web_console_start(void)
{
    if (s_server) {
        return ESP_OK;
    }
    if (!s_buf) {
        s_buf = heap_caps_calloc(1, sizeof *s_buf, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_buf) {
            ESP_LOGE(TAG, "web console: no PSRAM for its buffers");
            return ESP_ERR_NO_MEM;
        }
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT; /* the stack, not internal RAM */
    cfg.stack_size = 6144;
    cfg.task_priority = 2; /* below the bus, the screen and Matter */
    /* Core 0, with Wi-Fi and lwIP. Core 1 belongs to the screen: the RGB
     * panel's bounce-buffer interrupt and LVGL. Unpinned, the server could
     * run there and hold that interrupt off while it built a reply. */
    cfg.core_id = 0;
    cfg.max_open_sockets = 2;
    cfg.backlog_conn = 2;
    cfg.max_uri_handlers = 4;
    cfg.lru_purge_enable = true; /* a third browser closes the oldest connection */
    cfg.max_req_hdr_len = 2048; /* a browser's headers; allocated per request, from PSRAM when large */
    cfg.recv_wait_timeout = 5;
    cfg.send_wait_timeout = 5;
    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "web console did not start: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = get_page },
        { .uri = "/log", .method = HTTP_GET, .handler = get_log },
        { .uri = "/health", .method = HTTP_GET, .handler = get_health },
        { .uri = "/favicon.ico", .method = HTTP_GET, .handler = get_favicon },
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
        httpd_register_uri_handler(s_server, &uris[i]);
    }
    ESP_LOGI(TAG, "web console on port 80: open http://<the IP on the System screen>/ (read-only)");
    return ESP_OK;
}

#else

esp_err_t web_console_start(void)
{
    return ESP_OK;
}

#endif
