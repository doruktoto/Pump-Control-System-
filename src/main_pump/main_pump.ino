// Multi-Pump Syringe Bench — ESP32-S3 + 5× TMC2209
// Based on single-pump working code.  UART setup is attempted but not required;
// motors are driven via step/dir GPIO regardless of UART status.
// All control via USB Serial.  Single command can target any subset of pumps.
//
// Arduino IDE board settings:
//   Board:           ESP32S3 Dev Module
//   USB CDC On Boot: Enabled
//   Flash Size:      4MB (32Mb)
//   Partition:       Default 4MB with spiffs

#include <TMC2209.h>

// ============================================================================
// PIN DEFINITIONS (ESP32-S3)
// ============================================================================
#define NUM_PUMPS  5
#define EN_PIN     4            // Active-LOW, shared across all drivers

//                              Pump:  1   2   3   4   5
static const uint8_t STEP_PINS[] =   {12, 14, 10,  9,  6};
static const uint8_t DIR_PINS[]  =   {13, 15, 11,  3,  5};

#define UART_TX 17              // GPIO17 - UART TX
#define UART_RX 16              // GPIO16 - UART RX

// ============================================================================
// TMC2209 CONFIGURATION
// ============================================================================
#define DRIVER_ADDRESS 0b00     // MS1=GND, MS2=GND
#define R_SENSE 0.11f           // Sense resistor (0.11Ω typical)
#define MOTOR_RMS_CURRENT 800   // Motor RMS current in mA (adjust per motor)
#define MICROSTEPS 16           // Microstepping mode

// ============================================================================
// CALIBRATION
// ============================================================================
#define STEPS_PER_ML  22900     // Empirical @ 16 microsteps

// ============================================================================
// TMC2209 OBJECTS  (UART best-effort; stepping works without it)
// ============================================================================
HardwareSerial & serial_stream = Serial2;
TMC2209 driver;

// ============================================================================
// PER-PUMP STATE
// ============================================================================
struct Pump {
  bool     running        = false;
  bool     direction_fill = true;     // true = fill (fwd), false = discharge (rev)
  float    flow_rate      = 0.0f;     // mL/min
  float    volume         = 0.0f;     // mL accumulated since last reset
  uint32_t step_interval  = 0;        // µs half-period between STEP toggles
  uint32_t last_step_us   = 0;        // micros() at last toggle
  bool     step_high      = false;    // current STEP pin level
  uint32_t last_vol_ms    = 0;        // millis() for volume accumulation
};

Pump pumps[NUM_PUMPS];

// ============================================================================
// SETUP
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== ESP32-S3 Multi-Pump Bench (5 channels) ===\n");

  // --- TMC2209 UART init (best-effort; stepping works without it) ---
  serial_stream.begin(115200, SERIAL_8N1, UART_RX, UART_TX);
  driver.setup(serial_stream, 115200, TMC2209::SERIAL_ADDRESS_0);

  driver.setRunCurrent(MOTOR_RMS_CURRENT);
  driver.setMicrostepsPerStep(MICROSTEPS);
  driver.enableCoolStep();
  driver.enableStealthChop();
  driver.enable();

  delay(100);

  if (driver.isSetupAndCommunicating()) {
    Serial.println("✓ TMC2209 UART OK");
    Serial.print("  Version: 0x");
    Serial.println(driver.getVersion(), HEX);
  } else {
    Serial.println("✗ TMC2209 UART not connected — stepping via GPIO only");
  }

  // --- GPIO init ---
  pinMode(EN_PIN, OUTPUT);
  digitalWrite(EN_PIN, LOW);     // enable all drivers (active-LOW)

  for (int i = 0; i < NUM_PUMPS; i++) {
    pinMode(STEP_PINS[i], OUTPUT);
    pinMode(DIR_PINS[i],  OUTPUT);
    digitalWrite(STEP_PINS[i], LOW);
    digitalWrite(DIR_PINS[i],  LOW);
  }

  Serial.println("\nPin map:");
  Serial.println("  Pump  STEP    DIR");
  for (int i = 0; i < NUM_PUMPS; i++) {
    Serial.printf("   %d    GPIO%-2d  GPIO%d\n", i + 1, STEP_PINS[i], DIR_PINS[i]);
  }
  Serial.println("  EN    GPIO4   (shared, active-LOW)\n");

  print_help();
}

