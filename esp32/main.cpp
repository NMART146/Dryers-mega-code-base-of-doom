#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <AccelStepper.h>
#include <RBDdimmer.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <cmath>
#include <iostream>


//******************** PWM Fan Setup ********************//

const int fanAdsorb_PIN = 25;
const int fanRegen_PIN = 27;
const int PWM_FREQ = 25000;    // 25 kHz target frequency
const int fanAdsorb_CHANNEL = 0;     // LEDC channel (0-15)
const int fanRegen_CHANNEL = 1;       // LEDC channel (0-15)
const int PWM_RESOLUTION = 8;  // 8-bit resolution (0-255)

float cfmAdsorb = 0;
float cfmRegen = 0;

// Tachometer Pin Assignments
const int fanAdsorb_TACHO_PIN = 2;
const int fanRegen_TACHO_PIN = 26;

// Volatile pulse counters
volatile unsigned long pulseCountAdsorb = 0;
volatile unsigned long pulseCountRegen = 0;

// Shared lock for critical section
portMUX_TYPE tachoMux = portMUX_INITIALIZER_UNLOCKED;

// Interrupt Service Routine for Fan 1 (Adsorb)
void IRAM_ATTR tachoISR1() {
  static uint32_t last = 0;
  uint32_t t = micros();
  if (t - last < 2000) return;   // ignore <2 ms (max ~15k RPM)
  last = t;
  portENTER_CRITICAL_ISR(&tachoMux);
  pulseCountAdsorb++;
  portEXIT_CRITICAL_ISR(&tachoMux);
}

// Interrupt Service Routine for Fan 2 (Regen)
void IRAM_ATTR tachoISR2() {
  static uint32_t last = 0;
  uint32_t t = micros();
  if (t - last < 2000) return;   // ignore <2 ms (max ~15k RPM)
  last = t;
  portENTER_CRITICAL_ISR(&tachoMux);
  pulseCountRegen++;
  portEXIT_CRITICAL_ISR(&tachoMux);
}

void processFanSpeeds(unsigned long dt_ms) {
  portENTER_CRITICAL(&tachoMux);
  unsigned long count1 = pulseCountAdsorb;
  unsigned long count2 = pulseCountRegen;
  pulseCountAdsorb = 0;
  pulseCountRegen = 0;
  portEXIT_CRITICAL(&tachoMux);

  // pulses / (2 pulses per rev) / (dt in minutes)
  int rpmAdsorb = (int)(count1 * 60000UL / (2UL * dt_ms));
  int rpmRegen  = (int)(count2 * 60000UL / (2UL * dt_ms));

  cfmAdsorb = 32.666f * rpmAdsorb / 2200.0f;
  cfmRegen  = 32.666f * rpmRegen  / 2200.0f;
}

//*******************************************************//

//************* Sensors Setup and Variables *************//

// Initialize I2C multiplexer and BME280 sensor
#define multiplexer 0x70 // I2C address for multiplexer
Adafruit_BME280 bme[3];

// Stepper pins
#define stepPin 33
#define dirPin 32
#define motorInterfaceType 1
AccelStepper stepper(motorInterfaceType, stepPin, dirPin);

// SSR setup

// #define ZC_PIN 13
// #define HEATER_PIN 14
// #define HEATER2_PIN 18
// dimmerLamp HeaterDimmer(HEATER_PIN, ZC_PIN);
// dimmerLamp HeaterDimmer2(HEATER2_PIN, ZC_PIN);
const int SSR_PIN = 14;
const unsigned long SSR_WINDOW_MS = 1000; // 1-second cycle window
unsigned long ssrWindowStart = 0;


// Storage arrays: [temp, pressure, humidity]
float sensor1Data[3] = {0.0, 0.0, 0.0};
float sensor2Data[3] = {0.0, 0.0, 0.0};
float sensor3Data[3] = {0.0, 0.0, 0.0};

// Constants for wheel speed func
float omega_dot = 3.16; //rate of desiccant adsorption (g/(m^2*s))
float r = 0.2; //radius of wheel (0.2m)
float rho = 983200.0; //density of water @60c (g/m^3)
float h = 31125.0; //fabric mass enthalpy

float desired_m_water = 0.081; //desired water mass flow rate (g/s); equiv to 7L/day

