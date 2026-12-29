/* evroute.so: Apple Maps EV routing over iAP2 for the Audi MH2p (dio_manager preload).
 * GPL-3.0-or-later. Design and evidence: docs/ev-routing/PLAN.md.
 *
 * Loaded by the dio_manager wrapper AFTER altscreen.so and dio_cluster.so in LD_PRELOAD, so
 * dio_cluster.so's hooks run first and pass on with dlsym(RTLD_NEXT) to ours; we see its
 * already-patched Identify (route guidance merged) and add the EV components to it.
 *
 * Off unless /mnt/app/eso/bin/apps/cluster/evroute.conf exists (the installer writes it when
 * settings.txt has ev_routing=1). Fail-open everywhere: anything unexpected passes the
 * original message on unchanged.
 *
 *   identify=1  phase 2a: advertise the e-tron as an EV in Identify (0x1D01)
 *   status=1    phase 2b: answer 0xA100 with 0xA101 VehicleStatusUpdate every interval_s, but only
 *               once live SOC and range have been read from /tmp/evdata, and not while that file is
 *               older than live_max_age_s (default 3 x interval_s; EvDataFeed rewrites it at least
 *               every interval_s, so an old file means it stopped or never started)
 *   test_values=1  debug only: send the static evroute.conf values when there is no live data
 *   charge_curve=auto|cold|warm  charging curve: by outside temperature (default), or forced
 *   charge_learn=1|0  replace parts of the curve with what the car's own DC charges measured (default 1)
 *
 * Reads /tmp/evdata (live values) and, with charge_learn=1, /tmp/evcharge (the HMI's copy of the DC
 * charge record evcharge.log; read after each 0xA100 until a complete one was there). Both are in
 * RAM: after the start nothing is read from the flash.
 *
 * Log: /mnt/ota/modkit/Logs/evroute-runtime.log (dio_manager runs as user carplay; that folder is
 * world-writable and the ModKit copies it to the card on the next insert, no SSH needed).
 */
#define _GNU_SOURCE
#include "evroute_core.h"
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/stat.h>

#ifndef CONF_PATH              /* test_evroute_hook.c has its own paths */
#define CONF_PATH   "/mnt/app/eso/bin/apps/cluster/evroute.conf"
#define EVDATA_PATH "/tmp/evdata"
#define CHARGE_LOG_PATH "/tmp/evcharge"
#define LOG_PATH    "/mnt/ota/modkit/Logs/evroute-runtime.log"  /* not evroute.log: the card is FAT (case-insensitive) and the ModKit writes Logs/EvRoute.log for the mod install */
#endif
#define LOG_LIMIT   600        /* lines per dio_manager start */
#define LOG_MAX_BYTES 300000L  /* then rotate to .1: the ModKit never clears its Logs folder (#19) */
#define JSON_MAX    4096
#define CHARGE_LOG_MAX  65536      /* of a larger file only the end is read */

#define SYM_DEPLOY   "_ZN4iap219CIAP2ControlSession13deployMessageERKNS_30CIAP2ControlSessionMessageViewE"
#define SYM_SEND2SES "_ZN4iap29CIAP2Link13sendToSessionERKNS_15CIAP2PacketViewE"
#define SYM_VIEWCTOR "_ZN4iap230CIAP2ControlSessionMessageViewC1ESt22_Vector_const_iteratorISt11_Vector_valISt13_Simple_typesIhEEES6_"

typedef int  (*fn_deploy_t)(void *session, const void *view);
typedef int  (*fn_send2ses_t)(void *link, const void *packet_view);
typedef void (*fn_viewctor_t)(void *self, const uint8_t *begin, const uint8_t *end);

static fn_deploy_t   real_deploy;
static fn_send2ses_t real_send2ses;
static fn_viewctor_t view_ctor;

static int g_enabled, g_identify, g_status;
static int g_interval_s = 10;
static int g_test_values;              /* debug: static conf values allowed without live data */
static long g_live_max_age_s;          /* 0: EV_LIVE_AGE_INTERVALS x interval_s */
static int g_charge_mode = EV_CURVE_AUTO;
static int g_charge_learn = 1;
static char g_name[64] = "Audi e-tron";
static ev_vehicle_t g_veh;
static ev_status_t  g_st;
static char g_charging[JSON_MAX], g_consumption[JSON_MAX];

