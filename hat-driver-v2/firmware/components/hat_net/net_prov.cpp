// Setup portal on the SoftAP: a captive-portal page
// (esp_http_server) plus a tiny DNS responder that answers every A query
// with the AP's own address, so phones pop the page up by themselves.
//
// HTTP API:
//   GET  /             the page (inline HTML/CSS/JS, no external resources)
//   GET  /api/schema   {id, name, fw, ap_default, fields:[...]}  (PORTAL settings)
//   GET  /api/scan     {aps:[{ssid, rssi, secure}]}  one per SSID, cached 10 s
//   POST /api/apply    {values:{key:value}, ap_pass?} -> {ok:true} | 400 {error, key?}
//   GET  /api/status   {phase: idle|trying|saved|failed, reason, ap_default,
//                       ip?, host?, mqtt?}
//   anything else      302 to http://192.168.4.1/ (absolute: OS captive probes)
//
// Security model: WPA2 AP with the setup password (forced change away from
// the shared default on the first save), up only for the portal window.
// Secrets are write-only: never sent to the browser, empty = unchanged.
// /api/apply only validates; the net task tests the Wi-Fi credentials in
// RAM and commits the whole form only when the network works.

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "net_internal.hpp"
#include "net_portal_form.hpp"

namespace hat::net::prov {

static const char *TAG = "portal";

namespace {

httpd_handle_t    s_httpd = nullptr;
TaskHandle_t      s_dns_task = nullptr;
std::atomic<bool> s_dns_run{false};
uint32_t          s_ap_ip = 0;            // network byte order

constexpr size_t  BODY_MAX      = 2048;
constexpr size_t  SCAN_MAX      = 32;
constexpr int     SCAN_WAIT_MS  = 8000;    // also bounds a portal close during a scan
constexpr int64_t SCAN_CACHE_MS = 10000;

// /api/scan cache (httpd task only).
char    *s_scan_json = nullptr;
int64_t  s_scan_at   = 0;

// ---------------------------------------------------------------------
// DNS: answer every query for an A record with the AP address.
// ---------------------------------------------------------------------
void dns_task(void *)
{
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "DNS socket failed");
        s_dns_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    sockaddr_in addr = {};
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    timeval tv = { .tv_sec = 0, .tv_usec = 500000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (bind(sock, (sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "DNS bind failed");
        close(sock);
        s_dns_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    uint8_t buf[512];
    while (s_dns_run.load()) {
        sockaddr_in from = {};
        socklen_t flen = sizeof(from);
        const int n = recvfrom(sock, buf, sizeof(buf) - 16, 0, (sockaddr *)&from, &flen);
        if (n < 12) continue;
        const uint16_t flags = (uint16_t)((buf[2] << 8) | buf[3]);
        const uint16_t qd    = (uint16_t)((buf[4] << 8) | buf[5]);
        if ((flags & 0x8000) || qd < 1) continue;            // not a query
        // Walk the first question name.
        int p = 12;
        while (p < n && buf[p] != 0) {
            if ((buf[p] & 0xC0) != 0) { p = n; break; }       // no pointers in queries
            p += buf[p] + 1;
        }
        if (p + 5 > n) continue;
        p++;                                                  // zero label
        const uint16_t qtype = (uint16_t)((buf[p] << 8) | buf[p + 1]);
        p += 4;                                               // QTYPE + QCLASS
        const bool answer = (qtype == 1 /* A */ || qtype == 255 /* ANY */);

        buf[2] = 0x80 | (buf[2] & 0x01);                      // QR, keep RD
        buf[3] = 0x80;                                        // RA, NOERROR
        buf[4] = 0; buf[5] = 1;                               // QDCOUNT
        buf[6] = 0; buf[7] = answer ? 1 : 0;                  // ANCOUNT
        buf[8] = buf[9] = buf[10] = buf[11] = 0;              // NS, AR
        int len = p;
        if (answer) {
            const uint8_t rr[] = { 0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01,
                                   0x00, 0x00, 0x00, 0x3C, 0x00, 0x04 };
            memcpy(&buf[len], rr, sizeof(rr));
            len += sizeof(rr);
            memcpy(&buf[len], &s_ap_ip, 4);
            len += 4;
        }
        sendto(sock, buf, len, 0, (sockaddr *)&from, flen);
    }
    close(sock);
    s_dns_task = nullptr;
    vTaskDelete(nullptr);
}

// ---------------------------------------------------------------------
// The page. ES2017 (fetch/async): current phone browsers only.
// ---------------------------------------------------------------------
const char PAGE[] = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Desk setup</title><style>
body{font-family:system-ui,sans-serif;max-width:30em;margin:1em auto;padding:0 1em;color:#222}
label{display:block;margin-top:.9em}small{display:block;color:#666}
input,select{width:100%;padding:.5em;box-sizing:border-box;font-size:1em}
.cb input{width:auto}.pw{display:flex;gap:.4em}.pw button{padding:0 .8em}
button#go{margin-top:1.4em;padding:.7em 1.6em;font-size:1em}
summary{margin-top:1.2em;cursor:pointer}#msg{font-weight:bold}.err{color:#b00}
</style></head><body><h2 id="t">Desk setup</h2><small id="sub"></small>
<form id="f"><label>Wi-Fi network<select id="nets"><option value="">Scanning...</option></select></label>
<label>Network name (SSID)<input id="ssid" maxlength="32" required></label>
<label>Wi-Fi password<span class="pw"><input id="pass" type="password" maxlength="64"><button type="button">show</button></span></label>
<label id="apl">New password for this setup network<span class="pw"><input id="ap" type="password" minlength="8" maxlength="63"><button type="button">show</button></span><small id="aph"></small></label>
<details><summary>More settings</summary><div id="more"></div></details>
<button id="go">Connect</button></form><p id="msg"></p>
<script>
const $=i=>document.getElementById(i);let S;
const L={name:'Device name',site:'Site',tz:'Time zone',mqtt_uri:'MQTT broker',mqtt_user:'MQTT user',mqtt_pass:'MQTT password',ha_disc:'Home Assistant discovery'};
const R={wrong_password:'Wrong Wi-Fi password.',network_not_found:'Network not found.',timeout:'The network did not answer in time.',ap_pass_required:'Choose a new setup password (at least 8 characters, not the default).',invalid_value:'Invalid value',too_long:'Value too long',unknown_key:'Unknown setting',busy:'A test is already running.',storage_error:'Saving failed.'};
const KEEP='stored - leave empty to keep';
function msg(t,e){const m=$('msg');m.textContent=t;m.className=e?'err':''}
for(const b of document.querySelectorAll('.pw button'))b.onclick=()=>{const i=b.previousElementSibling;i.type=i.type=='password'?'text':'password';b.textContent=i.type=='password'?'show':'hide'};
async function j(u,o){const r=await fetch(u,o);const d=await r.json().catch(()=>({}));if(!r.ok)throw d;return d}
async function init(){S=await j('/api/schema');$('t').textContent=S.name+' setup';$('sub').textContent='Device '+S.id+', firmware '+S.fw;
for(const f of S.fields){if(f.key=='wifi_ssid'){$('ssid').value=f.value||'';continue}
if(f.key=='wifi_pass'){if(f.set)$('pass').placeholder=KEEP;continue}
const l=document.createElement('label'),i=document.createElement('input');i.name=f.key;l.append((L[f.key]||f.key)+' ');
if(f.type=='bool'){i.type='checkbox';i.checked=!!f.value;l.className='cb'}else{if(f.secret){i.type='password';if(f.set)i.placeholder=KEEP}else i.value=f.value==null?'':f.value;if(f.max_len)i.maxLength=f.max_len}
const h=document.createElement('small');h.textContent=f.help;l.append(i,h);$('more').append(l)}
$('ap').required=S.ap_default;$('aph').textContent=S.ap_default?'Required: replaces the shared default password.':'Optional: leave empty to keep it.';scan()}
async function scan(){const n=$('nets');try{const d=await j('/api/scan');n.innerHTML='<option value="">- choose or type below -</option>';
for(const a of d.aps){const o=document.createElement('option');o.value=a.ssid;o.textContent=a.ssid+' ('+a.rssi+' dBm'+(a.secure?'':', open')+')';n.append(o)}}catch(e){n.innerHTML='<option value="">Scan failed - type the name below</option>'}}
$('nets').onchange=e=>{if(e.target.value)$('ssid').value=e.target.value};
$('f').onsubmit=async e=>{e.preventDefault();const v={wifi_ssid:$('ssid').value,wifi_pass:$('pass').value};
for(const i of $('more').querySelectorAll('input'))v[i.name]=i.type=='checkbox'?i.checked:i.value;
const b={values:v};if($('ap').value)b.ap_pass=$('ap').value;msg('Checking...');
try{await j('/api/apply',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(b)});$('go').disabled=true;poll(0)}
catch(d){msg((R[d.error]||d.error||'Request failed')+(d.key&&d.error!='ap_pass_required'?' ('+(L[d.key]||d.key)+')':''),1)}};
async function poll(t){let d;try{d=await j('/api/status')}catch(e){setTimeout(()=>poll(t),1500);return}
if(d.phase=='trying'){msg('Connecting to the network - your phone may drop off this setup network for a moment...');setTimeout(()=>poll(t),1000);return}
if(d.phase=='failed'){$('go').disabled=false;msg((R[d.reason]||'Failed: '+d.reason)+' Nothing was saved.',1);return}
if(d.phase!='saved'){$('go').disabled=false;return}
let m='Saved. The desk is on your network: http://'+d.ip+'/ ('+d.host+').';
if(d.mqtt=='connected')m+=' MQTT broker connected.';
else if(d.mqtt!='disabled'){if(!t)t=Date.now();if(Date.now()-t<10000){msg(m+' Waiting for the MQTT broker...');setTimeout(()=>poll(t),1000);return}m+=' Saved, the broker has not answered yet.'}
msg(m+' This setup network closes in a moment.')}
init().catch(()=>msg('Could not load the settings - reload the page.',1));
</script></body></html>)HTML";

// ---------------------------------------------------------------------
// Handlers (httpd task, CPU1)
// ---------------------------------------------------------------------
esp_err_t send_json(httpd_req_t *req, const char *status, cJSON *doc)
{
    char *txt = doc ? cJSON_PrintUnformatted(doc) : nullptr;
    cJSON_Delete(doc);
    if (!txt) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t r = httpd_resp_send(req, txt, HTTPD_RESP_USE_STRLEN);
    free(txt);
    return r;
}

esp_err_t send_error(httpd_req_t *req, const char *status, const char *error, const char *key)
{
    cJSON *d = cJSON_CreateObject();
    if (d) {
        cJSON_AddStringToObject(d, "error", error);
        if (key) cJSON_AddStringToObject(d, "key", key);
    }
    return send_json(req, status, d);
}

esp_err_t on_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, PAGE, sizeof(PAGE) - 1);
}

esp_err_t on_get(httpd_req_t *req)
{
    if (strcmp(req->uri, "/") == 0 || strcmp(req->uri, "/index.html") == 0) {
        return on_page(req);
    }
    // Every other URL (OS captive-portal probes included) -> the page, by
    // an absolute URL: a relative "/" would keep the probe's host name.
    char loc[40];
    const uint8_t *ip = (const uint8_t *)&s_ap_ip;
    snprintf(loc, sizeof(loc), "http://%u.%u.%u.%u/", ip[0], ip[1], ip[2], ip[3]);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", loc);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, nullptr, 0);
}

esp_err_t on_schema(httpd_req_t *req)
{
    return send_json(req, "200 OK", schema_json(esp_app_get_description()->version));
}

esp_err_t on_scan(httpd_req_t *req)
{
    const int64_t now = now_ms();
    if (!s_scan_json || now - s_scan_at > SCAN_CACHE_MS) {
        auto *aps = static_cast<wifi::ScanAp *>(calloc(SCAN_MAX, sizeof(wifi::ScanAp)));
        if (!aps) return send_error(req, "500 Internal Server Error", "no_memory", nullptr);
        size_t n = 0;
        const esp_err_t e = wifi::scan_blocking(aps, SCAN_MAX, &n, SCAN_WAIT_MS);
        if (e != ESP_OK) {
            free(aps);
            return send_error(req, "503 Service Unavailable", "scan_failed", nullptr);
        }
        cJSON *d = cJSON_CreateObject();
        cJSON *arr = d ? cJSON_AddArrayToObject(d, "aps") : nullptr;
        // Strongest first already; one entry per SSID (mesh / multi-AP).
        for (size_t i = 0; arr && i < n; ++i) {
            if (aps[i].ssid[0] == '\0') continue;                   // hidden
            bool dup = false;
            for (size_t k = 0; k < i && !dup; ++k) dup = strcmp(aps[k].ssid, aps[i].ssid) == 0;
            if (dup) continue;
            cJSON *o = cJSON_CreateObject();
            if (!o) break;
            cJSON_AddStringToObject(o, "ssid", aps[i].ssid);
            cJSON_AddNumberToObject(o, "rssi", aps[i].rssi);
            cJSON_AddBoolToObject(o, "secure", aps[i].secure);
            cJSON_AddItemToArray(arr, o);
        }
        free(aps);
        char *txt = arr ? cJSON_PrintUnformatted(d) : nullptr;
        cJSON_Delete(d);
        if (!txt) return send_error(req, "500 Internal Server Error", "no_memory", nullptr);
        free(s_scan_json);
        s_scan_json = txt;
        s_scan_at   = now_ms();
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, s_scan_json, HTTPD_RESP_USE_STRLEN);
}

esp_err_t on_apply(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > BODY_MAX) {
        return send_error(req, "400 Bad Request", "bad_request", nullptr);
    }
    char *body = static_cast<char *>(calloc(1, req->content_len + 1));
    auto *p = static_cast<Pending *>(calloc(1, sizeof(Pending)));
    if (!body || !p) {
        free(body);
        free(p);
        return send_error(req, "500 Internal Server Error", "no_memory", nullptr);
    }
    size_t got = 0;
    while (got < req->content_len) {
        const int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) {
            memset(body, 0, req->content_len);
            free(body);
            free(p);
            return ESP_FAIL;
        }
        got += (size_t)r;
    }
    const char *err = nullptr;
    const char *key = nullptr;
    const esp_err_t e = parse_apply(body, p, &err, &key);
    memset(body, 0, req->content_len);         // passwords
    free(body);
    if (e != ESP_OK) {
        free(p);
        ESP_LOGW(TAG, "apply rejected: %s%s%s", err, key ? " key=" : "", key ? key : "");
        return send_error(req, "400 Bad Request", err, key);
    }
    const char *ssid_log = p->ssid;
    ESP_LOGI(TAG, "apply: testing \"%s\" (%u settings)", ssid_log, (unsigned)p->n);
    if (wifi::portal_try(p) != ESP_OK) {
        wipe_pending(p);
        free(p);
        return send_error(req, "409 Conflict", "busy", nullptr);
    }
    // p belongs to the net task now.
    cJSON *d = cJSON_CreateObject();
    if (d) cJSON_AddBoolToObject(d, "ok", true);
    return send_json(req, "200 OK", d);
}

