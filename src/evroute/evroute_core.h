/* evroute_core: pure iAP2 message building for Apple Maps EV routing on MH2p.
 * No hooks, no I/O: everything here is unit-tested on the host (test_evroute_core.c).
 * GPL-3.0-or-later. Parameter layout after Open-HMG hmgapi-wireless-cp-aa (identity.c) and
 * samrum/egmp-carplay-ev-routing (ev_extension.c, CONTRACTS.md); see docs/ev-routing/PLAN.md.
 *
 * iAP2 control-session message: 40 40 LL LL MM MM <params>
 * parameter: LL LL II II <data>   (big-endian length incl. the 4-byte header, then id)
 */
#ifndef EVROUTE_CORE_H
#define EVROUTE_CORE_H
#include <stddef.h>
#include <stdint.h>

#define EV_MSG_IDENTIFY_INFO     0x1D01
#define EV_MSG_STATUS_START      0xA100  /* iPhone -> accessory */
#define EV_MSG_STATUS_UPDATE     0xA101  /* accessory -> iPhone */
#define EV_MSG_STATUS_STOP       0xA102  /* iPhone -> accessory */

#define EV_ID_MSGS_SENT          0x0006  /* Identify: messages sent by accessory */
#define EV_ID_MSGS_RECV          0x0007  /* Identify: messages received from device */
#define EV_ID_VEHICLE_INFO       0x0014  /* 20 VehicleInformationComponent */
#define EV_ID_VEHICLE_STATUS     0x0015  /* 21 VehicleStatusComponent */

#define EV_CONNECTOR_CCS         0
#define EV_CONNECTOR_CHADEMO     1
#define EV_CONNECTOR_AC          2
#define EV_ENGINE_ELECTRIC       2

typedef struct {
    const char *name;        /* display name in Apple Maps, e.g. "Audi e-tron" */
    uint8_t  dc_connector;   /* EV_CONNECTOR_CCS or _CHADEMO */
    uint32_t dc_max_w;       /* e.g. 150000 */
    uint32_t ac_max_w;       /* e.g. 11000 */
} ev_vehicle_t;

typedef struct {
    uint32_t min_wh, current_wh, max_wh;  /* battery energy */
    uint32_t soc_e3;                       /* state of charge x1000, 80% = 80000 */
    uint16_t range_km;                     /* current range */
    uint16_t full_range_km;                /* range at 100% */
    uint8_t  low_range_warning;            /* 0/1 */
    const char *charging_json;             /* model_id 12582922 contract, compact JSON */
    const char *consumption_json;          /* model_id 12582921 contract, compact JSON */
} ev_status_t;

/* Rewrite an outgoing IdentificationInformation (0x1D01) message:
 * merge 0xA101 into 0x0006 and 0xA100/0xA102 into 0x0007 (only ids not already listed;
 * Apple rejects a second 0x0006/0x0007 parameter), drop any existing 0x0014/0x0015
 * component, and append ours with component identifiers not used by any other component.
 * Returns the new length, or 0 if the input is not a well-formed 0x1D01 (caller then
 * passes the original on unchanged). */
size_t ev_rewrite_identify(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap,
                           const ev_vehicle_t *veh);

/* Build a VehicleStatusUpdate (0xA101) message. Returns length or 0. */
size_t ev_build_status(uint8_t *out, size_t out_cap, const ev_status_t *st);