// Control parameters
struct Telemetry {
  float cfmAdsorb, cfmRegen;
  float s[3][3];            // [sensor][temp, pressure, humidity]
  float stepsPerSec;
  int heaterPct;
};
struct Commands {
  bool fanOn, heaterOn, motorOn;
  float adsorbPower, regenPower;
  bool heaterOverride; float heaterOverridePct;
  bool motorOverride;  float motorOverrideSps;
};
Commands cmd      = {true, false, false, 30.0f, 30.0f, false, 0.0f, false, 0.0f};
Commands localCmd = {true, false, false, 30.0f, 30.0f, false, 0.0f, false, 0.0f};

Telemetry telem = {};
SemaphoreHandle_t dataMutex;

float heaterPct = 0.0f;
int heaterTargetPct = 0;

//*******************************************************//

//********************** WIFI Setup *********************//

// WIFI Setup (setup specific to Mines network)
const char* SSID         = "Mines";
const char* EAP_IDENTITY = "email@mines.edu"; // mines email
const char* EAP_USERNAME = "email@mines.edu"; // mines email
const char* EAP_PASSWORD = "password"; // your Mines password
// IP of the computer running python app
const char* SERVER_URL = "http://10.186.161.208:5000/data";
const unsigned long SEND_INTERVAL_MS = 1000;  // how often to send a sample

HTTPClient http;
unsigned long lastSend = 0;

// Generate random sensor data for network testing purposes
void randomDataTest() {
  sensor1Data[0] = 20.0  + (random(0, 500)  / 100.0);  // Temp: 20.0 - 25.0 °C
  sensor1Data[1] = 980.0 + (random(0, 5000) / 100.0);  // Pressure: 980.0 - 1030.0 hPa
  sensor1Data[2] = 40.0  + (random(0, 1000) / 100.0);  // Humidity: 40.0 - 50.0 %

  sensor2Data[0] = 20.0  + (random(0, 500)  / 100.0);  // Temp: 20.0 - 25.0 °C
  sensor2Data[1] = 980.0 + (random(0, 5000) / 100.0);  // Pressure: 980.0 - 1030.0 hPa
  sensor2Data[2] = 40.0  + (random(0, 1000) / 100.0);  // Humidity: 40.0 - 50.0 %

  sensor3Data[0] = 20.0  + (random(0, 500)  / 100.0);  // Temp: 20.0 - 25.0 °C
  sensor3Data[1] = 980.0 + (random(0, 5000) / 100.0);  // Pressure: 980.0 - 1030.0 hPa
  sensor3Data[2] = 40.0  + (random(0, 1000) / 100.0);  // Humidity: 40.0 - 50.0 %
}

void connectWiFi() {
  Serial.print("Connecting to Wi-Fi");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(100);
  // PEAP/MSCHAPv2 (the most common 802.1X setup)
  WiFi.begin(SSID, WPA2_AUTH_PEAP, EAP_IDENTITY, EAP_USERNAME, EAP_PASSWORD);
  Serial.print("Connecting");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("Connected, IP: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("Connection failed");
  }
}

const unsigned long CMD_TIMEOUT_MS = 10000;   // heater off if no good reply for 10 s
volatile unsigned long lastCmdMs = 0;         // millis() of last good server reply; 0 = never

bool commsOk() {
  unsigned long t = lastCmdMs;
  return t != 0 && (millis() - t) < CMD_TIMEOUT_MS;   // unsigned math survives millis() rollover
}

void networkTask(void *);

//*******************************************************//

//******************* Misc. Functions *******************//

// Helper function to switch the active multiplexer channel (0 through 7)
void tcaselect(uint8_t bus) {
  if (bus > 7) return;
  Wire.beginTransmission(multiplexer);
  Wire.write(1 << bus);
  Wire.endTransmission();
}

// Function Declarations
void sensorPull(uint8_t channel, float &temp, float &pressure, float &humidity);
void updateHardware();
float massFlowWaterToThetaDotTransfer(float desired_flow, float regenFanPercent);
float rh2ah (float rh, float temp, float pressure);
double heaterControl(double temp,double sens);

float thetaDotToStepsPerSecond(float &theta_dot) {
  // Guard against NaN or negative angular velocities
  if (isnan(theta_dot) || theta_dot < 0.0f) {
    stepper.setSpeed(0.0f); // Safely halt the motor instead of holding the previous speed
    return 0.0f;
  }

  // Convert theta_dot (rad/s) to steps per second for the stepper motor
  // Assuming 200 steps per revolution and a gear ratio of 1:1
  float steps_per_revolution = 200.0;
  float gearRatio = 4.0;
  float steps_per_second = (theta_dot / (2 * PI)) * steps_per_revolution * gearRatio;
  if (steps_per_second > 20.0f) {
    steps_per_second = 20.0f; // Ensure we don't set a negative speed
  }
  stepper.setSpeed(steps_per_second);
  return steps_per_second;
}