static volatile int g_subscribed;      /* iPhone sent 0xA100 and no 0xA102 since */
static volatile time_t g_last_sent;
static volatile int g_repick;          /* new 0xA100: pick the charging curve again */
static uint8_t g_ident_buf[8192];     /* lives for the session, like dio_cluster's buffer */
static int g_in_inject;               /* no re-entry from our own deploy */
static long g_logged;

static void elog(const char *fmt, ...) {
    if (g_logged >= LOG_LIMIT) return;
    FILE *f = fopen(LOG_PATH, "a");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) == 0 && ftell(f) >= LOG_MAX_BYTES) {
        /* rotate: keep the newest data, at most 2 x LOG_MAX_BYTES on disk */
        fclose(f);
        rename(LOG_PATH, LOG_PATH ".1");
        f = fopen(LOG_PATH, "a");
        if (!f) return;
    }
    g_logged++;
    fprintf(f, "%ld ", (long)time(NULL));
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void elog_hex(const char *label, const uint8_t *p, size_t n) {
    char line[3 * 32 + 1];
    elog("%s (%u bytes):", label, (unsigned)n);
    for (size_t i = 0; i < n; i += 32) {
        size_t k = n - i < 32 ? n - i : 32, o = 0;
        for (size_t j = 0; j < k; j++) o += (size_t)snprintf(line + o, sizeof line - o, "%02x ", p[i + j]);
        elog("  %04x: %s", (unsigned)i, line);
    }
}

static int read_file(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, cap - 1, f);
    int too_big = !feof(f);
    fclose(f);
    if (too_big) return 0;
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) n--;
    buf[n] = 0;
    return n > 0;
}

/* without blanks and line end around it */
static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && strchr(" \t\r\n", s[n - 1])) n--;
    s[n] = 0;
    return s;
}

static void load_conf(void) {
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[512], charging_path[256] = "", consumption_path[256] = "";
    g_veh.dc_connector = EV_CONNECTOR_CCS; g_veh.dc_max_w = 150000; g_veh.ac_max_w = 11000;
    g_st.max_wh = 86500; g_st.soc_e3 = 80000; g_st.range_km = 300; g_st.full_range_km = 380;
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '='), *k, *v;
        if (line[0] == '#' || !eq) continue;
        *eq = 0; k = trim(line); v = trim(eq + 1);
        if (!strcmp(k, "identify")) g_identify = atoi(v);
        else if (!strcmp(k, "status")) g_status = atoi(v);
        else if (!strcmp(k, "interval_s")) g_interval_s = atoi(v);
        else if (!strcmp(k, "test_values")) g_test_values = atoi(v);
        else if (!strcmp(k, "live_max_age_s")) g_live_max_age_s = atol(v);
        else if (!strcmp(k, "charge_learn")) g_charge_learn = atoi(v) != 0;
        else if (!strcmp(k, "charge_curve")) {
            if (!strcmp(v, "cold")) g_charge_mode = EV_CURVE_COLD;
            else if (!strcmp(v, "warm")) g_charge_mode = EV_CURVE_WARM;
            else {
                g_charge_mode = EV_CURVE_AUTO;
                if (strcmp(v, "auto")) elog("charge_curve=%s unknown, using auto", v);
            }
        }
        else if (!strcmp(k, "name")) snprintf(g_name, sizeof g_name, "%s", v);
        else if (!strcmp(k, "dc_max_w")) g_veh.dc_max_w = (uint32_t)strtoul(v, 0, 10);
        else if (!strcmp(k, "ac_max_w")) g_veh.ac_max_w = (uint32_t)strtoul(v, 0, 10);
        else if (!strcmp(k, "max_wh")) g_st.max_wh = (uint32_t)strtoul(v, 0, 10);
        else if (!strcmp(k, "soc_e3")) g_st.soc_e3 = (uint32_t)strtoul(v, 0, 10);
        else if (!strcmp(k, "range_km")) g_st.range_km = (uint16_t)atoi(v);
        else if (!strcmp(k, "full_range_km")) g_st.full_range_km = (uint16_t)atoi(v);
        else if (!strcmp(k, "charging_json")) snprintf(charging_path, sizeof charging_path, "%s", v);
        else if (!strcmp(k, "consumption_json")) snprintf(consumption_path, sizeof consumption_path, "%s", v);
    }
    fclose(f);
    if (g_interval_s < 5) g_interval_s = 5;
    if (g_veh.dc_max_w < 10000u || g_veh.dc_max_w > 1000000u) {   /* caps the charging curve */
        elog("dc_max_w=%u is not usable, using 150000", (unsigned)g_veh.dc_max_w);
        g_veh.dc_max_w = 150000;
    }
    /* EvDataFeed's heartbeat rewrites /tmp/evdata every interval_s; never below that limit */
    if (g_live_max_age_s < (long)EV_LIVE_AGE_INTERVALS * g_interval_s)
        g_live_max_age_s = (long)EV_LIVE_AGE_INTERVALS * g_interval_s;
    g_veh.name = g_name;
    g_st.min_wh = 0;
    /* 32-bit only: no 64-bit division helper (__aeabi_uldivmod) needed at runtime */
    if (g_st.max_wh > 400000u) g_st.max_wh = 400000u;
    if (g_st.soc_e3 > 100000u) g_st.soc_e3 = 100000u;
    g_st.current_wh = (g_st.max_wh / 100u) * g_st.soc_e3 / 1000u;
    if (g_status && (!read_file(charging_path, g_charging, sizeof g_charging) ||
                     !read_file(consumption_path, g_consumption, sizeof g_consumption))) {
        elog("status: contract files missing or too big (%s, %s), status OFF", charging_path, consumption_path);
        g_status = 0;
    }
    g_st.charging_json = g_charging; g_st.consumption_json = g_consumption;
    g_enabled = g_identify || g_status;
}

