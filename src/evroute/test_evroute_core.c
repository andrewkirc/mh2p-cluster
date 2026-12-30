/* Host unit tests for evroute_core. Build and run: src/evroute/test.sh */
#include "evroute_core.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t b[2048]; size_t n; } buf;
static void p16(buf *m, uint16_t v) { ev_wr16(m->b + m->n, v); m->n += 2; }
static void param_raw(buf *m, uint16_t id, const void *d, size_t k) {
    p16(m, (uint16_t)(4 + k)); p16(m, id); memcpy(m->b + m->n, d, k); m->n += k;
}
static void param_list(buf *m, uint16_t id, const uint16_t *ids, size_t k) {
    p16(m, (uint16_t)(4 + 2 * k)); p16(m, id);
    for (size_t i = 0; i < k; i++) p16(m, ids[i]);
}
static void component(buf *m, uint16_t id, uint16_t cid, const char *name) {
    size_t at = m->n; p16(m, 0); p16(m, id);
    p16(m, 6); p16(m, 0); p16(m, cid);
    param_raw(m, 1, name, strlen(name) + 1);
    ev_wr16(m->b + at, (uint16_t)(m->n - at));
}
static void begin(buf *m) { m->n = 0; m->b[0] = 0x40; m->b[1] = 0x40; m->n = 4; p16(m, 0x1D01); }
static void end(buf *m) { ev_wr16(m->b + 2, (uint16_t)m->n); }

/* an Identify like Audi's after dio_cluster.so merged route guidance in */
static void sample_identify(buf *m, uint16_t extra_component_cid) {
    static const uint16_t sent[] = { 0xAE00, 0x5200, 0x5203 };
    static const uint16_t recv[] = { 0xAE01, 0x5201, 0x5202, 0x5204 };
    begin(m);
    param_raw(m, 0x0000, "MMI", 4);
    param_raw(m, 0x0001, "MH2p", 5);
    param_raw(m, 0x0002, "Audi AG", 8);
    param_list(m, 0x0006, sent, 3);
    param_list(m, 0x0007, recv, 4);
    component(m, 0x0010, 0x0001, "USB");
    component(m, 0x0011, 0x0002, "Bluetooth");
    component(m, 0x0018, 0x0003, "WiFi");
    component(m, 0x001E, 0x0010, "RouteGuidanceDisplayComponent");
    if (extra_component_cid) component(m, 0x0019, extra_component_cid, "Other");
    end(m);
}

static int count_param(const uint8_t *msg, size_t len, uint16_t want) {
    size_t off = 6; uint16_t id; const uint8_t *d; size_t dl; int n = 0;
    while (ev_param_at(msg, len, &off, &id, &d, &dl)) if (id == want) n++;
    return n;
}
static int list_has(const uint8_t *msg, size_t len, uint16_t list, uint16_t v, int *count) {
    size_t off = 6; uint16_t id; const uint8_t *d; size_t dl; *count = 0;
    while (ev_param_at(msg, len, &off, &id, &d, &dl))
        if (id == list) for (size_t j = 0; j + 1 < dl; j += 2) if (ev_rd16(d + j) == v) (*count)++;
    return *count > 0;
}
static int parses_fully(const uint8_t *msg, size_t len) {
    size_t off = 6; uint16_t id; const uint8_t *d; size_t dl;
    while (ev_param_at(msg, len, &off, &id, &d, &dl)) {}
    return off == len && ev_rd16(msg + 2) == len;
}
static int group_subparam(const uint8_t *msg, size_t len, uint16_t group, uint16_t sub,
                          const uint8_t **sd, size_t *sdl) {
    size_t off = 6; uint16_t id; const uint8_t *d; size_t dl;
    while (ev_param_at(msg, len, &off, &id, &d, &dl)) {
        if (id != group) continue;
        /* params inside a group use the same framing; walk them with a fake 6-byte header */
        size_t o = 0;
        while (o + 4 <= dl) {
            uint16_t pl = ev_rd16(d + o), pid = ev_rd16(d + o + 2);
            if (pl < 4 || o + pl > dl) return 0;
            if (pid == sub) { *sd = d + o + 4; *sdl = pl - 4u; return 1; }
            o += pl;
        }
    }
    return 0;
}

static const ev_vehicle_t VEH = { "Audi e-tron", EV_CONNECTOR_CCS, 150000, 11000 };

static void test_rewrite(void) {
    buf in, out; sample_identify(&in, 0);
    size_t n = ev_rewrite_identify(in.b, in.n, out.b, sizeof out.b, &VEH);
    CHECK(n > in.n);
    CHECK(parses_fully(out.b, n));
    CHECK(ev_msgid(out.b, n) == EV_MSG_IDENTIFY_INFO);
    CHECK(count_param(out.b, n, 0x0006) == 1);
    CHECK(count_param(out.b, n, 0x0007) == 1);
    CHECK(count_param(out.b, n, 0x0014) == 1);
    CHECK(count_param(out.b, n, 0x0015) == 1);
    CHECK(count_param(out.b, n, 0x001E) == 1);   /* route guidance kept */
    int c;
    CHECK(list_has(out.b, n, 0x0006, 0xA101, &c) && c == 1);
    CHECK(list_has(out.b, n, 0x0006, 0x5200, &c) && c == 1); /* existing kept */
    CHECK(list_has(out.b, n, 0x0007, 0xA100, &c) && c == 1);
    CHECK(list_has(out.b, n, 0x0007, 0xA102, &c) && c == 1);
    CHECK(list_has(out.b, n, 0x0007, 0x5204, &c) && c == 1);
    const uint8_t *sd; size_t sdl;
    CHECK(group_subparam(out.b, n, 0x0014, 0x0002, &sd, &sdl) && sdl == 1 && sd[0] == 2);
    CHECK(group_subparam(out.b, n, 0x0014, 0x0006, &sd, &sdl) && strcmp((const char *)sd, "Audi e-tron") == 0);
    CHECK(group_subparam(out.b, n, 0x0014, 0x000C, &sd, &sdl) && sdl == 4 &&
          ((uint32_t)sd[0] << 24 | sd[1] << 16 | sd[2] << 8 | sd[3]) == 150000);
    CHECK(group_subparam(out.b, n, 0x0014, 0x0000, &sd, &sdl) && ev_rd16(sd) == 0x0020);
    CHECK(group_subparam(out.b, n, 0x0015, 0x0000, &sd, &sdl) && ev_rd16(sd) == 0x0021);
    CHECK(group_subparam(out.b, n, 0x0015, 0x001E, &sd, &sdl) && sdl == 0);
    /* untouched params byte-identical at the front */
    CHECK(memcmp(out.b + 6, in.b + 6, 4 + 4 + 4 + 5 + 4 + 8) == 0);
}

static void test_idempotent(void) {
    buf in, once, twice; sample_identify(&in, 0);
    size_t n1 = ev_rewrite_identify(in.b, in.n, once.b, sizeof once.b, &VEH);
    size_t n2 = ev_rewrite_identify(once.b, n1, twice.b, sizeof twice.b, &VEH);
    CHECK(n1 && n1 == n2 && memcmp(once.b, twice.b, n1) == 0);
}

static void test_component_id_collision(void) {
    buf in, out; sample_identify(&in, 0x0020);   /* someone already uses 0x0020 */
    size_t n = ev_rewrite_identify(in.b, in.n, out.b, sizeof out.b, &VEH);
    const uint8_t *sd; size_t sdl;
    CHECK(n && group_subparam(out.b, n, 0x0014, 0x0000, &sd, &sdl) && ev_rd16(sd) == 0x0021);
    CHECK(group_subparam(out.b, n, 0x0015, 0x0000, &sd, &sdl) && ev_rd16(sd) == 0x0022);
}

static void test_rejects(void) {
    buf in, out; sample_identify(&in, 0);
    CHECK(ev_rewrite_identify(in.b, in.n - 1, out.b, sizeof out.b, &VEH) == 0);   /* length mismatch */
    buf bad = in; ev_wr16(bad.b + 4, 0x1D00);
    CHECK(ev_rewrite_identify(bad.b, bad.n, out.b, sizeof out.b, &VEH) == 0);     /* not 0x1D01 */
    bad = in; ev_wr16(bad.b + 6, 2);                                               /* param len < 4 */
    CHECK(ev_rewrite_identify(bad.b, bad.n, out.b, sizeof out.b, &VEH) == 0);
    CHECK(ev_rewrite_identify(in.b, in.n, out.b, in.n + 10, &VEH) == 0);          /* no room */
    /* two 0x0006 lists: refuse rather than guess */
    buf two; begin(&two); static const uint16_t l[] = { 1 };
    param_list(&two, 6, l, 1); param_list(&two, 6, l, 1); param_list(&two, 7, l, 1); end(&two);
    CHECK(ev_rewrite_identify(two.b, two.n, out.b, sizeof out.b, &VEH) == 0);
}

static void test_status(void) {
    ev_status_t st = { 0, 69200, 86500, 80000, 300, 380, 0, "{\"model_id\":12582922}", "{\"model_id\":12582921}" };
    uint8_t out[512];
    size_t n = ev_build_status(out, sizeof out, &st);
    CHECK(n > 6 && ev_msgid(out, n) == EV_MSG_STATUS_UPDATE && ev_rd16(out + 2) == n);
    CHECK(count_param(out, n, 0x0016) == 1 && count_param(out, n, 0x001A) == 1);
    size_t off = 6; uint16_t id; const uint8_t *d; size_t dl; int ok = 0;
    while (ev_param_at(out, n, &off, &id, &d, &dl))
        if (id == 0x0018) ok = (dl == 4 && ((uint32_t)d[0] << 24 | d[1] << 16 | d[2] << 8 | d[3]) == 80000);
    CHECK(ok && off == n);
    ev_status_t bad = st; bad.current_wh = 90000;
    CHECK(ev_build_status(out, sizeof out, &bad) == 0);
    bad = st; bad.soc_e3 = 100001;
    CHECK(ev_build_status(out, sizeof out, &bad) == 0);
    CHECK(ev_build_status(out, 20, &st) == 0);
}

