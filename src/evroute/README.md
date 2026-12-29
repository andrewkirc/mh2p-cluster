# evroute: Apple Maps EV routing over iAP2 (Audi MH2p)

**Trial, off by default.** Switch it on with `ev_routing=1` in `Mods/ClusterIntegration/settings.txt`, with `Mods/EvRoute` on the card; `ev_routing=0` (or removing the key) takes it off at the next insert. Developed and verified on a 2019 e-tron (US, `MH2p_US_AUG35_P2873`). Plan, evidence and phases: [docs/ev-routing/PLAN.md](../../docs/ev-routing/PLAN.md) (issue numbers there refer to andy83-projects/mh2p-cluster).

`evroute.conf` carries the e-tron 55's values (name, CCS 150 kW, AC 11 kW); other EVs need their own. The live values (SOC, energy, range, the car's consumption model, auxiliary power) come from the car through `EvDataFeed`. The charging curve depends on the outside temperature and is learned from the car's DC charges (see [Charging curve by temperature](#charging-curve-by-temperature)). State of charge and usable energy are the car's own energy and full energy (`updateRDEnergyRange`), not `currentChargeLevel`: that one can stay unsent for an hour (see below), and is only used when the energies are not valid. `0xA101` only goes out once live SOC and range have been read, and stops while `/tmp/evdata` is missing, unreadable or older than 3 × `interval_s` (30 s by default; `EvDataFeed` rewrites it on every change and at least every `interval_s` as a heartbeat; `live_max_age_s` can raise the limit). The static `max_wh`/`soc_e3`/`range_km` values in `evroute.conf` are sent only with the debug switch `test_values=1`.

| File | What it is |
|---|---|
| `evroute_core.c/.h` | Pure message building: rewrites the outgoing Identify (0x1D01) by merging 0xA101 into 0x0006 and 0xA100/0xA102 into 0x0007, then appends VehicleInformation (0x14) and VehicleStatus (0x15) with component IDs no other component uses. Also builds 0xA101 VehicleStatusUpdate. No I/O. |
| `test_evroute_core.c`, `test_evroute_hook.c`, `test.sh` | Host unit tests under ASan/UBSan, of the core and of the hook with iAP2 replaced by stubs. Covers keeping route guidance, no duplicate lists, idempotence, ID collisions, malformed input and bounds. |
| `evroute.c` | The hook in `dio_manager`. Hooks `deployMessage` (Identify rewrite, 0xA101 sends) and `sendToSession` (watches for 0xA100/0xA102, 0x1D02/0x1D03). Fail-open. Logs to `/mnt/ota/modkit/Logs/evroute-runtime.log`. |
| `test_charge.sh`, `test_charge_replay.c`, `testdata/` | Replays the real cold DC charge through the recorder and the curve code, and compares predicted with measured minutes. Needs Java and ECJ for the recorder part. |
| `build.sh` | Runs the tests, then cross-compiles with the QNX 6.5 armv7 Docker image (same as `src/altscreen/build.sh`). |
| `evroute.conf.example` | Config: `identify=1 status=0` for the phase 2a go/no-go test. |
| `evroute_charging.json`, `evroute_consumption.json` | Static e-tron 55 contracts (model IDs 12582922/12582921), sent only while there is no live data (`test_values=1`). With live data `evroute.so` builds both itself. The values in these files are rough and unvalidated. |

The `dio_manager` wrapper preloads `evroute.so` last, after `altscreen.so` and `dio_cluster.so`, and only when `evroute.so` and `evroute.conf` are both installed. `modkit/Mods/EvRoute` is a separate ModKit mod: with `ev_routing=1` it copies `evroute.so` (built by `build.sh`), `evroute.conf` and the contracts into `/mnt/app/eso/bin/apps/cluster/`; without it, or with `uninstall.txt` in `Mods/EvRoute/`, it removes exactly those files.

**Reading the result after a drive.** Re-insert the card. `Logs/evroute-runtime.log` shows:
- `IDENTIFY: N -> M bytes`: the rewrite happened.
- `IdentificationAccepted` / `IdentificationRejected`: what iOS answered. On a rejection the rejected parameters are logged.
- `0xA100 StartVehicleStatusUpdates`: **go**. iOS took the e-tron as an EV.
- `0xA101 sent`: what Apple Maps got, one line a minute. `live=31` means state of charge and `max_wh` come from the car's energy and full energy, `live=15` that they come from `currentChargeLevel`. `max_wh` should stay near the car's usable energy (about 76 kWh on an e-tron 55).

## Charging curve by temperature

Apple Maps gets the charge power at 0, 10 .. 100 % state of charge. `evroute.so` builds that curve from the outside temperature and, later, from the car's own DC charges. Not yet run in a car. Nobody has confirmed yet that Apple Maps uses this curve in this car.

**Starting curves** (kW), for the e-tron 55. Other cars need their own (they are in `evroute_core.c`); `dc_max_w` only caps them.

