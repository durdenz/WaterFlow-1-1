/*******************************************************
 * ESP32 Water Meter → Firebase (Meter_Readings node)
 * - LCD + Web UI (flow/pressure/daily & units)
 * - Writes to:
 *   Meter_Readings/Daily_consumption  (float, liters today)
 *   Meter_Readings/Flow_Rate          (float, L/min)
 *   Meter_Readings/Monthly_Units      (int,   Liters for current month)
 *   Meter_Readings/Pressure           (float, bar)
 *   Meter_Readings/Total_Units        (int,   cumulative Liters)
 *   Meter_Readings/ts                 (int,   epoch seconds)
 *******************************************************/

#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <math.h>
#include <time.h>

/************** Wi-Fi **************/
// const char* ssid     = "CXNK94K6F";
// const char* password = "PCx8120059";

const char* ssid     = "Epiphany";
const char* password = "Jeanneau452";

// const char* ssid     = "Abyss";
// const char* password = "Tigress1";

/************** Sensor **************/
const int   SENSOR_PIN = 14;
float       calibrationFactor = 7.5f;     // tune for your flow sensor
volatile uint16_t pulseCount = 0;

unsigned long lastMillis = 0;
const long    interval   = 1000;          // compute every 1 s

/************** Pipe **************/
const float pipeDiameter = 0.0127f;       // 12.7 mm ID
const float pipeArea     = 3.1416f * pow(pipeDiameter / 2.0f, 2);

/************** Relay **************/
#define RELAY_PIN 5                        // Active LOW

/************** Web **************/
WebServer server(80);

/************** Persistent counters **************/
Preferences preferences;

const unsigned long thirtyDaysInSeconds = 30UL * 24UL * 60UL * 60UL;

struct WaterData {
  float totalLiters;          // cumulative
  float monthlyLiters;        // rolling 30 days
  float dailyLiters;          // today
  int   totalUnits;           // floor(monthlyLiters/1000)
  int   lastRecordedDay;      // for daily reset
  unsigned long lastMonthlyReset; // epoch seconds anchor
} waterData;

/************** Firebase throttle **************/
unsigned long lastFBMillis = 0;
const unsigned long fbInterval = 5000;    // upload every 5 s

/**************** ISR ****************/
void IRAM_ATTR pulseCounter() { pulseCount++; }

/**************** Persistence ****************/
void saveWaterData() {
  preferences.putBytes("waterData", &waterData, sizeof(waterData));
 }

void loadWaterData() {
  size_t len = preferences.getBytesLength("waterData");
 if (len == sizeof(waterData)) {
    preferences.getBytes("waterData", &waterData, sizeof(waterData));
  } else {
    waterData.totalLiters = 0.0f;
    waterData.monthlyLiters = 0.0f;
    waterData.dailyLiters = 0.0f;
    waterData.totalUnits = 0;
    waterData.lastRecordedDay = -1;
    waterData.lastMonthlyReset = 0;
  }
}

