/* evroute_core: see evroute_core.h. GPL-3.0-or-later. C99, no libc beyond memcpy/strlen. */
#include "evroute_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint16_t ev_rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
void ev_wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

uint16_t ev_msgid(const uint8_t *msg, size_t len) {
    if (!msg || len < 6 || msg[0] != 0x40 || msg[1] != 0x40) return 0;
    return ev_rd16(msg + 4);
}

int ev_param_at(const uint8_t *msg, size_t len, size_t *off, uint16_t *id,
                const uint8_t **data, size_t *dlen) {
    size_t o = *off;
    if (o + 4 > len) return 0;
    uint16_t plen = ev_rd16(msg + o);
    if (plen < 4 || o + plen > len) return 0;
    *id = ev_rd16(msg + o + 2);
    *data = msg + o + 4;
    *dlen = plen - 4u;
    *off = o + plen;
    return 1;
}

/* --- small writer with bounds checking --- */
typedef struct { uint8_t *p; size_t n, cap; int bad; } wbuf;
static uint8_t *wreserve(wbuf *w, size_t k) {
    if (w->bad || w->n + k > w->cap) { w->bad = 1; return 0; }
    uint8_t *r = w->p + w->n; w->n += k; return r;
}
static void put_hdr(wbuf *w, uint16_t id, size_t datalen) {
    uint8_t *h = wreserve(w, 4);
    if (h) { ev_wr16(h, (uint16_t)(4 + datalen)); ev_wr16(h + 2, id); }
}
static void put_none(wbuf *w, uint16_t id) { put_hdr(w, id, 0); }
static void put_u8(wbuf *w, uint16_t id, uint8_t v) {
    put_hdr(w, id, 1); uint8_t *d = wreserve(w, 1); if (d) d[0] = v;
}
static void put_u16(wbuf *w, uint16_t id, uint16_t v) {
    put_hdr(w, id, 2); uint8_t *d = wreserve(w, 2); if (d) ev_wr16(d, v);
}
static void put_u32(wbuf *w, uint16_t id, uint32_t v) {
    put_hdr(w, id, 4); uint8_t *d = wreserve(w, 4); if (d) wr32(d, v);
}
static void put_str(wbuf *w, uint16_t id, const char *s) {  /* UTF-8 with trailing NUL */
    size_t k = strlen(s) + 1;
    if (k > 0xFFFF - 4) { w->bad = 1; return; }
    put_hdr(w, id, k); uint8_t *d = wreserve(w, k); if (d) memcpy(d, s, k);
}
static void put_bytes(wbuf *w, const uint8_t *s, size_t k) {
    uint8_t *d = wreserve(w, k); if (d) memcpy(d, s, k);
}
/* open a group param; returns its offset so close_group can fix the length */
static size_t open_group(wbuf *w, uint16_t id) { size_t at = w->n; put_hdr(w, id, 0); return at; }
static void close_group(wbuf *w, size_t at) {
    if (w->bad) return;
    size_t len = w->n - at;
    if (len > 0xFFFF) { w->bad = 1; return; }
    ev_wr16(w->p + at, (uint16_t)len);
}

/* --- component identifiers --- */
/* A component is a top-level group param whose first sub-param is 0x0000 (uint16 id). */
static int component_id_of(const uint8_t *data, size_t dlen, uint16_t *cid) {
    if (dlen < 6) return 0;
    if (ev_rd16(data) != 6 || ev_rd16(data + 2) != 0x0000) return 0;
    *cid = ev_rd16(data + 4);
    return 1;
}

static int id_used(const uint8_t *msg, size_t len, uint16_t cid) {
    size_t off = 6; uint16_t id; const uint8_t *d; size_t dl;
    while (ev_param_at(msg, len, &off, &id, &d, &dl)) {
        uint16_t c;
        if (id == EV_ID_VEHICLE_INFO || id == EV_ID_VEHICLE_STATUS) continue; /* replaced */
        if (component_id_of(d, dl, &c) && c == cid) return 1;
    }
    return 0;
}

static uint16_t free_component_id(const uint8_t *msg, size_t len, uint16_t start, uint16_t avoid) {
    uint16_t c = start;
    for (int i = 0; i < 0x100; i++, c++) {
        if (c != avoid && !id_used(msg, len, c)) return c;
    }
    return 0;
}

/* merge msgids into a 0x0006/0x0007 list, skipping ones already present */
static void put_merged_list(wbuf *w, uint16_t id, const uint8_t *d, size_t dl,
                            const uint16_t *extra, size_t n_extra) {
    size_t add = 0;
    for (size_t i = 0; i < n_extra; i++) {
        int have = 0;
        for (size_t j = 0; j + 1 < dl; j += 2) if (ev_rd16(d + j) == extra[i]) { have = 1; break; }
        if (!have) add++;
    }
    put_hdr(w, id, dl + 2 * add);
    put_bytes(w, d, dl);
    for (size_t i = 0; i < n_extra; i++) {
        int have = 0;
        for (size_t j = 0; j + 1 < dl; j += 2) if (ev_rd16(d + j) == extra[i]) { have = 1; break; }
        if (!have) { uint8_t *p = wreserve(w, 2); if (p) ev_wr16(p, extra[i]); }
    }
}

