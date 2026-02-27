/*
 * GasGuard ESP32 Firmware
 * ========================
 * Sensors:  DYP-L06 (ultrasonic, UART) + MQ-6 (gas, ADC)
 * Protocol: WebSocket (port 81, primary) + HTTP REST (port 80, fallback)
 * Library:  WebSockets by Markus Sattler (install via Arduino Library Manager)
 *
 * WIRING:
 * ───────────────────────────────────────────
 * DYP-L06 TX  → ESP32 GPIO 16 (UART2 RX)
 * DYP-L06 VCC → 5V
 * DYP-L06 GND → GND
 *
 * MQ-6 AOUT   → ESP32 GPIO 34 (ADC1_CH6)
 * MQ-6 VCC    → 5V
 * MQ-6 GND    → GND
 *
 * LIBRARIES NEEDED (Arduino IDE → Library Manager):
 *   - WebSockets by Markus Sattler  (search: "WebSockets")
 *   - ArduinoJson by Benoit Blanchon
 * ───────────────────────────────────────────
 */

#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <ArduinoJson.h>

// ─── WiFi Credentials ──────────────────────────────────────
const char* WIFI_SSID     = "YOUR_WIFI_SSID";
const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";

// ─── Pin Definitions ───────────────────────────────────────
#define MQ6_PIN        34    // ADC pin for MQ-6 analog output
#define DYP_RX_PIN     16    // UART2 RX — connects to DYP-L06 TX
#define DYP_TX_PIN     17    // UART2 TX — not used but required by HardwareSerial

// ─── Server Ports ──────────────────────────────────────────
#define HTTP_PORT      80
#define WS_PORT        81

// ─── MQ-6 Calibration ──────────────────────────────────────
// Adjust RZERO after 48h sensor warmup in clean air
// Formula: Rs/R0 curve for LPG on MQ-6 datasheet
#define MQ6_RL_KOHM    10.0   // Load resistance on your board (kΩ)
#define MQ6_RZERO      9.83   // Calibrated R0 in clean air (adjust this!)
#define VCC            3.3    // ESP32 ADC reference voltage
#define ADC_MAX        4095.0 // 12-bit ADC

// ─── DYP-L06 ───────────────────────────────────────────────
HardwareSerial dypSerial(2);  // UART2

// ─── Servers ───────────────────────────────────────────────
WebServer       httpServer(HTTP_PORT);
WebSocketsServer wsServer(WS_PORT);

// ─── State ─────────────────────────────────────────────────
float   currentDistance   = -1;   // mm
float   currentPPM        = 0;
float   currentTemp       = 0;
int     wsClientCount     = 0;
unsigned long lastBroadcast = 0;
const unsigned long BROADCAST_INTERVAL = 1000; // ms between WS broadcasts

// ─── DYP-L06 Reading ───────────────────────────────────────
// The DYP-L06 sends 4 bytes: 0xFF, HIGH, LOW, CHECKSUM
// Distance (mm) = (HIGH << 8) | LOW
float readDYP() {
  // Flush any stale bytes to get clean frame alignment
  while (dypSerial.available() > 4) dypSerial.read();

  if (dypSerial.available() >= 4) {
    byte buf[4];
    dypSerial.readBytes(buf, 4);

    if (buf[0] != 0xFF) {
      // Out of sync — flush and wait for next cycle
      while (dypSerial.available()) dypSerial.read();
      return currentDistance; // return last known value
    }

    byte checksum = (buf[0] + buf[1] + buf[2]) & 0xFF;
    if (checksum != buf[3]) {
      Serial.println("[DYP] Checksum mismatch");
      return currentDistance;
    }

    float dist = (float)((buf[1] << 8) | buf[2]);

    // Sanity check: DYP-L06 range is 200mm – 4500mm
    if (dist < 30 || dist > 5000) {
      return currentDistance; // ignore out-of-range
    }

    return dist;
  }
  return currentDistance; // no new data
}

// ─── MQ-6 PPM Calculation ─────────────────────────────────
// Uses the standard Rs/R0 ratio method from MQ-6 datasheet
// LPG curve: PPM ≈ A * (Rs/R0)^B  where A=1000, B=-2.2 (approximate)
float readMQ6PPM() {
  // Average 10 samples to reduce noise
  long sum = 0;
  for (int i = 0; i < 10; i++) {
    sum += analogRead(MQ6_PIN);
    delay(2);
  }
  float rawADC = sum / 10.0;

  float voltage = (rawADC / ADC_MAX) * VCC;

  // Avoid division by zero
  if (voltage < 0.01) return 0;

  // Rs = (Vcc - Vout) / Vout * RL
  float rs = ((VCC - voltage) / voltage) * MQ6_RL_KOHM;

  float ratio = rs / MQ6_RZERO;

  // LPG PPM from datasheet curve (log-log linear regression)
  float ppm = 1000.0 * pow(ratio, -2.2);

  return constrain(ppm, 0, 5000);
}

