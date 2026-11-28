#include <Servo.h>
#include <SoftwareSerial.h>

// =========================================================================
// AgroFlow AI — Version 3.0 (Dual-Rail Hybrid Power + Relay K2 Automation)
// Architecture: 
//   - Rail 1 (USB): Arduino Uno, TDS (A0), Soil (A1), HC-05 (10,11), Relay Logic (7,8)
//   - Rail 2 (5.22V Adapter): SG90 Servo (Pin 3), 5V Submersible Pump (K2 Relay)
// Cycle Flow:
//   Schedule Start -> Pump ON 5s -> Pump OFF 5s -> 2-min TDS Sampling -> Decisive Valve
// =========================================================================

// --- Pin Definitions ---
const int PIN_TDS         = A0; // Analog TDS Sensor
const int PIN_SOIL        = A1; // Capacitive Soil Moisture Sensor (ALWAYS 100% LIVE)
const int PIN_SERVO       = 3;  // SG90 Servo Diverter (PWM)
const int PIN_RELAY_MAIN  = 7;  // Relay Channel 1 (IN1)
const int PIN_RELAY_K2    = 8;  // Relay Channel 2 (IN2 - K2 Screw Terminal for Pump)
const int PIN_BT_RX       = 10; // HC-05 TX
const int PIN_BT_TX       = 11; // HC-05 RX

// --- Relay Polarity (Songle Relays are Active-LOW) ---
const int RELAY_ACTIVE    = LOW;   // Relay Energized -> COM connects to NO -> Pump ON
const int RELAY_INACTIVE  = HIGH;  // Relay De-energized -> COM disconnected -> Pump OFF

SoftwareSerial btSerial(PIN_BT_RX, PIN_BT_TX);

const int TDS_CUTOFF = 490;

Servo diverterServo;
int currentServoAngle          = -1;
bool servoMoving               = false;
unsigned long servoMoveEndTime = 0;
unsigned long lastTelemetryTime = 0;

// --- AUTOMATION CYCLE STATES ---
enum AutomationStage {
  STAGE_IDLE,       // Resting, waiting for schedule or command
  STAGE_PUMP_ON,    // Pump runs for 5 seconds
  STAGE_PUMP_OFF,   // Pump rests for 5 seconds (water settling)
  STAGE_SAMPLING,   // 2-minute (120s) silent TDS sampling (Servo at 0°)
  STAGE_LOCKED      // Final decided state (Servo locked at 0° or 90°)
};

AutomationStage currentStage   = STAGE_IDLE;
unsigned long stageStartTime   = 0;

const unsigned long DURATION_PUMP_ON  = 5000;   // 5 seconds
const unsigned long DURATION_PUMP_OFF = 5000;   // 5 seconds
const unsigned long DURATION_SAMPLING = 120000; // 2 minutes (120,000 ms)

int lockedTDS                  = 0;
bool isLocked                  = false;
bool mainPumpActive            = false;

// --- Smooth Servo Movement with Auto-Detach ---
void moveServoSmoothly(int targetAngle) {
  targetAngle = (targetAngle >= 45) ? 90 : 0;
  
  if (targetAngle != currentServoAngle) {
    currentServoAngle = targetAngle;
    if (!diverterServo.attached()) {
      diverterServo.attach(PIN_SERVO);
    }
    diverterServo.write(currentServoAngle);
    servoMoveEndTime = millis() + 500;
    servoMoving = true;
  }
}

// --- Relay Pump Control (Triggers K2 on Pin 8, and Pin 7 for safety) ---
void setPumpState(bool turnOn) {
  mainPumpActive = turnOn;
  int state = turnOn ? RELAY_ACTIVE : RELAY_INACTIVE;
  digitalWrite(PIN_RELAY_K2, state);
  digitalWrite(PIN_RELAY_MAIN, state);
}

void broadcastMessage(const String& msg) {
  Serial.println(msg);
  btSerial.println(msg);
}

// --- Start Full Exhibition Cycle: Pump 5s ON -> 5s OFF -> 2-min Sampling ---
void startFullCycle() {
  currentStage = STAGE_PUMP_ON;
  stageStartTime = millis();
  isLocked = false;
  moveServoSmoothly(0); // Servo stays idle at 0°
  setPumpState(true);   // Start Pump
  broadcastMessage(F("{\"status\":\"CYCLE_STARTED\",\"step\":\"PUMP_ON_5S\",\"pump\":1}"));
}

// --- Stop Cycle / Home System ---
void stopCycle() {
  currentStage = STAGE_IDLE;
  setPumpState(false);
  moveServoSmoothly(0);
  isLocked = false;
  broadcastMessage(F("{\"status\":\"CYCLE_STOPPED\",\"pump\":0,\"servo\":0}"));
}