/* Live values from the HMI's EvDataFeed (/tmp/evdata). Anything missing or in an unexpected unit
 * keeps the previous value; send_status() only sends when SOC and range came from this read (or
 * test_values=1). Charging curve: by outside temperature, and learned from earlier DC charges. */
static char g_live_charging[JSON_MAX], g_live_consumption[JSON_MAX];
static ev_smooth_t g_smooth;
static double g_aux_w = EV_AUX_DEFAULT_W;
static time_t g_last_live;
static ev_curve_state_t g_curve;
static ev_learned_t g_learned;
static ev_unit_t g_unit;               /* miles or km: kept for the life of the process */
static int g_learn_due;                /* no complete charge record read since the last 0xA100 */
static char g_temp[16] = "none";       /* outside temperature of the last read, for the log */

/* seconds since /tmp/evdata was last written, -1 if it is not there */
static long live_age_s(void) {
    struct stat sb;
    if (stat(EVDATA_PATH, &sb) != 0) return -1;
    long age = (long)(time(NULL) - sb.st_mtime);
    return age < 0 ? 0 : age;   /* clock set back: treat as just written */
}

/* Reads the copy of the DC charge record. Returns 1 when it was complete (last line Z1). If not (not
 * there yet, or being written), what was learned before stays. */
static int load_learned(void) {
    static char text[CHARGE_LOG_MAX + 1];
    FILE *f = fopen(CHARGE_LOG_PATH, "r");
    if (!f) return 0;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    int cut = size > CHARGE_LOG_MAX;
    if (size < 0 || fseek(f, cut ? size - CHARGE_LOG_MAX : 0L, SEEK_SET) != 0) { fclose(f); return 0; }
    size_t n = fread(text, 1, CHARGE_LOG_MAX, f);
    fclose(f);
    size_t z = n;
    if (z && text[z - 1] == '\n') z--;
    if (z && text[z - 1] == '\r') z--;
    if (z < 2 || text[z - 2] != 'Z' || text[z - 1] != '1' || (z > 2 && text[z - 3] != '\n')) return 0;
    text[n] = 0;
    for (size_t i = 0; i < n; i++) if (!text[i]) text[i] = '\n';   /* left by a power cut */
    const char *start = text;
    if (cut) { start = strchr(text, '\n'); start = start ? start + 1 : text + n; }
    ev_learn_parse(start, &g_learned);
    return 1;
}

/* Holds the charging curve, picking it again after a new 0xA100, a large temperature change or a
 * charge record that came late. dt_s = seconds since the last call. */
