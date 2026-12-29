# evroute: Apple Maps EV routing over iAP2 (Audi MH2p)

**Trial, off by default.** Switch it on with `ev_routing=1` in `Mods/ClusterIntegration/settings.txt`, with `Mods/EvRoute` on the card; `ev_routing=0` (or removing the key) takes it off at the next insert. Developed and verified on a 2019 e-tron (US, `MH2p_US_AUG35_P2873`). Plan, evidence and phases: [docs/ev-routing/PLAN.md](../../docs/ev-routing/PLAN.md) (issue numbers there refer to andy83-projects/mh2p-cluster).

`evroute.conf` carries the e-tron 55's values (name, CCS 150 kW, AC 11 kW); other EVs need their own. The live values (SOC, energy, range, the car's consumption model, auxiliary power) come from the car through `EvDataFeed`; the charging curve is still a placeholder. State of charge and usable energy are the car's own energy and full energy (`updateRDEnergyRange`), not `currentChargeLevel`: that one can stay unsent for an hour (see below), and is only used when the energies are not valid. `0xA101` only goes out once live SOC and range have been read, and stops while `/tmp/evdata` is missing, unreadable or older than 3 × `interval_s` (30 s by default; `EvDataFeed` rewrites it on every change and at least every `interval_s` as a heartbeat; `live_max_age_s` can raise the limit). The static `max_wh`/`soc_e3`/`range_km` values in `evroute.conf` are sent only with the debug switch `test_values=1`.

| File | What it is |
|---|---|
| `evroute_core.c/.h` | Pure message building: rewrites the outgoing Identify (0x1D01) by merging 0xA101 into 0x0006 and 0xA100/0xA102 into 0x0007, then appends VehicleInformation (0x14) and VehicleStatus (0x15) with component IDs no other component uses. Also builds 0xA101 VehicleStatusUpdate. No I/O. |
| `test_evroute_core.c`, `test.sh` | Host unit tests under ASan/UBSan. Covers keeping route guidance, no duplicate lists, idempotence, ID collisions, malformed input and bounds. |
| `evroute.c` | The hook in `dio_manager`. Hooks `deployMessage` (Identify rewrite, 0xA101 sends) and `sendToSession` (watches for 0xA100/0xA102, 0x1D02/0x1D03). Fail-open. Logs to `/mnt/ota/modkit/Logs/evroute-runtime.log`. |
| `build.sh` | Runs the tests, then cross-compiles with the QNX 6.5 armv7 Docker image (same as `src/altscreen/build.sh`). |
| `evroute.conf.example` | Config: `identify=1 status=0` for the phase 2a go/no-go test. |
| `evroute_charging.json`, `evroute_consumption.json` | **Placeholder** e-tron 55 contracts (model IDs 12582922/12582921). The charging curve is a rough public-knowledge shape, and consumption is the E-GMP reference values scaled by about 1.25. Unvalidated; phase 5 calibrates them. |

The `dio_manager` wrapper preloads `evroute.so` last, after `altscreen.so` and `dio_cluster.so`, and only when `evroute.so` and `evroute.conf` are both installed. `modkit/Mods/EvRoute` is a separate ModKit mod: with `ev_routing=1` it copies `evroute.so` (built by `build.sh`), `evroute.conf` and the contracts into `/mnt/app/eso/bin/apps/cluster/`; without it, or with `uninstall.txt` in `Mods/EvRoute/`, it removes exactly those files.

**Reading the result after a drive.** Re-insert the card. `Logs/evroute-runtime.log` shows:
- `IDENTIFY: N -> M bytes`: the rewrite happened.
- `IdentificationAccepted` / `IdentificationRejected`: what iOS answered. On a rejection the rejected parameters are logged.
- `0xA100 StartVehicleStatusUpdates`: **go**. iOS took the e-tron as an EV.
- `0xA101 sent`: what Apple Maps got, one line a minute. `live=31` means state of charge and `max_wh` come from the car's energy and full energy, `live=15` that they come from `currentChargeLevel`. `max_wh` should stay near the car's usable energy (about 76 kWh on an e-tron 55).

**Why not `currentChargeLevel`.** On a US e-tron 55 (P2711, beta 7, 2026-12-25) it stayed at 80 for 67 minutes of driving, then at 25 for 22 minutes. Each new value came within two seconds of the car's charging profiles and timers being read, so probably when its Charging screen was opened. `max_wh` was energy / charge level, so it shrank to 27.8 kWh, and its average needed about five minutes to recover after a new value. Apple Maps showed 15 % on arrival 3 miles before the car arrived with 7 %. `updateRDEnergyRange` kept coming all the way, and energy / full energy was within 1.3 points of every charge level that was new. That drive replayed through the old and the new code gives 15 % and 8 % at that point.

**Range in miles or km.** `currentRangeUnit` is 1 on both US cars seen so far, but the range is miles on one (P2711) and km on the other (P2873). Taken as km on the first, Apple Maps got 39 km for 39 miles. The car's range with a full battery (`updateRDMaxRange1`) is miles on both, so range / state of charge against it tells them apart.
