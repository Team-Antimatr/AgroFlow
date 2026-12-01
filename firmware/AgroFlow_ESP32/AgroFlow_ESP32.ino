// =========================================================================
// AgroFlow AI — ESP32 Firmware v1.0 (Zero-Library, App + Relay Sync Edition)
// Compatible with ESP32 Core v2.x & v3.x (No external libraries needed!)
//
// Pinout (3.3V Safe):
//   - TDS Sensor:   Signal -> GPIO 34 (D34) | VCC -> 3V3 | GND -> GND
//   - Soil Sensor:  AOUT   -> GPIO 35 (D35) | VCC -> 3V3 | GND -> GND
//   - SG90 Servo:   Orange -> GPIO 13 (D13) | Red -> VIN (5V) | Brown -> GND
//   - Relay Module: IN     -> GPIO 26 (D26) | VCC -> VIN (5V) | GND -> GND
//   - Built-in LED: GPIO 2 (Mirrors Relay state for instant visual test!)
// =========================================================================

// --- Pin Definitions ---
const int PIN_TDS   = 34; // Analog ADC1 (3.3V max)
const int PIN_SOIL  = 35; // Analog ADC1 (3.3V max)
const int PIN_SERVO = 13; // SG90 Servo PWM
const int PIN_RELAY = 26; // Relay IN pin (Pump control)
const int PIN_LED   = 2;  // ESP32 Onboard Blue LED (lights up when Relay is ON!)

// --- Relay Polarity (Standard Relay Modules are Active-LOW) ---
const int RELAY_ACTIVE   = LOW;   // Relay ON
const int RELAY_INACTIVE = HIGH;  // Relay OFF

const int TDS_CUTOFF = 490;

int currentServoAngle           = -1;
unsigned long lastTelemetryTime = 0;

// --- CONTINUOUS AUTOMATION LOOP STATES ---
enum AutomationStage {
  STAGE_IDLE,       // Waiting for Start ('1')
  STAGE_PUMP_ON,    // Step 1: Relay/Pump ON for 5 seconds
  STAGE_PUMP_OFF,   // Step 2: Relay/Pump OFF for 5 seconds & TDS Catch
  STAGE_HOLD        // Step 3: Servo fixed for 5 seconds, then auto-repeat
};

AutomationStage currentStage   = STAGE_IDLE;
unsigned long stageStartTime   = 0;
bool loopActive                = false;

const unsigned long DURATION_PUMP_ON  = 5000; // 5 seconds Pump ON
const unsigned long DURATION_PUMP_OFF = 5000; // 5 seconds Pump OFF + TDS Catch
const unsigned long DURATION_HOLD     = 5000; // 5 seconds Hold before next cycle

int lockedTDS       = 0;
bool isLocked       = false;
bool mainPumpActive = false;

// --- Library-Free Smooth Servo Move (90° Anti-Clockwise Diversion) ---
// Logical 0° (Clean/Idle) -> Physical 90° | Logical 90° (Bio-Filter) -> Physical 0°
void moveServoSmoothly(int targetAngle) {
  targetAngle = (targetAngle >= 45) ? 90 : 0;

  if (targetAngle != currentServoAngle) {
    currentServoAngle = targetAngle;
    int physicalAngle = (currentServoAngle == 90) ? 0 : 90;
    int pulseUs = map(physicalAngle, 0, 180, 500, 2400);

    for (int i = 0; i < 25; i++) {
      digitalWrite(PIN_SERVO, HIGH);
      delayMicroseconds(pulseUs);
      digitalWrite(PIN_SERVO, LOW);
      delay(20);
    }
  }
}