//*******************************************************//
//*******************************************************//

//********************* ESP32 Setup *********************//
unsigned long lastLoopTime = millis();
void setup()
{
  Serial.begin(115200);
  // while (!Serial);
  delay(500);
  connectWiFi();
  http.setReuse(true);  // keep the TCP connection open between samples
  dataMutex = xSemaphoreCreateMutex();
  delay(500);
  Wire.begin();

  // Initialize sensors on multiplexer channels 0, 1, and 2
  for (uint8_t channel = 0; channel < 3; channel++) {
    tcaselect(channel);
    if (!bme[channel].begin(0x76, &Wire)) {
      Serial.printf("BME280 not found on channel %d\n", channel);
    } else {
      Serial.printf("BME280 initialized on channel %d\n", channel);
    }
  }

  // Initialize PWM for fan control
  ledcSetup(fanAdsorb_CHANNEL, PWM_FREQ, PWM_RESOLUTION);
  ledcSetup(fanRegen_CHANNEL, PWM_FREQ, PWM_RESOLUTION);
  ledcAttachPin(fanAdsorb_PIN, fanAdsorb_CHANNEL);
  ledcAttachPin(fanRegen_PIN, fanRegen_CHANNEL);
  ledcWrite(fanAdsorb_CHANNEL, 255);
  ledcWrite(fanRegen_CHANNEL, 255);

  // Configure Fan 1 (Adsorb) Interrupt
  pinMode(fanAdsorb_TACHO_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(fanAdsorb_TACHO_PIN), tachoISR1, FALLING);

  // Configure Fan 2 (Regen) Interrupt
  pinMode(fanRegen_TACHO_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(fanRegen_TACHO_PIN), tachoISR2, FALLING);

  // Initialize stepper motor
  // Set maximum allowable speed threshold (steps per second)
  stepper.setMaxSpeed(1000);
  // Set constant running speed (steps per second)
  stepper.setSpeed(30);

  // Initialize SSR pin
  pinMode(SSR_PIN, OUTPUT);
  digitalWrite(SSR_PIN, LOW);

  xTaskCreatePinnedToCore(networkTask, "net", 8192, NULL, 1, NULL, 0);

  ssrWindowStart = millis();
  lastLoopTime = millis();
}

//*******************************************************//

//******************* ESP32 Main Loop *******************//

// Loop Timing
const unsigned long LOOP_INTERVAL_MS = 100;  // 100 ms loop interval
void loop() {
  unsigned long now = millis();
  if (now - lastLoopTime >= LOOP_INTERVAL_MS) {
    lastLoopTime += LOOP_INTERVAL_MS;      // += avoids drift (not = now)

    sensorPull(0, sensor1Data[0], sensor1Data[1], sensor1Data[2]);
    sensorPull(1, sensor2Data[0], sensor2Data[1], sensor2Data[2]);
    sensorPull(2, sensor3Data[0], sensor3Data[1], sensor3Data[2]);

    

    // Publish telemetry
    xSemaphoreTake(dataMutex, portMAX_DELAY);
    if (!commsOk()) cmd.heaterOn = false;
    localCmd = cmd;

    float sps;
    if (localCmd.motorOverride) {
      sps = constrain(localCmd.motorOverrideSps, 0.0f, 1000.0f);  // matches setMaxSpeed
      stepper.setSpeed(sps);
    } else {
      float theta_dot = massFlowWaterToThetaDotTransfer(desired_m_water, localCmd.regenPower);
      sps = thetaDotToStepsPerSecond(theta_dot);
    }

    if (!localCmd.heaterOn) {
      heaterPct = 0.0f;
    } else if (localCmd.heaterOverride) {
      heaterPct = constrain(localCmd.heaterOverridePct, 0.0f, 100.0f);
    } else {
      heaterPct = constrain(heaterControl(60, sensor3Data[0]) * 100.0, 0.0, 100.0);
    }
    heaterTargetPct = constrain((int)heaterPct, 0, 100);

    memcpy(telem.s[0], sensor1Data, sizeof(sensor1Data));
    memcpy(telem.s[1], sensor2Data, sizeof(sensor2Data));
    memcpy(telem.s[2], sensor3Data, sizeof(sensor3Data));
    telem.cfmAdsorb = cfmAdsorb;
    telem.cfmRegen  = cfmRegen;
    telem.stepsPerSec = localCmd.motorOn ? sps : 0.0f;
    telem.heaterPct = heaterTargetPct;
    xSemaphoreGive(dataMutex);
  }


  static unsigned long lastTach = millis();
  unsigned long dt = millis() - lastTach;
  if (dt >= 1000) {
    processFanSpeeds(dt);
    lastTach = millis();
  }

  updateHardware();    // reads a local copy of cmd, then does the same as before
}

