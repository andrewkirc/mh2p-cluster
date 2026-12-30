/* Checks the charging curve against one real DC charge (testdata/dc-charge-32F.csv).
 * Build and run: src/evroute/test_charge.sh
 *   test_charge_replay <charge.csv> [<2runs.log> <1run.log> <2runs-no-temp.log> <50kW.log>
 *                                    <2runs-slower.log> <two-speeds.log>]
 * The logs are evcharge.log files made by the recorder from the charge (at 0 C, at 0 C, without a
 * temperature), from a simulated 50 kW charger (at 25 C) and from the charge stretched to take 25 %
 * longer. The last one is one run of the charge and one of the slower one. */
#include "evroute_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define DC_MAX_W   150000u
#define FROM_SOC   0.55
#define TO_SOC     0.90
#define MAX_ROWS   2000

typedef struct { double t, kwh, max_kwh; int mode, state; } row_t;

typedef struct {
    double from, to;       /* state of charge span that was measured */
    double minutes;        /* time the charge took for it */
    double max_wh;         /* battery energy when full, at the end of the charge */
} charge_t;

static int charging(const row_t *r) { return r->state == 2 && (r->mode == 2 || r->mode == 5); }

/* Time at which the charge reached a state of charge, or -1. */
static double reached(const row_t *r, int n, double soc) {
    for (int i = 1; i < n; i++) {
        if (!charging(&r[i - 1]) || !charging(&r[i])) continue;
        double a = r[i - 1].kwh / r[i - 1].max_kwh, b = r[i].kwh / r[i].max_kwh;
        if (a < soc && soc <= b) return r[i - 1].t + (soc - a) / (b - a) * (r[i].t - r[i - 1].t);
    }
    return -1;
}

static int load_charge(const char *path, charge_t *c) {
    static row_t r[MAX_ROWS];
    char line[256];
    double top = 0;
    int n = 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    while (n < MAX_ROWS && fgets(line, sizeof line, f)) {
        row_t *x = &r[n];
        if (line[0] == '#') continue;
        if (sscanf(line, "%lf,%lf,%lf,%d,%d", &x->t, &x->kwh, &x->max_kwh, &x->mode, &x->state) != 5) continue;
        if (charging(x)) {
            if (x->kwh / x->max_kwh > top) top = x->kwh / x->max_kwh;
            c->max_wh = x->max_kwh * 1000.0;
        }
        n++;
    }
    fclose(f);
    c->from = FROM_SOC;
    c->to = top < TO_SOC ? top : TO_SOC;   /* this charge stopped just short of 90 % of energy */
    double t0 = reached(r, n, c->from), t1 = reached(r, n, c->to);
    if (t0 < 0 || t1 <= t0) return 0;
    c->minutes = (t1 - t0) / 60.0;
    return 1;
}

/* Minutes for the measured span with a curve: power linear between the 11 points. */
static double predict(const uint32_t w[11], const charge_t *c) {
    const int steps = 10000;
    double d = (c->to - c->from) / steps, h = 0;
    for (int j = 0; j < steps; j++) {
        double s = (c->from + (j + 0.5) * d) * 10.0;
        int i = (int)s;
        if (i > 9) i = 9;
        double p = w[i] + (s - i) * ((double)w[i + 1] - w[i]);
        h += d * c->max_wh / p;
    }
    return h * 60.0;
}

static int close_to(double minutes, const charge_t *c) {
    return minutes >= c->minutes * 0.9 && minutes <= c->minutes * 1.1;
}

static void show(const char *what, double minutes, const charge_t *c) {
    printf("  %-22s %5.1f min (%+.0f %%)\n", what, minutes, 100.0 * (minutes / c->minutes - 1.0));
}

/* Returns the numbers after "key":[ , at most n of them. */
static int json_array(const char *js, const char *key, unsigned long *out, int n) {
    const char *p = strstr(js, key);
    int k = 0;
    if (!p || !(p = strchr(p, '['))) return 0;
    while (k < n) {
        char *end;
        out[k] = strtoul(p + 1, &end, 10);
        if (end == p + 1) break;
        k++;
        p = end;
        if (*p != ',') break;
    }
    return *p == ']' ? k : 0;
}

static void test_start_curves(const charge_t *c) {
    static const uint32_t placeholder[11] = { 150000, 150000, 150000, 150000, 150000, 150000, 150000,
                                              140000, 100000, 60000, 30000 };
    uint32_t cold[11], warm[11], none[11];
    ev_curve_for_temp(0, 0.0, NULL, DC_MAX_W, none);
    ev_curve_for_temp(1, 0.0, NULL, DC_MAX_W, cold);
    ev_curve_for_temp(1, 20.0, NULL, DC_MAX_W, warm);
    printf("measured %.0f to %.1f %%: %.1f min\n", c->from * 100, c->to * 100, c->minutes);
    show("cold start curve", predict(cold, c), c);
    show("no temperature", predict(none, c), c);
    show("old placeholder", predict(placeholder, c), c);
    show("warm start curve", predict(warm, c), c);
    CHECK(c->minutes > 30 && c->minutes < 36);
    CHECK(close_to(predict(cold, c), c));
    CHECK(close_to(predict(none, c), c));
    CHECK(memcmp(none, cold, sizeof none) == 0);
    CHECK(predict(placeholder, c) < c->minutes * 0.6);
    CHECK(predict(warm, c) < 20.0);
}

