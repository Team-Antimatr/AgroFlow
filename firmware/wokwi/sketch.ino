#include <Servo.h>
#include <SoftwareSerial.h>

// =========================================================================
// AgroFlow AI — Version 3.1 (Continuous Exhibition Loop Edition)
// Flow when Start ('1') is pressed (repeats until End ('0') is pressed):
//   1. Pump ON for 5 sec
//   2. Pump OFF for 5 sec & Catch TDS Data (Servo stays resting)
//   3. Fix Servo based on TDS (>=490 -> 90° Bio-Filter | <490 -> 0° Direct Crop)
//   4. Hold 5 sec -> Auto-Repeat Loop until End!
//   * Soil Moisture stays 100% ALWAYS LIVE & DYNAMIC!
// =========================================================================

// --- Pin Definitions ---
const int PIN_TDS         = A0; // Analog TDS Sensor
const int PIN_SOIL        = A1; // Capacitive Soil Moisture Sensor (ALWAYS 100% LIVE)
const int PIN_SERVO       = 3;  // SG90 Servo Diverter (PWM)
const int PIN_RELAY_MAIN  = 7;  // Relay Channel 1 (IN1)
const int PIN_RELAY_K2    = 8;  // Relay Channel 2 / Single Relay (IN)
const int PIN_BT_RX       = 10; // HC-05 TX
const int PIN_BT_TX       = 11; // HC-05 RX

// --- Relay Polarity (Songle Relays are Active-LOW) ---
const int RELAY_ACTIVE    = LOW;   // Relay ON -> Pump ON
const int RELAY_INACTIVE  = HIGH;  // Relay OFF -> Pump OFF

SoftwareSerial btSerial(PIN_BT_RX, PIN_BT_TX);

const int TDS_CUTOFF = 490;

Servo diverterServo;
int currentServoAngle          = -1;
bool servoMoving               = false;
unsigned long servoMoveEndTime = 0;
unsigned long lastTelemetryTime = 0;

// --- CONTINUOUS AUTOMATION LOOP STATES ---
enum AutomationStage {
  STAGE_IDLE,       // Waiting for Start ('1')
  STAGE_PUMP_ON,    // Step 1: Pump runs for 5 seconds
  STAGE_PUMP_OFF,   // Step 2: Pump stops for 5 seconds & TDS catches data
  STAGE_HOLD        // Step 3: Servo fixed at decided angle for 5 seconds, then loops!
};

AutomationStage currentStage   = STAGE_IDLE;
unsigned long stageStartTime   = 0;
bool loopActive                = false;

const unsigned long DURATION_PUMP_ON  = 10000; // 10 seconds Pump ON
const unsigned long DURATION_PUMP_OFF = 5000;  // 5 seconds Pump OFF + TDS Catch
const unsigned long DURATION_HOLD     = 5000;  // 5 seconds Hold before next cycle

int lockedTDS                  = 0;
bool isLocked                  = false;
bool mainPumpActive            = false;

// --- Smooth Servo Movement with Auto-Detach (90° Anti-Clockwise Diversion) ---
// Logical 0° (Clean/Idle) -> Physical 90° | Logical 90° (Bio-Filter) -> Physical 0°
// Moving 90° -> 0° rotates 90° Anti-Clockwise!
void moveServoSmoothly(int targetAngle) {
  targetAngle = (targetAngle >= 45) ? 90 : 0;
  
  if (targetAngle != currentServoAngle) {
    currentServoAngle = targetAngle;
    int physicalAngle = (currentServoAngle == 90) ? 0 : 90; // Inverted for Anti-Clockwise 90°
    if (!diverterServo.attached()) {
      diverterServo.attach(PIN_SERVO);
    }
    diverterServo.write(physicalAngle);
    servoMoveEndTime = millis() + 600;
    servoMoving = true;
  }
}

// --- Relay Pump Control ---
void setPumpState(bool turnOn) {
  mainPumpActive = turnOn;
  int state = turnOn ? RELAY_ACTIVE : RELAY_INACTIVE;
  digitalWrite(PIN_RELAY_K2, state);
  digitalWrite(PIN_RELAY_MAIN, state);
}

void broadcastMessage(const String& msg) {
  Serial.println(msg);
  // Prevent SoftwareSerial from interrupting Servo Timer1 PWM while servo is moving
  if (!servoMoving) {
    btSerial.println(msg);
  }
}

// --- Start Continuous Loop ---
void startFullCycle() {
  loopActive = true;
  currentStage = STAGE_PUMP_ON;
  stageStartTime = millis();
  lastTelemetryTime = 0; // Instant UI update
  isLocked = false;
  moveServoSmoothly(0); // Reset servo to 0° at cycle start
  setPumpState(true);   // Start Pump for 5s
  broadcastMessage(F("{\"status\":\"LOOP_STARTED\",\"step\":\"PUMP_ON_5S\",\"pump\":1}"));
}

// --- Stop Loop Completely (End pressed) ---
void stopCycle() {
  loopActive = false;
  currentStage = STAGE_IDLE;
  lastTelemetryTime = 0; // Instant UI update
  setPumpState(false);
  moveServoSmoothly(0);
  isLocked = false;
  broadcastMessage(F("{\"status\":\"LOOP_STOPPED\",\"pump\":0,\"servo\":0}"));
}

