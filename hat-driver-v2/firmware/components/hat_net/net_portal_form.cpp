// Portal form logic — see net_portal_form.hpp.

#include "net_portal_form.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

namespace hat::net::prov {

namespace {

void wipe(void *p, size_t len)
{
    volatile char *c = static_cast<volatile char *>(p);
    while (len--) *c++ = 0;
}

const char *type_name(config::Type t)
{
    switch (t) {
    case config::Type::Str:  return "str";
    case config::Type::Int:  return "int";
    case config::Type::Bool: return "bool";
    }
    return "str";
}

bool parse_bool(const char *s, bool *out)
{
    if (!strcasecmp(s, "1") || !strcasecmp(s, "true") || !strcasecmp(s, "on") ||
        !strcasecmp(s, "yes")) {
        *out = true;
        return true;
    }
    if (!strcasecmp(s, "0") || !strcasecmp(s, "false") || !strcasecmp(s, "off") ||
        !strcasecmp(s, "no")) {
        *out = false;
        return true;
    }
    return false;
}

// JSON value -> settings text. False = not a usable type / too long.
bool to_text(const cJSON *v, char *out, size_t cap)
{
    if (cJSON_IsString(v)) {
        if (strlen(v->valuestring) >= cap) return false;
        strcpy(out, v->valuestring);
        return true;
    }
    if (cJSON_IsBool(v)) {
        snprintf(out, cap, "%d", cJSON_IsTrue(v) ? 1 : 0);
        return true;
    }
    if (cJSON_IsNumber(v)) {
        const double d = v->valuedouble;
        if (d != (double)(long long)d) return false;
        snprintf(out, cap, "%lld", (long long)d);
        return true;
    }
    return false;
}

// An unset setting submitted at its current (default) value stays unset,
// so it keeps following the defaults of later images.
bool unset_at_default(const config::Item &it, const char *text)
{
    if (config::is_set(it.key)) return false;
    switch (it.type) {
    case config::Type::Str:
        return strcmp(text, it.def_str ? it.def_str : "") == 0;
    case config::Type::Int:
        return strtol(text, nullptr, 10) == (long)it.def_int && text[0] != '\0';
    case config::Type::Bool: {
        bool b = false;
        // ha_disc's effective unset value depends on the site.
        const bool eff = strcmp(it.key, "ha_disc") == 0 ? config::ha_disc_effective()
                                                        : it.def_int != 0;
        return parse_bool(text, &b) && b == eff;
    }
    }
    return false;
}

bool add_kv(Pending *p, const config::Item *it, const char *value)
{
    for (size_t i = 0; i < p->n; ++i) {
        if (p->kv[i].it == it) {
            strlcpy(p->kv[i].value, value, sizeof(p->kv[i].value));
            return true;
        }
    }
    if (p->n >= Pending::MAX_KV) return false;
    p->kv[p->n].it = it;
    strlcpy(p->kv[p->n].value, value, sizeof(p->kv[p->n].value));
    p->n++;
    return true;
}

} // namespace

bool qr_escape(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (; *in; ++in) {
        const char c = *in;
        const bool special = c == '\\' || c == ';' || c == ',' || c == ':' || c == '"';
        if (o + (special ? 2 : 1) >= cap) {
            if (cap) out[0] = '\0';
            return false;
        }
        if (special) out[o++] = '\\';
        out[o++] = c;
    }
    if (o >= cap) return false;
    out[o] = '\0';
    return true;
}

bool wifi_qr(char *out, size_t cap, const char *ssid, const char *pass)
{
    char s[2 * 32 + 1];
    char p[2 * 64 + 1];
    if (!qr_escape(ssid, s, sizeof(s))) s[0] = '\0';
    if (pass && pass[0] && qr_escape(pass, p, sizeof(p))) {
        const int n = snprintf(out, cap, "WIFI:T:WPA;S:%s;P:%s;;", s, p);
        wipe(p, sizeof(p));
        if (n > 0 && (size_t)n < cap) return true;
    }
    snprintf(out, cap, "WIFI:T:WPA;S:%s;;", s);
    return false;
}

bool ap_pass_is_default()
{
    char ap[config::VALUE_MAX];
    config::ap_password(ap, sizeof(ap));
    const bool def = strcmp(ap, config::AP_PASS_DEFAULT) == 0;
    wipe(ap, sizeof(ap));
    return def;
}

cJSON *schema_json(const char *fw_version)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return nullptr;
    char name[config::VALUE_MAX];
    config::device_name(name, sizeof(name));
    cJSON_AddStringToObject(root, "id", config::device_id());
    cJSON_AddStringToObject(root, "name", name);
    cJSON_AddStringToObject(root, "fw", fw_version ? fw_version : "");
    cJSON_AddBoolToObject(root, "ap_default", ap_pass_is_default());
    cJSON *fields = cJSON_AddArrayToObject(root, "fields");
    if (!fields) {
        cJSON_Delete(root);
        return nullptr;
    }
    char v[config::VALUE_MAX];
    for (size_t i = 0; i < config::count(); ++i) {
        const config::Item &it = *config::item(i);
        if (!(it.flags & config::PORTAL)) continue;
        cJSON *f = cJSON_CreateObject();
        if (!f) break;
        cJSON_AddItemToArray(fields, f);
        cJSON_AddStringToObject(f, "key", it.key);
        cJSON_AddStringToObject(f, "type", type_name(it.type));
        cJSON_AddStringToObject(f, "help", it.help ? it.help : "");
        cJSON_AddBoolToObject(f, "set", config::is_set(it.key));
        const bool secret = (it.flags & config::SECRET) != 0;
        if (secret) cJSON_AddBoolToObject(f, "secret", true);
        if (it.type == config::Type::Str) {
            cJSON_AddNumberToObject(f, "max_len", it.max_len);
        } else if (it.type == config::Type::Int) {
            cJSON_AddNumberToObject(f, "min", it.min);
            cJSON_AddNumberToObject(f, "max", it.max);
        }
        if (secret) continue;          // write-only: never sent to the browser
        switch (it.type) {
        case config::Type::Str:
            config::get_str(it.key, v, sizeof(v));
            cJSON_AddStringToObject(f, "value", v);
            break;
        case config::Type::Int:
            cJSON_AddNumberToObject(f, "value", config::get_int(it.key));
            break;
        case config::Type::Bool:
            cJSON_AddBoolToObject(f, "value", strcmp(it.key, "ha_disc") == 0
                                                  ? config::ha_disc_effective()
                                                  : config::get_bool(it.key));
            break;
        }
    }
    return root;
}