static const uint16_t SENT_EXTRA[] = { EV_MSG_STATUS_UPDATE };
static const uint16_t RECV_EXTRA[] = { EV_MSG_STATUS_START, EV_MSG_STATUS_STOP };

size_t ev_rewrite_identify(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap,
                           const ev_vehicle_t *veh) {
    if (!in || !out || !veh || !veh->name || ev_msgid(in, in_len) != EV_MSG_IDENTIFY_INFO) return 0;
    size_t declared = ev_rd16(in + 2);
    if (declared != in_len) return 0;

    /* the whole message must parse cleanly, and carry exactly one 0x0006 and one 0x0007 */
    size_t off = 6; uint16_t id; const uint8_t *d; size_t dl; int n6 = 0, n7 = 0;
    while (ev_param_at(in, in_len, &off, &id, &d, &dl)) {
        if (id == EV_ID_MSGS_SENT) n6++;
        if (id == EV_ID_MSGS_RECV) n7++;
    }
    if (off != in_len || n6 != 1 || n7 != 1) return 0;

    uint16_t info_cid = free_component_id(in, in_len, 0x0020, 0xFFFF);
    uint16_t stat_cid = free_component_id(in, in_len, (uint16_t)(info_cid + 1), info_cid);
    if (!info_cid || !stat_cid) return 0;

    wbuf w = { out, 0, out_cap, 0 };
    put_bytes(&w, in, 6);                       /* 40 40 LL LL 1D 01; length fixed below */
    off = 6;
    while (ev_param_at(in, in_len, &off, &id, &d, &dl)) {
        if (id == EV_ID_MSGS_SENT)
            put_merged_list(&w, id, d, dl, SENT_EXTRA, sizeof SENT_EXTRA / sizeof *SENT_EXTRA);
        else if (id == EV_ID_MSGS_RECV)
            put_merged_list(&w, id, d, dl, RECV_EXTRA, sizeof RECV_EXTRA / sizeof *RECV_EXTRA);
        else if (id == EV_ID_VEHICLE_INFO || id == EV_ID_VEHICLE_STATUS)
            continue;                            /* never two of ours */
        else
            put_bytes(&w, d - 4, dl + 4);
    }

    /* 20 VehicleInformationComponent (identity.c info_copy order) */
    size_t g = open_group(&w, EV_ID_VEHICLE_INFO);
    put_u16(&w, 0x0000, info_cid);
    put_str(&w, 0x0001, "VehicleInformationComponent");
    put_u8 (&w, 0x0002, EV_ENGINE_ELECTRIC);
    put_str(&w, 0x0006, veh->name);
    put_str(&w, 0x0008, veh->name);
    put_u8 (&w, 0x000B, veh->dc_connector);
    put_u8 (&w, 0x000B, EV_CONNECTOR_AC);
    put_u32(&w, 0x000C, veh->dc_max_w);
    put_u32(&w, 0x000E, veh->ac_max_w);
    close_group(&w, g);

    /* 21 VehicleStatusComponent: which status params we will send */
    g = open_group(&w, EV_ID_VEHICLE_STATUS);
    put_u16(&w, 0x0000, stat_cid);
    put_str(&w, 0x0001, "VehicleStatusComponent");
    put_none(&w, 0x0003);   /* Range */
    put_none(&w, 0x0006);   /* LowRangeWarning */
    put_none(&w, 0x000B);   /* RangeElectric */
    put_none(&w, 0x000F);   /* LowRangeWarningElectric */
    put_none(&w, 0x0015);   /* EV battery energy (min/current/max/SOC block) */
    put_none(&w, 0x001E);   /* full-charge range */
    close_group(&w, g);

    if (w.bad || w.n > 0xFFFF) return 0;
    ev_wr16(out + 2, (uint16_t)w.n);
    return w.n;
}

size_t ev_build_status(uint8_t *out, size_t out_cap, const ev_status_t *st) {
    if (!out || !st || !st->charging_json || !st->consumption_json) return 0;
    if (st->min_wh > st->max_wh || st->current_wh < st->min_wh || st->current_wh > st->max_wh) return 0;
    if (st->soc_e3 > 100000) return 0;
    wbuf w = { out, 0, out_cap, 0 };
    uint8_t *h = wreserve(&w, 6);
    if (h) { h[0] = 0x40; h[1] = 0x40; ev_wr16(h + 4, EV_MSG_STATUS_UPDATE); }
    put_u16(&w, 0x0003, st->range_km);
    put_u8 (&w, 0x0006, st->low_range_warning ? 1 : 0);
    put_u16(&w, 0x000B, st->range_km);
    put_u8 (&w, 0x000F, st->low_range_warning ? 1 : 0);
    put_u32(&w, 0x0015, st->min_wh);
    put_u32(&w, 0x0016, st->current_wh);
    put_u32(&w, 0x0017, st->max_wh);
    put_u32(&w, 0x0018, st->soc_e3);
    put_str(&w, 0x001A, st->charging_json);
    put_str(&w, 0x001B, st->consumption_json);
    put_u16(&w, 0x001E, st->full_range_km);
    if (w.bad || w.n > 0xFFFF) return 0;
    ev_wr16(out + 2, (uint16_t)w.n);
    return w.n;
}