/* /tmp/evdata as EvDataFeed writes it, values from the e-tron on 2026-12-06 */
static const char *SAMPLE =
    "charge.chargeMode=0\ncharge.chargeState=1\ncharge.currentChargeLevel=91\n"
    "grade_fall.state=1\ngrade_fall.value=43.26\ngrade_rise.state=1\ngrade_rise.value=90.259995\n"
    "range_total.currentRangeUnit=1\nrange_total.currentRangeValue=327\nrange_total.state=1\n"
    "residual_energy.state=1\nresidual_energy.unit=1\nresidual_energy.value=70.0\n"
    "speed_cons_1.state=1\nspeed_cons_1.value=3.2200003\nspeed_cons_2.state=1\nspeed_cons_2.value=2.322\n"
    "speed_cons_3.state=1\nspeed_cons_3.value=1.7210001\nspeed_cons_4.state=1\nspeed_cons_4.value=1.7170001\n"
    "speed_cons_5.state=1\nspeed_cons_5.value=1.8690001\nspeed_cons_6.state=1\nspeed_cons_6.value=2.085\n"
    "speed_cons_7.state=1\nspeed_cons_7.value=2.085\nspeed_cons_8.state=1\nspeed_cons_8.value=2.42\n"
    "speed_cons_9.state=1\nspeed_cons_9.value=2.6750002\nspeed_cons_10.state=1\nspeed_cons_10.value=3.0890002\n"
    "speed_cons_unit=15\nts=11\nend=1\n";

static void test_live(void) {
    ev_live_t lv;
    CHECK(ev_live_parse(SAMPLE, &lv) == 1);
    CHECK(lv.has_soc && lv.soc_pct == 91 && lv.has_energy && lv.energy_kwh == 70.0);
    CHECK(lv.has_range && lv.range_km == 327 && lv.has_cons && lv.has_grade);
    CHECK(lv.cons_wh_per_m[0] > 0.321 && lv.cons_wh_per_m[0] < 0.323 && lv.cons_wh_per_m[3] > 0.171 && lv.cons_wh_per_m[3] < 0.172);
    CHECK(lv.rise_wh_per_m > 9.02 && lv.rise_wh_per_m < 9.03 && lv.fall_wh_per_m > 4.32 && lv.fall_wh_per_m < 4.33);

    ev_status_t st = { 0, 69200, 86500, 80000, 300, 380, 0, "{}", "{}" };
    CHECK(ev_live_apply(&lv, &st) == 3);
    CHECK(st.soc_e3 == 91000 && st.current_wh == 70000 && st.max_wh == 76923);
    CHECK(st.range_km == 327 && st.full_range_km == 359 && st.low_range_warning == 0);

    char js[1024];
    size_t n = ev_consumption_json(js, sizeof js, &lv, 500.0);
    CHECK(n > 0 && strstr(js, "\"model_id\":12582921") && strstr(js, "[0.3220,0.2322,0.1721,0.1717,"));
    CHECK(strstr(js, "\"vehicle_altitude_gain_consumption_wh_per_m\":9.03") != 0);
    static const uint32_t cw[11] = { 150000,150000,150000,150000,150000,150000,150000,140000,100000,60000,30000 };
    n = ev_charging_json(js, sizeof js, 76923, cw);
    CHECK(n > 0 && strstr(js, "\"vehicle_energy_axis_wh\":[0,7692,") && strstr(js, ",76920]"));
    CHECK(ev_charging_json(js, 40, 76923, cw) == 0);   /* too small: refuse, never truncate */

    /* wrong unit codes or no end marker: nothing is trusted */
    char bad[2048];
    snprintf(bad, sizeof bad, "%s", SAMPLE);
    char *u = strstr(bad, "residual_energy.unit=1"); u[21] = '2';
    u = strstr(bad, "speed_cons_3.value=1.7210001"); memcpy(u + 19, "99", 2);   /* 99.21: implausible */
    CHECK(ev_live_parse(bad, &lv) == 1 && !lv.has_energy && !lv.has_cons && lv.has_soc);
    CHECK(ev_live_apply(&lv, &st) == 2);   /* range only */
    snprintf(bad, sizeof bad, "%s", SAMPLE);
    u = strstr(bad, "speed_cons_unit=15"); memcpy(u + 16, "4\n", 2);   /* "mode" 4, as on 2026-12-07 */
    CHECK(ev_live_parse(bad, &lv) == 1 && lv.has_cons);
    snprintf(bad, sizeof bad, "%s", SAMPLE);
    *strstr(bad, "end=1") = 'x';
    CHECK(ev_live_parse(bad, &lv) == 0);
    CHECK(ev_live_parse(SAMPLE, &lv) == 1 && !lv.has_aux);   /* no consumers in the 2026-12-06 sample */
}

/* consumers as EvDataFeed writes them; values from the e-tron on 2026-12-07 */
static void aux_text(char *out, size_t cap, const char *interior, int st_interior) {
    snprintf(out, cap, "aux_comfort.state=1\naux_comfort.value=0.7\naux_residual.state=1\naux_residual.value=5.3\n"
             "aux_tme_components.state=1\naux_tme_components.value=0.0\n"
             "aux_tme_interior.state=%d\naux_tme_interior.value=%s\nend=1\n", st_interior, interior);
}

static void test_aux(void) {
    char t[512];
    ev_live_t lv;
    aux_text(t, sizeof t, "0.0", 1);                       /* heat off */
    CHECK(ev_live_parse(t, &lv) == 1 && lv.has_aux && lv.aux_w > 599 && lv.aux_w < 601);
    aux_text(t, sizeof t, "31.9", 1);                      /* heat on */
    CHECK(ev_live_parse(t, &lv) == 1 && lv.has_aux && lv.aux_w > 3789 && lv.aux_w < 3791);
    aux_text(t, sizeof t, "655.35", 4);                    /* not available yet (startup) */
    CHECK(ev_live_parse(t, &lv) == 1 && !lv.has_aux);
    aux_text(t, sizeof t, "655.35", 1);                    /* implausible even with state 1 */
    CHECK(ev_live_parse(t, &lv) == 1 && !lv.has_aux);

    ev_smooth_t sm;
    memset(&sm, 0, sizeof sm);
    CHECK(ev_smooth_aux(&sm, &lv, 10) == EV_AUX_DEFAULT_W);   /* nothing valid yet */
    aux_text(t, sizeof t, "0.0", 1); ev_live_parse(t, &lv);
    CHECK(ev_smooth_aux(&sm, &lv, 0) == 600);                /* first value is taken as is */
    aux_text(t, sizeof t, "31.9", 1); ev_live_parse(t, &lv);
    double a = ev_smooth_aux(&sm, &lv, 10);                   /* heater on: 1/6 of the way in 10 s */
    CHECK(a == 1125);                                         /* 600 + 3190/6 = 1131.7 -> 1125 */
    for (int i = 0; i < 30; i++) a = ev_smooth_aux(&sm, &lv, 10);
    CHECK(a == 3775 || a == 3800);                            /* settles near 3790 */
    CHECK((long)a % 25 == 0);
    aux_text(t, sizeof t, "655.35", 4); ev_live_parse(t, &lv);
    CHECK(ev_smooth_aux(&sm, &lv, 10) == a);                  /* a gap keeps the last average */
    CHECK(ev_smooth_aux(0, &lv, 10) == EV_AUX_DEFAULT_W);
}

/* energy_range as EvDataFeed writes it, beside a charge level, residual energy and range */
static void pack_text(char *out, size_t cap, int soc, const char *kwh10, const char *max10, int state,
                      int unit, const char *kwh, int range) {
    snprintf(out, cap, "charge.currentChargeLevel=%d\nenergy_range.state=%d\nenergy_range.value=%s\n"
             "energy_range_max.state=%d\nenergy_range_max.value=%s\nenergy_range_unit=%d\n"
             "range_total.currentRangeUnit=1\nrange_total.currentRangeValue=%d\nrange_total.state=1\n"
             "residual_energy.state=1\nresidual_energy.unit=1\nresidual_energy.value=%s\nend=1\n",
             soc, state, kwh10, state, max10, unit, range, kwh);
}

