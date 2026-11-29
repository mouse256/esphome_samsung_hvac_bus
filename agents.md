# agents.md — working notes: warmtepomp-f1f2 (Samsung heat pump, NonNASA bus)

Analysis of how this repo works + findings from `warmtepomp-f1f2-logs.txt` (2304 RECV packets,
21:11:24 → 21:15:46, unit idle the whole time). Written 2026-11; log file is in repo root.

## How the project works

```
ESP32 UART (9600 8E1 on F1/F2, optional flow_control_pin)
  → samsung_ac.cpp            byte stream → process_data()
  → protocol.cpp              frame: 0x32 ... 0x34, 14 bytes, XOR checksum over bytes 1..11
                                auto-detect: NonNASA = 2-hex-digit addresses, NASA = "xx.yy"
  → protocol_non_nasa.cpp     NonNasaDataPacket::decode(): switch on cmd byte (data[3]);
                                known cmds → struct, unknown → raw hex (logged if
                                debug_log_undefined_messages: true)
  → process_non_nasa_packet() decoded fields → MessageTarget::set_*()
  → samsung_ac.h/.device      execute_if_device_exists(address) → publish to ESPHome entities
```

Extension points:
- `protocol_non_nasa.h`: `NonNasaCommand` enum + per-command struct + union in `NonNasaDataPacket`.
- `NonNasaDataPacket::decode()`: one `case` per command = byte layout definition.
- `process_non_nasa_packet()`: which fields get published via `target->set_*` /
  `set_custom_sensor(address, message_number, value)`.
- `__init__.py`: YAML schema; `custom_sensor: - message: 0x....` maps to
  `add_custom_sensor(message, sensor)` → `custom_sensor_map` per device. Non-NASA CmdF0
  already publishes custom message numbers 0xF004–0xF008.
- Temperature encoding (`Temperature::decode`): °C = raw − 55; bit7 set → °F (raw − 128 − 59…).
- Non-NASA control: register controller (d1→c8), request_control 0xC6 c8→d0, ack 0x54,
  control frames via NonNasaRequest::encode (0xB0/0x20 family).

## What the heatpump's bus looks like (from the logdump)

Bus participants: `c8` = outdoor unit, `00` = indoor/hydro unit. `de`/`ad`/`f0` are only ever
destinations (polls/broadcasts c7→de, d1→ad, 86→f0) — those devices never transmit in the log.
Cycle ≈ every 250 ms: c8 sends c7/86/d1, indoor 00 replies with a rotating command.

| cmd | flow | n | status in current code |
|---|---|---|---|
| 0x20 | 00→c8 | 66 | decoded+published: room/target/pipe temps, power, mode, fan, wind |
| 0xC0 | c8→00 | 29 | decoded (op mode, 4-way valve, hot-gas bypass, compressor, fan, outdoor/discharge/condenser temps) — only outdoor temp published |
| 0xC1 | c8→00 | 29 | decoded (sump temp) — NOT published |
| 0xF0 | c8→00 | 28 | published: error_code + custom 0xF004 (defrost), 0xF005/6/7 (inverter order/target/current freq Hz), 0xF008 (BLDC fan) |
| 0xF1 | c8→00 | 28 | decoded (EEV A–D) — NOT published |
| 0xF3 | c8→00 | 28 | decoded (inverter max freq, capacity req kW, current A, voltage V, power W) — NOT published |
| 0x8D | — | 0 | power/energy cmd — this unit never sends it → outdoor_instantaneous_power / cumulative_energy / current / voltage stay unpublished |
| 0x1a 0x1b 0x1c 0x1d 0x21 0x40 | 00→c8 | 66 ea | raw only; 0x1d looks like an indexed parameter dump (byte0 = rolling index 05,06,…, 16-bit value in bytes 2–3) |
| 0x80 0x82 0x88 0x89 0xc2 0xc3 0xc5 0xcf 0xf4 0xf5 0xf8 | c8→00 | ~29 ea | raw only (mostly constant while idle; f4/f5/f8/82 vary) |
| 0xc7 0xd1 0x86 | c8→de/ad/f0 | ~460 ea | raw only — keepalive/registration/polls |

Idle-state observations: Cmd20 always `power:0, mode:00, target 30°C, room 20°C, pipe_in 40°C`;
CmdC0 `ou_operation_mode:88, compressor:0, outdoor 8°C, discharge 31°C`; F3 inverter 0 Hz / 0 W.

## Viability of extending

Viable. Frame handling is generic; per-command decode is a switch; raw hex of all unknown
commands is already in the log (debug_log_undefined_messages: true was on), so byte layouts
can be reverse-engineered from the logdump, cross-checked with known values (temps use
raw−55). Community reference for NonNASA framing: DannyDeGaspari/Samsung-HVAC-buscontrol
(linked from docs_src/wiki).