/* ---------------- live car data ---------------- */

/* value of "key=" at the start of a line, or NULL */
static const char *kv(const char *text, const char *key) {
    size_t k = strlen(key);
    const char *p = text;
    while (p && *p) {
        if (strncmp(p, key, k) == 0 && p[k] == '=') return p + k + 1;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}
static int kv_num(const char *text, const char *key, double *out) {
    const char *v = kv(text, key);
    char *end;
    if (!v) return 0;
    double d = strtod(v, &end);
    if (end == v) return 0;
    for (; v < end; v++)   /* strtod also takes "nan", "inf" and hex: all have an n or an x */
        if (*v == 'n' || *v == 'N' || *v == 'x' || *v == 'X') return 0;
    *out = d;
    return 1;
}
static int kv_is(const char *text, const char *key, double want) {
    double d;
    return kv_num(text, key, &d) && d == want;
}

/* The car's own energy now and when full, kWh. 0: this car never sent energy_range, or nothing valid
 * now. top is the higher one of two readings that are apart (else = kwh). */
static int live_pack(const ev_live_t *lv, double *kwh, double *max, double *top) {
    if (lv->has_pack) {
        *kwh = *top = lv->pack_kwh; *max = lv->pack_max_kwh;
        if (lv->has_energy && lv->energy_kwh < lv->pack_kwh - EV_ENERGY_DIFF_KWH) *kwh = lv->energy_kwh;
        else if (lv->has_energy && lv->energy_kwh > lv->pack_kwh + EV_ENERGY_DIFF_KWH) *top = lv->energy_kwh;
        return 1;
    }
    if (!lv->has_pack_last || !lv->has_energy || lv->pack_last_kwh <= 0) return 0;
    *kwh = *top = lv->energy_kwh; *max = lv->pack_last_kwh;
    return 1;
}

int ev_live_parse(const char *text, ev_live_t *lv) {
    if (!text || !lv) return 0;
    memset(lv, 0, sizeof *lv);
    if (!kv_is(text, "end", 1)) return 0;
    double d, s, kwh, max, top;
    if (kv_num(text, "charge.currentChargeLevel", &d) && d >= 0 && d <= 100) {
        lv->soc_pct = d; lv->has_soc = 1;
    }
    if (kv_num(text, "residual_energy.value", &d) && kv_is(text, "residual_energy.unit", 1) &&
        kv_is(text, "residual_energy.state", 1) && d > 0 && d < 200) {
        lv->energy_kwh = d; lv->has_energy = 1;
    }
    /* one callback carries both, so they always belong together */
    if (kv_num(text, "energy_range.value", &d) && kv_is(text, "energy_range.state", 1) &&
        kv_num(text, "energy_range_max.value", &s) && kv_is(text, "energy_range_max.state", 1) &&
        kv_is(text, "energy_range_unit", 0) && d > 0 && s >= 100 && s < 2000 && d <= s * 1.05) {
        lv->pack_kwh = d / 10.0; lv->pack_max_kwh = s / 10.0; lv->has_pack = 1;
    }
    if (kv(text, "energy_range_max.last")) {   /* without a usable value 0: then only energy_range counts */
        lv->has_pack_last = 1;
        if (kv_num(text, "energy_range_max.last", &s) && kv_is(text, "energy_range_unit", 0) && s >= 100 && s < 2000)
            lv->pack_last_kwh = s / 10.0;
        if (lv->energy_kwh > lv->pack_last_kwh * 1.05) lv->has_energy = 0;   /* same limit as above */
    }
    if (kv_num(text, "range_total.currentRangeValue", &d) && kv_is(text, "range_total.currentRangeUnit", 1) &&
        kv_is(text, "range_total.state", 1) && d >= 0 && d < 2000) {
        lv->range_raw = d; lv->has_range = 1;
        /* Unit 1 is miles or km, depending on the car. max_range (full battery) is miles, so
         * range / SOC is about 1 x or 1.61 x of it. Two energies apart: the SOC is not sure, no ratio. */
        if (live_pack(lv, &kwh, &max, &top) && kwh == top && kv_num(text, "max_range.currentRangeValue", &s) &&
            kv_is(text, "max_range.currentRangeUnit", 1) && kv_is(text, "max_range.state", 1) &&
            s > 0 && s < 2000)
            lv->range_ratio = d * max / kwh / s;
    }
    ev_live_unit(0, lv);
    /* speed_cons_unit is not a unit: it was 15 on 2026-12-06 and 4 on 2026-12-07 with values on the
     * same scale (probably the drive/efficiency mode). Accept by plausible range instead. */
    {
        int ok = 1;
        for (int i = 0; i < 10 && ok; i++) {
            char kval[32], kst[32];
            snprintf(kval, sizeof kval, "speed_cons_%d.value", i + 1);
            snprintf(kst, sizeof kst, "speed_cons_%d.state", i + 1);
            if (!kv_num(text, kval, &d) || !kv_num(text, kst, &s) || s != 1 || d < 0.5 || d > 20) ok = 0;
            else lv->cons_wh_per_m[i] = d / 10.0;
        }
        lv->has_cons = ok;
    }
    if (kv_num(text, "grade_rise.value", &d) && kv_is(text, "grade_rise.state", 1) && d > 0 && d < 500 &&
        kv_num(text, "grade_fall.value", &s) && kv_is(text, "grade_fall.state", 1) && s > 0 && s < 500) {
        lv->rise_wh_per_m = d / 10.0; lv->fall_wh_per_m = s / 10.0; lv->has_grade = 1;
    }
    /* auxiliary consumers: all four valid (state 1, 0..20 kW each), or none is used */
    {
        static const char *const AUX[4] = { "aux_tme_interior", "aux_tme_components", "aux_comfort", "aux_residual" };
        double sum = 0;
        int ok = 1;
        for (int i = 0; i < 4 && ok; i++) {
            char kval[40], kst[40];
            snprintf(kval, sizeof kval, "%s.value", AUX[i]);
            snprintf(kst, sizeof kst, "%s.state", AUX[i]);
            if (!kv_num(text, kval, &d) || !kv_is(text, kst, 1) || d < 0 || d > 200) ok = 0;
            else sum += d * 100.0;
        }
        if (ok) { lv->aux_w = sum; lv->has_aux = 1; }
    }
    if (kv_num(text, "outside_temp.value", &d) && kv_is(text, "outside_temp.state", 1) && d >= -50 && d <= 60) {
        lv->temp_c = d; lv->has_temp = 1;
    }
    return 1;
}

void ev_live_unit(ev_unit_t *u, ev_live_t *lv) {
    double kwh, max, top;
    int unit = u ? u->unit : EV_UNIT_UNKNOWN;
    if (!lv || !lv->has_range) return;
    if (lv->range_ratio > 0 && live_pack(lv, &kwh, &max, &top)) {
        if (kwh >= 0.3 * max) {
            unit = lv->range_ratio < 1.27 ? EV_UNIT_MILES : EV_UNIT_KM;
            if (u) u->unit = unit;
        } else if (unit == EV_UNIT_UNKNOWN && lv->range_ratio < 1.15) unit = EV_UNIT_MILES;
    }
    lv->range_km = unit == EV_UNIT_MILES ? lv->range_raw * EV_KM_PER_MILE : lv->range_raw;
}

double ev_smooth_aux(ev_smooth_t *sm, const ev_live_t *lv, double dt_s) {
    if (!sm) return EV_AUX_DEFAULT_W;
    if (lv && lv->has_aux) {
        if (!sm->aux_valid) { sm->aux_avg = lv->aux_w; sm->aux_valid = 1; }
        else {
            double k = dt_s <= 0 ? 0 : dt_s >= EV_AUX_TAU_S ? 1.0 : dt_s / EV_AUX_TAU_S;
            sm->aux_avg += (lv->aux_w - sm->aux_avg) * k;
        }
    }
    if (!sm->aux_valid) return EV_AUX_DEFAULT_W;
    return (double)(long)(sm->aux_avg / EV_AUX_STEP_W + 0.5) * EV_AUX_STEP_W;
}

uint32_t ev_smooth_max(ev_smooth_t *sm, uint32_t raw_max_wh, uint32_t current_wh) {
    if (!sm) return raw_max_wh;
    if (!sm->max_valid) { sm->max_avg = (double)raw_max_wh; sm->max_valid = 1; }
    else sm->max_avg += ((double)raw_max_wh - sm->max_avg) * EV_MAX_ALPHA;
    uint32_t out = (uint32_t)(sm->max_avg / (double)EV_MAX_STEP_WH + 0.5) * EV_MAX_STEP_WH;
    return out < current_wh ? current_wh : out;
}

int ev_live_apply(const ev_live_t *lv, ev_status_t *st) {
    int applied = 0;
    if (!lv || !st) return 0;
    double kwh, full_kwh, top, soc = 0;   /* 0: no full range from it */
    if (live_pack(lv, &kwh, &full_kwh, &top)) {
        /* The car's own energy and full energy. currentChargeLevel can be an hour old, and
         * energy / old SOC then makes the battery look far too small (max_wh 27.8 kWh sent for a
         * 76 kWh one), so Apple Maps promised much more charge on arrival than there was. */
        uint32_t cur = (uint32_t)(kwh * 1000.0 + 0.5);
        uint32_t max = (uint32_t)(full_kwh * 1000.0 + 0.5);
        if (max < cur) max = cur;
        soc = kwh * 100.0 / full_kwh;
        if (soc > 100) soc = 100;
        st->min_wh = 0; st->current_wh = cur; st->max_wh = max;
        st->soc_e3 = (uint32_t)(soc * 1000.0 + 0.5);
        applied |= 1 | EV_APPLIED_PACK;
        if (soc < 1) soc = 0;   /* whole km / a tiny SOC says nothing */
        else if (top > kwh) soc = top < full_kwh ? top * 100.0 / full_kwh : 100;   /* which one is old? the lower full range */
    } else if (!lv->has_pack_last && lv->has_soc && lv->soc_pct >= 5) {
        soc = lv->soc_pct;
        uint32_t cur = (uint32_t)(lv->energy_kwh * 1000.0 + 0.5);
        uint32_t max = (uint32_t)(lv->energy_kwh * 100000.0 / lv->soc_pct + 0.5);
        if (lv->has_energy && max >= cur && max < 200000) {
            st->min_wh = 0; st->current_wh = cur; st->max_wh = max;
            st->soc_e3 = (uint32_t)(lv->soc_pct * 1000.0 + 0.5);
            applied |= 1;
        }
    }
    if (lv->has_range) {
        st->range_km = (uint16_t)(lv->range_km + 0.5);
        if (soc > 0) {
            double full = lv->range_km * 100.0 / soc;
            if (full < 2000) st->full_range_km = (uint16_t)(full + 0.5);
        }
        st->low_range_warning = lv->range_km < 40 ? 1 : 0;
        applied |= 2;
    }
    return applied;
}

int ev_status_ready(int applied, long age_s, long max_age_s, int test_values) {
    if (test_values) return 1;
    if (applied < 0 || (applied & 3) != 3) return 0;
    return age_s >= 0 && age_s <= max_age_s;
}

size_t ev_consumption_json(char *out, size_t cap, const ev_live_t *lv, double aux_w) {
    if (!out || !lv || !lv->has_cons || !lv->has_grade) return 0;
    size_t n = 0;
    int r = snprintf(out, cap, "{\"model_id\":12582921,\"vehicle_parameters\":{\"vehicle_auxiliary_power_w\":%.1f,"
                     "\"vehicle_consumption_values_wh_per_m\":[", aux_w);
    if (r < 0 || (size_t)r >= cap) return 0;
    n = (size_t)r;
    for (int i = 0; i < 10; i++) {
        r = snprintf(out + n, cap - n, "%s%.4f", i ? "," : "", lv->cons_wh_per_m[i]);
        if (r < 0 || (size_t)r >= cap - n) return 0;
        n += (size_t)r;
    }
    r = snprintf(out + n, cap - n, "],\"vehicle_altitude_gain_consumption_wh_per_m\":%.2f,"
                 "\"vehicle_altitude_loss_consumption_wh_per_m\":%.2f}}", lv->rise_wh_per_m, lv->fall_wh_per_m);
    if (r < 0 || (size_t)r >= cap - n) return 0;
    return n + (size_t)r;
}

/* ---------------- charging curve ---------------- */

/* W at 0, 10 .. 100 % state of charge, until the car's own charges replace them */
static const uint32_t START_COLD[11] = { 60000, 60000, 60000, 60000, 60000, 60000, 69000, 63000, 43000, 29000, 15000 };
static const uint32_t START_WARM[11] = { 100000, 150000, 150000, 150000, 150000, 150000, 150000, 150000, 110000, 75000, 50000 };

#define LEARN_BANDS     20
#define LEARN_NEWEST    8      /* sessions per range and band that count */
#define LEARN_SESSIONS  192    /* sessions kept while reading; of more, the newest */

/* One session of evcharge.log. Bit k of a mask: band k has the value. */
typedef struct {
    uint32_t id, got, got_a, got_t;
    uint32_t w[LEARN_BANDS];
    uint16_t a10[LEARN_BANDS];     /* 0.1 A */
    int16_t  t10[LEARN_BANDS];     /* 0.1 degrees C */
} learn_session;

/* Reads one field up to stop (',' or the line end) and moves *p behind it. Plain decimals only:
 * no exponent, no hex, no nan. Returns 1 for a number, 2 for "NA", 0 for anything else. */
static int learn_field(const char **p, const char *end, char stop, double *out) {
    const char *s = *p;
    int neg = 0, digits = 0, r = 1;
    double v = 0, unit = 1;
    if (end - s >= 2 && s[0] == 'N' && s[1] == 'A') { s += 2; r = 2; }
    else {
        if (s < end && *s == '-') { neg = 1; s++; }
        for (; s < end && *s >= '0' && *s <= '9'; s++) {
            if (++digits > 15) return 0;
            v = v * 10 + (*s - '0');
        }
        if (!digits) return 0;
        if (s < end && *s == '.') {
            const char *first = ++s;
            for (; s < end && *s >= '0' && *s <= '9'; s++)
                if (s - first < 6) { unit *= 0.1; v += (*s - '0') * unit; }
            if (s == first) return 0;
        }
    }
    if (stop == ',') {
        if (s >= end || *s != ',') return 0;
        s++;
    } else if (s != end) return 0;
    *p = s;
    *out = neg ? -v : v;
    return r;
}

/* The session's slot, moved to the front of order[] (newest first). A new session takes a free
 * slot, or that of the oldest one. */
static learn_session *learn_slot(learn_session *all, uint8_t *order, int *n, uint32_t id) {
    int k = 0;
    while (k < *n && all[order[k]].id != id) k++;
    if (k == *n) {
        if (*n < LEARN_SESSIONS) { order[k] = (uint8_t)k; (*n)++; }
        else k--;
        memset(&all[order[k]], 0, sizeof *all);
        all[order[k]].id = id;
    }
    uint8_t slot = order[k];
    for (; k > 0; k--) order[k] = order[k - 1];
    order[0] = slot;
    return &all[slot];
}

/* One line without its line end. Anything but a complete C1 line within the bounds is skipped. */
static void learn_line(const char *p, const char *end, learn_session *all, uint8_t *order, int *n) {
    double id, band, w, secs, temp, max_wh, amps, when;
    if (end - p < 3 || p[0] != 'C' || p[1] != '1' || p[2] != ',') return;
    p += 3;
    if (learn_field(&p, end, ',', &id) != 1 || learn_field(&p, end, ',', &band) != 1 ||
        learn_field(&p, end, ',', &w) != 1 || learn_field(&p, end, ',', &secs) != 1) return;
    int has_t = learn_field(&p, end, ',', &temp);
    if (!has_t || learn_field(&p, end, ',', &max_wh) != 1) return;
    int has_a = learn_field(&p, end, ',', &amps);
    if (!has_a || learn_field(&p, end, 0, &when) != 1) return;
    if (id < 0 || id > 4294967295.0 || band < 0 || band >= LEARN_BANDS || w < 3000 || w > 270000 ||
        secs < 10 || secs > 7200 || max_wh < 10000 || max_wh > 200000) return;
    uint32_t sid = (uint32_t)id;
    int b = (int)band;
    if ((double)sid != id || (double)b != band) return;

    learn_session *s = learn_slot(all, order, n, sid);
    uint32_t bit = 1u << b;                 /* a band that comes twice: the later line replaces all of it */
    s->got |= bit; s->got_a &= ~bit; s->got_t &= ~bit;
    s->w[b] = (uint32_t)(w + 0.5);
    if (has_a == 1 && amps >= 1 && amps <= 1000) { s->a10[b] = (uint16_t)(amps * 10 + 0.5); s->got_a |= bit; }
    if (has_t == 1 && temp >= -50 && temp <= 60) {
        s->t10[b] = (int16_t)(temp * 10 + (temp < 0 ? -0.5 : 0.5)); s->got_t |= bit;
    }
}

/* All n values within pct % of their mean. Integers: the largest term is 100000 * 20 * 100. */
static int learn_steady(uint32_t lo, uint32_t hi, uint32_t sum, uint32_t n, uint32_t pct) {
    return (hi * n - sum) * 100u <= sum * pct && (sum - lo * n) * 100u <= sum * pct;
}

/* Takes out the bands where the charger and not the car set the power: 3 or more in a row below
 * 100 kW at a steady current (power, where one has no current). The car's own limit moves with the
 * state of charge. In a row = as recorded: bands missing in between do not end it. The other bands
 * of the session stay, so a cold battery that is steady for a while loses only that part. Returns
 * whether there were any. */
static int learn_drop_limited(learn_session *s) {
    int band[LEARN_BANDS], n = 0;
    uint32_t drop = 0;
    for (int b = 0; b < LEARN_BANDS; b++) if (s->got >> b & 1u) band[n++] = b;
    for (int first = 0; first + 3 <= n; first++) {
        uint32_t row = 0, bits = 0, wlo = 0, whi = 0, wsum = 0, alo = 0, ahi = 0, asum = 0;
        int all_a = 1;
        for (int k = first; k < n && s->w[band[k]] < 100000u; k++) {
            uint32_t bit = 1u << band[k], w = s->w[band[k]], a = s->a10[band[k]];
            if (!(s->got_a & bit)) all_a = 0;
            if (!row || w < wlo) wlo = w;
            if (!row || w > whi) whi = w;
            if (!row || a < alo) alo = a;
            if (!row || a > ahi) ahi = a;
            wsum += w; asum += a; row++; bits |= bit;
            if (row >= 3 && (all_a ? learn_steady(alo, ahi, asum, row, 2) : learn_steady(wlo, whi, wsum, row, 3)))
                drop |= bits;
        }
    }
    s->got &= ~drop;
    return drop != 0;
}

static int learn_range(const learn_session *s) {
    int sum = 0, n = 0;
    for (int b = 0; b < LEARN_BANDS; b++) if (s->got_t >> b & 1u) { sum += s->t10[b]; n++; }
    if (!n) return EV_RANGE_NONE;
    return sum < (int)(EV_TEMP_COLD_MAX_C * 10) * n ? EV_RANGE_COLD : sum > (int)(EV_TEMP_MID_MAX_C * 10) * n ? EV_RANGE_WARM : EV_RANGE_MID;
}

/* The lines of a session may be anywhere in the text; the newest session is the one with the last
 * line. Not reentrant: the work array (34 KB) is static to keep it off the caller's stack. */
int ev_learn_parse(const char *text, ev_learned_t *out) {
    static learn_session all[LEARN_SESSIONS];
    static uint8_t order[LEARN_SESSIONS];
    uint32_t got[EV_RANGES] = { 0 }, val[EV_RANGES][LEARN_BANDS];
    int n = 0, points = 0;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!text) return 0;
    while (*text) {
        const char *end = text;
        while (*end && *end != '\n') end++;
        const char *next = *end ? end + 1 : end;
        if (end > text && end[-1] == '\r') end--;
        learn_line(text, end, all, order, &n);
        text = next;
    }

    /* order[]: newest session first. range[]: -1 = nothing left of it */
    uint32_t top[LEARN_NEWEST];
    int8_t range[LEARN_SESSIONS];
    for (int k = 0; k < n; k++) {
        learn_session *s = &all[order[k]];
        range[k] = (int8_t)learn_range(s);
        if (learn_drop_limited(s)) out->limited++;
        if (s->got) out->sessions[range[k]]++;
        else range[k] = -1;
    }
    for (int r = 0; r < EV_RANGES; r++) for (int b = 0; b < LEARN_BANDS; b++) {
        int m = 0;
        for (int k = 0; k < n && m < LEARN_NEWEST; k++) {
            const learn_session *s = &all[order[k]];
            if (range[k] != r || !(s->got >> b & 1u)) continue;
            int i = m++;                    /* sorted high to low */
            for (; i > 0 && top[i - 1] < s->w[b]; i--) top[i] = top[i - 1];
            top[i] = s->w[b];
        }
        /* the lower median; without a temperature the slowest: they may be from another season */
        if (m >= EV_LEARN_MIN_SESSIONS) { val[r][b] = top[r == EV_RANGE_NONE ? m - 1 : m / 2]; got[r] |= 1u << b; }
    }
    for (int r = 0; r < EV_RANGES; r++) for (int i = 0; i <= 10; i++) {
        int lo = i == 0 ? 0 : 2 * i - 1, hi = i == 10 ? 19 : 2 * i;   /* the bands beside 10i % */
        if (!(got[r] >> lo & 1u) || !(got[r] >> hi & 1u)) continue;
        out->w[r][i] = (val[r][lo] + val[r][hi] + 1u) / 2u;
        out->has[r][i] = 1;
        points++;
    }
    return points;
}