/* The charge level that was not sent for an hour (US e-tron 55, P2711, 2026-12-25) */
static void test_stale_charge_level(void) {
    char t[1024];
    ev_live_t lv;
    ev_status_t st = { 0, 69200, 86500, 80000, 300, 380, 0, "{}", "{}" };

    /* charge level still 80, the battery at 26.5 %: 0xA101 went out with 80 % and max_wh 27800 */
    pack_text(t, sizeof t, 80, "202.0", "762.0", 1, 0, "20.15", 39);
    CHECK(ev_live_parse(t, &lv) == 1 && lv.has_pack && lv.has_soc && lv.soc_pct == 80);
    CHECK(ev_live_apply(&lv, &st) == (3 | EV_APPLIED_PACK));
    CHECK(st.soc_e3 == 26509 && st.current_wh == 20200 && st.max_wh == 76200);
    CHECK(st.range_km == 39 && st.full_range_km == 147 && st.low_range_warning == 1);
    CHECK(ev_status_ready(EV_APPLIED_PACK | 3, 5, 30, 0) == 1);

    /* with a fresh charge level both agree: the car showed 68 */
    pack_text(t, sizeof t, 68, "522.0", "768.0", 1, 0, "52.15", 101);
    CHECK(ev_live_parse(t, &lv) == 1 && ev_live_apply(&lv, &st) == (3 | EV_APPLIED_PACK));
    CHECK(st.soc_e3 == 67969 && st.max_wh == 76800);

    /* below 5 % it keeps going, the energies are the car's own */
    pack_text(t, sizeof t, 3, "26.5", "767.0", 1, 0, "2.65", 5);
    CHECK(ev_live_parse(t, &lv) == 1 && ev_live_apply(&lv, &st) == (3 | EV_APPLIED_PACK));
    CHECK(st.soc_e3 == 3455 && st.current_wh == 2650 && st.max_wh == 76700 && st.full_range_km == 145);

    /* a little more than full: never above 100 %, never more energy than fits */
    pack_text(t, sizeof t, 100, "768.0", "765.0", 1, 0, "76.8", 185);
    CHECK(ev_live_parse(t, &lv) == 1 && ev_live_apply(&lv, &st) == (3 | EV_APPLIED_PACK));
    CHECK(st.soc_e3 == 100000 && st.current_wh == 76800 && st.max_wh == 76800);

    /* not available (3276.75, state 4), another unit or implausible: charge level as before */
    static const struct { const char *e, *m; int state, unit; } BAD[] = {
        { "3276.75", "3276.75", 4, 0 }, { "202.0", "762.0", 1, 1 }, { "0.0", "762.0", 1, 0 },
        { "20.2", "76.2", 1, 0 }, { "202.0", "3276.75", 1, 0 }, { "900.0", "762.0", 1, 0 } };
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        pack_text(t, sizeof t, 26, BAD[i].e, BAD[i].m, BAD[i].state, BAD[i].unit, "20.15", 39);
        CHECK(ev_live_parse(t, &lv) == 1 && !lv.has_pack && ev_live_apply(&lv, &st) == 3);
        CHECK(st.soc_e3 == 26000 && st.current_wh == 20150 && st.max_wh == 77500 && st.full_range_km == 150);
    }
}

/* currentRangeUnit 1 is miles on one US e-tron 55 and km on another */
static void test_range_unit(void) {
    char t[1200];
    ev_live_t lv;
    ev_status_t st = { 0, 69200, 86500, 80000, 300, 380, 0, "{}", "{}" };
    static const char MAX[] = "max_range.currentRangeUnit=1\nmax_range.currentRangeValue=%d\nmax_range.state=%d\n%s";
    static const struct { const char *e, *m; int range, max, state, km, full; } R[] = {
        { "202.0", "762.0", 39, 155, 1, 63, 237 },   /* P2711, 26.5 %: 39 miles */
        { "753.5", "769.0", 184, 188, 1, 296, 302 }, /* P2711, full: 184 miles */
        { "58.0", "765.0", 13, 167, 1, 21, 276 },    /* P2711, 7.6 %: whole miles, still clear */
        { "700.0", "769.0", 327, 223, 1, 327, 359 }, /* P2873: 327 km while the car showed ~203 mi */
        { "202.0", "762.0", 39, 155, 4, 39, 147 },   /* no valid max_range: km, never too much */
    };
    for (size_t i = 0; i < sizeof R / sizeof *R; i++) {
        char p[1024], kwh[16];
        snprintf(kwh, sizeof kwh, "%.2f", atof(R[i].e) / 10);
        pack_text(p, sizeof p, 50, R[i].e, R[i].m, 1, 0, kwh, R[i].range);
        snprintf(t, sizeof t, MAX, R[i].max, R[i].state, p);
        CHECK(ev_live_parse(t, &lv) == 1 && ev_live_apply(&lv, &st) == (3 | EV_APPLIED_PACK));
        if (st.range_km != R[i].km || st.full_range_km != R[i].full)
            fprintf(stderr, "case %d: range %u full %u\n", (int)i, st.range_km, st.full_range_km);
        CHECK(st.range_km == R[i].km && st.full_range_km == R[i].full);
        CHECK(st.low_range_warning == (R[i].km < 40));
    }
}

/* /tmp/evdata of a car that sends energy_range: soc is the old currentChargeLevel */
typedef struct {
    int soc; double e10, m10, last10; int state;   /* energy_range in 0.1 kWh; last10 0 = key not there */
    double kwh; int kstate;                        /* residual_energy */
    int range, max;                                /* max 0 = max_range not valid */
} snap;
static int snap_parse(const snap *p, ev_live_t *lv) {
    char t[1200], last[64] = "";
    if (p->last10 != 0) snprintf(last, sizeof last, "energy_range_max.last=%.1f\n", p->last10);
    snprintf(t, sizeof t, "charge.currentChargeLevel=%d\nenergy_range.state=%d\nenergy_range.value=%.1f\n%s"
             "energy_range_max.state=%d\nenergy_range_max.value=%.1f\nenergy_range_unit=0\n"
             "max_range.currentRangeUnit=1\nmax_range.currentRangeValue=%d\nmax_range.state=%d\n"
             "range_total.currentRangeUnit=1\nrange_total.currentRangeValue=%d\nrange_total.state=1\n"
             "residual_energy.state=%d\nresidual_energy.unit=1\nresidual_energy.value=%.2f\nend=1\n",
             p->soc, p->state, p->e10, last, p->state, p->m10, p->max, p->max > 0, p->range, p->kstate, p->kwh);
    return ev_live_parse(t, lv);
}

static void test_energy_order(void) {
    static const struct { snap s; int applied; uint32_t soc, cur, max; int full; } E[] = {
        /* both valid and together: energy_range */
        { { 80, 202, 762, 762, 1, 20.15, 1, 39, 0 }, 19, 26509, 20200, 76200, 147 },
        { { 80, 202, 762, 762, 1, 18.25, 1, 39, 0 }, 19, 26509, 20200, 76200, 147 },
        { { 80, 202, 762, 762, 1, 22.15, 1, 39, 0 }, 19, 26509, 20200, 76200, 147 },
        /* apart: the lower one, driving (energy_range old) and charging (residual_energy old), and
         * the full range that is lower */
        { { 80, 610, 762, 762, 1, 15.24, 1, 60, 0 }, 19, 20000, 15240, 76200, 75 },
        { { 80, 152.4, 762, 762, 1, 60.96, 1, 60, 0 }, 19, 20000, 15240, 76200, 75 },
        { { 80, 152.4, 762, 762, 1, 80.0, 1, 60, 0 }, 19, 20000, 15240, 76200, 60 },
        /* one of them */
        { { 80, 202, 762, 762, 1, 60.0, 0, 39, 0 }, 19, 26509, 20200, 76200, 147 },
        { { 80, 610, 762, 762, 0, 15.24, 1, 60, 0 }, 19, 20000, 15240, 76200, 300 },   /* reviewers' case */
        /* last known full energy a little too low: 100 %, never more */
        { { 80, 700, 732.5, 732.5, 0, 76.05, 1, 180, 0 }, 19, 100000, 76050, 76050, 180 },
        /* far too low, or not usable: residual_energy says nothing then */
        { { 80, 700, 732.5, 732.5, 0, 77.0, 1, 180, 0 }, 2, 0, 0, 0, 0 },
        { { 80, 202, 762, 76.2, 0, 20.15, 1, 39, 0 }, 2, 0, 0, 0, 0 },
        { { 80, 202, 762, 76.2, 0, 5.0, 1, 10, 0 }, 2, 0, 0, 0, 0 },
        { { 80, 202, 762, 3276.75, 0, 20.15, 1, 39, 0 }, 2, 0, 0, 0, 0 },
        { { 80, 202, 762, 76.2, 1, 20.15, 1, 39, 0 }, 19, 26509, 20200, 76200, 147 },
        /* neither: nothing, and never the charge level */
        { { 80, 610, 762, 762, 0, 60.96, 0, 240, 0 }, 2, 0, 0, 0, 0 },
        /* energy_range never came: residual_energy / charge level as before */
        { { 26, 202, 762, 0, 0, 20.15, 1, 39, 0 }, 3, 26000, 20150, 77500, 150 },
        { { 26, 202, 762, 0, 0, 20.15, 0, 39, 0 }, 2, 0, 0, 0, 150 },
        { { 4, 202, 762, 0, 0, 20.15, 1, 39, 0 }, 2, 0, 0, 0, 0 },
    };
    ev_live_t lv;
    for (size_t i = 0; i < sizeof E / sizeof *E; i++) {
        ev_status_t st = { 0, 0, 0, 0, 0, 0, 0, "{}", "{}" };
        CHECK(snap_parse(&E[i].s, &lv) == 1);
        int a = ev_live_apply(&lv, &st);
        int ok = a == E[i].applied && st.soc_e3 == E[i].soc && st.current_wh == E[i].cur && st.max_wh == E[i].max &&
                 st.full_range_km == E[i].full;
        if (!ok) fprintf(stderr, "case %d: applied %d soc %u cur %u max %u full %u\n", (int)i, a, st.soc_e3, st.current_wh, st.max_wh, st.full_range_km);
        CHECK(ok);
        CHECK(ev_status_ready(a, 5, 30, 0) == ((E[i].applied & 1) != 0));
    }
    /* another unit: the last value is not in 0.1 kWh either */
    CHECK(ev_live_parse("energy_range_max.last=762.0\nenergy_range_unit=1\nresidual_energy.state=1\n"
                        "residual_energy.unit=1\nresidual_energy.value=20.0\ncharge.currentChargeLevel=80\nend=1\n", &lv) == 1);
    ev_status_t st = { 0, 0, 0, 0, 0, 0, 0, "{}", "{}" };
    CHECK(lv.has_pack_last && ev_live_apply(&lv, &st) == 0);
}