static void test_json(const charge_t *c) {
    uint32_t w[11], max_wh = (uint32_t)(c->max_wh + 0.5);
    char js[4096], cons[1024];
    uint8_t msg[4096];
    unsigned long axis[12], watts[12];
    ev_live_t lv;
    ev_status_t st;

    ev_curve_for_temp(1, 0.0, NULL, DC_MAX_W, w);
    size_t n = ev_charging_json(js, sizeof js, max_wh, w);
    CHECK(n > 0 && n < sizeof js);
    CHECK(n == strlen(js));
    CHECK(json_array(js, "\"vehicle_energy_axis_wh\"", axis, 12) == 11);
    CHECK(json_array(js, "\"vehicle_charge_axis_w\"", watts, 12) == 11);
    for (int i = 0; i <= 10; i++) {
        CHECK(axis[i] == max_wh / 10u * (unsigned)i);
        CHECK(watts[i] == w[i]);
    }

    /* the whole status message, with both contracts, still fits */
    memset(&lv, 0, sizeof lv);
    lv.has_cons = lv.has_grade = 1;
    for (int i = 0; i < 10; i++) lv.cons_wh_per_m[i] = 19.9999;
    lv.rise_wh_per_m = lv.fall_wh_per_m = 999.99;
    CHECK(ev_consumption_json(cons, sizeof cons, &lv, 20000.0) > 0);
    memset(&st, 0, sizeof st);
    st.max_wh = st.current_wh = max_wh;
    st.charging_json = js;
    st.consumption_json = cons;
    size_t m = ev_build_status(msg, sizeof msg, &st);
    printf("charging JSON %u bytes, status message %u of %u\n", (unsigned)n, (unsigned)m, (unsigned)sizeof msg);
    CHECK(m > n && m < sizeof msg);
}

static char *slurp(const char *path) {
    static char buf[65536];
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot read %s\n", path); exit(1); }
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

/* Two runs of the charge at range r: points 60, 70 and 80 % are learned there and nowhere else.
 * 90 % needs 85..95 %, which the charge does not finish. */
static void check_learned(const char *log, int r, ev_learned_t *ln) {
    const char *text = slurp(log);
    size_t len = strlen(text);
    CHECK(len >= 3 && !strcmp(text + len - 3, "Z1\n"));   /* the recorder's copy is complete */
    int got = ev_learn_parse(text, ln);
    CHECK(ln->limited == 0);
    CHECK(ln->sessions[r] == 2);
    CHECK(got == 3);
    for (int k = 0; k < EV_RANGES; k++)
        for (int i = 0; i <= 10; i++) CHECK(ln->has[k][i] == (k == r && i >= 6 && i <= 8));
    printf("learned (range %d), kW:", r);
    for (int i = 0; i <= 10; i++)
        if (ln->has[r][i]) printf(" %d%%=%.1f", i * 10, ln->w[r][i] / 1000.0);
    printf("\n");
}

static void test_logs(const charge_t *c, char **log) {
    ev_learned_t ln;
    uint32_t w[11], start[11];

    check_learned(log[0], EV_RANGE_COLD, &ln);
    ev_curve_for_temp(1, 0.0, &ln, DC_MAX_W, w);
    show("cold + learned", predict(w, c), c);
    CHECK(close_to(predict(w, c), c));

    CHECK(ev_learn_parse(slurp(log[1]), &ln) == 0);   /* one charge is not enough */
    CHECK(ln.sessions[EV_RANGE_COLD] == 1);

    /* without a temperature: kept apart, used only when there is none now */
    check_learned(log[2], EV_RANGE_NONE, &ln);
    ev_curve_for_temp(0, 0.0, &ln, DC_MAX_W, w);
    show("no temp + learned", predict(w, c), c);
    CHECK(close_to(predict(w, c), c));
    ev_curve_for_temp(1, 0.0, &ln, DC_MAX_W, w);
    ev_curve_for_temp(1, 0.0, NULL, DC_MAX_W, start);
    CHECK(memcmp(w, start, sizeof w) == 0);

    CHECK(ev_learn_parse(slurp(log[3]), &ln) == 0);   /* 50 kW charger: says nothing about the car */
    CHECK(ln.limited == 2);
    ev_curve_for_temp(1, 25.0, &ln, DC_MAX_W, w);
    ev_curve_for_temp(1, 25.0, NULL, DC_MAX_W, start);
    CHECK(memcmp(w, start, sizeof w) == 0);
    printf("50 kW charger: %d sessions left out\n", ln.limited);
}

/* One charge and a slower one in the same range: the slower one counts. */
static void test_two_speeds(const char *fast_log, const char *slow_log, const char *both_log) {
    ev_learned_t fast, slow, both;
    check_learned(fast_log, EV_RANGE_COLD, &fast);
    check_learned(slow_log, EV_RANGE_COLD, &slow);
    check_learned(both_log, EV_RANGE_COLD, &both);
    for (int i = 6; i <= 8; i++) {
        CHECK(slow.w[EV_RANGE_COLD][i] < fast.w[EV_RANGE_COLD][i] * 0.9);
        CHECK(both.w[EV_RANGE_COLD][i] == slow.w[EV_RANGE_COLD][i]);
    }
}

int main(int argc, char **argv) {
    charge_t c;
    if (argc != 2 && argc != 8) {
        fprintf(stderr, "usage: %s charge.csv [2runs.log 1run.log 2runs-no-temp.log 50kW.log "
                        "2runs-slower.log two-speeds.log]\n", argv[0]);
        return 2;
    }
    if (!load_charge(argv[1], &c)) { fprintf(stderr, "no usable charge in %s\n", argv[1]); return 1; }
    test_start_curves(&c);
    test_json(&c);
    if (argc == 8) {
        test_logs(&c, argv + 2);
        test_two_speeds(argv[2], argv[6], argv[7]);
    }
    if (fails) { fprintf(stderr, "%d check(s) failed\n", fails); return 1; }
    printf("charge replay: all checks passed\n");
    return 0;
}