// --- Relay Control (Open-Drain for 5V Active-LOW Relay on 3.3V ESP32) + Blue LED ---
void setPumpState(bool turnOn) {
  mainPumpActive = turnOn;
  if (turnOn) {
    pinMode(PIN_RELAY, OUTPUT);
    digitalWrite(PIN_RELAY, LOW);  // Sink to 0V -> Relay 100% ON
  } else {
    pinMode(PIN_RELAY, INPUT);     // High-Z (Open) -> 0mA -> Relay 100% OFF!
  }
  digitalWrite(PIN_LED, turnOn ? HIGH : LOW); // Blue LED turns ON when Relay is ON
}

void broadcastMessage(const String& msg) {
  Serial.println(msg);
}

// --- Start Continuous Loop ---
void startFullCycle() {
  loopActive = true;
  currentStage = STAGE_PUMP_ON;
  stageStartTime = millis();
  lastTelemetryTime = 0; // Instant Web App UI update
  isLocked = false;
  moveServoSmoothly(0);
  setPumpState(true);
  broadcastMessage("{\"status\":\"LOOP_STARTED\",\"step\":\"PUMP_ON_5S\",\"pump\":1}");
}

// --- Stop Loop Completely ---
void stopCycle() {
  loopActive = false;
  currentStage = STAGE_IDLE;
  lastTelemetryTime = 0; // Instant Web App UI update
  setPumpState(false);
  moveServoSmoothly(0);
  isLocked = false;
  broadcastMessage("{\"status\":\"LOOP_STOPPED\",\"pump\":0,\"servo\":0}");
}

void processCommand(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;

  if (cmd == "1" || cmd == "CMD:SCHEDULE:START" || cmd == "CMD_START" || cmd == "start" || cmd == "START" || cmd == "p" || cmd == "r" || cmd == "R" || cmd == "CMD:REFRESH") {
    startFullCycle();
  }
  else if (cmd == "0" || cmd == "CMD:SCHEDULE:END" || cmd == "CMD_STOP" || cmd == "stop" || cmd == "STOP") {
    stopCycle();
  }
  else if (cmd == "s" || cmd == "S" || cmd == "CMD:VALVE:90") {
    loopActive = false;
    currentStage = STAGE_IDLE;
    setPumpState(false);
    isLocked = true;
    lockedTDS = 650;
    moveServoSmoothly(90);
    broadcastMessage("{\"ack\":\"VALVE\",\"angle\":90,\"path\":\"BIO_FILTER\"}");
  }
  else if (cmd == "c" || cmd == "C" || cmd == "CMD:VALVE:0") {
    loopActive = false;
    currentStage = STAGE_IDLE;
    setPumpState(false);
    isLocked = true;
    lockedTDS = 45;
    moveServoSmoothly(0);
    broadcastMessage("{\"ack\":\"VALVE\",\"angle\":0,\"path\":\"DIRECT_CROP\"}");
  }
}

void setup() {
  Serial.begin(9600);
  Serial.setTimeout(25);

  pinMode(PIN_SERVO, OUTPUT);
  pinMode(PIN_RELAY, OUTPUT);
  pinMode(PIN_LED, OUTPUT);

  setPumpState(false);
  moveServoSmoothly(0);

  currentStage = STAGE_IDLE;
  broadcastMessage("{\"status\":\"AGROFLOW_ESP32_READY\",\"relay\":\"GPIO26\"}");
}