//*******************************************************//
//*******************************************************//

//********* Sensor, Wifi, and Hardware Functions ********//

void sensorPull(uint8_t channel, float &temp, float &pressure, float &humidity) {
  tcaselect(channel); // Switch multiplexer to target channel

  temp = bme[channel].readTemperature();
  pressure = bme[channel].readPressure();
  humidity = bme[channel].readHumidity();
}

void networkTask(void *) {
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      connectWiFi();                       // blocking is fine here, control loop is unaffected
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }

    // Snapshot telemetry
    Telemetry t;
    xSemaphoreTake(dataMutex, portMAX_DELAY);
    t = telem;
    xSemaphoreGive(dataMutex);

    char payload[512];
    snprintf(payload, sizeof(payload),
      "{\"cfmAdsorb\":%.2f,\"cfmRegen\":%.2f,"
      "\"stepsPerSec\":%.2f,\"heaterPct\":%d,"
      "\"sensor1\":{\"temp\":%.2f,\"pressure\":%.2f,\"humidity\":%.2f},"
      "\"sensor2\":{\"temp\":%.2f,\"pressure\":%.2f,\"humidity\":%.2f},"
      "\"sensor3\":{\"temp\":%.2f,\"pressure\":%.2f,\"humidity\":%.2f}}",
      t.cfmAdsorb, t.cfmRegen,
      t.stepsPerSec, t.heaterPct,
      isnan(t.s[0][0]) ? 0.0 : t.s[0][0], isnan(t.s[0][1]) ? 0.0 : t.s[0][1], isnan(t.s[0][2]) ? 0.0 : t.s[0][2],
      isnan(t.s[1][0]) ? 0.0 : t.s[1][0], isnan(t.s[1][1]) ? 0.0 : t.s[1][1], isnan(t.s[1][2]) ? 0.0 : t.s[1][2],
      isnan(t.s[2][0]) ? 0.0 : t.s[2][0], isnan(t.s[2][1]) ? 0.0 : t.s[2][1], isnan(t.s[2][2]) ? 0.0 : t.s[2][2]);

    http.begin(SERVER_URL);
    http.setTimeout(2000);                 // don't hang forever on a dead server
    http.addHeader("Content-Type", "application/json");
    int code = http.POST(payload);

    if (code == HTTP_CODE_OK) {
      JsonDocument doc;
      DeserializationError err = deserializeJson(doc, http.getStream());
      if (!err) {
        xSemaphoreTake(dataMutex, portMAX_DELAY);
        cmd.fanOn       = doc["fan_on"]       | cmd.fanOn;
        cmd.heaterOn    = doc["heater_on"]    | cmd.heaterOn;
        cmd.motorOn     = doc["motor_on"]     | cmd.motorOn;
        cmd.adsorbPower = doc["adsorb_power"] | cmd.adsorbPower;
        cmd.regenPower  = doc["regen_power"]  | cmd.regenPower;
        cmd.heaterOverride    = doc["heater_override"]     | cmd.heaterOverride;
        cmd.heaterOverridePct = doc["heater_override_pct"] | cmd.heaterOverridePct;
        cmd.motorOverride     = doc["stepper_override"]    | cmd.motorOverride;
        cmd.motorOverrideSps  = doc["stepper_override_sps"]| cmd.motorOverrideSps;
        lastCmdMs = millis();
        xSemaphoreGive(dataMutex);
      } else {
        Serial.printf("JSON error: %s\n", err.c_str());
      }
    } else if (code > 0) {
      Serial.printf("HTTP status %d\n", code);
    } else {
      Serial.printf("POST error: %s\n", http.errorToString(code).c_str());
    }
    http.end();

    vTaskDelay(pdMS_TO_TICKS(SEND_INTERVAL_MS));
  }
}