/* ---- live car data (/tmp/evdata, written by the HMI's EvDataFeed) ----
 * Units decoded on the e-tron P2873 US, 2026-12-06:
 *   charge.currentChargeLevel       state of charge, %
 *                                   Only sent now and then: on a US e-tron 55 (P2711) it stayed at
 *                                   80 for 67 minutes of driving while the battery went down to
 *                                   about 26 %. Used only when energy_range is not valid.
 *   residual_energy.value / .unit   kWh when unit == 1
 *   energy_range / energy_range_max energy in the battery and when full, 0.1 kWh when
 *                                   energy_range_unit == 0 (202.0 of 762.0 -> 20.2 of 76.2 kWh).
 *                                   Follows the drive; energy / max was within 1.3 points of a
 *                                   newly sent currentChargeLevel. State 4 = not available yet.
 *   range_total.currentRangeValue   with currentRangeUnit == 1 miles on one US e-tron 55 (P2711: fell by
 *                                   122 over 106 miles driven), km on another (P2873: 327 while the
 *                                   car showed ~203 mi). max_range is miles on both, so range / SOC
 *                                   against it tells which: 0.97..1.05 on the first, 1.61 on the second.
 *   speed_cons_1..10.value          Wh per 10 m, accepted 0.5..20 (1.72 -> 0.172 Wh/m); speed_cons_unit
 *                                   is NOT a unit (15 one day, 4 the next, same scale)
 *   grade_rise / grade_fall .value  Wh per 10 vertical m (90.26 -> 9.03 Wh/m)
 *   aux_tme_interior, aux_tme_components, aux_comfort, aux_residual .value
 *                                   auxiliary consumers, read as 100 W per unit (2026-12-07: heat off
 *                                   0 + 0 + 0..0.7 + 5.3 = ~0.6 kW; heat on, interior 31.9 = 3.19 kW);
 *                                   state 4 / 655.35 = not available yet. Unit not yet confirmed by a
 *                                   parked max-heat test.
 *   outside_temp.value / .state     degrees C, state 1 = valid (EvDataFeed converts and checks it)
 *   energy_range_max.last           the last valid energy_range_max.value since the MMI started;
 *                                   stays when the energy becomes invalid. There at all = this car
 *                                   sends energy_range, so currentChargeLevel is never used.
 * EvDataFeed sets a .state to 0 when a callback comes without a valid value or its service goes. */
typedef struct {
    int has_soc, has_energy, has_pack, has_range, has_cons, has_grade, has_aux, has_temp;
    double soc_pct, energy_kwh, range_km;
    double pack_kwh, pack_max_kwh;         /* energy_range: in the battery now, and when full */
    double cons_wh_per_m[10];
    double rise_wh_per_m, fall_wh_per_m;
    double aux_w;                          /* sum of the four consumers, W */
    double temp_c;                         /* outside temperature */
    int has_pack_last;                     /* energy_range_max.last is there */
    double pack_last_kwh;
    double range_raw, range_ratio;         /* as sent; range / SOC against max_range, 0 = unknown */
} ev_live_t;

/* Parses an evdata snapshot. Returns 0 unless it ends with end=1. Each has_* is set only when the
 * value is present, valid (state 1) and in the unit decoded above. */
int ev_live_parse(const char *text, ev_live_t *lv);

/* Whether the car's range is miles or km, remembered over the drive: with a low battery one reading
 * can be ambiguous. Zero-initialise. */
#define EV_UNIT_UNKNOWN 0
#define EV_UNIT_KM      1
#define EV_UNIT_MILES   2
typedef struct { int unit; } ev_unit_t;
/* Sets lv->range_km from range_raw. ratio (range_ratio) is about 1.0 for miles and 1.61 for km:
 *   SOC >= 30 %                  below 1.27 miles, else km, remembered
 *   lower                        what is remembered; if nothing is: below 1.15 miles, else km (the
 *                                lower range), not remembered
 * u may be NULL: nothing is remembered. ev_live_parse does it that way. */
void ev_live_unit(ev_unit_t *u, ev_live_t *lv);

/* Apply live values to a status (soc, energies, ranges). Returns a bitmask of what was applied:
 * 1 soc+energy, 2 range, EV_APPLIED_PACK when soc and max_wh come from the car's own energy and
 * full energy (has_pack) and not from currentChargeLevel. Leaves fields alone that have no valid
 * live value. */
#define EV_KM_PER_MILE 1.609344
#define EV_APPLIED_PACK 16   /* 4 and 8 are evroute.c's consumption and charging contracts */
/* Energy, in this order:
 *   energy_range and residual_energy both valid   energy_range, or the lower of the two when they
 *                                                 are more than EV_ENERGY_DIFF_KWH apart (one of
 *                                                 them is old then)
 *   only energy_range valid                       that
 *   only residual_energy valid, has_pack_last     that, with pack_last_kwh as the full energy
 *   neither, has_pack_last                        nothing: no status goes out
 *   no has_pack_last (energy_range never came)    residual_energy / currentChargeLevel, as before
 * All but the last set EV_APPLIED_PACK. */
