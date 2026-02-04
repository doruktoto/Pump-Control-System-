# Syringe Pump Test Bench — Software Development Document

**Version:** 1.1
**Date:** 2026-02-04
**Status:** Phase 2 Complete — 5-Channel Serial Control
**Source Design Doc:** `syringe_pump_testbench_design.md`

---

## 1. Scope

This document covers the firmware and software deliverables for the 5-channel syringe pump test bench. It tracks what is implemented, what is tested, and what remains. Hardware design, BOM, and mechanical assembly are covered in the parent design document.

---

## 2. Implementation Status

| Phase | Description | Status |
|-------|-------------|--------|
| 1 | Single-pump prototype — TMC2209 + serial control | **Complete** |
| 2 | Multi-pump serial control (5 channels, step/dir) | **Complete** |
| 3 | WiFi web interface + WebSocket | Pending |
| 4 | Clog detection via external current sensor | Pending |
| 5 | Data logging, SD card, CSV export, sensor integration | Pending |

---

## 3. Current Firmware — `src/main_pump.ino`

### 3.1 Target Platform

| Parameter | Value |
|-----------|-------|
| Board | ESP32-S3 Dev Module |
| USB CDC On Boot | Enabled |
| Flash | 4 MB (32 Mb) |
| Partition Scheme | Default 4MB with SPIFFS (1.2MB APP / 1.5MB SPIFFS) |

### 3.2 Pin Mapping

All five TMC2209 drivers are in step/dir mode. EN is shared; each driver has its own STEP and DIR line.

| Signal | GPIO | Notes |
|--------|------|-------|
| STEP 1 | 12 | Driver 1 step pulse |
| DIR 1 | 13 | Driver 1 direction |
| STEP 2 | 14 | Driver 2 step pulse |
| DIR 2 | 15 | Driver 2 direction |
| STEP 3 | 10 | Driver 3 step pulse |
| DIR 3 | 11 | Driver 3 direction |
| STEP 4 | 9 | Driver 4 step pulse |
| DIR 4 | 3 | Driver 4 direction |
| STEP 5 | 6 | Driver 5 step pulse |
| DIR 5 | 5 | Driver 5 direction |
| EN | 4 | Active-LOW, shared across all drivers |

### 3.3 TMC2209 Configuration

No UART communication is used. Each driver runs in step/dir mode; current and microstepping are set on the driver board hardware.

| Parameter | Value | Notes |
|-----------|-------|-------|
| Sense Resistor | 0.11 Ω | TMC2209 V3.0 default |
| RMS Current | Per driver | Set via VREF trim pot on each driver board |
| Microsteps | 16 | Set via MS1/MS2 pins on each driver |
| StealthChop | Enabled | Default in step/dir mode |

### 3.4 Calibration

| Parameter | Design Estimate | Firmware Value | Source |
|-----------|-----------------|----------------|--------|
| Steps/mL | 9,692 | **22,900** | Empirical bench calibration @ 16 microsteps |
| Syringe ID | 14.5 mm (10 mL Luer-Lock) | — | Per BOM |
| Lead Screw Pitch | 2 mm (T8) | — | Per BOM |

The `STEPS_PER_ML` value was determined by dispensing a known volume and measuring actual output.

### 3.5 Serial Command Interface

All control is via USB Serial (115200 baud). A single command can target one, several, or all pumps simultaneously.

| Command | Syntax | Action |
|---------|--------|--------|
| Start fill | `start fill <pumps> <mL/min>` | Run selected pumps forward at target rate |
| Start discharge | `start discharge <pumps> <mL/min>` | Run selected pumps reverse at target rate |
| Stop | `stop [pumps]` | Halt selected pumps (default: all) |
| Status | `status` | Print state of all 5 pumps |
| Reset | `reset [pumps]` | Zero volume counter(s) (default: all) |
| Help | `help` | List all commands |

`<pumps>` accepts `all`, a single number (`1`–`5`), or a comma-separated list (`1,2,3`).

**Examples:**
```
start fill all 2.0        — fill all pumps at 2 mL/min
start discharge 1,3 1.5   — discharge pumps 1 & 3 at 1.5 mL/min
stop 2                    — stop pump 2 only
stop                      — stop all pumps
reset 1,2                 — zero volume on pumps 1 and 2
```

### 3.6 Stepping Implementation

Flow rate is converted to a fixed toggle interval on each pump's STEP pin:

```
steps/sec  = (mL/min × STEPS_PER_ML) / 60
interval   = 500,000 µs / steps/sec      (half-period for HIGH/LOW toggle)
```

- Minimum toggle interval enforced: **2 µs**
- Volume is accumulated every 1 s per pump using `flow_rate × elapsed_time`. This tracks the *commanded* rate, not actual dispensed volume.

### 3.7 What Is Not Yet Implemented

The following features are absent in the current firmware:

- WiFi / AsyncWebServer / WebSocket
- SPIFFS web UI
- External current sensor integration (per channel)
- Pressure sensor integration
- Clog detection algorithm
- SD card data logging
- Emergency stop GPIO handler
- Watchdog timer
- Over-travel / end-stop handling

---

## 4. Test Results

Tests performed against a **2.000 mL/min** set-point using an SLF3S-1300 flow sensor (10 Hz, serial number 2508001283). Data recorded via Sensirion ControlCenter v1.49.1. Steady-state analysis excludes the first sample (startup transient, typically < 0.2 mL/min).

### 4.1 Test 1 — `260203-11:00-Test-2mL` (min.edf)

| Metric | Value |
|--------|-------|
| Samples (steady-state) | 224 |
| Mean | 1.693 mL/min |
| Median | 1.728 mL/min |
| Std Dev | 0.185 mL/min |
| Bias | −0.307 mL/min (−15.4%) |
| Mean as % of set-point | 84.65% |
| CV | 10.93% |
| 95% range | [1.32, 2.06] mL/min |

### 4.2 Test 2 — `260203-11:50-Test-2mL.edf`

| Metric | Value |
|--------|-------|
| Samples (steady-state) | 285 |
| Mean | 2.008 mL/min |
| Median | 1.998 mL/min |
| Std Dev | 0.164 mL/min |
| Bias | +0.008 mL/min (+0.41%) |
| Mean as % of set-point | 100.41% |
| CV | 8.18% |
| 95% range | [1.69, 2.33] mL/min |

### 4.3 Test-to-Test Delta

| Metric | Test 1 | Test 2 | Change |
|--------|--------|--------|--------|
| Bias | −15.4% | +0.41% | +15.8 pp |
| CV | 10.93% | 8.18% | −2.75 pp |
| Std Dev | 0.185 | 0.164 | −0.021 |

Test 2 is on-target. The systematic under-delivery in Test 1 was resolved between runs — the change that fixed it should be documented.

### 4.4 Analysis Notes

- Volume tracking in firmware accumulates based on commanded flow rate, not sensor feedback. The sensor data here is the ground truth; firmware volume will diverge whenever the actual rate deviates from the set-point (as seen in Test 1).
- Sensor noise (Std Dev ~0.16–0.19 mL/min at 2 mL/min) sets a practical floor on the CV achievable by this sensor at this flow rate.

---

## 5. Planned Software Work

### 5.1 Phase 3 — Web Interface

- Serve `index.html` from SPIFFS
- AsyncWebServer for HTTP; WebSocketsServer for real-time push at 10 Hz
- Dashboard: per-pump flow rate input, start/stop, volume counter, status badge
- Chart.js graphs for flow history
- Emergency-stop-all button

### 5.2 Phase 4 — Clog Detection

- Read motor current via external current sensor (ADC) per channel
- Compute moving-average baseline current per channel
- Flag clog when current exceeds baseline + 2σ for N consecutive samples
- Flag leak when current drops below baseline − 20% sustained
- Auto-stop affected channel on clog
- Tune thresholds against artificial-clog bench tests (pinch tubing)

### 5.3 Phase 5 — Logging, Sensors & Hardening

- **External current sensor** ADC reads (per channel) — required for clog/load monitoring
- **Pressure sensor** ADC reads — flow verification and end-of-stroke detection
- SD card write: timestamped CSV (epoch, flow_rate, current, pressure, volume, status)
- Export endpoint on web interface
- Replace commanded-volume accumulation with step-counted volume
- Add watchdog timer
- Add emergency-stop GPIO interrupt handler

---

## 6. Key Discrepancies — Design Doc vs Firmware

| Item | Design Doc | Actual Firmware | Action |
|------|------------|-----------------|--------|
| Microsteps | 16 | 16 | Resolved |
| Steps/mL | 9,692 (calc) | 22,900 (empirical) | Empirical value in use |
| Volume tracking | Step-counted | Time × commanded rate | Tracked as Phase 5 item |

---

## 7. Libraries

| Library | Purpose | Source |
|---------|---------|--------|
| (future) AccelStepper | Smooth motion profiles | Arduino Library Manager |
| (future) AsyncWebServer | HTTP server | Arduino Library Manager |
| (future) WebSocketsServer | Real-time push | Arduino Library Manager |
| (future) ArduinoJson | JSON command/response | Arduino Library Manager |
| (future) SPIFFS | Web UI file serving | ESP32 core |

> The current firmware does **not** use any external libraries. Stepping is bare GPIO toggle per pump. AccelStepper (or equivalent) will be needed in later phases if ramp-up/ramp-down profiles are required.

---

## 8. References

- Parent design document: `syringe_pump_testbench_design.md`
- Firmware source: `src/main_pump.ino`
- Test data: `260203-11:00-Test-2mL/min.edf`, `260203-11:50-Test-2mL.edf`
- TMC2209 datasheet: https://www.trinamic.com/products/integrated-circuits/details/tmc2209-la/