void processCommand(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;

  // 1. Start Schedule / Full Cycle
  if (cmd == "CMD:SCHEDULE:START" || cmd == "CMD_START" || cmd == "start" || cmd == "START" || cmd == "p" || cmd == "1") {
    startFullCycle();
  }
  // 2. Stop Schedule
  else if (cmd == "CMD:SCHEDULE:END" || cmd == "CMD_STOP" || cmd == "stop" || cmd == "STOP" || cmd == "0") {
    stopCycle();
  }
  // 3. 'r' = Refresh / Re-run Cycle
  else if (cmd == "r" || cmd == "R" || cmd == "CMD:REFRESH" || cmd == "CMD:RESET") {
    startFullCycle();
  }
  // 4. Manual Servo 90° (Bio-Filter)
  else if (cmd == "s" || cmd == "S" || cmd == "CMD:VALVE:90") {
    currentStage = STAGE_LOCKED;
    isLocked = true;
    lockedTDS = 650;
    moveServoSmoothly(90);
    broadcastMessage(F("{\"ack\":\"VALVE\",\"angle\":90,\"path\":\"BIO_FILTER\"}"));
  }
  // 5. Manual Servo 0° (Clean Crop)
  else if (cmd == "c" || cmd == "C" || cmd == "CMD:VALVE:0") {
    currentStage = STAGE_LOCKED;
    isLocked = true;
    lockedTDS = 45;
    moveServoSmoothly(0);
    broadcastMessage(F("{\"ack\":\"VALVE\",\"angle\":0,\"path\":\"DIRECT_CROP\"}"));
  }
}

void setup() {
  Serial.begin(9600);
  btSerial.begin(9600);
  Serial.setTimeout(50);
  btSerial.setTimeout(50);

  // Initialize Relay Pins - Songle Active-LOW starts HIGH (OFF)
  pinMode(PIN_RELAY_K2, OUTPUT);
  pinMode(PIN_RELAY_MAIN, OUTPUT);
  setPumpState(false);

  // Home Servo at 0°
  moveServoSmoothly(0);

  // Startup defaults to IDLE waiting for app schedule start or refresh
  currentStage = STAGE_IDLE;
  broadcastMessage(F("{\"status\":\"AGROFLOW_V3_ONLINE\",\"relay\":\"K2_READY\",\"edition\":\"DualRail_Hybrid\"}"));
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

  // 2. Auto-detach Servo (Zero hum & power safe)
  if (servoMoving && now >= servoMoveEndTime) {
    diverterServo.detach();
    servoMoving = false;
  }

  // 3. SOIL MOISTURE: ALWAYS 100% LIVE (NEVER LOCKED)
  int rawSoil = analogRead(PIN_SOIL);
  int soilMoisturePct = map(rawSoil, 650, 300, 0, 100);
  soilMoisturePct = constrain(soilMoisturePct, 0, 100);

  // 4. AUTOMATION STATE MACHINE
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
        secondsLeft = (DURATION_PUMP_ON - elapsed) / 1000 + 1;
        setPumpState(true);
      } else {
        // 5 Seconds Complete -> Switch to PUMP_OFF
        currentStage = STAGE_PUMP_OFF;
        stageStartTime = now;
        setPumpState(false);
        broadcastMessage(F("{\"step\":\"PUMP_OFF_5S\",\"pump\":0}"));
      }
      int rawTDS = analogRead(PIN_TDS);
      currentTDS = map(rawTDS, 0, 1023, 0, 1500);
      if (currentTDS < 0) currentTDS = 0;
      break;
    }

    case STAGE_PUMP_OFF: {
      stageName = "PUMP_OFF";
      unsigned long elapsed = now - stageStartTime;
      if (elapsed < DURATION_PUMP_OFF) {
        secondsLeft = (DURATION_PUMP_OFF - elapsed) / 1000 + 1;
        setPumpState(false);
      } else {
        // 5 Seconds Settling Complete -> Start 2-minute Sampling Window!
        currentStage = STAGE_SAMPLING;
        stageStartTime = now;
        isLocked = false;
        moveServoSmoothly(0); // Servo stays resting at 0° during sampling
        broadcastMessage(F("{\"step\":\"SAMPLING_120S\",\"duration\":120}"));
      }
      int rawTDS = analogRead(PIN_TDS);
      currentTDS = map(rawTDS, 0, 1023, 0, 1500);
      if (currentTDS < 0) currentTDS = 0;
      break;
    }

    case STAGE_SAMPLING: {
      stageName = "SAMPLING";
      unsigned long elapsed = now - stageStartTime;
      if (elapsed < DURATION_SAMPLING) {
        secondsLeft = (DURATION_SAMPLING - elapsed) / 1000 + 1;
        
        // Live TDS tracking for display only
        int rawTDS = analogRead(PIN_TDS);
        currentTDS = map(rawTDS, 0, 1023, 0, 1500);
        if (currentTDS < 0) currentTDS = 0;

        // SERVO STAYS STRICTLY AT 0° DURING SAMPLING
      } else {
        // 2 Minutes Finished -> LOCK & SINGLE DECISIVE MOVE!
        currentStage = STAGE_LOCKED;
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

    case STAGE_LOCKED: {
      stageName = "LOCKED";
      currentTDS = lockedTDS;
      break;
    }
  }

  // 5. Telemetry Broadcast (Every 1 Second)
  if (now - lastTelemetryTime >= 1000) {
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
