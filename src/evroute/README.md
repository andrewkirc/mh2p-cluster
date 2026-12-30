# evroute: Apple Maps EV routing over iAP2 (Audi MH2p)

**Trial, off by default.** Switch it on with `ev_routing=1` in `Mods/ClusterIntegration/settings.txt`, with `Mods/EvRoute` on the card; `ev_routing=0` (or removing the key) takes it off at the next insert. Developed and verified on a 2019 e-tron (US, `MH2p_US_AUG35_P2873`). Plan, evidence and phases: [docs/ev-routing/PLAN.md](../../docs/ev-routing/PLAN.md) (issue numbers there refer to andy83-projects/mh2p-cluster).

`evroute.conf` carries the e-tron 55's values (name, CCS 150 kW, AC 11 kW); other EVs need their own. The live values (SOC, energy, range, the car's consumption model, auxiliary power) come from the car through `EvDataFeed`. The charging curve depends on the outside temperature and is learned from the car's DC charges (see [Charging curve by temperature](#charging-curve-by-temperature)). State of charge and usable energy come from the car's energy readings (see [State of charge](#state-of-charge)). `0xA101` only goes out once live SOC and range have been read, and stops while `/tmp/evdata` is missing, unreadable or older than 3 × `interval_s` (30 s by default; `EvDataFeed` rewrites it on every change and at least every `interval_s` as a heartbeat; `live_max_age_s` can raise the limit). The static `max_wh`/`soc_e3`/`range_km` values in `evroute.conf` are sent only with the debug switch `test_values=1`.

| File | What it is |
|---|---|
| `evroute_core.c/.h` | Pure message building: rewrites the outgoing Identify (0x1D01) by merging 0xA101 into 0x0006 and 0xA100/0xA102 into 0x0007, then appends VehicleInformation (0x14) and VehicleStatus (0x15) with component IDs no other component uses. Also builds 0xA101 VehicleStatusUpdate. No I/O. |
| `test_evroute_core.c`, `test_evroute_hook.c`, `test.sh` | Host unit tests under ASan/UBSan, of the core and of the hook with iAP2 replaced by stubs. Covers keeping route guidance, no duplicate lists, idempotence, ID collisions, malformed input and bounds. |
| `evroute.c` | The hook in `dio_manager`. Hooks `deployMessage` (Identify rewrite, 0xA101 sends) and `sendToSession` (watches for 0xA100/0xA102, 0x1D02/0x1D03). Fail-open. Logs to `/mnt/ota/modkit/Logs/evroute-runtime.log`. |
| `test_charge.sh`, `test_charge_replay.c`, `testdata/` | Replays the real cold DC charge through the recorder and the curve code, and compares predicted with measured minutes. Needs Java and ECJ for the recorder part. |
| `build.sh` | Runs the tests, then cross-compiles with the QNX 6.5 armv7 Docker image (same as `src/altscreen/build.sh`). |
| `evroute.conf.example` | Config: `identify=1 status=0` for the phase 2a go/no-go test. |
| `evroute_charging.json`, `evroute_consumption.json` | Static e-tron 55 contracts (model IDs 12582922/12582921), sent only while there is no live data (`test_values=1`). With live data `evroute.so` builds both itself. The values in these files are rough and unvalidated. |

The `dio_manager` wrapper preloads `evroute.so` last, after `altscreen.so` and `dio_cluster.so`, and only when `evroute.so` and `evroute.conf` are both installed. `modkit/Mods/EvRoute` is a separate ModKit mod: with `ev_routing=1` it copies `evroute.so` (built by `build.sh`), `evroute.conf` and the contracts into `/mnt/app/eso/bin/apps/cluster/`; without it, or with `uninstall.txt` in `Mods/EvRoute/`, it removes exactly those files. Each file is copied next to its target as `<name>.new`, compared with the card (size and line counts) and only then renamed, so an interrupted insert leaves whole files. Uninstalling (`uninstall.txt`) also deletes the charge history in `/mnt/ota/modkit/Logs`; `ev_routing=0` keeps it.

**Reading the result after a drive.** Re-insert the card. `Logs/evroute-runtime.log` shows:
- `IDENTIFY: N -> M bytes`: the rewrite happened.
- `IdentificationAccepted` / `IdentificationRejected`: what iOS answered. On a rejection the rejected parameters are logged.
- `0xA100 StartVehicleStatusUpdates`: **go**. iOS took the e-tron as an EV.
- `0xA101 sent`: what Apple Maps got, one line a minute. `live=31` means state of charge and `max_wh` come from the car's energy readings, `live=15` that they come from `currentChargeLevel`. `max_wh` should stay near the car's usable energy (about 76 kWh on an e-tron 55).

## Charging curve by temperature

Apple Maps gets the charge power at 0, 10 .. 100 % state of charge. `evroute.so` builds that curve from the outside temperature and, later, from the car's own DC charges. The curve by temperature runs in one car (2019 US e-tron 55, P2711, since 2026-12-29). Learning has not been tried in a car yet, because there has been no DC charge since. Nobody has confirmed yet that Apple Maps uses this curve.

**Starting curves** (kW), for the e-tron 55. Other cars need their own (they are in `evroute_core.c`); `dc_max_w` only caps them.

| State of charge | 0 % | 10 % | 20 % | 30 % | 40 % | 50 % | 60 % | 70 % | 80 % | 90 % | 100 % |
|---|---|---|---|---|---|---|---|---|---|---|---|
| cold, 0 °C / 32 °F | 60 | 60 | 60 | 60 | 60 | 60 | 69 | 63 | 43 | 29 | 15 |
| mid, 10 °C / 50 °F | 80 | 105 | 105 | 105 | 105 | 105 | 109.5 | 106.5 | 76.5 | 52 | 32.5 |
| warm, 20 °C / 68 °F | 100 | 150 | 150 | 150 | 150 | 150 | 150 | 150 | 110 | 75 | 50 |

- **Measured:** cold from 55 to 90 % comes from one real DC charge at about 32 °F, which took 33 min (the old fixed 150 kW curve predicted 14 min).
- **Assumed:** the rest of the cold curve is a guess. The warm curve is based on Audi's 150 kW claim and the owner's summer charging speeds. The mid curve is the mean of the two.
- Between 0, 10 and 20 °C the power is interpolated. Below 0 and above 20 °C the cold or warm curve holds. Without a temperature the cold curve is used: rather too slow than too fast.
- The curve is held. It is picked again after a new `0xA100` (new CarPlay connection), when a temperature arrives for the first time, when it has moved by 3 °C (about 5 °F), or when it has been gone for 10 minutes.
- Outside temperature comes from the car through `DSICarKombi` (`outside_temp.value` / `.state` in `/tmp/evdata`). Confirmed on one MH2p car (2019 US e-tron 55, P2711), where it matches the dash. If nothing arrives, the cold curve is used.
- `charge_curve=cold` or `warm` in `evroute.conf` acts as if it were 0 or 20 °C outside. The default is `auto`.

**Learning.** The HMI writes one line to `/mnt/ota/modkit/Logs/evcharge.log` for each 5 % step of a DC charge. AC charges are not recorded. Charging is recorded only while the MMI is on. `evroute.so` does not read that file from the flash. It reads `/tmp/evcharge`, a copy in RAM that `EvDataFeed` keeps, after each new `0xA100`. The copy ends in `Z1`; until a complete one is there, the starting curve (or what was learned before) is used.

- Charges are sorted by temperature: below 5 °C (41 °F) cold, 5 to 15 °C mid, above 15 °C (59 °F) warm. Charges without a temperature are kept apart. They count only while there is no temperature, and then the others do not.
- Steps where the charger set the limit are left out: 3 or more in a row with flat current (or flat power) below 100 kW. The rest of that charge counts. A charger that holds the car back at 100 kW or more, or a stop with only 2 such steps, is not recognised.
- A step counts once 2 charges in that range have it. Of the newest 8 the middle one is used, and of two the slower. Without a temperature the slowest of the 8 is used, and only where it is slower than the cold curve: they may come from another season. So a car that never sends a temperature gets slow estimates in summer too; `charge_curve=warm` changes that by hand.
- A curve point needs the steps on both sides of it (0 % and 100 % need one). Learned points replace the starting curve's points in that range. Where the next range has nothing measured, they hold up to the border (5 or 15 °C), so charges at 4 °C do correct the curve at 4 °C.
- `charge_learn=0` ignores the history. It is still recorded.

**Lines and files.**

- `charging curve: mode=auto temp_c=0.5 record=ok sessions cold=2 mid=0 warm=1 no_temp=0 limited=0 kW: ...` in `evroute-runtime.log`: a curve was picked. It shows whether the history was read (`record=ok`, `incomplete` or `off`), the usable charges per range, those without a temperature (`no_temp`), those with charger-limited steps left out, and the 11 values.
- `temp_c=` in the once-a-minute `0xA101 sent` line: the last outside temperature, or `none`.
- `charge_curve=... unknown, using auto`: a typo in `evroute.conf`.
- `C1,<session>,<step 0..19>,<avg W>,<seconds>,<temp °C|NA>,<max Wh>,<avg A|NA>,<unix time>` in `evcharge.log`: one step (step k is 5k to 5k+5 %). The last step of a charge is written if no more than 1 point is missing: the car stops at "80 %" with about 79 % by energy.
- `E1,<session>,<unix time>` in `evcharge.log`: that charge ended.
- The HMI does all its writes to the unit's flash (`evdata.log`, `evcharge.log`) on one low-priority background thread, so the car's callbacks do not wait for it. If it falls behind, lines are dropped and the count is logged.
- `evcharge.log` never grows above 64 KB and `evdata.log` never above 1.2 MB (two files of 600 KB). If it cannot be trimmed, nothing more is stored.

**Reset.** Delete `/mnt/ota/modkit/Logs/evcharge.log` and, if they are there, `evcharge.log.old` and `.tmp` on the unit, then restart the MMI: the copy in RAM is renewed at start. Deleting the copy on the card does not do this. Without a shell, uninstall EvRoute (`uninstall.txt`; the history is copied to `Logs` on the card first), or set `charge_learn=0`. Each card insert overwrites `evroute.conf`, but the history is in `Logs` and stays.

**Rebuilding the HMI classes.** `modkit/build_ev_feed.sh` rebuilds just the EV feed classes (`Ev*`), without the unit's stock classes.

## State of charge

State of charge is the energy in the battery / the energy when full, taken from two readings:

| Readings that are valid | Used |
|---|---|
| `energy_range` and `residual_energy` | `energy_range`; if they are more than 2 kWh apart, the lower one (one of them is old) |
| only `energy_range` | that |
| only `residual_energy` | that, with the last valid full energy |
| neither | nothing: no `0xA101` goes out |

`currentChargeLevel` is only for cars that never send `energy_range`. When a reading becomes invalid or its service goes, `EvDataFeed` marks it so, and an old value is not sent as current.

## Notes from drives

**Why not `currentChargeLevel`.** On a US e-tron 55 (P2711, beta 7, 2026-12-25) it stayed at 80 for 67 minutes of driving, then at 25 for 22 minutes. Each new value came within two seconds of the car's charging profiles and timers being read, so probably when its Charging screen was opened. `max_wh` was energy / charge level, so it shrank to 27.8 kWh, and its average needed about five minutes to recover after a new value. Apple Maps showed 15 % on arrival 3 miles before the car arrived with 7 %. `updateRDEnergyRange` kept coming all the way, and energy / full energy was within 1.3 points of every charge level that was new. That drive replayed through the old and the new code gives 15 % and 8 % at that point.

**Range in miles or km.** `currentRangeUnit` is 1 on both US cars seen so far, but the range is miles on one (P2711) and km on the other (P2873). Taken as km on the first, Apple Maps got 39 km for 39 miles. The car's range with a full battery (`updateRDMaxRange1`) is miles on both, so range / state of charge against it tells them apart: from 30 % state of charge up, below 1.27 is miles, else km, and that is remembered while CarPlay's process runs. With less charge the remembered unit counts; if there is none, below 1.15 is miles, else km. In a case that is not clear and with nothing remembered, km is taken, which gives the lower range. On the miles car the ratio was 0.90 to 1.045 in 129 readings.