void ev_curve_for_temp(int has_temp, double temp_c, const ev_learned_t *ln, uint32_t dc_max_w,
                       uint32_t out[11]) {
    int a = EV_RANGE_NONE, b = EV_RANGE_NONE;   /* between ranges a and b: anchors ta, tb, border */
    double ta = 0, tb = 1, border = 0;
    if (!out) return;
    if (has_temp && temp_c == temp_c) {         /* not nan */
        if (temp_c <= EV_TEMP_COLD_C) a = b = EV_RANGE_COLD;
        else if (temp_c >= EV_TEMP_WARM_C) a = b = EV_RANGE_WARM;
        else if (temp_c < EV_TEMP_MID_C) { a = EV_RANGE_COLD; b = EV_RANGE_MID; ta = EV_TEMP_COLD_C; tb = EV_TEMP_MID_C; border = EV_TEMP_COLD_MAX_C; }
        else { a = EV_RANGE_MID; b = EV_RANGE_WARM; ta = EV_TEMP_MID_C; tb = EV_TEMP_WARM_C; border = EV_TEMP_MID_MAX_C; }
    }
    for (int i = 0; i <= 10; i++) {
        uint32_t w[EV_RANGES];
        w[EV_RANGE_COLD] = w[EV_RANGE_NONE] = START_COLD[i];
        w[EV_RANGE_MID] = (START_COLD[i] + START_WARM[i]) / 2u;
        w[EV_RANGE_WARM] = START_WARM[i];
        for (int r = 0; ln && r < EV_RANGES; r++) if (ln->has[r][i]) w[r] = ln->w[r][i];
        /* measured without a temperature, perhaps in summer: may only make it slower */
        if (w[EV_RANGE_NONE] > START_COLD[i]) w[EV_RANGE_NONE] = START_COLD[i];
        double k = 0;
        if (a != b) {
            int ha = ln && ln->has[a][i], hb = ln && ln->has[b][i];
            double from = ha && !hb ? border : ta, to = hb && !ha ? border : tb;
            k = temp_c <= from ? 0 : temp_c >= to ? 1 : (temp_c - from) / (to - from);
        }
        uint32_t v = (uint32_t)((double)w[a] + ((double)w[b] - (double)w[a]) * k + 0.5);
        out[i] = v > dc_max_w ? dc_max_w : v;
    }
}

