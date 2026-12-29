/* Host test of evroute.c itself: config, reading evcharge.log, and when the charging curve is
 * picked. Includes the source to reach its statics; iAP2 is replaced by stubs. test.sh gives it
 * the folder for its files. GPL-3.0-or-later. */
static const char *conf_path(void), *evdata_path(void), *charge_path(void);
#define CONF_PATH       conf_path()
#define EVDATA_PATH     evdata_path()
#define CHARGE_LOG_PATH charge_path()
#define LOG_PATH        "evroute-runtime.log"
#include "evroute.c"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char *conf_path(void) { return "evroute.conf"; }
static const char *evdata_path(void) { return "evdata"; }
static const char *charge_path(void) { return "evcharge.log"; }

static int sent;                       /* 0xA101 messages */
static char json[JSON_MAX];            /* charging contract of the last one */
static const uint8_t *frame_b, *frame_e;
/* the real view is 16 bytes on the 32-bit unit: keep the pointers here instead */
static void stub_ctor(void *self, const uint8_t *b, const uint8_t *e) { (void)self; frame_b = b; frame_e = e; }
static int stub_deploy(void *s, const void *v) {
    (void)s; (void)v;
    if (!g_in_inject) return 0;
    size_t off = 6, dl, len = (size_t)(frame_e - frame_b); uint16_t id; const uint8_t *d;
    CHECK(ev_msgid(frame_b, len) == EV_MSG_STATUS_UPDATE);
    sent++;
    while (ev_param_at(frame_b, len, &off, &id, &d, &dl))
        if (id == 0x001A) snprintf(json, sizeof json, "%s", (const char *)d);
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
static void evdata(const char *temp) {
    char t[1024];
    int n = snprintf(t, sizeof t, "energy_range.state=1\nenergy_range.value=500.0\nenergy_range_max.state=1\n"
        "energy_range_max.value=762.0\nenergy_range_unit=0\n%s%s%srange_total.currentRangeUnit=1\n"
        "range_total.currentRangeValue=200\nrange_total.state=1\nend=1\n",
        temp ? "outside_temp.state=1\noutside_temp.value=" : "", temp ? temp : "", temp ? "\n" : "");
    put("evdata", t, (size_t)n);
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
#define MID  "80000,105000,105000,105000,105000,105000,109500,106500,76500,52000,32500"
#define LEARNED "60000,60000,60000,60000,60000,60000,55000,63000,43000,29000,15000"   /* 60 % */

static size_t charges(char *t, size_t cap) {
    size_t n = 0;
    for (int s = 1; s <= 2; s++)
        n += (size_t)snprintf(t + n, cap - n, "C1,%d,11,60000,220,0.0,75000,140,17\r\nC1,%d,12,50000,220,0.0,75000,120,17\r\nE1,%d,17\r\n", s, s, s);
    return n;
}

int main(void) {
    static char big[200000];
    real_deploy = stub_deploy; real_send2ses = stub_send2ses; view_ctor = stub_ctor;
    remove("evcharge.log"); remove("evdata");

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
    evdata(0);      CHECK(status() == 1 && curve_is(MID));
    evdata("0.5");  CHECK(status() == 1 && curve_is("61000,62250,62250,62250,62250,62250,71025,65175,44675,30150,15875"));
    evdata("0.0");  connect(); CHECK(status() == 1 && curve_is(COLD));
    CHECK(strstr(json, "[0,7700,15400,") != 0);            /* axis: 76.2 kWh rounded up to 77 */
    evdata("7.5");  CHECK(status() == 1 && curve_is(COLD));
    evdata(0);      CHECK(status() == 1 && curve_is(COLD));
    evdata("20.0"); CHECK(status() == 1 && curve_is(WARM));

    /* measured charges count from the next connection on */
    evdata("0.0"); connect(); CHECK(status() == 1 && curve_is(COLD));
    size_t n = charges(big, sizeof big);
    put("evcharge.log", big, n);
    CHECK(status() == 1 && curve_is(COLD));
    connect(); CHECK(status() == 1 && curve_is(LEARNED));
    remove("evcharge.log"); CHECK(status() == 1 && curve_is(LEARNED));
    connect(); CHECK(status() == 1 && curve_is(COLD));

    /* NUL bytes left by a power cut do not hide what follows */
    memset(big, 0, 500); n = 500 + charges(big + 500, sizeof big - 500);
    put("evcharge.log", big, n); connect(); CHECK(status() == 1 && curve_is(LEARNED));
    /* a file over 64 KB: only its end counts */
    n = charges(big, sizeof big);
    while (n < 100000) n += (size_t)snprintf(big + n, sizeof big - n, "junk %d\n", (int)n);
    put("evcharge.log", big, n); connect(); CHECK(status() == 1 && curve_is(COLD));
    n += charges(big + n, sizeof big - n);
    put("evcharge.log", big, n); connect(); CHECK(status() == 1 && curve_is(LEARNED));
    /* one endless line */
    memset(big, 'C', 100000); put("evcharge.log", big, 100000); connect(); CHECK(status() == 1 && curve_is(COLD));

    /* forced and switched off */
    n = charges(big, sizeof big); put("evcharge.log", big, n);
    conf("charge_learn=0\n");    connect(); CHECK(status() == 1 && curve_is(COLD));
    conf("charge_curve=warm\n"); connect(); CHECK(status() == 1 && curve_is(WARM));
    evdata("35.0"); CHECK(status() == 1 && curve_is(WARM));

    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("evroute hook: all tests passed\n");
    return 0;
}