/**************** Web UI ****************/
void handleRoot() {
  server.send(200, "text/html", R"rawliteral(
    <!DOCTYPE html>
    <html>
    <head>
      <title>Water Flow Monitor</title>
      <meta name="viewport" content="width=device-width, initial-scale=1">
      <link href="https://fonts.googleapis.com/icon?family=Material+Icons" rel="stylesheet">
      <style>
        :root{ --card-pad:20px; --radius:16px; }
        *{box-sizing:border-box}
        body{ background:#f0f4f8; font-family:'Segoe UI',Arial,sans-serif; margin:0; padding:0; }
        .container{ max-width:980px; margin:32px auto; padding:0 16px 24px; }
        .header{ background:#fff; border-radius:var(--radius); box-shadow:0 4px 16px rgba(0,0,0,.08);
                 padding:20px; display:flex; align-items:center; justify-content:space-between; margin-bottom:16px; }
        h1{ color:#2196F3; margin:0; font-size:1.6rem; font-weight:700; display:flex; align-items:center; gap:10px; }
        .live{ width:10px; height:10px; background:#4caf50; border-radius:50%; animation:blink 1s infinite; display:inline-block }
        @keyframes blink{0%,100%{opacity:1}50%{opacity:.3}}
        .grid{ display:grid; grid-template-columns:repeat(2,minmax(240px,1fr)); gap:16px; }
        @media (max-width:720px){ .grid{ grid-template-columns:1fr; } }
        .card{ background:#fff; border-radius:var(--radius); box-shadow:0 4px 16px rgba(0,0,0,.08); padding:var(--card-pad); text-align:center; }
        .label{ font-size:1.35rem; color:#37474F; margin:2px 0 8px; font-weight:600; display:flex; align-items:center; justify-content:center; gap:8px; }
        .reading{ font-size:3.0rem; margin:2px 0 10px; font-weight:800; line-height:1.1; }
        .unit{ font-size:.45em; font-weight:600; color:#546E7A; margin-left:4px; }
        .subreading{ font-size:1.4rem; color:#455A64; font-weight:700; }
        .actions{ margin-left:auto; display:flex; gap:8px; flex-wrap:wrap; }
        button{ padding:10px 14px; background:#2196F3; color:#fff; border:none; border-radius:10px; cursor:pointer; font-size:.95em; }
        button:hover{ background:#1976D2 }
        .btn-warn{ background:#FF9800 } .btn-warn:hover{ background:#F57C00 }
        .btn-red{ background:#f44336 } .btn-red:hover{ background:#d32f2f }
      </style>
      <script>
        function fetchData(){
          fetch('/data').then(r=>r.json()).then(d=>{
            document.getElementById('units_total').textContent = d.totalUnitsCumulative;
            document.getElementById('units_month').textContent = d.totalUnits;
            document.getElementById('flow').textContent = d.flowRate.toFixed(2);
            document.getElementById('pressure').textContent = d.pressureBar.toFixed(3);
            document.getElementById('daily').textContent = d.dailyLiters.toFixed(3);
          });
        }
        function resetUsage(){ if(confirm("Reset monthly usage now?")) fetch('/reset').then(fetchData); }
        function resetCumulative(){ if(confirm("Reset Cumulative now?")) fetch('/resetCumulative').then(fetchData); }
        function relayOn(){ fetch('/on'); }
        function relayOff(){ fetch('/off'); }
        setInterval(fetchData, 1000); window.onload = fetchData;
      </script>
    </head>
    <body>
      <div class="container">
        <div class="header">
          <h1><span class="material-icons">opacity</span>Water Flow Monitor <span class="live"></span></h1>
          <div class="actions">
            <!-- <button class="btn-red" onclick="relayOn()">Relay ON</button> -->
            <!-- <button class="btn-red" onclick="relayOff()">Relay OFF</button> -->
            <button class="btn-red" onclick="resetCumulative()">Reset Cumulative</button>
            <button class="btn-warn" onclick="resetUsage()">Reset Monthly</button>
          </div>
        </div>
        <div class="grid">
          <div class="card">
            <div class="label"><span class="material-icons">stacked_bar_chart</span>Total Units (Cumulative)</div>
            <div class="reading"><span id="units_total">0</span><span class="unit">Liters</span></div>
          </div>
          <div class="card">
            <div class="label"><span class="material-icons">calendar_view_month</span>Monthly Units</div>
            <div class="reading"><span id="units_month">0</span><span class="unit">Liters</span></div>
          </div>
          <div class="card">
            <div class="label"><span class="material-icons">speed</span>Flow &amp; Pressure</div>
            <div class="reading"><span id="flow">0.00</span><span class="unit">L/min</span></div>
            <div class="subreading"><span id="pressure">0.000</span><span class="unit">bar</span></div>
          </div>
          <div class="card">
            <div class="label"><span class="material-icons">calendar_today</span>Today</div>
            <div class="reading"><span id="daily">0.000</span><span class="unit">Liters</span></div>
          </div>
        </div>
      </div>
    </body>
    </html>
  )rawliteral");
}

void handleData() {
  float flowRateLocal = (pulseCount / calibrationFactor);   // L/min
  float flowRateM3ps  = flowRateLocal / 1000.0f / 60.0f;
  float velocity      = flowRateM3ps / pipeArea;
  float rho           = 997.0f;
  float pressurePa    = 0.5f * rho * velocity * velocity;
  float pressureBar   = pressurePa / 100000.0f;

  int totalUnitsCumulative = static_cast<int>(waterData.totalLiters);

  String json = "{";
  json += "\"flowRate\":" + String(flowRateLocal, 2) + ",";
  json += "\"pressureBar\":" + String(pressureBar, 3) + ",";
  json += "\"dailyLiters\":" + String(waterData.dailyLiters, 3) + ",";
  json += "\"totalUnits\":" + String(waterData.totalUnits) + ",";
  json += "\"totalUnitsCumulative\":" + String(totalUnitsCumulative);
  json += "}";
  server.send(200, "application/json", json);
}

void handleReset() {
  waterData.monthlyLiters = 0;
  waterData.dailyLiters   = 0;
  waterData.totalUnits    = 0;
  waterData.lastMonthlyReset = 0;
  waterData.lastRecordedDay  = -1;
  saveWaterData();
  server.send(200, "text/plain", "Monthly usage reset.");
}

void handleResetCumulative() {
  waterData.totalLiters = 0;
  saveWaterData();
  server.send(200, "text/plain", "Cumulative Usage reset.");
}

void handleRelayOn()  { digitalWrite(RELAY_PIN, LOW);  server.send(200, "text/plain", "Relay ON");  }
void handleRelayOff() { digitalWrite(RELAY_PIN, HIGH); server.send(200, "text/plain", "Relay OFF"); }

/**************** Setup ****************/
void setup() {
  Serial.begin(9600);

  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, HIGH); // default OFF (active LOW)

  // WiFi
  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
  Serial.println("\nIP: " + WiFi.localIP().toString());

  // NTP (Sri Lanka GMT+5:30)
  configTime(-21600, 3600, "pool.ntp.org"); // CDT
  struct tm timeinfo;

  Serial.println("\n\nContacting NTP Server");
  while (!getLocalTime(&timeinfo)) { Serial.println("\n\nWaiting for NTP..."); delay(1000); }

  Serial.println(&timeinfo, "%A, %B %d %Y %H:%M:%S"); // GADIV

  // Pulse input
  pinMode(SENSOR_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(SENSOR_PIN), pulseCounter, FALLING);
  lastMillis = millis();

  // Preferences
  preferences.begin("water-data", false);
  loadWaterData();
  if (waterData.lastRecordedDay == -1) waterData.lastRecordedDay = timeinfo.tm_mday;
  saveWaterData();

  // Web
  server.on("/", handleRoot);
  server.on("/data", handleData);
  server.on("/reset", handleReset);
  server.on("/resetCumulative", handleResetCumulative);
  server.on("/on", handleRelayOn);
  server.on("/off", handleRelayOff);
  server.begin();
}

/**************** Loop ****************/
void loop() {
  server.handleClient();
  unsigned long currentMillis = millis();

  if (currentMillis - lastMillis >= interval) {
    detachInterrupt(digitalPinToInterrupt(SENSOR_PIN));

    float flowRate = (pulseCount / calibrationFactor);   // L/min in this 1s window
    float incrementLiters = (flowRate / 60.0f);          // liters this second

    // Accumulators
    waterData.totalLiters   += incrementLiters;
    waterData.monthlyLiters += incrementLiters;
    waterData.dailyLiters   += incrementLiters;

     // Monthly units
    waterData.totalUnits = static_cast<int>(waterData.monthlyLiters);

    // Time-based resets
    struct tm timeinfo;
    time_t nowEpoch;
    if (getLocalTime(&timeinfo)) {
      nowEpoch = mktime(&timeinfo);

      if (timeinfo.tm_mday != waterData.lastRecordedDay) {
        waterData.dailyLiters = 0;
        waterData.lastRecordedDay = timeinfo.tm_mday;
      }

      if (waterData.lastMonthlyReset == 0) {
        waterData.lastMonthlyReset = nowEpoch;
      } else if ((nowEpoch - waterData.lastMonthlyReset) >= thirtyDaysInSeconds) {
        waterData.monthlyLiters = 0;
        waterData.totalUnits = 0;
        waterData.dailyLiters = 0; // optional
        waterData.lastMonthlyReset = nowEpoch;
      }
    }

     saveWaterData();

    // Compute pressure (for Firebase & UI parity)
    float flowRateM3ps = flowRate / 1000.0f / 60.0f;
    float velocity     = flowRateM3ps / pipeArea;
    float rho          = 997.0f;
    float pressurePa   = 0.5f * rho * velocity * velocity;
    float pressureBar  = pressurePa / 100000.0f;

    // Throttled push to Firebase (every fbInterval)
    if (WiFi.status() == WL_CONNECTED && (currentMillis - lastFBMillis >= fbInterval)) {
      unsigned long ts = 0;
      if (getLocalTime(&timeinfo)) ts = (unsigned long)mktime(&timeinfo);
     // pushToFirebase(flowRate, pressureBar, ts);
      lastFBMillis = currentMillis;
    }

    pulseCount = 0;
    lastMillis = currentMillis;
    attachInterrupt(digitalPinToInterrupt(SENSOR_PIN), pulseCounter, FALLING);
  }
}