static double unit_km(ev_unit_t *u, double kwh, int range, int max) {
    snap p = { 80, kwh * 10, 760, 760, 1, kwh, 1, range, max };
    ev_live_t lv;
    CHECK(snap_parse(&p, &lv) == 1);
    ev_live_unit(u, &lv);
    return lv.range_km;
}
#define NEAR(a, b) ((a) - (b) < 0.01 && (b) - (a) < 0.01)

static void test_unit_memory(void) {
    static const double MI = EV_KM_PER_MILE;
    ev_unit_t u;
    ev_live_t lv;

    /* reviewers' case: km car, 10 %, 25 km left. Not 40, nothing remembered or km remembered */
    snap low = { 80, 76, 760, 760, 1, 7.6, 1, 25, 200 };
    for (int first = EV_UNIT_UNKNOWN; first <= EV_UNIT_KM; first++) {
        ev_status_t st = { 0, 0, 0, 0, 0, 0, 0, "{}", "{}" };
        u.unit = first;
        CHECK(snap_parse(&low, &lv) == 1 && lv.range_km == 25 && lv.range_raw == 25 && NEAR(lv.range_ratio, 1.25));
        ev_live_unit(&u, &lv);
        CHECK(u.unit == first && ev_live_apply(&lv, &st) == 19 && st.range_km == 25 && st.low_range_warning == 1 && st.full_range_km == 250);
    }
    u.unit = EV_UNIT_MILES;                                   /* a miles car: remembered */
    ev_live_unit(&u, &lv); CHECK(NEAR(lv.range_km, 25 * MI) && u.unit == EV_UNIT_MILES);
    ev_live_unit(0, &lv);  CHECK(lv.range_km == 25);          /* from range_raw each time */

    /* the miles car: 0.90 .. 1.045 at any battery level, nothing or miles remembered. From 30 % on it
     * is remembered and puts a wrong memory right; below, km that is remembered stays. */
    for (int pct = 2; pct <= 100; pct++) for (int r = 900; r <= 1045; r += 5) for (int m = 0; m <= 2; m++) {
        memset(&lv, 0, sizeof lv);
        lv.has_pack = lv.has_range = 1; lv.pack_max_kwh = 76; lv.pack_kwh = 0.76 * pct;
        lv.range_ratio = r / 1000.0; lv.range_raw = 155.0 * pct / 100 * lv.range_ratio;
        u.unit = m; ev_live_unit(&u, &lv);
        int sure = lv.pack_kwh >= 0.3 * 76;
        if (!sure && m == EV_UNIT_KM) CHECK(u.unit == m && lv.range_km == lv.range_raw);
        else CHECK(u.unit == (sure ? EV_UNIT_MILES : m) && NEAR(lv.range_km, lv.range_raw * MI));
    }

    /* limits: 1.15 below 30 % with nothing remembered, 1.27 from 30 % on (22.8 of 76 kWh) */
    u.unit = 0; CHECK(NEAR(unit_km(&u, 7.6, 1149, 10000), 1149) && u.unit == 0);   /* max_range implausible */
    u.unit = 0; CHECK(NEAR(unit_km(&u, 76, 1149, 1000), 1149 * MI) && u.unit == EV_UNIT_MILES);
    u.unit = 0; CHECK(NEAR(unit_km(&u, 7.6, 114, 1000), 114 * MI) && u.unit == EV_UNIT_UNKNOWN);
    u.unit = 0; CHECK(unit_km(&u, 7.6, 116, 1000) == 116 && u.unit == EV_UNIT_UNKNOWN);
    u.unit = 0; CHECK(NEAR(unit_km(&u, 22.8, 380, 1000), 380 * MI) && u.unit == EV_UNIT_MILES);   /* 1.267 */
    u.unit = 0; CHECK(unit_km(&u, 22.8, 382, 1000) == 382 && u.unit == EV_UNIT_KM);               /* 1.273 */
    u.unit = 0; CHECK(unit_km(&u, 22.7, 360, 1000) == 360 && u.unit == EV_UNIT_UNKNOWN);          /* 29.9 % */
    u.unit = EV_UNIT_MILES; CHECK(NEAR(unit_km(&u, 22.7, 482, 1000), 482 * MI) && u.unit == EV_UNIT_MILES);

    /* a drive in the km car: known at 60 %, then down to where one reading says nothing */
    u.unit = 0;
    CHECK(unit_km(&u, 45.6, 190, 200) == 190 && u.unit == EV_UNIT_KM);
    CHECK(unit_km(&u, 19.0, 60, 200) == 60 && u.unit == EV_UNIT_KM);
    CHECK(unit_km(&u, 7.6, 25, 200) == 25 && u.unit == EV_UNIT_KM);
    CHECK(unit_km(&u, 7.6, 22, 200) == 22 && u.unit == EV_UNIT_KM);        /* 1.10, like a miles car */
    CHECK(unit_km(&u, 7.6, 0, 200) == 0 && u.unit == EV_UNIT_KM);          /* 0 left is no ratio */
    /* and in the miles car, with max_range gone in between */
    u.unit = 0;
    CHECK(NEAR(unit_km(&u, 45.6, 92, 155), 92 * MI) && u.unit == EV_UNIT_MILES);
    CHECK(NEAR(unit_km(&u, 7.6, 15, 0), 15 * MI) && u.unit == EV_UNIT_MILES);
    /* a wrong memory is put right by a clear reading */
    CHECK(unit_km(&u, 45.6, 190, 200) == 190 && u.unit == EV_UNIT_KM);

    /* two energies apart: which SOC is right is not known, so no ratio. An old 80 % would have made
     * the km car's 64 km (20 %) look like miles. */
    snap apart = { 80, 608, 760, 760, 1, 15.2, 1, 64, 200 };
    u.unit = 0;
    CHECK(snap_parse(&apart, &lv) == 1 && lv.range_ratio == 0);
    ev_live_unit(&u, &lv); CHECK(lv.range_km == 64 && u.unit == EV_UNIT_UNKNOWN);
    /* only residual_energy: a ratio from it and the last full energy */
    snap res = { 80, 608, 760, 760, 0, 38, 1, 100, 200 };
    CHECK(snap_parse(&res, &lv) == 1 && NEAR(lv.range_ratio, 1.0) && NEAR(lv.range_km, 100 * MI));
    /* cars that never send energy_range: km as before, whatever max_range says */
    snap old = { 50, 608, 760, 0, 0, 38, 1, 100, 200 };
    u.unit = 0;
    CHECK(snap_parse(&old, &lv) == 1 && lv.range_ratio == 0);
    ev_live_unit(&u, &lv); CHECK(lv.range_km == 100 && u.unit == EV_UNIT_UNKNOWN);
    /* no range at all: nothing is touched */
    memset(&lv, 0, sizeof lv); lv.range_ratio = 1; lv.has_pack = 1; lv.pack_kwh = lv.pack_max_kwh = 76;
    ev_live_unit(&u, &lv); CHECK(u.unit == EV_UNIT_UNKNOWN && lv.range_km == 0);
    ev_live_unit(&u, 0);
}

static void test_status_ready(void) {
    CHECK(ev_status_ready(3, 5, 30, 0) == 1);
    CHECK(ev_status_ready(3 | 4 | 8, 30, 30, 0) == 1);
    CHECK(ev_status_ready(-1, 5, 30, 0) == 0);    /* /tmp/evdata missing or unparseable */
    CHECK(ev_status_ready(1, 5, 30, 0) == 0);     /* SOC but no range */
    CHECK(ev_status_ready(2, 5, 30, 0) == 0);     /* range but no SOC */
    CHECK(ev_status_ready(0, 5, 30, 0) == 0);
    CHECK(ev_status_ready(3, 31, 30, 0) == 0);   /* stale: EvDataFeed stopped writing */
    CHECK(ev_status_ready(3, -1, 30, 0) == 0);    /* age unknown */
    CHECK(ev_status_ready(-1, -1, 30, 1) == 1);   /* debug: static test values allowed */

    /* the real gate: a bad unit leaves SOC/energy out, so nothing is sent */
    ev_live_t lv;
    ev_status_t st = { 0, 69200, 86500, 80000, 300, 380, 0, "{}", "{}" };
    CHECK(ev_live_parse(SAMPLE, &lv) == 1 && ev_status_ready(ev_live_apply(&lv, &st), 0, 30, 0) == 1);
    char bad[2048];
    snprintf(bad, sizeof bad, "%s", SAMPLE);
    char *u = strstr(bad, "residual_energy.unit=1"); u[21] = '2';
    CHECK(ev_live_parse(bad, &lv) == 1 && ev_status_ready(ev_live_apply(&lv, &st), 0, 30, 0) == 0);
}

static void test_smooth_max(void) {
    ev_smooth_t sm;
    memset(&sm, 0, sizeof sm);
    /* 2026-12-07: energy / whole-percent SOC gave 77500, 78176, 78059, 77706 Wh */
    CHECK(ev_smooth_max(&sm, 77500, 66650) == 77500);
    uint32_t m = ev_smooth_max(&sm, 78176, 66450);
    CHECK(m == 77500);                                        /* 77533.8 -> 77500, not a 676 Wh jump */
    m = ev_smooth_max(&sm, 78059, 66350);
    m = ev_smooth_max(&sm, 77706, 66050);
    CHECK(m == 77600 && m % EV_MAX_STEP_WH == 0);
    CHECK(ev_smooth_max(&sm, 60000, 77700) == 77700);          /* never below the energy we have */
}

/* ---- charging curve ---- */

/* starting curves, kW x 1000 */
static const uint32_t COLD[11] = { 60000, 60000, 60000, 60000, 60000, 60000, 69000, 63000, 43000, 29000, 15000 };
static const uint32_t MID[11]  = { 80000, 105000, 105000, 105000, 105000, 105000, 109500, 106500, 76500, 52000, 32500 };
static const uint32_t WARM[11] = { 100000, 150000, 150000, 150000, 150000, 150000, 150000, 150000, 110000, 75000, 50000 };