void processCommand(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;

  // 1. Start Schedule / Continuous Loop
  if (cmd == "1" || cmd == "CMD:SCHEDULE:START" || cmd == "CMD_START" || cmd == "start" || cmd == "START" || cmd == "p" || cmd == "r" || cmd == "R" || cmd == "CMD:REFRESH") {
    startFullCycle();
  }
  // 2. End Schedule / Stop Loop
  else if (cmd == "0" || cmd == "CMD:SCHEDULE:END" || cmd == "CMD_STOP" || cmd == "stop" || cmd == "STOP") {
    stopCycle();
  }
  // 3. Manual Servo 90°
  else if (cmd == "s" || cmd == "S" || cmd == "CMD:VALVE:90") {
    loopActive = false;
    currentStage = STAGE_IDLE;
    setPumpState(false);
    isLocked = true;
    lockedTDS = 650;
    moveServoSmoothly(90);
    broadcastMessage(F("{\"ack\":\"VALVE\",\"angle\":90,\"path\":\"BIO_FILTER\"}"));
  }
  // 4. Manual Servo 0°
  else if (cmd == "c" || cmd == "C" || cmd == "CMD:VALVE:0") {
    loopActive = false;
    currentStage = STAGE_IDLE;
    setPumpState(false);
    isLocked = true;
    lockedTDS = 45;
    moveServoSmoothly(0);
    broadcastMessage(F("{\"ack\":\"VALVE\",\"angle\":0,\"path\":\"DIRECT_CROP\"}"));
  }
}

void setup() {
  Serial.begin(9600);
  btSerial.begin(9600);
  Serial.setTimeout(25);
  btSerial.setTimeout(25);

  pinMode(PIN_RELAY_K2, OUTPUT);
  pinMode(PIN_RELAY_MAIN, OUTPUT);
  setPumpState(false);

  moveServoSmoothly(0);

  currentStage = STAGE_IDLE;
  broadcastMessage(F("{\"status\":\"AGROFLOW_V3.1_LOOP_READY\",\"relay\":\"PIN8\"}"));
}

void loop() {
  unsigned long now = millis();

  // 1. Inbound Commands (USB + Bluetooth)
  if (Serial.available() > 0) {
    String cmd = Serial.readStringUntil('\n');
    processCommand(cmd);
  }
  if (btSerial.available() > 0) {
    String cmd = btSerial.readStringUntil('\n');
    processCommand(cmd);
  }

  // 2. Auto-detach Servo after rotation completes
  if (servoMoving && now >= servoMoveEndTime) {
    diverterServo.detach();
    servoMoving = false;
  }

  // 3. SOIL MOISTURE: ALWAYS 100% LIVE (NEVER LOCKED)
  int rawSoil = analogRead(PIN_SOIL);
  int soilMoisturePct = map(rawSoil, 650, 300, 0, 100);
  soilMoisturePct = constrain(soilMoisturePct, 0, 100);

  // 4. CONTINUOUS AUTOMATION STATE MACHINE
  int currentTDS = 0;
  int secondsLeft = 0;
  String stageName = "IDLE";

  switch (currentStage) {
    case STAGE_IDLE: {
      stageName = "IDLE";
      setPumpState(false);
      int rawTDS = analogRead(PIN_TDS);
      currentTDS = map(rawTDS, 0, 1023, 0, 1500);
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
        // 10s Pump ON Complete -> Switch to 5s Pump OFF & TDS Catch
        currentStage = STAGE_PUMP_OFF;
        stageStartTime = now;
        setPumpState(false);
        broadcastMessage(F("{\"step\":\"PUMP_OFF_CATCH_5S\",\"pump\":0}"));
      }
      int rawTDS = analogRead(PIN_TDS);
      currentTDS = map(rawTDS, 0, 1023, 0, 1500);
      if (currentTDS < 0) currentTDS = 0;
      break;
    }

    case STAGE_PUMP_OFF: {
      stageName = "SAMPLING";
      unsigned long elapsed = now - stageStartTime;
      if (elapsed < DURATION_PUMP_OFF) {
        secondsLeft = (DURATION_PUMP_OFF - elapsed - 1) / 1000 + 1;
        setPumpState(false);
        
        // Catch live TDS data during the 5-second window
        int rawTDS = analogRead(PIN_TDS);
        currentTDS = map(rawTDS, 0, 1023, 0, 1500);
        if (currentTDS < 0) currentTDS = 0;
      } else {
        // 5 Seconds Catch Complete -> EVALUATE TDS & FIX SERVO!
        currentStage = STAGE_HOLD;
        stageStartTime = now;
        isLocked = true;
        
        int rawTDS = analogRead(PIN_TDS);
        lockedTDS = map(rawTDS, 0, 1023, 0, 1500);
        if (lockedTDS < 0) lockedTDS = 0;
        currentTDS = lockedTDS;

        if (lockedTDS >= TDS_CUTOFF) {
          moveServoSmoothly(90); // Impure -> 90° Bio-Filter
        } else {
          moveServoSmoothly(0);  // Pure -> 0° Direct Clean Crop
        }

        broadcastMessage(String("{\"alert\":\"DECISION_COMPLETE\",\"final_tds\":") + String(lockedTDS) + 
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
        // 5s Hold Complete -> If End was not pressed, AUTO-REPEAT LOOP!
        if (loopActive) {
          currentStage = STAGE_PUMP_ON;
          stageStartTime = now;
          isLocked = false;
          moveServoSmoothly(0); // Reset servo cleanly for fresh cycle
          setPumpState(true);
          broadcastMessage(F("{\"status\":\"LOOP_REPEAT\",\"step\":\"PUMP_ON_10S\",\"pump\":1}"));
        } else {
          currentStage = STAGE_IDLE;
        }
      }
      break;
    }
  }

  // 5. Telemetry Broadcast (Every 500ms for crisp frontend countdown timer)
  if (now - lastTelemetryTime >= 500) {
    lastTelemetryTime = now;
    int filterActive = (currentServoAngle == 90) ? 1 : 0;
    float flowVal = mainPumpActive ? 1.8 : 0.0;

    String packet = String("{\"tds\":") + String(currentTDS) +
                    ",\"moisture\":" + String(soilMoisturePct) +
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