esp_err_t on_status(httpd_req_t *req)
{
    wifi::TryStatus st;
    wifi::portal_try_status(&st);
    static const char *const PHASE[] = { "idle", "trying", "saved", "failed" };
    cJSON *d = cJSON_CreateObject();
    if (d) {
        cJSON_AddStringToObject(d, "phase", PHASE[(int)st.phase]);
        cJSON_AddStringToObject(d, "reason", st.reason);
        cJSON_AddBoolToObject(d, "ap_default", ap_pass_is_default());
        if (st.phase == wifi::TryPhase::Saved) {
            char host[48];
            snprintf(host, sizeof(host), "%s.local", config::device_id());
            cJSON_AddStringToObject(d, "ip", st.ip);
            cJSON_AddStringToObject(d, "host", host);
            cJSON_AddStringToObject(d, "mqtt", mqtt::state_name());
        }
    }
    return send_json(req, "200 OK", d);
}

} // namespace

esp_err_t start()
{
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    esp_netif_ip_info_t ip = {};
    if (!ap || esp_netif_get_ip_info(ap, &ip) != ESP_OK || ip.ip.addr == 0) {
        ESP_LOGE(TAG, "no SoftAP netif");
        return ESP_FAIL;
    }
    s_ap_ip = ip.ip.addr;

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.core_id          = NET_CORE;
    hc.task_priority    = 3;
    hc.stack_size       = 6144;
    hc.max_open_sockets = 4;           // lwIP has 10 sockets; MQTT/DNS need some
    hc.lru_purge_enable = true;
    hc.uri_match_fn     = httpd_uri_match_wildcard;
    esp_err_t e = httpd_start(&s_httpd, &hc);
    if (e != ESP_OK) {
        s_httpd = nullptr;
        return e;
    }
    // Specific URIs first: the wildcard catch-all must come last.
    const httpd_uri_t uris[] = {
        { .uri = "/api/schema", .method = HTTP_GET,  .handler = on_schema, .user_ctx = nullptr },
        { .uri = "/api/scan",   .method = HTTP_GET,  .handler = on_scan,   .user_ctx = nullptr },
        { .uri = "/api/status", .method = HTTP_GET,  .handler = on_status, .user_ctx = nullptr },
        { .uri = "/api/apply",  .method = HTTP_POST, .handler = on_apply,  .user_ctx = nullptr },
        { .uri = "/*",          .method = HTTP_GET,  .handler = on_get,    .user_ctx = nullptr },
    };
    for (const httpd_uri_t &u : uris) httpd_register_uri_handler(s_httpd, &u);

    s_dns_run.store(true);
    if (xTaskCreatePinnedToCore(dns_task, "net_dns", 3072, nullptr, 3,
                                &s_dns_task, NET_CORE) != pdPASS) {
        s_dns_task = nullptr;
        ESP_LOGW(TAG, "DNS task not started — portal reachable by IP only");
    }
    return ESP_OK;
}

void stop()
{
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = nullptr;
    }
    free(s_scan_json);
    s_scan_json = nullptr;
    s_dns_run.store(false);
    for (int i = 0; i < 20 && s_dns_task; ++i) vTaskDelay(pdMS_TO_TICKS(100));
}

} // namespace hat::net::prov
