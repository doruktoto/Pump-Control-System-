// Simple Syringe Pump - ESP32-S3 + TMC2209
// Displays motor current in Serial Plotter
// Pin assignments from wiring diagram

/*
 * IMPORTANT: Arduino IDE Board Settings
 * ======================================
 * Board: "ESP32S3 Dev Module"
 * USB CDC On Boot: "Enabled"
 * Flash Size: "4MB (32Mb)" or larger
 * Partition Scheme: "Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS)"
 * 
 * If you get partition errors:
 * Tools -> Partition Scheme -> Select any option (try "Default 4MB with spiffs")
 */

#include <TMC2209.h>

// ============================================================================
// PIN DEFINITIONS (ESP32-S3)
// ============================================================================
#define STEP_PIN 12         // GPIO12 - Stepper STEP signal
#define DIR_PIN 13          // GPIO13 - Stepper DIR signal
#define EN_PIN 4            // GPIO4 - TMC2209 Enable (LOW = enabled, Shared)

#define UART_TX 17          // GPIO17 - U1TXD (Shared for all drivers)
#define UART_RX 18          // GPIO18 - U1RXD (Shared for all drivers)

// ============================================================================
// TMC2209 CONFIGURATION
// ============================================================================
#define DRIVER_ADDRESS 0b00     // MS1=GND, MS2=GND for Driver 1
#define R_SENSE 0.11f           // Sense resistor (0.11Ω typical)
#define MOTOR_RMS_CURRENT 1200  // Motor RMS current in mA (adjust for your motor)
#define MICROSTEPS 16           // Microstepping mode — 256 did not take effect, see setup() readback

// ============================================================================
// SYRINGE PUMP CALIBRATION
// ============================================================================
#define STEPS_PER_ML 	22900   // CALIBRATED AFTER BENCHMARKING @ 16 microsteps
// Calculate: (200 steps/rev × 16 microsteps) / (2mm pitch × 165.13 mm² area)

// ============================================================================
// CLOG GUARD CONFIGURATION
// ============================================================================
#define CLOG_POLL_MS            200     // Poll PWM_SCALE every 200ms
#define CLOG_BASELINE_MS        5000    // Collect baseline for 5s after pump starts
#define CLOG_RATIO              1.5f    // Trigger if PWM > baseline_max × this
#define CLOG_CONSECUTIVE        3       // Consecutive high polls to trigger (600ms)

// ============================================================================
// GLOBAL OBJECTS
// ============================================================================
// GPIO17/18 are UART1 on ESP32-S3
HardwareSerial & serial_stream = Serial1;
TMC2209 driver;

// ============================================================================
// STATE VARIABLES
// ============================================================================
float target_flow_rate = 0.0;       // Target flow rate in mL/min
bool pump_running = false;
float total_volume_dispensed = 0.0;
bool pump_direction_fill = true;    // true = fill (forward), false = discharge (reverse)

// Stepping control
uint32_t step_interval_us = 0;      // Microseconds between steps
uint32_t last_step_time = 0;        // Last step timestamp
bool step_pin_state = LOW;          // Current step pin state

// Clog guard
enum ClogState { CLOG_IDLE, CLOG_BASELINE, CLOG_MONITORING };
ClogState clog_state          = CLOG_IDLE;
uint8_t   pwm_baseline_max    = 0;
uint32_t  clog_baseline_start_ms = 0;
uint8_t   clog_consecutive_high  = 0;
uint32_t  last_pwm_poll_ms    = 0;
uint8_t   pwm_last_reading    = 0;      // Last PWM_SCALE value — shown in status