### Suggested phases
1. (code, trivial) Publish already-decoded-but-dropped fields in `process_non_nasa_packet()`:
   C0 discharge/condenser temps + compressor/valve/fan bits + op mode, C1 sump temp,
   F1 EEV steps, F3 inverter current/voltage/power — via existing setters or custom_sensor
   message numbers (e.g. 0xF3xx).
2. (code, main work) Decode raw commands seen on this unit: indoor 0x1a/0x1b/0x1c/0x1d/0x21/0x40
   and outdoor 0x80/0x82/0x88/0x89/0xc2/0xc3/0xc5/0xcf/0xf4/0xf5/0xf8. Add enum + struct +
   decode case + publish calls, following the existing Cmd20/C0/F0 pattern.
3. (optional) Control of heat-pump-specific functions (DHW target etc.) via NonNasaRequest.

### Additional input needed
- Logs while the unit is actively heating / doing DHW / defrosting (idle log has static bytes,
  can't distinguish temp from counter).
- Ground truth from the Samsung wired controller / SNET Pro at the same time to label bytes.
- The device's `esphome.yaml` (was missing from repo; user added it — see below).
- Which sensors the user actually misses, and whether control is wanted.

## DHW-on log: warmtepomp-f1f2-logs-dhw-on.txt (20:30:24 → 20:33:18, ~3 min, DHW active)

Same command set as the idle log. Decoded commands now show the running state:
- Cmd20: pipe_out 52–53 °C (was 26–27 idle), power still 0, mode 00
- CmdC0: op_mode 0x88→**0x8a**, 4-way valve 0→**1**, compressor 0→**1**, discharge 31→**59–60 °C**, condenser mid 8–9→**5 °C**
- CmdC1: sump 38–39→**55 °C**
- CmdF0: inverter freqs 0→**36 Hz**, BLDC fan 0→1
- CmdF1: EEV_B 0→**8960–9216**, EEV_A=126, EEV_D=160
- CmdF3: capacity req **5.1 kW**, current **6.0 A**, voltage **~300 V**, power **~180 W**

### Implemented (Tier 1 — was decoded but not published; verified by test/main_test_non_nasa_dhw.cpp, ALL PASS)

`process_non_nasa_packet()` in protocol_non_nasa.cpp now publishes:
- CmdC0 → custom 0xC001 op mode, 0xC002 4-way valve, 0xC003 hot-gas bypass, 0xC004 compressor,
  0xC005 AC fan, 0xC006 discharge temp, 0xC007 condenser mid temp (outdoor temp was already published)
- CmdC1 → 0xC101 sump temp
- CmdF1 → 0xF101–0xF104 EEV A–D
- CmdF3 → `outdoor_instantaneous_power` / `outdoor_current` / `outdoor_voltage` /
  `outdoor_cumulative_energy` (same handling as Cmd8D, incl. trapezoidal energy integration)
  + custom 0xF301 max freq, 0xF302 capacity requirement kW

esphome.yaml updated: power/energy/current/voltage re-enabled on "c8" (fed by CmdF3 now),
custom_sensor entries for all the above added.

### Tier 2 candidates in still-raw commands (need ground truth to label — see "additional input")

- `c8->00 82`: b1/b2 = 0x00 idle → **0x24 (36) during DHW** = inverter frequency (corroborates F0)
- `c8->00 89`: b4 = 0x13 (19) idle → **0x16–0x19 (22–25) DHW** — candidate DHW tank temp if ×2 → 44–50 °C
- `c8->00 80`: b1 = 0 idle → **0x02 DHW** — mode/activity flag candidate
- `c8->00 c3`: b3 = 0 idle → **0x3f DHW** — flag candidate
- `00->c8 1a`: b2 = 0x10 idle → **0xf8 DHW** — flag candidate
- `00->c8 1d`: rolling indexed dump (b0 = index, b1 = page 7/8/11/12/15/19…, b2b3 = int16 LE value,
  b4 = small field); b1=11 page shows values rising 195→255 over ~80 s — possibly a temperature
  in some scaled encoding; unlabeled
- `00->c8 21`: b3 rotates 0–8 with 4 varying bytes per record — possibly a 9-entry error/status history
- `c8->00 f4/f5/f8`: f5 b6 = 0x3d (61) during DHW ≈ condenser/outdoor temp raw+55; f4 b2 149–153, b5 29–31

## Heating-on log: warmtepomp-f1f2-logs-heating-on.txt (09:47:52 → 09:53:40 UTC ≈ 10:47–10:53 local)

Ground truth from the unit's display at ~10:51 local (≈09:51 UTC): water outlet **28.1 °C**,
DHW tank **45.1 °C**, room **23.5 °C**, outdoor **0.0 °C**.

### SOLVED: Cmd1C (00→c8) carries exactly these, as 4× big-endian int16 in 0.1 °C
Frame `00 eb 01 19 01 19 01 c3` @09:51:11 → room 23.5 ✓, water outlet 28.1 ✓, water temp 2 28.1,
tank 45.1 ✓. Implemented as `NonNasaCommand1C` (decode + to_string + publish as custom
sensors **0x1C01 room, 0x1C02 water outlet, 0x1C03 water temp 2, 0x1C04 DHW tank**), YAML added
under device "00". Verified in test/main_test_non_nasa_dhw.cpp (ALL PASS).

### SOLVED: negative temperature wrap bug
CmdC0 condenser mid showed 245–248 °C in the heating log (outdoor 0 °C) — raw byte 0x2e must be
read as int8: **−9 °C**, not 247. Fixed in `Temperature::to_celsius()` (unwrap via raw byte);
to_string uses it too. Affects all NonNASA temps in cold weather. Test: C0_NEG frame → 0xC007 = −9.

### Other observations in the heating log
- Cmd20 room_temp reads 20 °C (integer, raw−55) while the display/1C say 23.5 — Cmd20's room
  byte appears stale/coarse on this unit; 0x1C01 is the accurate room temp (published separately
  to avoid flapping with Cmd20).
- Cmd1B (00→c8) as BE u16/10: [32.0 const (likely heating water target), 23.5 room ✓,
  23.6–23.8, 42.6–43.3 drifting]. In the DHW log 1b was [49.0, 24.8, 44.2, 52.7] — b6b7 ≈ pipe_out
  52–53, b4b5 ≈ tank. So 1b ≈ [target?, room, tank/room2, water/pipe] but field roles shift
  between modes — not published yet, only 1C is trusted.
- Cmd1D: rolling indexed dump (b0 index wraps, b1 page, b2b3 int16 LE value, b4 small field);
  page 0x13 values rose 15.0→16.8 °C during the log. Not decoded — low priority now that 1C
  covers the key temps.
- Cmd21: b3 rotates 0–8, 9 sub-records (likely error/status history). Not decoded.
- c8→00 82: b1=b2=b3=0x38=56 = inverter freq 56 Hz during heating (corroborates F0 0xF007).
- c8→00 89: b2=b3 0x21–0x25 (33–37) — unverified (earlier guess "tank×2" wrong; tank is in 1C).
- c8→00 f5 b6 = 0x46/0x3d ≈ condenser/outdoor temp raw+55.

### FIXED: CmdF3 power was 10× too low
F3 reports current in 0.1 A units (data[8]/10 = **amperes**, e.g. 6.9 A) and voltage = DC link
(data[9]×2 ≈ 300 V), so real power = I×V ≈ **2 kW** while heating — matching the user's own
~1700 W measurement (indoor+outdoor; PF<1 explains the difference) and the 5.1 kW capacity
requirement. The decode formula had a spurious `* 0.1f` (copied from Cmd8D, whose raw current
is in 0.01 A units and is compensated by the YAML filter). Removed for CmdF3 only; Cmd8D
untouched. Also: `outdoor_current` in esphome.yaml now uses `filters: []` because the schema's
default `multiply: 0.1` is only correct for Cmd8D units. Test updated: F3 6.0 A × 304 V → 1824 W
(ALL PASS). Cumulative energy now integrates the corrected power.

### Power factor (CmdC3) and indoor-unit power
- **CmdC3 (c8→00) payload byte 3 = inverter power factor in %**: 0 idle, 63 (0.63) DHW @36 Hz,
  86 (0.86) heating @56 Hz. Cross-check vs wall meter: F3 DC power 2040 W × 0.86 ≈ 1755 W ≈ the
  user's ~1700 W total measurement. Implemented: `NonNasaCommandC3`, published as custom
  **0xC301 = PF (0..1)**; CmdF3 additionally publishes **0xF303 = estimated AC input power =
  I×V × PF**. Tests pass (1824 W × 0.86 = 1568.64 W asserted).
- **No indoor-unit power measurement exists on this bus**: indoor (00→c8) sends only
  1a/1b/1c/1d/21/40 — temps/status, no power field found. The dominant load is the outdoor
  inverter (F3); indoor consumers (circulation pump, electronics, possible backup heater) are
  not reported separately. For whole-system power use a wall meter; the component's sensors
  cover the outdoor unit only. (PF note: V_dc×I_dc is DC-link real power; AC real power ≈ that
  divided by rectifier efficiency, but empirically ×PF matches the wall meter here, hence 0xF303.)

## esphome.yaml fix (done)

User's config only declared `address: "00"` (no entities) and `"c8"` with NASA-oriented sensors.
Fixed to publish everything the current code already emits on this bus:
- device "00": climate, room_temperature, target_temperature, power, mode,
  indoor_eva_in/out_temperature (all fed by Cmd20).
- device "c8": outdoor_temperature (CmdC0), error_code (CmdF0), custom_sensor entries
  0xF004 (binary defrost), 0xF005/0xF006/0xF007 (Hz), 0xF008 (binary fan).
- Commented out: outdoor_operation_odu_mode / heatcool text sensors (NASA-only 0x8001/0x8003,
  never fired on NonNASA) and outdoor_instantaneous_power / cumulative_energy / current /
  voltage (need Cmd8D, which this unit never sends; inverter power arrives via CmdF3 but is
  not published yet — phase 1 above).