static int same(const uint32_t a[11], const uint32_t b[11]) { return memcmp(a, b, 11 * sizeof *a) == 0; }

static void test_live_temp(void) {
    static const struct { const char *v; int state, has; double t; } T[] = {
        { "0.5", 1, 1, 0.5 }, { "-12.5", 1, 1, -12.5 }, { "0.0", 1, 1, 0 }, { "-50", 1, 1, -50 }, { "60.0", 1, 1, 60 },
        { "0.5", 0, 0, 0 }, { "0.5", 4, 0, 0 }, { "-50.5", 1, 0, 0 }, { "60.5", 1, 0, 0 }, { "NaN", 1, 0, 0 },
        { "nan", 1, 0, 0 }, { "Infinity", 1, 0, 0 }, { "-inf", 1, 0, 0 }, { "0x10", 1, 0, 0 }, { "", 1, 0, 0 } };
    char t[2048];
    ev_live_t lv;
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        snprintf(t, sizeof t, "outside_temp.state=%d\noutside_temp.value=%s\nend=1\n", T[i].state, T[i].v);
        CHECK(ev_live_parse(t, &lv) == 1 && lv.has_temp == T[i].has && lv.temp_c == T[i].t);
    }
    CHECK(ev_live_parse("outside_temp.value=5.0\nend=1\n", &lv) == 1 && !lv.has_temp);   /* no state */
    CHECK(ev_live_parse(SAMPLE, &lv) == 1 && !lv.has_temp);                              /* older EvDataFeed */
    /* a NaN from Java never gets into the consumption contract either */
    snprintf(t, sizeof t, "%s", SAMPLE);
    memcpy(strstr(t, "speed_cons_3.value=1.7210001") + 19, "NaN\n#", 5);
    CHECK(ev_live_parse(t, &lv) == 1 && !lv.has_cons && lv.has_grade);
}

static void test_curve_temp(void) {
    uint32_t w[11];
    ev_curve_for_temp(1, 0, 0, 150000, w);     CHECK(same(w, COLD));
    ev_curve_for_temp(1, -30, 0, 150000, w);   CHECK(same(w, COLD));   /* beyond an anchor: that one */
    ev_curve_for_temp(1, 10, 0, 150000, w);    CHECK(same(w, MID));
    ev_curve_for_temp(1, 20, 0, 150000, w);    CHECK(same(w, WARM));
    ev_curve_for_temp(1, 45, 0, 150000, w);    CHECK(same(w, WARM));
    ev_curve_for_temp(0, 0, 0, 150000, w);     CHECK(same(w, COLD));   /* no temperature */
    ev_curve_for_temp(0, 30, 0, 150000, w);    CHECK(same(w, COLD));
    ev_curve_for_temp(1, NAN, 0, 150000, w);   CHECK(same(w, COLD));
    ev_curve_for_temp(1, INFINITY, 0, 150000, w);  CHECK(same(w, WARM));
    ev_curve_for_temp(1, 5, 0, 150000, w);     /* halfway cold and mid */
    CHECK(w[0] == 70000 && w[1] == 82500 && w[6] == 89250 && w[10] == 23750);
    ev_curve_for_temp(1, 12.5, 0, 150000, w);  /* a quarter from mid to warm */
    CHECK(w[0] == 85000 && w[1] == 116250 && w[10] == 36875);
    /* the cap holds for every point, also learned ones, and leaves lower points alone */
    ev_curve_for_temp(1, 20, 0, 100000, w);
    CHECK(w[0] == 100000 && w[1] == 100000 && w[8] == 100000 && w[9] == 75000);
    ev_learned_t ln;
    memset(&ln, 0, sizeof ln);
    ln.has[EV_RANGE_WARM][3] = 1; ln.w[EV_RANGE_WARM][3] = 200000;
    ev_curve_for_temp(1, 20, &ln, 150000, w);  CHECK(same(w, WARM));
    ev_curve_for_temp(1, 20, &ln, 250000, w);  CHECK(w[3] == 200000 && w[2] == 150000);
}

static void test_curve_update(void) {
    ev_curve_state_t cs;
    memset(&cs, 0, sizeof cs);
    CHECK(ev_curve_update(0, EV_CURVE_AUTO, 1, 0, 0, 150000, 10) == 0);
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 0, 0, 0, 150000, 10) == 1);     /* first pick, no temperature */
    CHECK(cs.valid && !cs.has_temp && same(cs.w, COLD));
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 0, 0, 0, 150000, 10) == 0);
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, NAN, 0, 150000, 10) == 0);
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, 0, 0, 150000, 10) == 1);     /* it arrives: at once */
    CHECK(cs.has_temp && cs.temp_c == 0 && same(cs.w, COLD));
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 0, 0, 0, 150000, 10) == 0 && same(cs.w, COLD));   /* goes away */
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, 2.9, 0, 150000, 10) == 0 && same(cs.w, COLD) && cs.temp_c == 0);
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, -2.9, 0, 150000, 10) == 0);
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, 3, 0, 150000, 10) == 1 && cs.temp_c == 3 && !same(cs.w, COLD));
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, 0.1, 0, 150000, 10) == 0);   /* counted from the last pick */
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, 0, 0, 150000, 10) == 1 && same(cs.w, COLD));
    /* new connection: again, also with the same temperature */
    cs.valid = 0;
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, 3, 0, 150000, 10) == 1 && cs.temp_c == 3);
    cs.valid = 0;
    CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 0, 3, 0, 150000, 10) == 1 && !cs.has_temp && same(cs.w, COLD));

    /* out of a heated garage, 16 C down to 0 C: it follows, always less than one step behind */
    memset(&cs, 0, sizeof cs);
    int picks = 0;
    for (double t = 16; t >= 0; t -= 0.5) {
        picks += ev_curve_update(&cs, EV_CURVE_AUTO, 1, t, 0, 150000, 10);
        CHECK(cs.temp_c - t < EV_TEMP_REPICK_C);
    }
    CHECK(picks == 6 && cs.temp_c == 1);
    /* a reading that wavers does not make it pick again and again */
    for (int i = 0; i < 50; i++) CHECK(ev_curve_update(&cs, EV_CURVE_AUTO, 1, i % 2 ? 3.5 : -1.5, 0, 150000, 10) == 0);

    /* forced: the temperature outside does not matter */
    memset(&cs, 0, sizeof cs);
    CHECK(ev_curve_update(&cs, EV_CURVE_COLD, 1, 30, 0, 150000, 10) == 1 && same(cs.w, COLD));
    CHECK(ev_curve_update(&cs, EV_CURVE_COLD, 1, 10, 0, 150000, 10) == 0);
    CHECK(ev_curve_update(&cs, EV_CURVE_COLD, 0, 0, 0, 150000, 10) == 0);
    CHECK(ev_curve_update(&cs, EV_CURVE_WARM, 0, 0, 0, 150000, 10) == 1 && same(cs.w, WARM));
    CHECK(ev_curve_update(&cs, EV_CURVE_WARM, 1, -20, 0, 150000, 10) == 0 && same(cs.w, WARM));
}

/* a temperature that is gone */
static void test_curve_temp_lost(void) {
    ev_curve_state_t cs;
    ev_learned_t ln;
    memset(&cs, 0, sizeof cs); memset(&ln, 0, sizeof ln);
    ln.has[EV_RANGE_NONE][3] = 1; ln.w[EV_RANGE_NONE][3] = 41000;
#define UPD(has, t, dt) ev_curve_update(&cs, EV_CURVE_AUTO, has, t, &ln, 150000, dt)
    CHECK(UPD(1, 20, 0) == 1 && same(cs.w, WARM));
    for (int i = 0; i < 59; i++) CHECK(UPD(0, 0, 10) == 0 && same(cs.w, WARM));
    CHECK(UPD(1, 20, 10) == 0);                          /* back in time: counted from the start again */
    for (int i = 0; i < 59; i++) CHECK(UPD(0, 0, 10) == 0 && same(cs.w, WARM));
    CHECK(UPD(0, 0, -100000) == 0 && UPD(0, 0, NAN) == 0 && cs.lost_s == 590);
    CHECK(UPD(0, 0, 10) == 1 && !cs.has_temp && cs.w[3] == 41000 && cs.w[2] == 60000 && cs.w[10] == 15000);
    CHECK(UPD(0, 0, 10000) == 0);                        /* once */
    CHECK(UPD(1, 20, 10) == 1 && same(cs.w, WARM));      /* back later: at once */
    CHECK(UPD(0, 0, 590) == 0 && UPD(1, 30, 10) == 1);   /* a new pick starts the time again too */
    CHECK(UPD(0, 0, 590) == 0);
    cs.valid = 0;                                        /* new connection without it: no waiting */
    CHECK(UPD(0, 0, 10) == 1 && !cs.has_temp && cs.w[3] == 41000);
    cs.valid = 0; CHECK(UPD(1, 20, 10) == 1);            /* nothing left of the earlier wait */
    CHECK(UPD(0, 0, 590) == 0);
#undef UPD
    memset(&cs, 0, sizeof cs);                           /* a forced curve needs no temperature */
    CHECK(ev_curve_update(&cs, EV_CURVE_WARM, 0, 0, &ln, 150000, 0) == 1);
    CHECK(ev_curve_update(&cs, EV_CURVE_WARM, 0, 0, &ln, 150000, 10000) == 0 && same(cs.w, WARM));
}