// ============================================================================
// LOOP
// ============================================================================
void loop() {
  for (int i = 0; i < NUM_PUMPS; i++) {
    if (pumps[i].running) {
      do_stepping(i);
      track_volume(i);
    }
  }
  handle_serial_commands();
}

// ============================================================================
// STEPPING
// ============================================================================
void do_stepping(int i) {
  uint32_t now = micros();
  if (now - pumps[i].last_step_us >= pumps[i].step_interval) {
    pumps[i].step_high = !pumps[i].step_high;
    digitalWrite(STEP_PINS[i], pumps[i].step_high);
    pumps[i].last_step_us = now;
  }
}

// ============================================================================
// VOLUME TRACKING  (time × commanded rate, per pump)
// ============================================================================
void track_volume(int i) {
  uint32_t now = millis();
  uint32_t dt  = now - pumps[i].last_vol_ms;
  if (dt >= 1000) {
    pumps[i].volume += (pumps[i].flow_rate / 60.0f) * (dt / 1000.0f);
    pumps[i].last_vol_ms = now;
  }
}

// ============================================================================
// START / STOP  (single pump)
// ============================================================================
void start_pump(int i, float ml_per_min, bool fill) {
  if (ml_per_min <= 0) { stop_pump(i); return; }

  float    sps      = (ml_per_min * STEPS_PER_ML) / 60.0f;   // steps / sec
  uint32_t interval = (uint32_t)(500000.0f / sps);            // µs half-period

  if (interval < 2) {
    float max_rate = (500000.0f / 2.0f) * 60.0f / STEPS_PER_ML;
    Serial.printf("✗ Pump %d: rate too high (max %.2f mL/min)\n", i + 1, max_rate);
    return;
  }

  pumps[i].running        = true;
  pumps[i].direction_fill = fill;
  pumps[i].flow_rate      = ml_per_min;
  pumps[i].step_interval  = interval;
  pumps[i].last_step_us   = micros();
  pumps[i].step_high      = false;
  pumps[i].last_vol_ms    = millis();

  digitalWrite(DIR_PINS[i],  fill ? LOW : HIGH);
  digitalWrite(STEP_PINS[i], LOW);

  Serial.printf("✓ Pump %d  %s  %.2f mL/min  (%.1f steps/s, %d µs interval)\n",
                i + 1, fill ? "FILL" : "DISCHARGE", ml_per_min, sps, interval);
}

void stop_pump(int i) {
  pumps[i].running   = false;
  pumps[i].flow_rate = 0.0f;
  digitalWrite(STEP_PINS[i], LOW);
  Serial.printf("✓ Pump %d stopped\n", i + 1);
}

// ============================================================================
// COMMAND PARSING HELPERS
// ============================================================================
// "all" → 0x1F,  "3" → 0x04,  "1,3,5" → 0x15.  Returns 0 on bad input.
uint8_t parse_pump_mask(const String& s) {
  if (s == "all") return (1 << NUM_PUMPS) - 1;

  uint8_t mask = 0;
  String  rem  = s;
  while (rem.length()) {
    int    pos = rem.indexOf(',');
    String tok = (pos >= 0) ? rem.substring(0, pos) : rem;
    rem        = (pos >= 0) ? rem.substring(pos + 1) : "";
    int num    = tok.toInt();
    if (num < 1 || num > NUM_PUMPS) return 0;
    mask |= (1 << (num - 1));
  }
  return mask;
}