int ev_curve_update(ev_curve_state_t *cs, int mode, int has_temp, double temp_c,
                    const ev_learned_t *ln, uint32_t dc_max_w, double dt_s) {
    if (!cs) return 0;
    double step = EV_TEMP_REPICK_C;
    if (mode == EV_CURVE_COLD || mode == EV_CURVE_WARM) {
        has_temp = 1; temp_c = mode == EV_CURVE_COLD ? EV_TEMP_COLD_C : EV_TEMP_WARM_C;
        step = 0.1;                         /* a forced curve is taken at once, then never moves */
    }
    if (temp_c != temp_c) has_temp = 0;     /* nan */
    if (cs->valid && has_temp) {
        double moved = temp_c - cs->temp_c;
        cs->lost_s = 0;
        if (cs->has_temp && moved < step && moved > -step) return 0;
    } else if (cs->valid) {
        if (!cs->has_temp) return 0;
        if (dt_s > 0) cs->lost_s += dt_s;
        if (cs->lost_s < EV_TEMP_LOST_S) return 0;
    }
    ev_curve_for_temp(has_temp, temp_c, ln, dc_max_w, cs->w);
    cs->valid = 1; cs->lost_s = 0; cs->has_temp = has_temp ? 1 : 0; cs->temp_c = has_temp ? temp_c : 0;
    return 1;
}

