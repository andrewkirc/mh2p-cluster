/* Host test of evroute.c itself: config, reading the live data and the charge record, and when the
 * charging curve is picked. Includes the source to reach its statics; iAP2 is replaced by stubs. test.sh gives it
 * the folder for its files. GPL-3.0-or-later. */
static const char *conf_path(void), *evdata_path(void), *charge_path(void);
#define CONF_PATH       conf_path()
#define EVDATA_PATH     evdata_path()
#define CHARGE_LOG_PATH charge_path()
#define LOG_PATH        "evroute-runtime.log"
#define _GNU_SOURCE
#include <time.h>
#include <utime.h>
static time_t test_time(void);         /* evroute.c's clock */
#define time(p) test_time()
#include "evroute.c"
#undef time
static time_t now_s = 1766700000;
static time_t test_time(void) { return now_s; }

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char *conf_path(void) { return "evroute.conf"; }
static const char *evdata_path(void) { return "evdata"; }
static const char *charge_path(void) { return "evcharge"; }

static int sent;                       /* 0xA101 messages */
static char json[JSON_MAX];            /* charging contract of the last one */
static uint32_t soc_e3, current_wh, max_wh, range_km, low_range;   /* and its values */
static const uint8_t *frame_b, *frame_e;
/* the real view is 16 bytes on the 32-bit unit: keep the pointers here instead */
static void stub_ctor(void *self, const uint8_t *b, const uint8_t *e) { (void)self; frame_b = b; frame_e = e; }
static int stub_deploy(void *s, const void *v) {
    (void)s; (void)v;
    if (!g_in_inject) return 0;
    size_t off = 6, dl, len = (size_t)(frame_e - frame_b); uint16_t id; const uint8_t *d;
    CHECK(ev_msgid(frame_b, len) == EV_MSG_STATUS_UPDATE);
    sent++;
    while (ev_param_at(frame_b, len, &off, &id, &d, &dl)) {
        uint32_t v = 0;
        for (size_t i = 0; dl <= 4 && i < dl; i++) v = v << 8 | d[i];
        if (id == 0x001A) snprintf(json, sizeof json, "%s", (const char *)d);
        if (id == 0x0003) range_km = v;
        if (id == 0x0006) low_range = v;
        if (id == 0x0016) current_wh = v;
        if (id == 0x0017) max_wh = v;
        if (id == 0x0018) soc_e3 = v;
    }
    return 0;
}
static int stub_send2ses(void *l, const void *v) { (void)l; (void)v; return 0; }

static void put(const char *path, const char *text, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(text, 1, n, f) != n) { perror(path); exit(1); }
    fclose(f);
}
static void conf(const char *extra) {
    char t[1024];
    int n = snprintf(t, sizeof t, "# test\nstatus=1\ncharging_json=c.json\nconsumption_json=c.json\n%s", extra);
    put("c.json", "{}", 2);
    put("evroute.conf", t, (size_t)n);
    g_charge_mode = EV_CURVE_AUTO; g_charge_learn = 1; g_curve.valid = 0;
    load_conf();
}
static void put_evdata(const char *text, size_t n) {
    struct utimbuf u = { now_s, now_s };
    put("evdata", text, n);
    CHECK(utime("evdata", &u) == 0);
}
static void evdata(const char *temp) {
    char t[1024];
    int n = snprintf(t, sizeof t, "energy_range.state=1\nenergy_range.value=500.0\nenergy_range_max.state=1\n"
        "energy_range_max.value=762.0\nenergy_range_unit=0\n%s%s%srange_total.currentRangeUnit=1\n"
        "range_total.currentRangeValue=200\nrange_total.state=1\nend=1\n",
        temp ? "outside_temp.state=1\noutside_temp.value=" : "", temp ? temp : "", temp ? "\n" : "");
    put_evdata(t, (size_t)n);
}
/* the car's energy (0.1 kWh, 0 = not valid now), the last full energy (0 = key not there),
 * residual_energy (kWh, 0 = not valid), range and max_range as sent; charge level stuck at 80 */