#define EV_ENERGY_DIFF_KWH 2.0   /* P2711: never more than 0.1 apart in 680 pairs */
int ev_live_apply(const ev_live_t *lv, ev_status_t *st);

/* Whether a 0xA101 may go out. Live SOC+energy and range must both have come from this read
 * (applied & 3 == 3, -1 = file missing or unparseable) and the snapshot must be at most max_age_s
 * old (age_s < 0 = unknown, treated as stale). test_values=1 (debug only) also allows sending the
 * static evroute.conf values. Never sends made-up numbers otherwise. */
#define EV_LIVE_AGE_INTERVALS 3   /* default max age: EvDataFeed rewrites at least every interval_s */
int ev_status_ready(int applied, long age_s, long max_age_s, int test_values);

/* Consumption contract (model 12582921) from the car's speed and grade tables; aux_w is the
 * auxiliary power. Returns length or 0. */
size_t ev_consumption_json(char *out, size_t cap, const ev_live_t *lv, double aux_w);

/* Smoothing between live updates, so Apple Maps does not recalculate on every small change.
 * Zero-initialise before first use. */
#define EV_AUX_DEFAULT_W  500.0   /* sent until the car reports its consumers */
#define EV_AUX_TAU_S      60.0    /* averaging time constant, s */
#define EV_AUX_STEP_W     25.0    /* sent value is rounded to this */
#define EV_MAX_ALPHA      0.05    /* weight of each new usable-capacity estimate */
#define EV_MAX_STEP_WH    100u    /* sent usable capacity is rounded to this */
typedef struct {
    int    aux_valid;     /* aux_avg holds a value */
    double aux_avg;       /* W, time-weighted average */
    int    max_valid;
    double max_avg;       /* Wh, running average of energy / SOC */
} ev_smooth_t;

/* Auxiliary power to send (W, multiple of EV_AUX_STEP_W): the car's consumers averaged over about
 * EV_AUX_TAU_S (dt_s = seconds since the last call). Without a valid value it keeps the last
 * average, or EV_AUX_DEFAULT_W if there has never been one. */
double ev_smooth_aux(ev_smooth_t *sm, const ev_live_t *lv, double dt_s);

/* Usable capacity to send (Wh, multiple of EV_MAX_STEP_WH, never below current_wh): energy / SOC
 * jumps by up to 1% each time the whole-percent SOC ticks over, so it is averaged. */
uint32_t ev_smooth_max(ev_smooth_t *sm, uint32_t raw_max_wh, uint32_t current_wh);

/* ---- charging curve: starting curves by outside temperature, replaced by measured ones ----
 * A curve is the charge power (W) at 0, 10 .. 100 % state of charge. There is one per temperature
 * range, anchored at EV_TEMP_COLD_C, EV_TEMP_MID_C and EV_TEMP_WARM_C; between the anchors the
 * power is interpolated linearly, outside them the nearest one holds. A point that was measured in
 * one range and not in the next holds up to the border between them, so that charges at 4 C do
 * correct the curve at 4 C. The starting middle curve is the mean of cold and warm. Without a
 * temperature it is the cold starting curve, or what was measured without a temperature where that
 * is slower (it may be from another season): rather too slow than too fast. */
#define EV_TEMP_COLD_C      0.0    /* 32 F */
#define EV_TEMP_MID_C      10.0    /* 50 F */
#define EV_TEMP_WARM_C     20.0    /* 68 F */
#define EV_TEMP_REPICK_C    3.0    /* 5.4 F: a held curve changes only after the temperature moved this much */
#define EV_TEMP_COLD_MAX_C  5.0    /* borders between the ranges a charge is counted in */
#define EV_TEMP_MID_MAX_C  15.0
#define EV_RANGE_COLD       0      /* sessions below 5 C (41 F) */
#define EV_RANGE_MID        1      /* 5..15 C */
#define EV_RANGE_WARM       2      /* above 15 C (59 F) */
#define EV_RANGE_NONE       3      /* sessions without a temperature: used only when there is none now */
#define EV_RANGES           4