uint32_t ev_axis_update(ev_curve_state_t *cs, uint32_t max_wh) {
    if (cs && cs->axis_wh >= max_wh && cs->axis_wh - max_wh <= 2u * EV_AXIS_STEP_WH) return cs->axis_wh;
    uint32_t over = max_wh % EV_AXIS_STEP_WH, up = over ? EV_AXIS_STEP_WH - over : 0;
    uint32_t axis = max_wh > UINT32_MAX - up ? max_wh : max_wh + up;
    if (cs) cs->axis_wh = axis;
    return axis;
}

/* energy_w_per_h shape from the E-GMP reference (77.4 kWh), normalised to 1.0 at the end */
static const double EWPH_SHAPE[21] = {
    0, 0.04737, 0.09539, 0.14666, 0.19598, 0.24270, 0.29332, 0.34199, 0.39131, 0.44192, 0.49124,
    0.53991, 0.58923, 0.64114, 0.68851, 0.74173, 0.79104, 0.84296, 0.89228, 0.94419, 1.0 };

size_t ev_charging_json(char *out, size_t cap, uint32_t max_wh, const uint32_t charge_w[11]) {
    if (!out || !charge_w || max_wh < 10000 || max_wh > 200000) return 0;
    size_t n = 0;
    int r = snprintf(out, cap, "{\"model_id\":12582922,\"vehicle_parameters\":{\"vehicle_energy_axis_wh\":[");
    if (r < 0 || (size_t)r >= cap) return 0;
    n = (size_t)r;
    for (int i = 0; i <= 10; i++) {
        r = snprintf(out + n, cap - n, "%s%lu", i ? "," : "", (unsigned long)(max_wh / 10u * (uint32_t)i));
        if (r < 0 || (size_t)r >= cap - n) return 0;
        n += (size_t)r;
    }
    r = snprintf(out + n, cap - n, "],\"vehicle_charge_axis_w\":[");
    if (r < 0 || (size_t)r >= cap - n) return 0;
    n += (size_t)r;
    for (int i = 0; i <= 10; i++) {
        r = snprintf(out + n, cap - n, "%s%lu", i ? "," : "", (unsigned long)charge_w[i]);
        if (r < 0 || (size_t)r >= cap - n) return 0;
        n += (size_t)r;
    }
    r = snprintf(out + n, cap - n, "],\"energy_w_per_h\":[");
    if (r < 0 || (size_t)r >= cap - n) return 0;
    n += (size_t)r;
    for (int i = 0; i < 21; i++) {
        r = snprintf(out + n, cap - n, "%s%.0f", i ? "," : "", EWPH_SHAPE[i] * (double)max_wh);
        if (r < 0 || (size_t)r >= cap - n) return 0;
        n += (size_t)r;
    }
    r = snprintf(out + n, cap - n, "],\"efficiency_factor\":0.95}}");
    if (r < 0 || (size_t)r >= cap - n) return 0;
    return n + (size_t)r;
}
