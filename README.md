# Syringe Pump Test Bench — Software Development Document

**Version:** 1.0
**Date:** 2026-02-03
**Status:** Phase 1 Complete — Single-Pump Prototype
**Source Design Doc:** `syringe_pump_testbench_design.md`

---

## 1. Scope

This document covers the firmware and software deliverables for the 5-channel syringe pump test bench. It tracks what is implemented, what is tested, and what remains. Hardware design, BOM, and mechanical assembly are covered in the parent design document.

---

## 2. Implementation Status

| Phase | Description | Status |
|-------|-------------|--------|
| 1 | Single-pump prototype — TMC2209 + serial control | **Complete** |
| 2 | Multi-pump hardware + addressing | Pending | 
| 3 | WiFi web interface + WebSocket | Pending | 
| 4 | Clog detection algorithm | Pending | 
| 5 | Data logging, SD card, CSV export | Pending | 

---

## 3. Current Firmware — `esp32s3_tmc2209_pump_1.ino`

### 3.1 Target Platform

| Parameter | Value |
|-----------|-------|
| Board | ESP32-S3 Dev Module |
| USB CDC On Boot | Enabled |
| Flash | 4 MB (32 Mb) |
| Partition Scheme | Default 4MB with SPIFFS (1.2MB APP / 1.5MB SPIFFS) |

### 3.2 Pin Mapping

| Signal | GPIO | Notes |
|--------|------|-------|
| STEP | 12 | Driver 1 step pulse |
| DIR | 13 | Driver 1 direction |
| EN | 4 | Active-LOW, shared across all drivers |
| UART TX | 17 | Shared UART bus to TMC2209 PDN_UART (via 1kΩ) |
| UART RX | 16 | Shared UART bus from TMC2209 PDN_UART (direct) |

### 3.3 TMC2209 Configuration

| Parameter | Value | Notes |
|-----------|-------|-------|
| UART Baud | 115200 | Serial2 hardware UART |
| Driver Address | 0b00 | MS1=GND, MS2=GND |
| Sense Resistor | 0.11 Ω | TMC2209 V3.0 default |
| RMS Current | 800 mA | Adjust per motor datasheet |
| Microsteps | 54 | Non-standard; verified empirically |
| StealthChop | Enabled | Silent stepping |
| CoolStep | Enabled | Automatic current reduction at low load |

> **Note:** The design document lists 9600 baud and 16 microsteps as defaults. The actual firmware uses 115200 baud and 54 microsteps based on driver behaviour observed during commissioning.

### 3.4 Calibration

| Parameter | Design Estimate | Firmware Value | Source |
|-----------|-----------------|----------------|--------|
| Steps/mL | 9,692 | **45,800** (`11450 × 4`) | Empirical bench calibration |
| Syringe ID | 14.5 mm (10 mL Luer-Lock) | — | Per BOM |
| Lead Screw Pitch | 2 mm (T8) | — | Per BOM |

The `STEPS_PER_ML` value was determined by dispensing a known volume and measuring actual output. The large deviation from the theoretical value (×4.7) is consistent with the non-standard microstepping setting (54 vs 16).

### 3.5 Serial Command Interface

All control is currently via USB Serial (115200 baud).

| Command | Syntax | Action |
|---------|--------|--------|
| Start fill | `start fill <mL/min>` | Run pump forward at target rate |
| Start discharge | `start discharge <mL/min>` | Run pump reverse at target rate |
| Stop | `stop` | Halt stepping, hold position |
| Status | `status` | Print running state, direction, flow rate, volume, step interval |
| Reset | `reset` | Zero the volume counter |
| Help | `help` | List all commands |

### 3.6 Stepping Implementation

Flow rate is converted to a fixed toggle interval on the STEP pin:

```
steps/sec  = (mL/min × STEPS_PER_ML) / 60
interval   = 500,000 µs / steps/sec      (half-period for HIGH/LOW toggle)
```

- Minimum toggle interval enforced: **2 µs**
- Volume is accumulated every 1 s using `flow_rate × elapsed_time`, not step counting. This means the reported volume tracks the *commanded* rate, not actual dispensed volume.

### 3.7 What Is Not Yet Implemented

The following features from the design document are absent in the current firmware:

- Multi-pump control (only Driver 1 is addressed)
- WiFi / AsyncWebServer / WebSocket
- SPIFFS web UI
- TMC2209 current readback (CS_ACTUAL / SG_RESULT registers are not polled)
- Clog detection algorithm
- SD card data logging
- Emergency stop GPIO handler
- Watchdog timer
- Over-travel / end-stop handling
- Pressure sensor ADC reads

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

Test 2 is on-target. The systematic under-delivery in Test 1 was resolved between runs — the change that fixed it should be documented before moving to multi-pump.

### 4.4 Analysis Notes

- Volume tracking in firmware accumulates based on commanded flow rate, not sensor feedback. The sensor data here is the ground truth; firmware volume will diverge whenever the actual rate deviates from the set-point (as seen in Test 1).
- Sensor noise (Std Dev ~0.16–0.19 mL/min at 2 mL/min) sets a practical floor on the CV achievable by this sensor at this flow rate.

---

## 5. Planned Software Work

### 5.1 Phase 2 — Multi-Pump Addressing

- Extend pin map for Drivers 2–5 (STEP/DIR per design doc)
- Implement per-driver address selection (MS1/MS2 truth table)
- Resolve Driver 5 address conflict (see design doc §UART Addressing); consider second UART or software serial
- Verify UART communication with all 5 drivers sequentially

### 5.2 Phase 3 — Web Interface

- Serve `index.html` from SPIFFS
- AsyncWebServer for HTTP; WebSocketsServer for real-time push at 10 Hz
- Dashboard: per-pump flow rate input, start/stop, current display, volume counter, status badge
- Chart.js graphs for current and flow history
- Emergency-stop-all button

### 5.3 Phase 4 — Clog Detection

- Poll CS_ACTUAL register via UART at 100 ms intervals
- Compute moving-average baseline current per channel
- Flag clog when current exceeds baseline + 2σ for N consecutive samples
- Flag leak when current drops below baseline − 20% sustained
- Generate WebSocket alert; optionally auto-stop affected channel
- Tune thresholds against artificial-clog bench tests (pinch tubing)

### 5.4 Phase 5 — Logging & Hardening

- SD card write: timestamped CSV (epoch, flow_rate, current, volume, status)
- Export endpoint on web interface
- Replace commanded-volume accumulation with step-counted volume
- Add watchdog timer
- Add emergency-stop GPIO interrupt handler
- Pressure sensor ADC reads (if hardware fitted)

---

## 6. Key Discrepancies — Design Doc vs Firmware

| Item | Design Doc | Actual Firmware | Action |
|------|------------|-----------------|--------|
| UART baud | 9600 | 115200 | Update design doc |
| Microsteps | 16 | 54 | Update design doc; document why |
| Steps/mL | 9,692 (calc) | 45,800 (empirical) | Correct; recalc is consistent with 54 microsteps |
| Volume tracking | Step-counted | Time × commanded rate | Tracked as Phase 5 item |
| Current readback | Polled every 100 ms | Not implemented | Phase 4 |

---

## 7. Libraries

| Library | Purpose | Source |
|---------|---------|--------|
| TMC2209 | UART driver communication | Arduino Library Manager |
| (future) AccelStepper | Smooth motion profiles | Arduino Library Manager |
| (future) AsyncWebServer | HTTP server | Arduino Library Manager |
| (future) WebSocketsServer | Real-time push | Arduino Library Manager |
| (future) ArduinoJson | JSON command/response | Arduino Library Manager |
| (future) SPIFFS | Web UI file serving | ESP32 core |

> The current firmware does **not** use AccelStepper. Stepping is a bare GPIO toggle loop. AccelStepper (or equivalent) will be needed in later phases if ramp-up/ramp-down profiles are required.

---

## 8. References

- Parent design document: `syringe_pump_testbench_design.md`
- Firmware source: `esp32s3_tmc2209_pump_1/esp32s3_tmc2209_pump_1.ino`
- Test data: `260203-11:00-Test-2mL/min.edf`, `260203-11:50-Test-2mL.edf`
- TMC2209 datasheet: https://www.trinamic.com/products/integrated-circuits/details/tmc2209-la/
- TMCStepper Arduino library: https://github.com/teemuatlut/TMCStepper