static void energy(double e10, double last10, double kwh, int range, int max) {
    char t[1024], last[64] = "";
    if (last10 > 0) snprintf(last, sizeof last, "energy_range_max.last=%.1f\n", last10);
    int n = snprintf(t, sizeof t, "charge.currentChargeLevel=80\nenergy_range.state=%d\nenergy_range.value=%.1f\n"
        "energy_range_max.state=%d\nenergy_range_max.value=%.1f\n%senergy_range_unit=0\n"
        "residual_energy.state=%d\nresidual_energy.unit=1\nresidual_energy.value=%.2f\n"
        "outside_temp.state=1\noutside_temp.value=0.0\n"
        "max_range.currentRangeUnit=1\nmax_range.currentRangeValue=%d\nmax_range.state=1\n"
        "range_total.currentRangeUnit=1\nrange_total.currentRangeValue=%d\nrange_total.state=1\nend=1\n",
        e10 > 0, e10 > 0 ? e10 : 608.0, e10 > 0, last10, last, kwh > 0, kwh, max, range);
    put_evdata(t, (size_t)n);
}
static void connect(void) {            /* 0xA100 from the iPhone */
    uint8_t d[32] = { 0 };
    d[9] = d[10] = 0x40; d[12] = 6; d[13] = 0xA1;
    uintptr_t v[3] = { 0, (uintptr_t)d, 0 };
    _ZN4iap29CIAP2Link13sendToSessionERKNS_15CIAP2PacketViewE(0, v);
}
static int status(void) {              /* the next message goes by; 1 when a status went with it */
    static const uint8_t m[6] = { 0x40, 0x40, 0, 6, 0x12, 0x34 };
    uintptr_t v[3] = { 0, (uintptr_t)m, (uintptr_t)(m + 6) };
    int before = sent;
    g_last_sent = 0;
    _ZN4iap219CIAP2ControlSession13deployMessageERKNS_30CIAP2ControlSessionMessageViewE(0, v);
    return sent - before;
}
static int curve_is(const char *w) {
    char want[256];
    snprintf(want, sizeof want, "\"vehicle_charge_axis_w\":[%s]", w);
    int ok = strstr(json, want) != 0;
    if (!ok) fprintf(stderr, "sent %s\nwanted %s\n", json, want);
    return ok;
}
#define COLD "60000,60000,60000,60000,60000,60000,69000,63000,43000,29000,15000"
#define WARM "100000,150000,150000,150000,150000,150000,150000,150000,110000,75000,50000"
#define LEARNED "60000,60000,60000,60000,60000,60000,55000,63000,43000,29000,15000"   /* 60 % */
#define LEARNED_NONE "60000,60000,60000,60000,60000,60000,45000,63000,43000,29000,15000"

/* two charges at 0 degrees (60 %: 55 kW) and two without a temperature (45 kW) */
static size_t charges(char *t, size_t cap) {
    size_t n = 0;
    for (int s = 1; s <= 4; s++) {
        int w = s <= 2 ? 60000 : 50000;
        const char *temp = s <= 2 ? "0.0" : "NA";
        n += (size_t)snprintf(t + n, cap - n, "C1,%d,11,%d,220,%s,75000,140,17\r\nC1,%d,12,%d,220,%s,75000,120,17\r\nE1,%d,17\r\n",
                              s, w, temp, s, w - 10000, temp, s);
    }
    return n;
}
/* the copy as EvDataFeed writes it: the record and then tail ("Z1\n" = complete) */
static void copy(char *text, size_t n, const char *tail) {
    memcpy(text + n, tail, strlen(tail));
    put("evcharge", text, n + strlen(tail));
}
static int curve_lines(void) {         /* in the log */
    static char t[400000];
    FILE *f = fopen(LOG_PATH, "r");
    int k = 0;
    if (!f) return 0;
    t[fread(t, 1, sizeof t - 1, f)] = 0;
    fclose(f);
    for (char *p = t; (p = strstr(p, "charging curve:")) != 0; p++) k++;
    return k;
}
static int last_curve_has(const char *what) {
    static char t[400000];
    FILE *f = fopen(LOG_PATH, "r");
    char *last = 0;
    if (!f) return 0;
    t[fread(t, 1, sizeof t - 1, f)] = 0;
    fclose(f);
    for (char *p = t; (p = strstr(p, "charging curve:")) != 0; p++) last = p;
    if (last) last[strcspn(last, "\n")] = 0;
    if (last && strstr(last, what)) return 1;
    fprintf(stderr, "logged %s\n", last ? last : "nothing");
    return 0;
}