// ============================================================================
// SETUP
// ============================================================================
void setup() {
  // Initialize USB Serial for debugging
  Serial.begin(115200);
  delay(1000);  // Give Serial time to initialize
  Serial.println("\n=== ESP32-S3 Syringe Pump ===");
  
  // EN pin must be LOW (driver enabled) before UART will respond
  pinMode(EN_PIN, OUTPUT);
  digitalWrite(EN_PIN, LOW);

  // Initialize TMC2209 UART on Serial1 (GPIO17 TX, GPIO18 RX)
  // Use ESP32 5-arg overload — lets the library call begin() with correct pins
  driver.setup(serial_stream, 115200, TMC2209::SERIAL_ADDRESS_0, UART_RX, UART_TX);
  delay(100);  // Allow driver to respond

  // Configure TMC2209
  driver.setRMSCurrent(MOTOR_RMS_CURRENT, R_SENSE);
  driver.setMicrostepsPerStep(MICROSTEPS);
  // Disable CoolStep: per Trinamic guide it is incompatible with
  // StallGuard4 / StealthChop-based load sensing.  With CoolStep off the
  // TMC2209 defaults to StealthChop, where getPwmScaleSum() reflects load.
  driver.disableCoolStep();
  driver.enable();
  
  // Verify UART communication
  if (driver.isSetupAndCommunicating()) {
    Serial.println("✓ TMC2209 UART OK");
    Serial.print("  Version: 0x");
    Serial.println(driver.getVersion(), HEX);
    Serial.print("  RMS Current: ");
    Serial.print(MOTOR_RMS_CURRENT);
    Serial.println(" mA");
    Serial.print("  Microsteps (requested): ");
    Serial.println(MICROSTEPS);
    Serial.print("  Microsteps (readback):  ");
    Serial.println(driver.getMicrostepsPerStep());
  } else {
    Serial.println("✗ TMC2209 UART FAILED!");

    // Raw UART diagnostic — sends a TMC2209 sync byte and dumps whatever comes back
    while (serial_stream.available()) serial_stream.read(); // flush
    serial_stream.write(0xA5);                              // sync nibble
    serial_stream.flush();
    delay(50);
    Serial.print("  Raw RX after 0xA5: ");
    int rx_count = 0;
    while (serial_stream.available() && rx_count < 10) {
      Serial.print(serial_stream.read(), HEX);
      Serial.print(" ");
      rx_count++;
    }
    Serial.println(rx_count == 0 ? "none (no bytes received)" : "");

    Serial.println("  Check:");
    Serial.println("    - VIO = 3.3V (measure with multimeter)");
    Serial.println("    - TX (GPIO17) → TMC RX");
    Serial.println("    - RX (GPIO18) → TMC TX");
    Serial.println("    - PDN_UART disconnected or floating");
    Serial.println("    - MS1 = GND, MS2 = GND");
  }
  
  // Initialize remaining GPIO pins (EN already set above)
  pinMode(STEP_PIN, OUTPUT);
  pinMode(DIR_PIN, OUTPUT);

  digitalWrite(STEP_PIN, LOW);
  digitalWrite(DIR_PIN, LOW);    // Forward direction
  
  Serial.println("✓ GPIO initialized");
  Serial.println("  STEP: GPIO12");
  Serial.println("  DIR:  GPIO13");
  Serial.println("  EN:   GPIO4 (shared)");
  Serial.println("\nCommands:");
  Serial.println("  start fill <mL/min>");
  Serial.println("  start discharge <mL/min>");
  Serial.println("  stop");
  Serial.println("  status");
  Serial.println("  reset");
  Serial.println("  Clog guard auto-starts with pump; tune via CLOG_* defines");
  Serial.println();
}

// ============================================================================
// MAIN LOOP
// ============================================================================
void loop() {
  // Handle stepping and clog guard
  if (pump_running) {
    do_stepping();
    track_volume();
    clog_guard_poll();
  }
  
  // Handle commands
  handle_serial_commands();
}

// ============================================================================
// STEPPING LOGIC
// ============================================================================
void do_stepping() {
  uint32_t current_time = micros();
  
  // Check if it's time to toggle the step pin
  if (current_time - last_step_time >= step_interval_us) {
    step_pin_state = !step_pin_state;
    digitalWrite(STEP_PIN, step_pin_state);
    last_step_time = current_time;
  }
}

// ============================================================================
// VOLUME TRACKING
// ============================================================================
void track_volume() {
  static uint32_t last_volume_update = 0;
  uint32_t elapsed = millis() - last_volume_update;
  
  if (elapsed >= 1000) {
    // Volume = (flow rate) × (time elapsed)
    float volume_increment = (target_flow_rate / 60.0) * (elapsed / 1000.0);
    total_volume_dispensed += volume_increment;
    last_volume_update = millis();
  }
}

// ============================================================================
// CLOG GUARD
// ============================================================================
void clog_guard_start() {
  clog_state = CLOG_BASELINE;
  pwm_baseline_max = 0;
  clog_baseline_start_ms = millis();
  clog_consecutive_high = 0;
  last_pwm_poll_ms = millis();
  Serial.println("  Clog guard: baseline phase...");
}

void clog_guard_stop() {
  clog_state = CLOG_IDLE;
}

void clog_guard_poll() {
  if (clog_state == CLOG_IDLE) return;

  uint32_t now = millis();
  if (now - last_pwm_poll_ms < CLOG_POLL_MS) return;
  last_pwm_poll_ms = now;

  uint8_t pwm = driver.getPwmScaleSum();
  pwm_last_reading = pwm;
  int16_t pwm_auto = driver.getPwmScaleAuto();
  uint32_t tstep = driver.getInterstepDuration();
  Serial.print("PWM:");
  Serial.print(pwm);
  Serial.print(" AUTO:");
  Serial.print(pwm_auto);
  Serial.print(" TSTEP:");
  Serial.println(tstep);

  if (clog_state == CLOG_BASELINE) {
    if (pwm > pwm_baseline_max) pwm_baseline_max = pwm;
    if (now - clog_baseline_start_ms >= CLOG_BASELINE_MS) {
      clog_state = CLOG_MONITORING;
      Serial.print("  Clog guard: monitoring (baseline max PWM = ");
      Serial.print(pwm_baseline_max);
      Serial.println(")");
    }
  }
  else if (clog_state == CLOG_MONITORING) {
    uint16_t threshold = (uint16_t)(pwm_baseline_max * CLOG_RATIO);
    if (threshold > 255) threshold = 255;
    if (pwm > threshold) {
      if (++clog_consecutive_high >= CLOG_CONSECUTIVE) {
        Serial.print("✗ CLOG DETECTED — PWM=");
        Serial.print(pwm);
        Serial.print(" (threshold=");
        Serial.print(threshold);
        Serial.println(")");
        stop_pump();
        return;
      }
    } else {
      clog_consecutive_high = 0;
    }
  }
}