void updateHardware() {
  static int lastHeaterPct = 0;
  Commands c;
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  if (!commsOk()) cmd.heaterOn = false;
  c = cmd;
  xSemaphoreGive(dataMutex);

  float adsorb = c.fanOn ? constrain(c.adsorbPower, 0.0f, 100.0f) : 0.0f;
  float regen  = c.fanOn ? constrain(c.regenPower,  0.0f, 100.0f) : 0.0f;
  ledcWrite(fanAdsorb_CHANNEL, (uint8_t)(adsorb / 100.0f * 255));
  ledcWrite(fanRegen_CHANNEL,  (uint8_t)(regen  / 100.0f * 255));

  int targetPct = heaterTargetPct;
  if(!c.heaterOn)
  {
    targetPct = 0;
  }
  unsigned long now = millis();
  while (now - ssrWindowStart >= SSR_WINDOW_MS) {
    ssrWindowStart += SSR_WINDOW_MS;
  }

  unsigned long onTime = (SSR_WINDOW_MS * targetPct) / 100;
  if (targetPct > 0 && (now - ssrWindowStart) < onTime) {
    digitalWrite(SSR_PIN, HIGH);
  } else {
    digitalWrite(SSR_PIN, LOW);
  }
  lastHeaterPct = targetPct;

  if (c.motorOn) {
    stepper.runSpeed();
  } else {
    // stepper.stop(); // not calling stepper.runSpeed() effectively stops the motor, no need to call stop(), in fact calling stop causes issues
  }
}

//*******************************************************//

//******************* Control Systems *******************//

float massFlowWaterToThetaDotTransfer(float desired_flow, float regenFanPercent)
{
  //iteratively adjust enthalpy value to find true value. if water flow rate is too low, lower enthalpy. too high, raise.
  //(30*pi^2*r^2*rho*h*omega_desmax)/(m.air*t_test*(omega_3-omega_4)(m.air*(omega_3-omega_4)+30*pi*r^2*rho*h*omega_3))
	//r, pi, rho, h, omega_desmax, t_test all constants
	//other vars will be collected with state sensors

  float m_air = (regenFanPercent/100)*32.66*2.0*0.47195;// L/s of air for both fans
  float omega_3 = rh2ah(sensor1Data[2]/100.0,sensor1Data[0],sensor1Data[1]); //humidity before wheels (at state 3) (updated every cycle)
  float omega_4 = rh2ah(sensor2Data[2]/100.0,sensor2Data[0],sensor2Data[1]); //humidity after wheels (at state 4) (updated every cycle)
  float theta_dot = (30.0 * (omega_3 - omega_4) * PI * PI * pow(r,2)*rho*h*omega_dot)/
  ((omega_3-omega_4)*(m_air*(omega_3-omega_4)+30.0*PI*pow(r,2)*rho*h*omega_3));
  if(m_air * (omega_3 - omega_4) > desired_m_water)
  {
    h += 0.3;
  }
  else
  {
    h -= 0.3;
  }
  return theta_dot;
}

float rh2ah (float rh, float temp, float pressure)
{
  float ps;
  if (temp >= 0.0)
  {
    ps = 610.78 * std::exp((17.27 * temp) / (temp + 237.3));
  }
  else
  {
    ps = 610.78 * std::exp((21.875 * temp) / (temp + 265.5));
  }
  float pa = ps * (rh/100.0)*100;
  float ah = 0.622 * (rh/100.0) * (pa)/(101325.0-pa);
  return ah;
}

double heaterControl(double T_in, double T_sensor)
{
  static double e_prev = 0.0;
  static double perc_prev = 0.0; //all perc vars are percent of full power of heater
  const double A_heater = 0.0056*2.0; // m^2
  const double h_conv = 21.3; // W/(m^2*K) convective coeff
  const double C_th = 50.0; // J/K thermal capacity
  const double P_max = 500.0; // heater power @ 100%
  const double Ts = LOOP_INTERVAL_MS / 1000.0; // 0.1 s
  const double zeta = 0.7; //damping ratio
  const double omega_n = 0.147; // natty freakquency for tr=15s ts=43s

  const double kp = max(0.0, (2.0 * zeta * omega_n * C_th - h_conv * A_heater) / P_max); // prop gain
  const double ki = (C_th * omega_n * omega_n) / P_max; //integ gain

  if (isnan(T_sensor)) { perc_prev = 0.0; e_prev = 0.0; return 0.0; }

  double err = T_in - T_sensor; //temp error
  double b0 = kp + 0.5 * ki * Ts;
  double b1 = 0.5 * ki * Ts - kp;
  double perc_out = constrain(perc_prev + b0 * err + b1 * e_prev, 0.0, 1.0); //updating our percent power with constraint so it doesnt explode

  e_prev = err; //pretty obv tbh
  perc_prev = perc_out; //also obv
  
  return perc_out;
}