static void test_energy(void) {
    remove("evcharge");
    connect(); g_unit.unit = EV_UNIT_UNKNOWN;
    /* 80 %, then invalid energy callbacks while driving on: residual_energy, not the old 80 % */
    energy(608, 760, 60.8, 250, 200);  CHECK(status() == 1 && soc_e3 == 80000 && max_wh == 76000 && range_km == 250);
    energy(0, 760, 60.8, 250, 200);    CHECK(status() == 1 && soc_e3 == 80000 && max_wh == 76000);
    energy(0, 760, 15.2, 50, 200);     CHECK(status() == 1 && soc_e3 == 20000 && current_wh == 15200 && max_wh == 76000);
    energy(0, 760, 0, 50, 200);        CHECK(status() == 0);
    energy(608, 760, 15.2, 50, 200);   CHECK(status() == 1 && soc_e3 == 20000 && max_wh == 76000);
    energy(150, 760, 15.0, 50, 200);   CHECK(status() == 1 && soc_e3 == 19737 && max_wh == 76000);
    /* the last full energy is a little too low: 100 %, and back at once when the energy is */
    energy(0, 732.5, 76.0, 300, 200);  CHECK(status() == 1 && soc_e3 == 100000 && current_wh == 76000 && max_wh == 76000);
    energy(700, 760, 70.0, 280, 200);  CHECK(status() == 1 && soc_e3 == 92105 && max_wh == 76000);

    /* km car, known since the readings above: 25 km at 10 % stay 25, also after a new connection */
    CHECK(g_unit.unit == EV_UNIT_KM);
    energy(76, 760, 7.6, 25, 200);     CHECK(status() == 1 && range_km == 25 && low_range == 1);
    connect();                         CHECK(status() == 1 && range_km == 25 && g_unit.unit == EV_UNIT_KM);
    g_unit.unit = EV_UNIT_UNKNOWN;     CHECK(status() == 1 && range_km == 25 && low_range == 1);
    /* miles car: known at 60 %, so also where one reading says nothing */
    energy(456, 760, 45.6, 92, 155);   CHECK(status() == 1 && range_km == 148 && g_unit.unit == EV_UNIT_MILES);
    energy(76, 760, 7.6, 19, 155);     CHECK(status() == 1 && range_km == 31);
    connect();                         CHECK(status() == 1 && range_km == 31);
    /* no energy_range ever: charge level and residual_energy as before */
    memset(&g_smooth, 0, sizeof g_smooth);
    energy(0, 0, 60.0, 250, 200);      CHECK(status() == 1 && soc_e3 == 80000 && max_wh == 75000 && range_km == 402);
    g_unit.unit = EV_UNIT_UNKNOWN;     CHECK(status() == 1 && range_km == 250);
}

/* the temperature goes away; interval_s is 10 */
static void test_temp_lost(void) {
    remove("evcharge"); memset(&g_learned, 0, sizeof g_learned);
    evdata("20.0"); connect(); CHECK(status() == 1 && curve_is(WARM));
    for (int i = 0; i < 59; i++) { now_s += 10; evdata(0); CHECK(status() == 1 && curve_is(WARM)); }
    /* the clock jumps: back counts nothing, forward 3 intervals at most */
    now_s += 10; evdata("20.0"); CHECK(status() == 1);
    now_s -= 1000000; evdata(0); CHECK(status() == 1 && curve_is(WARM));
    now_s += 2000000; evdata(0); CHECK(status() == 1 && curve_is(WARM));
    for (int i = 0; i < 56; i++) { now_s += 10; evdata(0); CHECK(status() == 1 && curve_is(WARM)); }
    now_s += 10; evdata(0); CHECK(status() == 1 && curve_is(COLD) && last_curve_has("temp_c=none"));
    now_s += 10; evdata("20.0"); CHECK(status() == 1 && curve_is(WARM) && last_curve_has("temp_c=20.0"));
    /* time without any usable values counts too */
    for (int i = 0; i < 30; i++) { now_s += 10; remove("evdata"); CHECK(status() == 0); }
    for (int i = 0; i < 30; i++) { now_s += 10; put_evdata("end=1\n", 6); CHECK(status() == 0); }
    now_s += 10; evdata(0); CHECK(status() == 1 && curve_is(COLD));
}