// ─── Build Sensor JSON ─────────────────────────────────────
String buildSensorJSON() {
  StaticJsonDocument<256> doc;

  doc["distance"]    = (int)currentDistance;
  doc["gas_ppm"]     = (float)round(currentPPM * 10) / 10.0;  // 1 decimal
  doc["temperature"] = (float)round(currentTemp * 10) / 10.0;
  doc["rssi"]        = WiFi.RSSI();
  doc["uptime_ms"]   = millis();
  doc["heap"]        = ESP.getFreeHeap();

  String output;
  serializeJson(doc, output);
  return output;
}

// ─── HTTP Handlers ─────────────────────────────────────────
void handleSensorHTTP() {
  // CORS headers — required so browser can fetch from different origin
  httpServer.sendHeader("Access-Control-Allow-Origin", "*");
  httpServer.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
  httpServer.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  httpServer.sendHeader("Cache-Control", "no-cache");

  if (httpServer.method() == HTTP_OPTIONS) {
    httpServer.send(204);
    return;
  }

  httpServer.send(200, "application/json", buildSensorJSON());
}

void handleStatus() {
  httpServer.sendHeader("Access-Control-Allow-Origin", "*");
  StaticJsonDocument<128> doc;
  doc["status"]    = "ok";
  doc["ws_port"]   = WS_PORT;
  doc["ws_clients"]= wsClientCount;
  doc["ip"]        = WiFi.localIP().toString();
  doc["uptime_s"]  = millis() / 1000;
  String out;
  serializeJson(doc, out);
  httpServer.send(200, "application/json", out);
}

void handleNotFound() {
  httpServer.sendHeader("Access-Control-Allow-Origin", "*");
  httpServer.send(404, "text/plain", "Not found. Use GET /sensor");
}

// ─── WebSocket Event Handler ───────────────────────────────
void onWebSocketEvent(uint8_t clientNum, WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {

    case WStype_CONNECTED: {
      IPAddress ip = wsServer.remoteIP(clientNum);
      Serial.printf("[WS] Client #%u connected from %s\n", clientNum, ip.toString().c_str());
      wsClientCount++;

      // Send current readings immediately on connect
      String json = buildSensorJSON();
      wsServer.sendTXT(clientNum, json);
      break;
    }

    case WStype_DISCONNECTED:
      Serial.printf("[WS] Client #%u disconnected\n", clientNum);
      wsClientCount = max(0, wsClientCount - 1);
      break;

    case WStype_TEXT: {
      // Handle ping from app — respond with pong
      String msg = String((char*)payload);
      if (msg.indexOf("\"ping\"") >= 0) {
        wsServer.sendTXT(clientNum, "{\"pong\":1}");
      }
      break;
    }

    case WStype_ERROR:
      Serial.printf("[WS] Error on client #%u\n", clientNum);
      break;

    default:
      break;
  }
}

// ─── WiFi Setup ────────────────────────────────────────────
void setupWiFi() {
  Serial.printf("\nConnecting to WiFi: %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 30) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n✅ WiFi Connected!");
    Serial.printf("   IP Address : http://%s\n", WiFi.localIP().toString().c_str());
    Serial.printf("   HTTP API   : http://%s:%d/sensor\n", WiFi.localIP().toString().c_str(), HTTP_PORT);
    Serial.printf("   WebSocket  : ws://%s:%d\n", WiFi.localIP().toString().c_str(), WS_PORT);
    Serial.printf("   Signal     : %d dBm\n", WiFi.RSSI());
  } else {
    Serial.println("\n❌ WiFi connection failed! Check credentials.");
    Serial.println("   Running in offline mode...");
  }
}

