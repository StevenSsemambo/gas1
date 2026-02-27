# GasGuard 🔥 — Smart LPG Monitor (WebSocket Edition)

Real-time LPG gas level monitoring and leak detection PWA.  
Connects to ESP32 via **WebSocket (primary)** with automatic **HTTP REST fallback**.

---

## Connection Architecture

```
GasGuard App (Browser)
        │
        ▼
ws://ESP32_IP:81  ◄── WebSocket (primary, real-time push)
        │ fails?
        ▼
http://ESP32_IP:80/sensor  ◄── HTTP REST polling (fallback)
```

The app tries WebSocket first (4s timeout). If the ESP32 doesn't support WS or the connection fails, it automatically falls back to polling the HTTP endpoint every N seconds.

---

## File Structure

```
gasguard/
├── index.html              ← Main PWA app
├── manifest.json           ← PWA manifest
├── sw.js                   ← Service worker (offline + notifications)
├── vercel.json             ← Vercel deployment config
└── gasguard_esp32/
    └── gasguard_esp32.ino  ← Complete ESP32 firmware
```

---

## ESP32 Setup

### Install Libraries (Arduino IDE → Library Manager)
1. **WebSockets** by Markus Sattler
2. **ArduinoJson** by Benoit Blanchon

### Wiring

| Component | ESP32 Pin | Notes |
|-----------|-----------|-------|
| DYP-L06 TX | GPIO 16 (UART2 RX) | Sensor TX → ESP32 RX |
| DYP-L06 VCC | 5V | |
| DYP-L06 GND | GND | |
| MQ-6 AOUT | GPIO 34 (ADC) | Analog output only |
| MQ-6 VCC | 5V | |
| MQ-6 GND | GND | |

### Flash the Firmware
1. Open `gasguard_esp32/gasguard_esp32.ino` in Arduino IDE
2. Set your WiFi credentials:
   ```cpp
   const char* WIFI_SSID     = "YOUR_SSID";
   const char* WIFI_PASSWORD = "YOUR_PASSWORD";
   ```
3. Select **ESP32 Dev Module** (Tools → Board)
4. Flash. Open Serial Monitor (115200 baud)
5. Note the IP address printed — enter it in the app Settings

### Endpoints Exposed

| Endpoint | Description |
|----------|-------------|
| `ws://IP:81` | WebSocket — real-time JSON push |
| `http://IP:80/sensor` | HTTP GET — single JSON reading |
| `http://IP:80/status` | HTTP GET — connection info |

### JSON Format (sent by ESP32)
```json
{
  "distance": 125,
  "gas_ppm": 48.5,
  "temperature": 28.3,
  "rssi": -62,
  "uptime_ms": 48291,
  "heap": 241320
}
```

---

## App Configuration (Settings Tab)

| Field | Description | Default |
|-------|-------------|---------|
| ESP32 IP | Your ESP32's local IP address | 192.168.1.100 |
| HTTP Port | ESP32 HTTP server port | 80 |
| WebSocket Port | ESP32 WS server port | 81 |
| HTTP Endpoint | REST API path | /sensor |
| Poll Interval | HTTP fallback polling rate (s) | 2 |
| Empty Height (mm) | DYP distance when cylinder is empty | 300 |
| Full Height (mm) | DYP distance when cylinder is full | 50 |
| Low Gas Threshold | Alert level (%) | 15 |

---

## ⚠️ Mixed Content Warning (Important!)

When the app is hosted on **HTTPS** (e.g. Vercel), browsers **block** connections to plain `ws://` and `http://` endpoints.

### ✅ Recommended Solutions

**Option A — Access app via HTTP on local network (simplest)**
```bash
# On your PC, in the gasguard folder:
npx serve .
# Then open: http://YOUR_PC_IP:3000 on your phone
```
Same WiFi network → no mixed content.

**Option B — Host app directly on ESP32 (best for standalone use)**
- Upload `index.html` to ESP32 SPIFFS/LittleFS
- Add to firmware: `httpServer.serveStatic("/", SPIFFS, "/");`
- Access via `http://ESP32_IP` — same origin, no issues

**Option C — GitHub Pages with HTTP (free)**
- Host on GitHub Pages
- Add `<meta http-equiv="Content-Security-Policy" content="upgrade-insecure-requests">` workaround doesn't apply for WS
- Use the HTTP fallback polling mode only

---

## Gas Leak Thresholds

| Severity | PPM Range | Action |
|----------|-----------|--------|
| Safe | 0 – 100 | Monitor normally |
| Low | 101 – 300 | Ventilate, check connections |
| Medium | 301 – 600 | Close valve, evacuate room |
| High | 601 – 1000 | Evacuate building, call fire brigade |
| Critical | > 1000 | IMMEDIATE evacuation, explosion risk |

---

## Deploy to Vercel

```bash
npm i -g vercel
vercel deploy
```

Or connect your GitHub repo at vercel.com for auto-deploy.

> Note: HTTPS deployment works perfectly for demo mode and for app logic.
> For real ESP32 connection use HTTP hosting (Option A or B above).

---

## MQ-6 Calibration

The MQ-6 needs 24-48h warmup. After warmup:
1. Place sensor in clean air outdoors
2. Read ADC values from Serial Monitor
3. Calculate: `Rs = ((3.3 - V) / V) * 10.0`
4. Set `MQ6_RZERO = Rs` in firmware

---

MIT License — Built for real-world LPG safety monitoring.