/* a copy that is not there or not complete */
static void test_copy(char *big, size_t cap) {
    static const char *const CUT[] = { "", "Z", "Z1x\n", "Z1\nC1,9", "Z1\nE1,4,17\n", "xZ1\n", " Z1\n", "Z1\n\n", "z1\n", "Z2\n" };
    static const char *const WHOLE[] = { "Z1\n", "Z1\r\n", "Z1" };
    size_t n;
    memset(&g_learned, 0, sizeof g_learned);
    for (size_t i = 0; i < sizeof CUT / sizeof *CUT; i++) {
        n = charges(big, cap); copy(big, n, CUT[i]);
        evdata("0.0"); connect(); CHECK(status() == 1 && curve_is(COLD));
    }
    CHECK(last_curve_has("record=incomplete"));
    put("evcharge", "", 0); CHECK(status() == 1 && curve_is(COLD));
    put("evcharge", "1\n", 2); CHECK(status() == 1 && curve_is(COLD));
    /* long incomplete: nothing more in the log; then complete: once more, and then not read again */
    int lines = curve_lines();
    for (int i = 0; i < 500; i++) CHECK(status() == 1 && curve_is(COLD));
    CHECK(curve_lines() == lines);
    n = charges(big, cap); copy(big, n, "Z1\n");
    CHECK(status() == 1 && curve_is(LEARNED) && curve_lines() == lines + 1);
    CHECK(last_curve_has("temp_c=0.0 record=ok sessions cold=2 mid=0 warm=0 no_temp=2 limited=0 kW: 60 60 60 60 60 60 55 63 43 29 15"));
    put("evcharge", "Z1\n", 3);
    for (int i = 0; i < 5; i++) CHECK(status() == 1 && curve_is(LEARNED));
    CHECK(curve_lines() == lines + 1);
    /* new connection, incomplete or missing: what was learned before; an empty record: nothing */
    put("evcharge", "C1,1", 4); connect(); CHECK(status() == 1 && curve_is(LEARNED));
    remove("evcharge");         connect(); CHECK(status() == 1 && curve_is(LEARNED));
    put("evcharge", "Z1\n", 3); CHECK(status() == 1 && curve_is(COLD));
    for (size_t i = 0; i < sizeof WHOLE / sizeof *WHOLE; i++) {
        put("evcharge", "Z1\n", 3); connect(); CHECK(status() == 1 && curve_is(COLD));
        n = charges(big, cap); copy(big, n, WHOLE[i]); connect(); CHECK(status() == 1 && curve_is(LEARNED));
    }
    /* complete only after the temperature went: the held one still counts */
    remove("evcharge"); memset(&g_learned, 0, sizeof g_learned);
    connect(); CHECK(status() == 1 && curve_is(COLD));
    n = charges(big, cap); copy(big, n, "Z1\n");
    evdata(0); CHECK(status() == 1 && curve_is(LEARNED) && g_curve.has_temp && last_curve_has("temp_c=0.0"));
    connect(); CHECK(status() == 1 && curve_is(LEARNED_NONE));      /* none since the connection */
    /* a warm curve moves with the late record too, and only at its own temperature */
    remove("evcharge"); memset(&g_learned, 0, sizeof g_learned);
    evdata("20.0"); connect(); CHECK(status() == 1 && curve_is(WARM));
    evdata("15.0"); copy(big, n, "Z1\n"); CHECK(status() == 1 && curve_is(WARM) && g_curve.temp_c == 20);
}