void loop() {
  unsigned long now = millis();

  // 1. Inbound Commands from Web App / Serial Monitor
  if (Serial.available() > 0) {
    String cmd = Serial.readStringUntil('\n');
    processCommand(cmd);
  }

  // 2. SOIL MOISTURE: ALWAYS 100% LIVE (12-bit ESP32 ADC: 0..4095)
  int rawSoil = analogRead(PIN_SOIL);
  int soilMoisturePct = map(rawSoil, 3500, 1400, 0, 100);
  soilMoisturePct = constrain(soilMoisturePct, 0, 100);

  // 3. CONTINUOUS AUTOMATION STATE MACHINE
  int currentTDS = 0;
  int secondsLeft = 0;
  String stageName = "IDLE";

  switch (currentStage) {
    case STAGE_IDLE: {
      stageName = "IDLE";
      setPumpState(false);
      int rawTDS = analogRead(PIN_TDS);
      currentTDS = map(rawTDS, 0, 4095, 0, 1500);
      if (currentTDS < 0) currentTDS = 0;
      break;
    }

    case STAGE_PUMP_ON: {
      stageName = "PUMP_ON";
      unsigned long elapsed = now - stageStartTime;
      if (elapsed < DURATION_PUMP_ON) {
        secondsLeft = (DURATION_PUMP_ON - elapsed - 1) / 1000 + 1;
        setPumpState(true);
      } else {
        currentStage = STAGE_PUMP_OFF;
        stageStartTime = now;
        setPumpState(false);
        broadcastMessage("{\"step\":\"PUMP_OFF_CATCH_5S\",\"pump\":0}");
      }
      int rawTDS = analogRead(PIN_TDS);
      currentTDS = map(rawTDS, 0, 4095, 0, 1500);
      if (currentTDS < 0) currentTDS = 0;
      break;
    }

    case STAGE_PUMP_OFF: {
      stageName = "SAMPLING";
      unsigned long elapsed = now - stageStartTime;
      if (elapsed < DURATION_PUMP_OFF) {
        secondsLeft = (DURATION_PUMP_OFF - elapsed - 1) / 1000 + 1;
        setPumpState(false);
        int rawTDS = analogRead(PIN_TDS);
        currentTDS = map(rawTDS, 0, 4095, 0, 1500);
        if (currentTDS < 0) currentTDS = 0;
      } else {
        currentStage = STAGE_HOLD;
        stageStartTime = now;
        isLocked = true;

        int rawTDS = analogRead(PIN_TDS);
        lockedTDS = map(rawTDS, 0, 4095, 0, 1500);
        if (lockedTDS < 0) lockedTDS = 0;
        currentTDS = lockedTDS;

        if (lockedTDS >= TDS_CUTOFF) {
          moveServoSmoothly(90);
        } else {
          moveServoSmoothly(0);
        }

        broadcastMessage("{\"alert\":\"DECISION_COMPLETE\",\"final_tds\":" + String(lockedTDS) +
                         ",\"servo\":" + String(currentServoAngle) + "}");
      }
      break;
    }

    case STAGE_HOLD: {
      stageName = "LOCKED";
      currentTDS = lockedTDS;
      unsigned long elapsed = now - stageStartTime;
      if (elapsed < DURATION_HOLD) {
        secondsLeft = (DURATION_HOLD - elapsed - 1) / 1000 + 1;
      } else {
        if (loopActive) {
          currentStage = STAGE_PUMP_ON;
          stageStartTime = now;
          isLocked = false;
          moveServoSmoothly(0);
          setPumpState(true);
          broadcastMessage("{\"status\":\"LOOP_REPEAT\",\"step\":\"PUMP_ON_5S\",\"pump\":1}");
        } else {
          currentStage = STAGE_IDLE;
        }
      }
      break;
    }
  }

  // 4. Telemetry Broadcast (Every 500ms)
  if (now - lastTelemetryTime >= 500) {
    lastTelemetryTime = now;
    int filterActive = (currentServoAngle == 90) ? 1 : 0;
    float flowVal = mainPumpActive ? 1.8 : 0.0;

    String packet = "{\"tds\":" + String(currentTDS) +
                    ",\"moisture\":" + String(soilMoisturePct) +
                    ",\"raw_soil\":" + String(rawSoil) +
                    ",\"servo\":" + String(currentServoAngle) +
                    ",\"filter\":" + String(filterActive) +
                    ",\"pump\":" + String(mainPumpActive ? 1 : 0) +
                    ",\"stage\":\"" + stageName + "\"" +
                    ",\"seconds_left\":" + String(secondsLeft) +
                    ",\"locked\":" + String(isLocked ? 1 : 0) +
                    ",\"flow\":" + String(flowVal, 1) + "}";
    broadcastMessage(packet);
  }
}