static void test_axis(void) {
    ev_curve_state_t cs;
    memset(&cs, 0, sizeof cs);
    CHECK(ev_axis_update(&cs, 75200) == 76000);
    CHECK(ev_axis_update(&cs, 76000) == 76000);
    CHECK(ev_axis_update(&cs, 74000) == 76000);        /* 2 steps below: held */
    CHECK(ev_axis_update(&cs, 73999) == 74000);        /* more: released */
    CHECK(ev_axis_update(&cs, 74000) == 74000);
    CHECK(ev_axis_update(&cs, 74001) == 75000);        /* above: released at once */
    memset(&cs, 0, sizeof cs);
    CHECK(ev_axis_update(&cs, 76000) == 76000);        /* already whole */
    CHECK(ev_axis_update(0, 75200) == 76000);
    memset(&cs, 0, sizeof cs);
    /* the real charge: full energy went from 73.25 to 76.05 kWh in 50 Wh steps */
    int changes = 0; uint32_t last = ev_axis_update(&cs, 73250);
    for (uint32_t m = 73250; m <= 76050; m += 50) {
        uint32_t a = ev_axis_update(&cs, m);
        CHECK(a >= m && a - m <= 2 * EV_AXIS_STEP_WH && a % EV_AXIS_STEP_WH == 0);
        if (a != last) { changes++; last = a; }
    }
    CHECK(changes == 3);
    CHECK(ev_axis_update(&cs, 4294967295u) == 4294967295u);   /* no wrap to a small axis */
    CHECK(ev_axis_update(&cs, 0) == 0);
}

/* builds an evcharge.log */
typedef struct { char t[70000]; size_t n; } clog;
static clog L;
static void c1(int ses, int band, int w, const char *temp, const char *amps) {
    L.n += (size_t)snprintf(L.t + L.n, sizeof L.t - L.n, "C1,%d,%d,%d,220,%s,75000,%s,1766700000\n", ses, band, w, temp, amps);
}
static void e1(int ses) { L.n += (size_t)snprintf(L.t + L.n, sizeof L.t - L.n, "E1,%d,1766700000\n", ses); }
static void reset(void) { L.n = 0; L.t[0] = 0; }
/* bands from..to at power w + 5000 per band down, so it never looks like a limited charger */
static void session(int ses, int from, int to, int w, const char *temp) {
    for (int b = from; b <= to; b++) c1(ses, b, w - 5000 * (b - from), temp, "NA");
    e1(ses);
}

/* one session of the cold charge in the contract, bands measured from the real log */
static void real_cold(int ses, int amps) {
    static const int W[6] = { 64831, 70299, 67843, 58126, 47720, 38459 };
    static const char *const A[6] = { "135.1", "146.5", "147.3", "131.0", "112.8", "92.9" };
    for (int i = 0; i < 6; i++) c1(ses, 11 + i, W[i], "0.5", amps ? A[i] : "NA");
    e1(ses);
}

static void test_learn(void) {
    ev_learned_t ln;
    uint32_t w[11];

    /* nothing */
    memset(&ln, 0xFF, sizeof ln);
    CHECK(ev_learn_parse("", &ln) == 0 && ln.limited == 0 && ln.sessions[0] == 0 && ln.has[2][10] == 0 && ln.w[2][10] == 0);
    memset(&ln, 0xFF, sizeof ln);
    CHECK(ev_learn_parse(0, &ln) == 0 && ln.sessions[1] == 0);
    CHECK(ev_learn_parse("C1", 0) == 0);

    /* one session changes nothing, two do */
    reset(); real_cold(1, 1);
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.sessions[EV_RANGE_COLD] == 1 && ln.limited == 0);
    ev_curve_for_temp(1, 0, &ln, 150000, w); CHECK(same(w, COLD));
    real_cold(2, 1);
    CHECK(ev_learn_parse(L.t, &ln) == 3 && ln.sessions[EV_RANGE_COLD] == 2 && ln.limited == 0);
    /* bands 11 to 16 give 60, 70 and 80 %; 50 % would also need bands 9 and 10 */
    CHECK(!ln.has[EV_RANGE_NONE][6] && !ln.has[0][5] && ln.has[0][6] && ln.has[0][7] && ln.has[0][8] && !ln.has[0][9]);
    CHECK(ln.w[0][6] == 67565 && ln.w[0][7] == 62985 && ln.w[0][8] == 43090);
    ev_curve_for_temp(1, 0, &ln, 150000, w);
    CHECK(w[5] == 60000 && w[6] == 67565 && w[7] == 62985 && w[8] == 43090 && w[9] == 29000);
    /* nothing is learned in the middle: what was measured holds up to the border at 5 C, then it goes
     * over to the middle curve. A point that was not measured is interpolated from 0 C as before. */
    ev_curve_for_temp(1, 4, &ln, 150000, w);
    CHECK(w[5] == 78000 && w[6] == 67565 && w[7] == 62985 && w[8] == 43090);
    ev_curve_for_temp(1, 5, &ln, 150000, w);
    CHECK(w[5] == 82500 && w[6] == 67565 && w[8] == 43090);
    ev_curve_for_temp(1, 7.5, &ln, 150000, w);
    CHECK(w[6] == 88533 && w[8] == 59795);
    ev_curve_for_temp(1, 10, &ln, 150000, w); CHECK(same(w, MID));
    ev_curve_for_temp(1, 20, &ln, 150000, w); CHECK(same(w, WARM));
    ev_curve_for_temp(0, 0, &ln, 150000, w);  CHECK(same(w, COLD));   /* not from the cold range's charges */

    /* the ends: 0 % is band 0 alone, 100 % is band 19 alone; a full charge gives all 11 points */
    reset(); for (int s = 1; s <= 2; s++) { c1(s, 0, 50000, "20", "NA"); c1(s, 19, 12000, "20", "NA"); }
    CHECK(ev_learn_parse(L.t, &ln) == 2 && ln.w[2][0] == 50000 && ln.w[2][10] == 12000);
    reset(); session(1, 0, 19, 150000, "20"); session(2, 0, 19, 150000, "20");
    CHECK(ev_learn_parse(L.t, &ln) == 11 && ln.w[2][0] == 150000 && ln.w[2][1] == 142500 && ln.w[2][10] == 55000);

    /* half of a point known twice, the other half once: not used */
    reset(); c1(1, 5, 90000, "0", "NA"); c1(1, 6, 90000, "0", "NA"); c1(2, 5, 90000, "0", "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.sessions[0] == 2);
}

/* 30 % (bands 5 and 6) at one power */
static void pair(int ses, int w, const char *temp) { c1(ses, 5, w, temp, "NA"); c1(ses, 6, w, temp, "NA"); e1(ses); }