void wipe_pending(Pending *p)
{
    if (p) wipe(p, sizeof(*p));
}

esp_err_t parse_apply(const char *body, Pending *out, const char **err, const char **err_key)
{
    static const char *const BAD = "bad_request";
    memset(out, 0, sizeof(*out));
    *err = nullptr;
    *err_key = nullptr;

    cJSON *root = body ? cJSON_Parse(body) : nullptr;
    const cJSON *values = root ? cJSON_GetObjectItemCaseSensitive(root, "values") : nullptr;
    if (!cJSON_IsObject(root) || !cJSON_IsObject(values)) {
        cJSON_Delete(root);
        *err = BAD;
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t e = ESP_OK;
    char text[config::VALUE_MAX];
    bool have_ssid = false, have_pass = false;
    const config::Item *ssid_it = config::find("wifi_ssid");
    const config::Item *pass_it = config::find("wifi_pass");

    const cJSON *c = nullptr;
    cJSON_ArrayForEach(c, values) {
        const config::Item *it = config::find(c->string);
        if (!it || !(it->flags & config::PORTAL)) {
            // The key text lives in the cJSON tree: keep a copy for the reply.
            static char s_bad_key[config::KEY_MAX + 1];
            strlcpy(s_bad_key, c->string ? c->string : "", sizeof(s_bad_key));
            *err = config::err_str(ESP_ERR_NOT_FOUND);
            *err_key = s_bad_key;
            e = ESP_ERR_NOT_FOUND;
            break;
        }
        if (!to_text(c, text, sizeof(text))) {
            *err = config::err_str(ESP_ERR_INVALID_ARG);
            *err_key = it->key;
            e = ESP_ERR_INVALID_ARG;
            break;
        }
        if (it == ssid_it) {
            strlcpy(out->ssid, text, sizeof(out->ssid));
            have_ssid = strlen(text) < sizeof(out->ssid);
            if (!have_ssid) {
                *err = config::err_str(ESP_ERR_INVALID_SIZE);
                *err_key = it->key;
                e = ESP_ERR_INVALID_SIZE;
                break;
            }
            continue;
        }
        if (it == pass_it) {
            if (text[0] != '\0') {
                const esp_err_t v = config::validate(it->key, text);
                if (v != ESP_OK) {
                    *err = config::err_str(v);
                    *err_key = it->key;
                    e = v;
                    break;
                }
                strlcpy(out->pass, text, sizeof(out->pass));
                have_pass = true;
            }
            continue;
        }
        if ((it->flags & config::SECRET) && text[0] == '\0') continue;   // unchanged
        if (unset_at_default(*it, text)) continue;
        const esp_err_t v = config::validate(it->key, text);
        if (v != ESP_OK) {
            *err = config::err_str(v);
            *err_key = it->key;
            e = v;
            break;
        }
        if (!add_kv(out, it, text)) {
            *err = config::err_str(ESP_ERR_NO_MEM);
            e = ESP_ERR_NO_MEM;
            break;
        }
    }

    // Wi-Fi: an SSID is required (the credentials are tested before saving).
    char stored_ssid[33];
    config::get_str("wifi_ssid", stored_ssid, sizeof(stored_ssid));
    if (e == ESP_OK && !have_ssid) strlcpy(out->ssid, stored_ssid, sizeof(out->ssid));
    if (e == ESP_OK && out->ssid[0] == '\0') {
        *err = config::err_str(ESP_ERR_INVALID_ARG);
        *err_key = "wifi_ssid";
        e = ESP_ERR_INVALID_ARG;
    }
    if (e == ESP_OK) {
        e = config::validate("wifi_ssid", out->ssid);
        if (e != ESP_OK) {
            *err = config::err_str(e);
            *err_key = "wifi_ssid";
        }
    }
    if (e == ESP_OK) {
        const bool same_net = strcmp(out->ssid, stored_ssid) == 0;
        if (!add_kv(out, ssid_it, out->ssid)) e = ESP_ERR_NO_MEM;
        if (have_pass) {
            if (e == ESP_OK && !add_kv(out, pass_it, out->pass)) e = ESP_ERR_NO_MEM;
        } else if (same_net) {
            // Unchanged: test with the stored password, commit nothing for it.
            config::get_str("wifi_pass", out->pass, sizeof(out->pass));
        } else {
            out->pass[0] = '\0';                        // new network, no password = open
            if (e == ESP_OK && !add_kv(out, pass_it, "")) e = ESP_ERR_NO_MEM;
        }
        if (e != ESP_OK) *err = config::err_str(e);
    }

    // Setup-AP password: forced change while it is the shared default.
    if (e == ESP_OK) {
        const cJSON *ap = cJSON_GetObjectItemCaseSensitive(root, "ap_pass");
        const char *ap_new = cJSON_IsString(ap) ? ap->valuestring : "";
        if (ap && !cJSON_IsString(ap) && !cJSON_IsNull(ap)) {
            *err = BAD;
            *err_key = "ap_pass";
            e = ESP_ERR_INVALID_ARG;
        } else if (ap_new[0] == '\0') {
            if (ap_pass_is_default()) {
                *err = "ap_pass_required";
                *err_key = "ap_pass";
                e = ESP_ERR_INVALID_ARG;
            }
        } else if (strcmp(ap_new, config::AP_PASS_DEFAULT) == 0) {
            *err = "ap_pass_required";
            *err_key = "ap_pass";
            e = ESP_ERR_INVALID_ARG;
        } else {
            e = config::validate("ap_pass", ap_new);
            if (e == ESP_OK && !add_kv(out, config::find("ap_pass"), ap_new)) e = ESP_ERR_NO_MEM;
            if (e != ESP_OK) {
                *err = config::err_str(e);
                *err_key = "ap_pass";
            }
        }
    }

    // cJSON keeps its own copies of the strings: wipe the secrets in it too.
    if (pass_it) {
        cJSON *pv = cJSON_GetObjectItemCaseSensitive(values, "wifi_pass");
        if (cJSON_IsString(pv)) wipe(pv->valuestring, strlen(pv->valuestring));
    }
    cJSON *mp = cJSON_GetObjectItemCaseSensitive(values, "mqtt_pass");
    if (cJSON_IsString(mp)) wipe(mp->valuestring, strlen(mp->valuestring));
    cJSON *ap = cJSON_GetObjectItemCaseSensitive(root, "ap_pass");
    if (cJSON_IsString(ap)) wipe(ap->valuestring, strlen(ap->valuestring));
    cJSON_Delete(root);
    wipe(text, sizeof(text));

    if (e != ESP_OK) {
        const char *k = *err_key;
        const char *r = *err;
        wipe_pending(out);
        *err_key = k;
        *err = r ? r : BAD;
    }
    return e;
}

esp_err_t commit_pending(const Pending &p, const char **bad_key)
{
    *bad_key = nullptr;
    esp_err_t e = config::begin();
    if (e != ESP_OK) return e;
    for (size_t i = 0; i < p.n; ++i) {
        e = config::set(p.kv[i].it->key, p.kv[i].value);
        if (e != ESP_OK) {
            *bad_key = p.kv[i].it->key;
            config::abort();
            return e;
        }
    }
    return config::commit();
}

} // namespace hat::net::prov