// ─── SETUP ─────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  Serial.println("\n=============================");
  Serial.println("  GasGuard ESP32 Firmware");
  Serial.println("=============================");

  // Init DYP-L06 on UART2
  dypSerial.begin(9600, SERIAL_8N1, DYP_RX_PIN, DYP_TX_PIN);
  Serial.printf("[DYP] Sensor on UART2 RX=%d TX=%d @ 9600 baud\n", DYP_RX_PIN, DYP_TX_PIN);

  // Configure MQ-6 ADC
  analogReadResolution(12);       // 12-bit = 0-4095
  analogSetAttenuation(ADC_11db); // for 0-3.3V full range
  Serial.printf("[MQ6] ADC on GPIO%d\n", MQ6_PIN);

  // Connect WiFi
  setupWiFi();

  // HTTP REST server
  httpServer.on("/sensor",  HTTP_GET,     handleSensorHTTP);
  httpServer.on("/sensor",  HTTP_OPTIONS, handleSensorHTTP); // CORS preflight
  httpServer.on("/status",  HTTP_GET,     handleStatus);
  httpServer.onNotFound(handleNotFound);
  httpServer.begin();
  Serial.printf("[HTTP] Server started on port %d\n", HTTP_PORT);

  // WebSocket server
  wsServer.begin();
  wsServer.onEvent(onWebSocketEvent);
  Serial.printf("[WS]   Server started on port %d\n", WS_PORT);

  Serial.println("\n--- Ready. Streaming sensor data ---\n");
}

// ─── LOOP ──────────────────────────────────────────────────
void loop() {
  // Handle WebSocket events
  wsServer.loop();

  // Handle HTTP requests
  httpServer.handleClient();

  // Read sensors
  float newDist = readDYP();
  if (newDist > 0) currentDistance = newDist;

  currentPPM  = readMQ6PPM();
  currentTemp = temperatureRead(); // ESP32 internal sensor (~±5°C, rough)

  // Broadcast to all connected WebSocket clients every BROADCAST_INTERVAL ms
  unsigned long now = millis();
  if (now - lastBroadcast >= BROADCAST_INTERVAL) {
    lastBroadcast = now;

    if (wsClientCount > 0) {
      String json = buildSensorJSON();
      wsServer.broadcastTXT(json);
    }

    // Also print to Serial for debugging
    Serial.printf("[DATA] dist=%.0fmm | ppm=%.1f | temp=%.1f°C | rssi=%ddBm | ws_clients=%d\n",
      currentDistance, currentPPM, currentTemp, WiFi.RSSI(), wsClientCount);
  }

  // Reconnect WiFi if dropped
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastReconnect = 0;
    if (now - lastReconnect > 10000) {
      lastReconnect = now;
      Serial.println("[WiFi] Reconnecting...");
      WiFi.reconnect();
    }
  }
}

/*
 * ─── CALIBRATION GUIDE ─────────────────────────────────────
 *
 * MQ-6 Sensor Warmup:
 *   The MQ-6 requires 24-48 hours of continuous power for stable readings.
 *   After warmup, calibrate MQ6_RZERO:
 *
 *   1. Place sensor in clean fresh air (outdoors)
 *   2. Power on and let run for 5 minutes
 *   3. Open Serial Monitor at 115200 baud
 *   4. Read the [DATA] lines and note the raw ADC value
 *   5. Calculate: Rs = ((3.3 - V) / V) * 10.0   where V = adc/4095 * 3.3
 *   6. Set MQ6_RZERO = Rs (this is your clean-air resistance)
 *
 * DYP-L06 Cylinder Calibration:
 *   1. With FULL cylinder: note distance reading → set as "fullHeight" in app (e.g. 50mm)
 *   2. With EMPTY cylinder: note distance reading → set as "emptyHeight" (e.g. 300mm)
 *   3. App will linearly interpolate gas % between these two values
 *
 * ─── IMPORTANT NOTES ───────────────────────────────────────
 *
 * Mixed Content (HTTPS → HTTP):
 *   If you access this app from https://yourapp.vercel.app, the browser
 *   will BLOCK the WebSocket (ws://) and HTTP (http://) connections
 *   because they are plain HTTP from an HTTPS page.
 *
 *   Solutions (choose ONE):
 *   A) Access the app over HTTP from your local network:
 *      → Open a static server on your PC: npx serve .
 *      → Access via http://192.168.1.xx:PORT (not https)
 *
 *   B) Host the app ON the ESP32 itself using SPIFFS/LittleFS
 *      → Flash index.html to SPIFFS → httpServer.serveStatic("/", SPIFFS, "/")
 *      → Access via http://ESP32_IP — same origin = no mixed content!
 *
 *   C) Use a local Caddy/nginx reverse proxy with self-signed SSL
 *      → Adds SSL to ESP32 traffic so https app can reach wss://
 *
 * ───────────────────────────────────────────────────────────
 */