static void test_learn_median(void) {
    static const struct { int n, w[5]; uint32_t want; } M[] = {
        { 2, { 60000, 100000 }, 60000 }, { 2, { 100000, 60000 }, 60000 },
        { 3, { 60000, 100000, 80000 }, 80000 }, { 4, { 70000, 60000, 100000, 80000 }, 70000 },
        { 5, { 50000, 90000, 60000, 80000, 70000 }, 70000 }, { 3, { 70000, 70000, 40000 }, 70000 } };
    ev_learned_t ln;
    for (size_t i = 0; i < sizeof M / sizeof *M; i++) {
        reset();
        for (int k = 0; k < M[i].n; k++) pair(k + 1, M[i].w[k], "20");
        CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[2][3] == M[i].want && ln.sessions[2] == M[i].n);
    }
    /* only the newest 8 count, whatever their numbers: the last in the file is the newest */
    reset();
    for (int k = 0; k < 6; k++) pair(900 + k, 140000, "20");
    for (int k = 0; k < 8; k++) pair(3 * k, 50000 + 1000 * k, "20");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[2][3] == 53000 && ln.sessions[2] == 14);
    reset();   /* and all 8 of them do */
    for (int k = 0; k < 8; k++) pair(k + 1, 57000 - 1000 * k, "20");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[2][3] == 53000);
    /* the newest 8 of the range: sessions of other ranges in between do not push them out */
    for (int k = 0; k < 20; k++) pair(1000 + k, 65000, "0");
    CHECK(ev_learn_parse(L.t, &ln) == 2 && ln.w[2][3] == 53000 && ln.w[0][3] == 65000 && ln.sessions[0] == 20);

    /* a band that comes twice: the later line, with its temperature; still one session */
    reset(); c1(1, 5, 90000, "20", "NA"); pair(1, 40000, "0");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.sessions[0] == 1 && ln.sessions[1] == 0 && ln.sessions[2] == 0);
    pair(2, 40000, "0");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[0][3] == 40000);
    /* a later line without a temperature or current takes the earlier ones away too */
    reset(); c1(1, 5, 40000, "0", "125"); c1(1, 5, 40000, "NA", "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.sessions[0] == 0 && ln.sessions[EV_RANGE_NONE] == 1);
    /* the lines of a session apart from each other: still one session */
    reset(); c1(1, 5, 50000, "0", "NA"); c1(2, 5, 60000, "0", "NA"); c1(1, 6, 50000, "0", "NA"); c1(2, 6, 60000, "0", "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[0][3] == 50000 && ln.sessions[0] == 2);
}

/* sessions without a temperature: the slowest of the newest 8, and only when there is none now */
static void test_learn_no_temp(void) {
    ev_learned_t ln;
    uint32_t w[11];
    reset(); pair(1, 80000, "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.sessions[EV_RANGE_NONE] == 1);
    pair(2, 50000, "NA"); pair(3, 90000, "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[EV_RANGE_NONE][3] == 50000 && ln.sessions[EV_RANGE_NONE] == 3);
    CHECK(ln.sessions[0] == 0 && ln.sessions[1] == 0 && ln.sessions[2] == 0);
    ev_curve_for_temp(0, 0, &ln, 150000, w); CHECK(w[2] == 60000 && w[3] == 50000 && w[4] == 60000);
    ev_curve_for_temp(1, 0, &ln, 150000, w); CHECK(same(w, COLD));
    ev_curve_for_temp(1, 10, &ln, 150000, w); CHECK(same(w, MID));
    ev_curve_for_temp(1, 20, &ln, 150000, w); CHECK(same(w, WARM));
    /* one of each never makes two; and the other ranges do not reach the curve without one */
    reset(); pair(1, 80000, "NA"); pair(2, 80000, "10");
    CHECK(ev_learn_parse(L.t, &ln) == 0);
    pair(3, 80000, "10"); pair(4, 80000, "0"); pair(5, 80000, "0"); pair(6, 80000, "20"); pair(7, 80000, "20");
    CHECK(ev_learn_parse(L.t, &ln) == 3 && !ln.has[EV_RANGE_NONE][3]);
    ev_curve_for_temp(0, 0, &ln, 150000, w); CHECK(same(w, COLD));
    /* the slowest one is forgotten after 8 newer ones */
    reset(); pair(1, 40000, "NA");
    for (int k = 0; k < 7; k++) pair(k + 2, 60000 + 1000 * k, "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[EV_RANGE_NONE][3] == 40000);
    pair(9, 90000, "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[EV_RANGE_NONE][3] == 60000);
    /* the last line of the copy is no charge */
    L.n += (size_t)snprintf(L.t + L.n, sizeof L.t - L.n, "Z1\n");
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[EV_RANGE_NONE][3] == 60000 && ln.sessions[EV_RANGE_NONE] == 9);
}

/* measured points beside unmeasured and beside measured ones, over the whole temperature range */
static void test_learn_borders(void) {
    ev_learned_t ln;
    uint32_t w[11];
    memset(&ln, 0, sizeof ln);
    ln.has[EV_RANGE_WARM][3] = 1; ln.w[EV_RANGE_WARM][3] = 140000;
    ev_curve_for_temp(1, 15, &ln, 150000, w);   CHECK(w[3] == 140000 && w[4] == 127500);
    ev_curve_for_temp(1, 16, &ln, 150000, w);   CHECK(w[3] == 140000);
    ev_curve_for_temp(1, 12.5, &ln, 150000, w); CHECK(w[3] == 122500);
    /* measured in the middle only: holds from 5 to 15 C */
    memset(&ln, 0, sizeof ln);
    ln.has[EV_RANGE_MID][3] = 1; ln.w[EV_RANGE_MID][3] = 90000;
    ev_curve_for_temp(1, 5, &ln, 150000, w);    CHECK(w[3] == 90000);
    ev_curve_for_temp(1, 15, &ln, 150000, w);   CHECK(w[3] == 90000);
    ev_curve_for_temp(1, 2.5, &ln, 150000, w);  CHECK(w[3] == 75000);
    ev_curve_for_temp(1, 17.5, &ln, 150000, w); CHECK(w[3] == 120000);
    /* measured in both: a straight line between the anchors */
    ln.has[EV_RANGE_COLD][3] = 1; ln.w[EV_RANGE_COLD][3] = 50000;
    ev_curve_for_temp(1, 5, &ln, 150000, w);    CHECK(w[3] == 70000);
    /* no jump anywhere, whatever is known */
    for (int m = 0; m < 8; m++) {
        uint32_t before = 0;
        for (int r = 0; r < 3; r++) { ln.has[r][3] = m >> r & 1; ln.w[r][3] = 40000u + 45000u * (uint32_t)r; }
        for (int t = -20; t <= 250; t++) {
            ev_curve_for_temp(1, t / 10.0, &ln, 150000, w);
            CHECK(t == -20 || (w[3] > before ? w[3] - before : before - w[3]) <= 2500);
            before = w[3];
        }
    }
}

static void test_learn_range(void) {
    static const struct { const char *t; int range; } R[] = {
        { "-20.0", 0 }, { "4.9", 0 }, { "5.0", 1 }, { "15.0", 1 }, { "15.1", 2 }, { "35", 2 }, { "NA", EV_RANGE_NONE }, { "99.0", EV_RANGE_NONE } };
    ev_learned_t ln;
    for (size_t i = 0; i < sizeof R / sizeof *R; i++) {
        reset(); pair(1, 70000, R[i].t); pair(2, 70000, R[i].t);
        CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.sessions[R[i].range] == 2 && ln.has[R[i].range][3]);
    }
    /* the mean of the lines that have one */
    reset(); c1(1, 5, 70000, "4.0", "NA"); c1(1, 6, 60000, "6.0", "NA"); c1(1, 7, 70000, "NA", "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.sessions[1] == 1);
    reset(); c1(1, 5, 70000, "4.0", "NA"); c1(1, 6, 60000, "NA", "NA"); c1(1, 7, 70000, "5.8", "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.sessions[0] == 1);
}

/* n bands from first on, powers and currents taking turns */
static int limited(int first, int n, int w0, int w1, const char *a0, const char *a1) {
    ev_learned_t ln;
    reset();
    for (int i = 0; i < n; i++) c1(1, first + i, i & 1 ? w1 : w0, "20", i & 1 ? a1 : a0);
    ev_learn_parse(L.t, &ln);
    CHECK(ln.limited + ln.sessions[2] >= 1);   /* what is left counts, if anything is */
    return ln.limited;
}

static void test_learn_limited(void) {
    CHECK(limited(4, 8, 48000, 50000, "124.0", "126.0") == 1);    /* 50 kW charger */
    CHECK(limited(4, 8, 50000, 50500, "NA", "NA") == 1);
    CHECK(limited(4, 4, 48000, 50000, "125", "125") == 1);
    CHECK(limited(4, 3, 50000, 50000, "125", "125") == 1);
    CHECK(limited(4, 2, 50000, 50000, "125", "125") == 0);        /* too few bands */
    CHECK(limited(12, 4, 50000, 50000, "125", "125") == 1);       /* 60 to 80 % */
    CHECK(limited(13, 7, 50000, 50000, "125", "125") == 1);       /* a short stop, from 65 % */
    CHECK(limited(16, 4, 50000, 50000, "125", "125") == 1);
    CHECK(limited(5, 3, 24000, 24000, "62", "62") == 1);
    CHECK(limited(4, 8, 99999, 99999, "250", "250") == 1);
    CHECK(limited(4, 8, 100000, 100000, "250", "250") == 0);      /* a fast one */
    CHECK(limited(4, 4, 50000, 50000, "98", "102") == 1);         /* 2 % is the limit */
    CHECK(limited(4, 4, 50000, 50000, "97.9", "102.1") == 0);
    CHECK(limited(4, 4, 48500, 51500, "NA", "NA") == 1);          /* 3 % */
    CHECK(limited(4, 4, 48499, 51501, "NA", "NA") == 0);
    CHECK(limited(4, 4, 40000, 50000, "125", "NA") == 0);         /* a current is missing: power */
    CHECK(limited(4, 4, 50000, 50000, "100", "NA") == 1);

    ev_learned_t ln;
    /* bands missing in between (MMI off) do not end the row */
    reset();
    for (int b = 5; b < 13; b++) if (b != 7 && b != 10) c1(1, b, 49000, "25", "125");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.limited == 1 && ln.sessions[2] == 0);
    /* only the steady bands go: a cold battery at a steady current, then its own peak and taper */
    reset();
    for (int s = 1; s <= 2; s++) { for (int b = 4; b < 8; b++) c1(s, b, 60000, "0", "128"); real_cold(s, 1); }
    CHECK(ev_learn_parse(L.t, &ln) == 3 && ln.limited == 2 && ln.sessions[0] == 2);
    CHECK(!ln.has[0][3] && ln.w[0][6] == 67565 && ln.w[0][8] == 43090);
    /* steady in the middle: the bands on both sides stay */
    reset();
    for (int s = 1; s <= 2; s++) {
        c1(s, 1, 90000, "20", "230"); c1(s, 2, 95000, "20", "240");
        for (int b = 4; b < 9; b++) c1(s, b, 50000, "20", "125");
        c1(s, 9, 40000, "20", "100"); c1(s, 10, 36000, "20", "90");
    }
    CHECK(ev_learn_parse(L.t, &ln) == 2 && ln.limited == 2 && ln.w[2][1] == 92500 && ln.w[2][5] == 38000);
    /* two in a row say nothing */
    reset(); c1(1, 12, 50000, "20", "125"); c1(1, 13, 50000, "20", "125"); c1(1, 14, 40000, "20", "100");
    CHECK(ev_learn_parse(L.t, &ln) == 0 && ln.limited == 0 && ln.sessions[2] == 1);
    /* 50 kW sessions do not count, with or without current; the car's own cold curve does */
    reset();
    real_cold(1, 1);
    for (int b = 11; b < 17; b++) c1(2, b, 49000 + 100 * b, "0.5", "125.0");
    real_cold(3, 0);
    for (int b = 11; b < 17; b++) c1(4, b, 49000 + 100 * b, "0.5", "NA");
    CHECK(ev_learn_parse(L.t, &ln) == 3 && ln.limited == 2 && ln.sessions[0] == 2 && ln.w[0][6] == 67565);
}

static void test_learn_damaged(void) {
    /* %d: session number. None of these may count. */
    static const char *const BAD[] = {
        "C1,%d,20,70000,220,0.5,75000,NA,1766700000", "C1,%d,-1,70000,220,0.5,75000,NA,1766700000",
        "C1,%d,5.5,70000,220,0.5,75000,NA,1766700000", "C1,%d,5,2999,220,0.5,75000,NA,1766700000",
        "C1,%d,5,270001,220,0.5,75000,NA,1766700000", "C1,%d,5,70000,9,0.5,75000,NA,1766700000",
        "C1,%d,5,70000,7201,0.5,75000,NA,1766700000", "C1,%d,5,70000,220,0.5,9999,NA,1766700000",
        "C1,%d,5,70000,220,0.5,200001,NA,1766700000", "C1,%d,5,nan,220,0.5,75000,NA,1766700000",
        "C1,%d,5,inf,220,0.5,75000,NA,1766700000", "C1,%d,5,0x11170,220,0.5,75000,NA,1766700000",
        "C1,%d,5,7e4,220,0.5,75000,NA,1766700000", "C1,%d,NA,70000,220,0.5,75000,NA,1766700000",
        "C1,%d,5,99999999999999999999999999999,220,0.5,75000,NA,1766700000", "C1,%d,5,70000,220,0.5,75000,NA,",
        "C1,%d,5,70000,220,0.5,75000,NA", "C1,%d,5,70000,220,0.5,75000,", "C1,%d,5,70000,220", "C1,%d,", "C1,%d",
        "C1,%d,5,70000,220,,75000,NA,1766700000", "C1,%d,5,70000,220,0.,75000,NA,1766700000",
        "C1,%d,5,70000,220,NAN,75000,NA,1766700000", "C1,%d,5,70000,220,0.5,75000,NA,1766700000,1",
        "C1,%d,5,70000,220,0.5,75000,NA,1766700000C1,7,5,70000,220,0.5,75000,NA,1766700000",
        "C1, %d,5,70000,220,0.5,75000,NA,1766700000", " C1,%d,5,70000,220,0.5,75000,NA,1766700000",
        "C1,-%d,5,70000,220,0.5,75000,NA,1766700000", "C1,99999999999%d,5,70000,220,0.5,75000,NA,1766700000",
        "C2,%d,5,70000,220,0.5,75000,NA,1766700000", "E1,%d,1766700000", "1,%d,5,70000,220,0.5,75000,NA,1766700000",
        "\xff\xfe\x01%d,,,,,,,,", "%d" };
    static const char *const EOLS[] = { "\n", "\r\n" };
    ev_learned_t ln;
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        reset();
        for (int s = 1; s <= 3; s++) {
            L.n += (size_t)snprintf(L.t + L.n, sizeof L.t - L.n, BAD[i], s);
            L.n += (size_t)snprintf(L.t + L.n, sizeof L.t - L.n, "\n");
        }
        int n = ev_learn_parse(L.t, &ln);
        if (n || ln.sessions[0] || ln.sessions[1] || ln.sessions[2] || ln.sessions[3]) fprintf(stderr, "line: %s\n", BAD[i]);
        CHECK(n == 0 && ln.sessions[0] == 0 && ln.sessions[1] == 0 && ln.sessions[2] == 0 && ln.sessions[3] == 0 && ln.limited == 0);
        /* and it does not disturb the good lines around it */
        pair(11, 70000, "0"); pair(12, 70000, "0");
        CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[0][3] == 70000 && ln.sessions[0] == 2);
    }
    /* the limits themselves are fine; a cut-off first line; no line end after a complete last one */
    for (int k = 0; k < 2; k++) {
        const char *e = EOLS[k];
        reset();
        L.n = (size_t)snprintf(L.t, sizeof L.t, "0,220,0.5,75000,NA,1%sC1,1,0,3000,10,0.5,10000,NA,0%s%sC1,1,19,270000,7200,0.5,200000,1.5,1%s"
                               "C1,4294967295,0,3000,10,-0.5,10000,NA,1766700000000%sC1,4294967295,19,270000,7200,-0.5,200000,NA,1", e, e, e, e, e);
        CHECK(ev_learn_parse(L.t, &ln) == 2 && ln.sessions[0] == 2 && ln.w[0][0] == 3000 && ln.w[0][10] == 270000);
    }
    /* a last line cut off anywhere inside: the session still has its other band only */
    reset(); pair(1, 70000, "0"); c1(2, 5, 70000, "0", "NA");
    size_t at = L.n; c1(2, 6, 70000, "0", "125.0");
    size_t full = L.n;
    for (size_t k = at; k <= full; k++) {
        char keep = L.t[k]; L.t[k] = 0;
        int n = ev_learn_parse(L.t, &ln);
        CHECK(ln.sessions[0] == 2 && (n == 0 || (n == 1 && ln.w[0][3] == 70000 && k > full - 11)));
        L.t[k] = keep;
    }
}

/* 64 KB of the shortest lines, each a session of its own: more than the parser keeps */
static void test_learn_many(void) {
    ev_learned_t ln;
    reset();
    int s = 0;
    while (L.n < 65000) { s++; L.n += (size_t)snprintf(L.t + L.n, sizeof L.t - L.n, "C1,%d,0,%d,10,1,10000,NA,1\n", s, 3000 + s); }
    CHECK(s > 1900);
    CHECK(ev_learn_parse(L.t, &ln) == 1 && ln.w[0][0] == 3000u + (uint32_t)s - 4);   /* 5th highest of the last 8 */
    CHECK(ln.sessions[0] > 100 && ln.sessions[0] <= s);
    /* one endless line */
    memset(L.t, '1', 65000); memcpy(L.t, "C1,1,5,70000.", 13); L.t[65000] = 0;
    CHECK(ev_learn_parse(L.t, &ln) == 0);
}

static uint32_t rnd_state = 1;
static uint32_t rnd(uint32_t n) { rnd_state = rnd_state * 1664525u + 1013904223u; return (rnd_state >> 8) % n; }

/* Fixed seed. Random valid lines, then random damage; the copy is exactly as long as the text, so
 * the sanitizers see any read past it. */
static void test_learn_fuzz(void) {
    static const char SOUP[] = "0123456789,,,,..--\n\n\rCE1NAnaifxX +e\xff";
    for (int round = 0; round < 3000; round++) {
        reset();
        int lines = (int)rnd(120);
        for (int i = 0; i < lines; i++) {
            char t[16] = "NA", a[16] = "NA";
            if (rnd(4)) snprintf(t, sizeof t, "%d.%d", (int)rnd(60) - 20, (int)rnd(10));
            if (rnd(4)) snprintf(a, sizeof a, "%d.%d", (int)rnd(400), (int)rnd(10));
            c1((int)rnd(40), (int)rnd(21), (int)rnd(280000), t, a);
        }
        if (round % 10 == 9) while (L.n < 3000) L.t[L.n++] = SOUP[rnd(sizeof SOUP - 1)];
        for (uint32_t k = L.n ? rnd(30) : 0; k > 0; k--) L.t[rnd((uint32_t)L.n)] = SOUP[rnd(sizeof SOUP - 1)];
        size_t from = rnd((uint32_t)L.n + 1), n = rnd(2) ? L.n - from : from;   /* cut at the start or the end */
        char *copy = malloc(n + 1);
        if (!copy) return;
        memcpy(copy, L.n - from == n ? L.t + from : L.t, n); copy[n] = 0;
        ev_learned_t ln, again;
        int points = ev_learn_parse(copy, &ln), seen = 0;
        CHECK(points >= 0 && points <= 44 && ln.limited >= 0);
        for (int r = 0; r < EV_RANGES; r++) {
            CHECK(ln.sessions[r] >= 0);
            for (int i = 0; i < 11; i++) {
                seen += ln.has[r][i];
                CHECK(ln.has[r][i] ? ln.w[r][i] >= 3000 && ln.w[r][i] <= 270000 && ln.sessions[r] >= 2 : ln.w[r][i] == 0);
            }
        }
        CHECK(seen == points);
        CHECK(ev_learn_parse(copy, &again) == points && memcmp(&ln, &again, sizeof ln) == 0);   /* nothing left over */
        uint32_t w[11];
        ev_curve_for_temp(rnd(4) != 0, (double)rnd(40) - 10, &ln, 150000, w);
        for (int i = 0; i < 11; i++) CHECK(w[i] >= 3000 && w[i] <= 150000);
        free(copy);
    }
}

/* two fast charges in summer, no temperature ever: the curve must not be a summer one in winter */
static void test_no_temp_never_faster(void) {
    ev_learned_t ln;
    uint32_t w[11];
    reset();
    for (int s = 1; s <= 2; s++) for (int b = 3; b < 16; b++) c1(s, b, 140000 - 1000 * b, "NA", "NA");
    CHECK(ev_learn_parse(L.t, &ln) >= 5 && ln.has[EV_RANGE_NONE][5] && ln.w[EV_RANGE_NONE][5] > 100000);
    ev_curve_for_temp(0, 0, &ln, 150000, w); CHECK(same(w, COLD));
    /* slower ones do count */
    reset();
    for (int s = 1; s <= 2; s++) for (int b = 3; b < 16; b++) c1(s, b, 50000 - 1500 * b, "NA", "NA");
    CHECK(ev_learn_parse(L.t, &ln) >= 5);
    ev_curve_for_temp(0, 0, &ln, 150000, w); CHECK(w[5] == ln.w[EV_RANGE_NONE][5] && w[5] < 40000 && w[9] == 29000);
}

int main(void) {
    test_live_temp(); test_curve_temp(); test_curve_update(); test_curve_temp_lost(); test_no_temp_never_faster(); test_axis();
    test_learn(); test_learn_median(); test_learn_no_temp(); test_learn_borders(); test_learn_range(); test_learn_limited(); test_learn_damaged();
    test_learn_many(); test_learn_fuzz();
    test_live(); test_aux(); test_stale_charge_level(); test_range_unit(); test_energy_order(); test_unit_memory(); test_smooth_max(); test_status_ready();
    test_rewrite(); test_idempotent(); test_component_id_collision(); test_rejects(); test_status();
    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("evroute_core: all tests passed\n");
    return 0;
}