#define EV_CURVE_AUTO       0      /* evroute.conf charge_curve=auto|cold|warm */
#define EV_CURVE_COLD       1      /* as if it were EV_TEMP_COLD_C outside */
#define EV_CURVE_WARM       2      /* as if it were EV_TEMP_WARM_C outside */

/* What was learned from the car's own DC charges: per range, the curve points that are known. */
#define EV_LEARN_MIN_SESSIONS 2
typedef struct {
    uint8_t  has[EV_RANGES][11];
    uint32_t w[EV_RANGES][11];
    int      sessions[EV_RANGES];         /* usable sessions seen per range */
    int      limited;              /* sessions with steps left out as limited by the charger */
} ev_learned_t;

/* Reads the charge history: a copy of evcharge.log that EvDataFeed keeps in /tmp/evcharge, so that
 * CarPlay's process never waits for the flash. One line per 5 % step (the last one of
 * a charge may be short of its end by up to 1 point):
 *   C1,<session>,<band 0..19>,<avg W>,<seconds>,<outside temp C|NA>,<max Wh>,<avg A|NA>,<unix time>
 *   E1,<session>,<unix time>                                       charge ended
 *   Z1                                                             last line of a complete copy
 * Band k is 5k..5k+5 % state of charge. Unknown, damaged or cut-off lines are skipped. Always
 * leaves *out valid (all zero when there is nothing). Returns the number of learned points. */
int ev_learn_parse(const char *text, ev_learned_t *out);

/* The curve for a temperature. ln may be NULL (starting curves only). No point above dc_max_w. */
void ev_curve_for_temp(int has_temp, double temp_c, const ev_learned_t *ln, uint32_t dc_max_w,
                       uint32_t out[11]);

/* The curve and energy axis being sent, held still so Apple Maps does not plan again for nothing.
 * Zero-initialise; set valid = 0 to pick again (new CarPlay connection). */
#define EV_AXIS_STEP_WH 1000u
#define EV_TEMP_LOST_S  600.0      /* a temperature that is gone this long no longer counts */
typedef struct {
    int      valid, has_temp;      /* has_temp: the held curve was picked with a temperature */
    double   lost_s;               /* time without a temperature since */
    double   temp_c;
    uint32_t w[11];
    uint32_t axis_wh;
} ev_curve_state_t;

/* Picks the curve when none is held, when a temperature arrives for the first time, when it has
 * moved by EV_TEMP_REPICK_C since the last pick, and when it has been gone for EV_TEMP_LOST_S. dt_s =
 * seconds since the last call. mode = EV_CURVE_*. Returns 1 when it picked, else 0. */
int ev_curve_update(ev_curve_state_t *cs, int mode, int has_temp, double temp_c,
                    const ev_learned_t *ln, uint32_t dc_max_w, double dt_s);

/* End of the energy axis for ev_charging_json: max_wh rounded up to EV_AXIS_STEP_WH, never below
 * max_wh, and kept until max_wh is above it or more than 2 steps below it. */
uint32_t ev_axis_update(ev_curve_state_t *cs, uint32_t max_wh);

/* Charging contract (model 12582922): 11-point energy axis 0..max_wh with the given charge power
 * curve (W), 21-point energy_w_per_h scaled to max_wh. Returns length or 0. */
size_t ev_charging_json(char *out, size_t cap, uint32_t max_wh, const uint32_t charge_w[11]);

/* Helpers, also used by the hook and the tests. */
uint16_t ev_rd16(const uint8_t *p);
void     ev_wr16(uint8_t *p, uint16_t v);
uint16_t ev_msgid(const uint8_t *msg, size_t len);   /* 0 if not 40 40 framed */
/* Walk the top-level params of a message: returns 1 and fills id/data/dlen for index i. */
int      ev_param_at(const uint8_t *msg, size_t len, size_t *off, uint16_t *id,
                     const uint8_t **data, size_t *dlen);

#endif