| State of charge | 0 % | 10 % | 20 % | 30 % | 40 % | 50 % | 60 % | 70 % | 80 % | 90 % | 100 % |
|---|---|---|---|---|---|---|---|---|---|---|---|
| cold, 0 °C / 32 °F | 60 | 60 | 60 | 60 | 60 | 60 | 69 | 63 | 43 | 29 | 15 |
| mid, 10 °C / 50 °F | 80 | 105 | 105 | 105 | 105 | 105 | 109.5 | 106.5 | 76.5 | 52 | 32.5 |
| warm, 20 °C / 68 °F | 100 | 150 | 150 | 150 | 150 | 150 | 150 | 150 | 110 | 75 | 50 |

- **Measured:** cold from 55 to 90 % comes from one real DC charge at about 32 °F, which took 33 min (the old fixed 150 kW curve predicted 14 min).
- **Assumed:** the rest of the cold curve is a guess. The warm curve is based on Audi's 150 kW claim and the owner's summer charging speeds. The mid curve is the mean of the two.
- Between 0, 10 and 20 °C the power is interpolated. Below 0 and above 20 °C the cold or warm curve holds. Without a temperature the mid curve is used.
- The curve is held. It is picked again after a new `0xA100` (new CarPlay connection), when a temperature arrives for the first time, or when it has moved by 8 °C.
- Outside temperature comes from the car through `DSICarKombi` (`outside_temp.value` / `.state` in `/tmp/evdata`). This is not yet confirmed on MH2p. If nothing arrives, the mid curve is used.
- `charge_curve=cold` or `warm` in `evroute.conf` acts as if it were 0 or 20 °C outside. The default is `auto`.

**Learning.** The HMI's `EvChargeRecorder` writes one line to `/mnt/ota/modkit/Logs/evcharge.log` for each 5 % step of a DC charge. AC charges are not recorded. Charging is recorded only while the MMI is on. `evroute.so` reads the file after each new `0xA100`:

- Charges are sorted by temperature: below 5 °C (41 °F) cold, 5 to 15 °C mid (also when there was no temperature), above 15 °C (59 °F) warm.
- Steps where the charger set the limit are left out: 3 or more in a row with flat current (or flat power) below 100 kW. The rest of that charge counts. A charger that holds the car back at 100 kW or more, or a stop with only 2 such steps, is not recognised.
- A step counts once 2 charges in that range have it. The upper median of the newest 8 is used.
- A curve point needs the steps on both sides of it (0 % and 100 % need one). Learned points replace the starting curve's points in that range. Where the next range has nothing measured, they hold up to the border (5 or 15 °C), so charges at 4 °C do correct the curve at 4 °C.
- `charge_learn=0` ignores the file.

**Lines and files.**

- `charging curve: mode=auto temp_c=0.5 sessions cold=2 mid=0 warm=1 limited=0 kW: ...` in `evroute-runtime.log`: a curve was picked. It shows the usable charges per range, those with charger-limited steps left out, and the 11 values.
- `temp_c=` in the once-a-minute `0xA101 sent` line: the last outside temperature, or `none`.
- `charge_curve=... unknown, using auto`: a typo in `evroute.conf`.
- `C1,<session>,<step 0..19>,<avg W>,<seconds>,<temp °C|NA>,<max Wh>,<avg A|NA>,<unix time>` in `evcharge.log`: one step (step k is 5k to 5k+5 %). The last step of a charge is written if no more than 1 point is missing: the car stops at "80 %" with about 79 % by energy.
- `E1,<session>,<unix time>` in `evcharge.log`: that charge ended.

**Reset.** Delete `/mnt/ota/modkit/Logs/evcharge.log` and, if it is there, `evcharge.log.old` on the unit; it applies from the next CarPlay connection. Deleting the copy on the card does not do this. Without a shell, set `charge_learn=0` instead. Each card insert overwrites `evroute.conf`, but the learned data is in `Logs` and stays.

**Rebuilding the HMI classes.** `modkit/build_ev_feed.sh` rebuilds just `EvDataFeed` and `EvChargeRecorder`, without the unit's stock classes.

## Notes from drives

**Why not `currentChargeLevel`.** On a US e-tron 55 (P2711, beta 7, 2026-12-25) it stayed at 80 for 67 minutes of driving, then at 25 for 22 minutes. Each new value came within two seconds of the car's charging profiles and timers being read, so probably when its Charging screen was opened. `max_wh` was energy / charge level, so it shrank to 27.8 kWh, and its average needed about five minutes to recover after a new value. Apple Maps showed 15 % on arrival 3 miles before the car arrived with 7 %. `updateRDEnergyRange` kept coming all the way, and energy / full energy was within 1.3 points of every charge level that was new. That drive replayed through the old and the new code gives 15 % and 8 % at that point.

**Range in miles or km.** `currentRangeUnit` is 1 on both US cars seen so far, but the range is miles on one (P2711) and km on the other (P2873). Taken as km on the first, Apple Maps got 39 km for 39 miles. The car's range with a full battery (`updateRDMaxRange1`) is miles on both, so range / state of charge against it tells them apart.