// ============================================================================
// FLOW RATE CONTROL
// ============================================================================
void set_flow_rate(float ml_per_min, bool fill_direction) {
  if (ml_per_min <= 0) {
    stop_pump();
    return;
  }

  target_flow_rate = ml_per_min;
  pump_direction_fill = fill_direction;

  // Set direction pin: LOW = fill (forward), HIGH = discharge (reverse)
  digitalWrite(DIR_PIN, fill_direction ? LOW : HIGH);

  // Calculate step interval
  // steps/sec = (mL/min) × (steps/mL) / 60
  // We need to toggle pin twice per step (HIGH then LOW)
  // So interval = 1,000,000 / (steps/sec × 2)
  float steps_per_second = (ml_per_min * STEPS_PER_ML) / 60.0;
  step_interval_us = (uint32_t)(500000.0 / steps_per_second);  // Divide by 2 for toggle interval

  // Check minimum interval (ESP32 can handle very fast toggling, but 2µs is reasonable minimum)
  if (step_interval_us < 2) {
    Serial.print("✗ Flow rate too high! Max: ");
    float max_flow = (500000.0 / 2.0) * 60.0 / STEPS_PER_ML;
    Serial.print(max_flow, 2);
    Serial.println(" mL/min");
    return;
  }

  // Start stepping
  pump_running = true;
  last_step_time = micros();
  step_pin_state = LOW;
  digitalWrite(STEP_PIN, LOW);

  Serial.print("✓ Pump ");
  Serial.print(fill_direction ? "FILL" : "DISCHARGE");
  Serial.print(" started: ");
  Serial.print(ml_per_min, 2);
  Serial.print(" mL/min (");
  Serial.print(steps_per_second, 1);
  Serial.print(" steps/sec, ");
  Serial.print(step_interval_us);
  Serial.println(" µs toggle interval)");
  clog_guard_start();
}

void stop_pump() {
  pump_running = false;
  target_flow_rate = 0.0;
  digitalWrite(STEP_PIN, LOW);
  clog_guard_stop();
  Serial.println("✓ Pump stopped");
}

// ============================================================================
// SERIAL COMMANDS
// ============================================================================
void handle_serial_commands() {
  if (!Serial.available()) return;
  
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  
  if (cmd.startsWith("start fill ")) {
    float flow_rate = cmd.substring(11).toFloat();
    if (flow_rate > 0) {
      set_flow_rate(flow_rate, true);  // true = fill direction
    } else {
      Serial.println("✗ Invalid flow rate");
    }
  }
  else if (cmd.startsWith("start discharge ")) {
    float flow_rate = cmd.substring(16).toFloat();
    if (flow_rate > 0) {
      set_flow_rate(flow_rate, false);  // false = discharge direction
    } else {
      Serial.println("✗ Invalid flow rate");
    }
  }
  else if (cmd == "stop") {
    stop_pump();
  }
  else if (cmd == "status") {
    print_status();
  }
  else if (cmd == "reset") {
    total_volume_dispensed = 0.0;
    Serial.println("✓ Volume reset");
  }
  else if (cmd == "help") {
    Serial.println("\nCommands:");
    Serial.println("  start fill <mL/min>      - Start pump (fill/draw water)");
    Serial.println("  start discharge <mL/min> - Start pump (discharge/expel water)");
    Serial.println("  stop                     - Stop pump");
    Serial.println("  status                   - Show status");
    Serial.println("  reset                    - Reset volume");
    Serial.println("  help                     - Show this help");
  }
  else if (cmd.length() > 0) {
    Serial.println("✗ Unknown command (type 'help')");
  }
}

void print_status() {
  Serial.println("\n╔═══════════════════════════════╗");
  Serial.println("║      PUMP STATUS              ║");
  Serial.println("╠═══════════════════════════════╣");

  Serial.print("║ Running:       ");
  Serial.println(pump_running ? "YES            ║" : "NO             ║");

  Serial.print("║ Direction:     ");
  Serial.println(pump_direction_fill ? "FILL           ║" : "DISCHARGE      ║");

  Serial.print("║ Flow rate:     ");
  Serial.print(target_flow_rate, 2);
  Serial.println(" mL/min  ║");

  Serial.print("║ Volume:        ");
  Serial.print(total_volume_dispensed, 2);
  Serial.println(" mL      ║");

  Serial.print("║ Step interval: ");
  Serial.print(step_interval_us);
  Serial.println(" µs       ║");

  Serial.print("║ PWM_SCALE:     ");
  Serial.print(pwm_last_reading);
  Serial.println("               ║");

  Serial.print("║ Clog guard:    ");
  if (clog_state == CLOG_IDLE)          Serial.println("OFF            ║");
  else if (clog_state == CLOG_BASELINE) Serial.println("BASELINE       ║");
  else                                  Serial.println("MONITORING     ║");

  Serial.println("╚═══════════════════════════════╝\n");
}