int main(void) {
    static char big[200000];
    real_deploy = stub_deploy; real_send2ses = stub_send2ses; view_ctor = stub_ctor;
    remove("evcharge"); remove("evdata");

    /* config: blanks and CR, unknown and unusable values */
    conf("charge_curve = cold \r\ncharge_learn = 0\ninterval_s = 7\nname = Audi e-tron \n");
    CHECK(g_charge_mode == EV_CURVE_COLD && g_charge_learn == 0 && g_interval_s == 7 && !strcmp(g_name, "Audi e-tron"));
    conf("charge_curve=hot\n"); CHECK(g_charge_mode == EV_CURVE_AUTO && g_charge_learn == 1 && g_veh.dc_max_w == 150000);
    conf("dc_max_w=\n");        CHECK(g_veh.dc_max_w == 150000);
    conf("dc_max_w=150\n");     CHECK(g_veh.dc_max_w == 150000);
    conf("dc_max_w=125000\n");  CHECK(g_veh.dc_max_w == 125000);
    conf("");
    CHECK(g_enabled && g_status);

    /* nothing before 0xA100, nothing without live data */
    evdata(0); CHECK(status() == 0);
    remove("evdata"); connect(); CHECK(status() == 0);

    /* by temperature, held until it has moved by 8 degrees */
    evdata(0);      CHECK(status() == 1 && curve_is(COLD));
    evdata("0.5");  CHECK(status() == 1 && curve_is("61000,62250,62250,62250,62250,62250,71025,65175,44675,30150,15875"));
    evdata("0.0");  connect(); CHECK(status() == 1 && curve_is(COLD));
    CHECK(strstr(json, "[0,7700,15400,") != 0);            /* axis: 76.2 kWh rounded up to 77 */
    evdata("7.5");  CHECK(status() == 1 && curve_is(COLD));
    evdata(0);      CHECK(status() == 1 && curve_is(COLD));
    evdata("20.0"); CHECK(status() == 1 && curve_is(WARM));

    /* measured charges count from the next connection on */
    evdata("0.0"); connect(); CHECK(status() == 1 && curve_is(COLD));
    size_t n = charges(big, sizeof big);
    put("evcharge", "Z1\n", 3); CHECK(status() == 1 && curve_is(COLD));
    copy(big, n, "Z1\n");
    CHECK(status() == 1 && curve_is(COLD));
    connect(); CHECK(status() == 1 && curve_is(LEARNED));

    /* NUL bytes left by a power cut do not hide what follows */
    put("evcharge", "Z1\n", 3); connect(); CHECK(status() == 1 && curve_is(COLD));
    memset(big, 0, 500); n = 500 + charges(big + 500, sizeof big - 500);
    copy(big, n, "Z1\n"); connect(); CHECK(status() == 1 && curve_is(LEARNED));
    /* over 64 KB: only its end counts */
    n = charges(big, sizeof big);
    while (n < 100000) n += (size_t)snprintf(big + n, sizeof big - n, "junk %d\n", (int)n);
    copy(big, n, "Z1\n"); connect(); CHECK(status() == 1 && curve_is(COLD));
    n += charges(big + n, sizeof big - n);
    copy(big, n, "Z1\n"); connect(); CHECK(status() == 1 && curve_is(LEARNED));
    /* one endless line: not complete, what was learned before stays */
    memset(big, 'C', 100000); copy(big, 100000, "Z1\n"); connect(); CHECK(status() == 1 && curve_is(LEARNED));

    /* EvDataFeed stopped: up to 30 s old is sent, older is not */
    conf("interval_s=10\n"); evdata("0.0"); now_s += 30; CHECK(status() == 1);
    now_s += 1; CHECK(status() == 0);
    evdata("0.0"); CHECK(status() == 1);

    /* forced and switched off */
    n = charges(big, sizeof big); copy(big, n, "Z1\n");
    memset(&g_learned, 0, sizeof g_learned);
    conf("charge_learn=0\n");    connect(); CHECK(status() == 1 && curve_is(COLD));
    CHECK(g_learned.sessions[EV_RANGE_COLD] == 0);         /* not even read */
    CHECK(last_curve_has("record=off"));
    conf("charge_curve=warm\n"); connect(); CHECK(status() == 1 && curve_is(WARM));
    evdata("35.0"); CHECK(status() == 1 && curve_is(WARM));

    conf("interval_s=10\n");
    test_copy(big, sizeof big); test_temp_lost(); test_energy();

    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("evroute hook: all tests passed\n");
    return 0;
}