// ============================================================================
// SERIAL COMMAND HANDLER
// ============================================================================
void handle_serial_commands() {
  if (!Serial.available()) return;

  String line = Serial.readStringUntil('\n');
  line.trim();
  if (line.length() == 0) return;

  // --- start fill|discharge <pumps> <rate> ---
  if (line.startsWith("start fill ") || line.startsWith("start discharge ")) {
    bool   fill = line.startsWith("start fill ");
    String rest = fill ? line.substring(11) : line.substring(16);

    int sp = rest.indexOf(' ');
    if (sp < 0) {
      Serial.println("✗ Usage: start fill|discharge <pumps> <mL/min>");
      return;
    }

    uint8_t mask = parse_pump_mask(rest.substring(0, sp));
    float   rate = rest.substring(sp + 1).toFloat();

    if (mask == 0) { Serial.println("✗ Invalid pump list (use 1-5, comma-separated, or 'all')"); return; }
    if (rate <= 0) { Serial.println("✗ Invalid flow rate");                                        return; }

    for (int i = 0; i < NUM_PUMPS; i++)
      if (mask & (1 << i)) start_pump(i, rate, fill);
    return;
  }

  // --- stop [pumps] ---  (no argument = stop all)
  if (line == "stop" || line.startsWith("stop ")) {
    String rest = line.substring(4);
    rest.trim();
    uint8_t mask = (rest.length() == 0) ? (uint8_t)((1 << NUM_PUMPS) - 1)
                                        : parse_pump_mask(rest);
    if (mask == 0) { Serial.println("✗ Invalid pump list"); return; }
    for (int i = 0; i < NUM_PUMPS; i++)
      if (mask & (1 << i)) stop_pump(i);
    return;
  }

  // --- reset [pumps] ---  (no argument = reset all)
  if (line == "reset" || line.startsWith("reset ")) {
    String rest = line.substring(5);
    rest.trim();
    uint8_t mask = (rest.length() == 0) ? (uint8_t)((1 << NUM_PUMPS) - 1)
                                        : parse_pump_mask(rest);
    if (mask == 0) { Serial.println("✗ Invalid pump list"); return; }
    for (int i = 0; i < NUM_PUMPS; i++) {
      if (mask & (1 << i)) {
        pumps[i].volume = 0.0f;
        Serial.printf("✓ Pump %d volume reset\n", i + 1);
      }
    }
    return;
  }

  // --- status ---
  if (line == "status") { print_status(); return; }

  // --- help ---
  if (line == "help") { print_help(); return; }

  Serial.println("✗ Unknown command (type 'help')");
}

// ============================================================================
// STATUS & HELP
// ============================================================================
void print_status() {
  Serial.println("\n  Pump  Running  Direction   Rate (mL/min)  Volume (mL)");
  Serial.println("  ----  -------  ---------   -------------  -----------");
  for (int i = 0; i < NUM_PUMPS; i++) {
    Serial.printf("   %d      %-3s    %-9s      %8.2f       %8.2f\n",
      i + 1,
      pumps[i].running        ? "YES" : "NO",
      pumps[i].direction_fill ? "FILL"      : "DISCHARGE",
      pumps[i].flow_rate,
      pumps[i].volume);
  }
  Serial.println();
}

void print_help() {
  Serial.println("Commands:");
  Serial.println("  start fill|discharge <pumps> <mL/min>");
  Serial.println("  stop [pumps]             — omit pumps to stop all");
  Serial.println("  reset [pumps]            — zero volume counter(s)");
  Serial.println("  status                   — show all pump states");
  Serial.println("  help                     — this help text");
  Serial.println();
  Serial.println("<pumps> = 'all', '1', or '1,2,3'");
  Serial.println();
  Serial.println("Examples:");
  Serial.println("  start fill all 2.0       — fill all pumps at 2 mL/min");
  Serial.println("  start discharge 1,3 1.5  — discharge pumps 1 & 3 at 1.5 mL/min");
  Serial.println("  stop 2                   — stop pump 2 only");
  Serial.println("  stop                     — stop all pumps");
  Serial.println();
}