static void update_curve(const ev_live_t *lv, double dt_s) {
    int picked = 0;
    if (g_repick) { g_repick = 0; g_curve.valid = 0; g_learn_due = 1; }
    const ev_learned_t *ln = g_charge_learn ? &g_learned : NULL;
    if (ln && g_learn_due && load_learned()) {
        g_learn_due = 0;
        if (g_curve.valid) {   /* late: for the held temperature, which may be missing just now */
            ev_curve_for_temp(g_curve.has_temp, g_curve.temp_c, ln, g_veh.dc_max_w, g_curve.w);
            picked = 1;
        }
    }
    if (ev_curve_update(&g_curve, g_charge_mode, lv->has_temp, lv->temp_c, ln, g_veh.dc_max_w, dt_s)) picked = 1;
    if (!picked) return;
    char kw[11 * 5 + 1];
    size_t o = 0;
    for (int i = 0; i < 11 && o < sizeof kw; i++)
        o += (size_t)snprintf(kw + o, sizeof kw - o, " %u", (unsigned)((g_curve.w[i] + 500u) / 1000u));
    char temp[16] = "none";    /* the one the curve is for */
    if (g_curve.has_temp) snprintf(temp, sizeof temp, "%.1f", g_curve.temp_c);
    elog("charging curve: mode=%s temp_c=%s record=%s sessions cold=%d mid=%d warm=%d no_temp=%d limited=%d kW:%s",
         g_charge_mode == EV_CURVE_COLD ? "cold" : g_charge_mode == EV_CURVE_WARM ? "warm" : "auto",
         temp, !ln ? "off" : g_learn_due ? "incomplete" : "ok", ln ? ln->sessions[EV_RANGE_COLD] : 0, ln ? ln->sessions[EV_RANGE_MID] : 0,
         ln ? ln->sessions[EV_RANGE_WARM] : 0, ln ? ln->sessions[EV_RANGE_NONE] : 0, ln ? ln->limited : 0, kw);
}

static int load_live(void) {
    char text[4096];
    ev_live_t lv;
    /* Time for the curve: also counts reads without usable values. The unit's clock jumps: a step
     * back counts as 0, one forward as at most a few intervals. */
    static time_t last_look;
    static double curve_s;
    time_t now = time(NULL);
    double step = last_look ? (double)(now - last_look) : 0, most = (double)EV_LIVE_AGE_INTERVALS * g_interval_s;
    last_look = now;
    curve_s += step < 0 ? 0 : step > most ? most : step;
    if (!read_file(EVDATA_PATH, text, sizeof text) || !ev_live_parse(text, &lv)) return -1;
    ev_live_unit(&g_unit, &lv);
    int applied = ev_live_apply(&lv, &g_st);
    /* (applied & 1): max_wh is this update's energy / SOC; average it (#8). The car's own full
     * energy needs no averaging: start the average over from it, so it goes out at once. */
    if (applied & EV_APPLIED_PACK) g_smooth.max_valid = 0;
    if (applied & 1) g_st.max_wh = ev_smooth_max(&g_smooth, g_st.max_wh, g_st.current_wh);
    g_aux_w = ev_smooth_aux(&g_smooth, &lv, g_last_live ? (double)(now - g_last_live) : 0.0);
    g_last_live = now;
    if (ev_consumption_json(g_live_consumption, sizeof g_live_consumption, &lv, g_aux_w))
        { g_st.consumption_json = g_live_consumption; applied |= 4; }
    if (lv.has_temp) snprintf(g_temp, sizeof g_temp, "%.1f", lv.temp_c);
    else snprintf(g_temp, sizeof g_temp, "none");
    if (applied & 1) {
        update_curve(&lv, curve_s);
        curve_s = 0;
        uint32_t axis = ev_axis_update(&g_curve, g_st.max_wh);
        if (ev_charging_json(g_live_charging, sizeof g_live_charging, axis, g_curve.w))
            { g_st.charging_json = g_live_charging; applied |= 8; }
    }
    return applied;
}

/* view layout (libesoiap2 MessageView, see dio_manager_preload.c): [0] vtable, [1] begin, [2] end */
static void send_status(void *session) {
    long age = live_age_s();
    int live = load_live();
    static int was_ready = -1;
    int ready = ev_status_ready(live, age, g_live_max_age_s, g_test_values);
    if (ready != was_ready) {
        elog(ready ? "0xA101 on: live=%d age_s=%ld test_values=%ld"
                   : "0xA101 held: no fresh live SOC+range (live=%d age_s=%ld max=%ld), nothing sent",
             live, age, ready ? (long)g_test_values : g_live_max_age_s);
        was_ready = ready;
    }
    if (!ready) { g_last_sent = time(NULL); return; }   /* look again next interval */
    uint8_t frame[2 * JSON_MAX + 256], view[16];
    size_t n = ev_build_status(frame, sizeof frame, &g_st);
    if (!n || !view_ctor || !real_deploy) { elog("status: build/symbols failed (n=%u)", (unsigned)n); return; }
    memset(view, 0, sizeof view);
    view_ctor(view, frame, frame + n);
    g_in_inject = 1;
    int rc = real_deploy(session, view);
    g_in_inject = 0;
    g_last_sent = time(NULL);
    static int first = 1;
    if (first) { elog_hex("0xA101 first", frame, n); first = 0; }
    /* one line a minute, not every send (#19) */
    static unsigned long sends;
    static time_t last_logged;
    sends++;
    if (g_last_sent - last_logged >= 60) {
        elog("0xA101 sent x%lu: soc_e3=%u current_wh=%u max_wh=%u range_km=%u full_km=%u aux_w=%d temp_c=%s live=%d rc=%d",
             sends, g_st.soc_e3, g_st.current_wh, g_st.max_wh, g_st.range_km, g_st.full_range_km,
             (int)g_aux_w, g_temp, live, rc);
        if (live & 4) elog("consumption: %s", g_st.consumption_json);
        last_logged = g_last_sent;
    }
}

int _ZN4iap219CIAP2ControlSession13deployMessageERKNS_30CIAP2ControlSessionMessageViewE(
    void *self, const void *msgView) {
    if (!real_deploy) real_deploy = (fn_deploy_t)dlsym(RTLD_NEXT, SYM_DEPLOY);
    if (!real_deploy) return -1;
    if (!g_enabled || g_in_inject || !msgView) return real_deploy(self, msgView);

    uintptr_t *view = (uintptr_t *)msgView;  /* 32-bit on the unit */
    const uint8_t *b = (const uint8_t *)view[1], *e = (const uint8_t *)view[2];
    size_t len = (b && e > b) ? (size_t)(e - b) : 0;
    uint16_t msgid = ev_msgid(b, len);

    if (g_identify && msgid == EV_MSG_IDENTIFY_INFO) {
        size_t n = ev_rewrite_identify(b, len, g_ident_buf, sizeof g_ident_buf, &g_veh);
        if (n) {
            elog("IDENTIFY: %u -> %u bytes (EV components 0x14/0x15, 0xA100-0xA102)", (unsigned)len, (unsigned)n);
            elog_hex("IDENTIFY in", b, len);
            elog_hex("IDENTIFY out", g_ident_buf, n);
            view[1] = (uintptr_t)g_ident_buf;
            view[2] = (uintptr_t)(g_ident_buf + n);
        } else {
            elog("IDENTIFY: not rewritten (unexpected layout), passed on unchanged");
            elog_hex("IDENTIFY in", b, len);
        }
    }

    if (g_status && g_subscribed && (long)(time(NULL) - g_last_sent) >= (long)g_interval_s) send_status(self);
    return real_deploy(self, msgView);
}

/* incoming packets; layout per dio_manager_preload.c: view[1] = link packet, payload at +9 */
int _ZN4iap29CIAP2Link13sendToSessionERKNS_15CIAP2PacketViewE(void *self, const void *packetView) {
    if (!real_send2ses) real_send2ses = (fn_send2ses_t)dlsym(RTLD_NEXT, SYM_SEND2SES);
    if (!real_send2ses) return -1;
    if (g_enabled && packetView) {
        const uint8_t *d = (const uint8_t *)((const uintptr_t *)packetView)[1];
        if (d && d[9] == 0x40 && d[10] == 0x40) {
            uint16_t id = (uint16_t)((d[13] << 8) | d[14]);
            if (id == 0x1D02) elog("IdentificationAccepted");
            else if (id == 0x1D03) {
                uint16_t plen = (uint16_t)((d[11] << 8) | d[12]);
                elog("IdentificationRejected");
                if (plen >= 6 && plen <= 512) elog_hex("rejected params", d + 9, plen);
            } else if (id == EV_MSG_STATUS_START) {
                g_subscribed = 1; g_last_sent = 0;
                g_repick = 1;          /* only a flag here: this may be another thread */
                elog("0xA100 StartVehicleStatusUpdates from iPhone: EV identity accepted by iOS");
            } else if (id == EV_MSG_STATUS_STOP) {
                g_subscribed = 0;
                elog("0xA102 StopVehicleStatusUpdates");
            }
        }
    }
    return real_send2ses(self, packetView);
}

__attribute__((constructor)) static void evroute_load(void) {
    load_conf();
    if (!g_enabled) return;
    view_ctor = (fn_viewctor_t)dlsym(RTLD_DEFAULT, SYM_VIEWCTOR);
    elog("=== evroute loaded pid=%d identify=%d status=%d test_values=%d live_max_age_s=%ld name=\"%s\" dc=%u ac=%u view_ctor=%p ===",
         (int)getpid(), g_identify, g_status, g_test_values, g_live_max_age_s, g_name, g_veh.dc_max_w,
         g_veh.ac_max_w, (void *)view_ctor);
}
