/*
 * Détecteur de Mensonge connecté (IoT) - ESP32  [version corrigée]
 * ISI Kef - 3GLA : Malek Aloui, Hamza Rzig, Acef Laatiri, Arij Boudhiba
 *
 * 1) Calibration 10 s -> baseline (moyenne + écart-type) de chaque signal
 * 2) Surveillance : score z par signal, seuils dynamiques
 * 3) Probabilité = max( somme pondérée , 0.85 x signal le plus anormal )
 *    -> un seul signal très anormal (ex. respiration) suffit à déclencher l'alerte
 * 4) Hystérésis + confirmation, LCD, LEDs, buzzer, envoi JSON HTTP POST
 */
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ======================= CONFIGURATION =======================
const char* WIFI_SSID    = "Wokwi-GUEST";
const char* WIFI_PASS    = "";
const int   WIFI_CHANNEL = 6;
const char* SERVER_URL   = "http://192.168.1.10:5000/api/data";  // <- à remplacer par l'URL ngrok
const bool  SEND_ENABLED = true;
const char* DEVICE_ID    = "ESP32-LIE-01";

const uint8_t PIN_BPM = 34, PIN_GSR = 35, PIN_RESP = 32;
const uint8_t PIN_LED_G = 26, PIN_LED_R = 27, PIN_BUZZER = 25, PIN_BTN = 14;

const float BPM_MIN = 50.0f, BPM_MAX = 140.0f;
const float GSR_MIN = 1.0f,  GSR_MAX = 15.0f;
const float RESP_MIN = 6.0f, RESP_MAX = 40.0f;

const uint32_t CALIB_DURATION_MS = 10000;
const uint32_t CALIB_SAMPLE_MS   = 100;
const uint32_t SAMPLE_MS         = 200;
const float    EMA_ALPHA         = 0.3f;
const float    SD_MIN[3]         = { 3.0f, 0.4f, 1.5f };
const float    WEIGHT[3]         = { 0.35f, 0.40f, 0.25f };
const float    Z_FULL            = 4.0f;
const float    SINGLE_SIGNAL_FACTOR = 0.85f;   // un seul signal anormal suffit
const float    TH_ON             = 50.0f;
const float    TH_OFF            = 30.0f;
const uint8_t  CONFIRM_SAMPLES   = 5;
const float    ADAPT_RATE        = 0.002f;
const float    ADAPT_MAX_PROB    = 20.0f;

// ======================= ÉTAT GLOBAL =======================
enum State { ST_CALIB, ST_CALM, ST_STRESS };

LiquidCrystal_I2C lcd(0x27, 20, 4);

State    state = ST_CALIB;
float    filt[3] = { 0, 0, 0 };
bool     filtInit = false;
double   cSum[3], cSq[3];
uint32_t cN = 0;
float    baseMean[3] = { 70, 4, 15 };
float    baseSd[3]   = { 3, 0.4f, 1.5f };
float    prob = 0.0f;
uint8_t  streak = 0;

uint32_t calibStart = 0, lastCalibSample = 0, lastSample = 0, lastLcd = 0;
uint32_t lastSend = 0, lastSerial = 0, lastBlink = 0, lastAlarm = 0;
uint32_t lastWifiTry = 0, httpBlockedUntil = 0, lastBtn = 0;
bool     blinkOn = false;

// ======================= UTILITAIRES =======================
void beep(uint16_t ms) {
  uint32_t end = millis() + ms;
  while (millis() < end) {
    digitalWrite(PIN_BUZZER, HIGH);
    delayMicroseconds(250);
    digitalWrite(PIN_BUZZER, LOW);
    delayMicroseconds(250);
  }
  digitalWrite(PIN_BUZZER, LOW);
}

void alarmTriple() {
  for (int i = 0; i < 3; i++) { beep(120); delay(80); }
}

void lcdLine(uint8_t row, const char* s) {
  char buf[21];
  snprintf(buf, sizeof(buf), "%-20s", s);
  lcd.setCursor(0, row);
  lcd.print(buf);
}

bool wifiOk() { return WiFi.status() == WL_CONNECTED; }

// ======================= ACQUISITION =======================
float readAdc(uint8_t pin) {
  uint32_t s = 0;
  for (int i = 0; i < 8; i++) s += analogRead(pin);
  return s / 8.0f;
}

// Simulation : potentiomètres. Matériel réel : remplacer par MAX30102 / GSR / capteur respiration.
void readRaw(float out[3]) {
  out[0] = BPM_MIN  + (readAdc(PIN_BPM)  / 4095.0f) * (BPM_MAX  - BPM_MIN);
  out[1] = GSR_MIN  + (readAdc(PIN_GSR)  / 4095.0f) * (GSR_MAX  - GSR_MIN);
  out[2] = RESP_MIN + (readAdc(PIN_RESP) / 4095.0f) * (RESP_MAX - RESP_MIN);
}

void updateFilter() {
  float raw[3];
  readRaw(raw);
  if (!filtInit) {
    for (int i = 0; i < 3; i++) filt[i] = raw[i];
    filtInit = true;
  } else {
    for (int i = 0; i < 3; i++) filt[i] = EMA_ALPHA * raw[i] + (1.0f - EMA_ALPHA) * filt[i];
  }
}

// ======================= CALIBRATION =======================
void startCalibration() {
  for (int i = 0; i < 3; i++) { cSum[i] = 0; cSq[i] = 0; }
  cN = 0;
  filtInit = false;
  prob = 0;
  streak = 0;
  state = ST_CALIB;
  calibStart = millis();
  lastCalibSample = 0;
  lcd.clear();
  Serial.println(F("[CALIB] Debut de la calibration (10 s) - sujet au repos"));
  beep(80);
}

void finishCalibration() {
  for (int i = 0; i < 3; i++) {
    float mean = (float)(cSum[i] / cN);
    float var  = (float)(cSq[i] / cN) - mean * mean;
    if (var < 0) var = 0;
    float sd = sqrtf(var);
    baseMean[i] = mean;
    baseSd[i]   = (sd < SD_MIN[i]) ? SD_MIN[i] : sd;
  }
  state = ST_CALM;
  streak = 0;
  lcd.clear();
  Serial.printf("[CALIB] Termine (%lu ech.) | BPM %.1f +/- %.1f | GSR %.2f +/- %.2f | Resp %.1f +/- %.1f\n",
                (unsigned long)cN, baseMean[0], baseSd[0], baseMean[1], baseSd[1], baseMean[2], baseSd[2]);
  beep(300);
}

// ======================= DÉTECTION =======================
void evaluate() {
  float c[3];
  float z0 = (filt[0] - baseMean[0]) / baseSd[0];   // BPM : hausse
  float z1 = (filt[1] - baseMean[1]) / baseSd[1];   // GSR : hausse
  float z2 = (filt[2] - baseMean[2]) / baseSd[2];   // Resp : écart dans les 2 sens

  c[0] = fminf(fmaxf(z0 / Z_FULL, 0.0f), 1.0f);
  c[1] = fminf(fmaxf(z1 / Z_FULL, 0.0f), 1.0f);
  c[2] = fminf(fabsf(z2) / Z_FULL, 1.0f);

  float S    = WEIGHT[0] * c[0] + WEIGHT[1] * c[1] + WEIGHT[2] * c[2];
  float cMax = fmaxf(c[0], fmaxf(c[1], c[2]));
  prob = 100.0f * fmaxf(S, SINGLE_SIGNAL_FACTOR * cMax);

  if (state == ST_CALM) {
    if (prob >= TH_ON) {
      if (++streak >= CONFIRM_SAMPLES) {
        state = ST_STRESS;
        streak = 0;
        lastAlarm = millis();
        Serial.println(F("[ALERTE] Stress / mensonge detecte"));
        alarmTriple();
      }
    } else {
      streak = 0;
    }
    if (prob < ADAPT_MAX_PROB) {
      for (int i = 0; i < 3; i++) baseMean[i] += ADAPT_RATE * (filt[i] - baseMean[i]);
    }
  } else if (state == ST_STRESS) {
    if (prob < TH_OFF) {
      if (++streak >= CONFIRM_SAMPLES) {
        state = ST_CALM;
        streak = 0;
        Serial.println(F("[INFO] Retour au calme"));
      }
    } else {
      streak = 0;
    }
  }
}

// ======================= AFFICHAGE / ACTIONNEURS =======================
void updateLcd() {
  char line[32];

  if (state == ST_CALIB) {
    uint32_t el = millis() - calibStart;
    uint32_t remaining = (el >= CALIB_DURATION_MS) ? 0 : (CALIB_DURATION_MS - el) / 1000 + 1;
    lcdLine(0, "CALIBRATION...");
    snprintf(line, sizeof(line), "Restez calme: %2lus", (unsigned long)remaining);
    lcdLine(1, line);
    snprintf(line, sizeof(line), "BPM:%3.0f GSR:%4.1fuS", filt[0], filt[1]);
    lcdLine(2, line);
    int filled = (int)((el * 20UL) / CALIB_DURATION_MS);
    if (filled > 20) filled = 20;
    char bar[21];
    for (int i = 0; i < 20; i++) bar[i] = (i < filled) ? '#' : '-';
    bar[20] = '\0';
    lcdLine(3, bar);
    return;
  }

  lcdLine(0, state == ST_CALM ? "Etat: CALME (VERITE)" : "!! STRESS/MENSONGE !");
  snprintf(line, sizeof(line), "BPM:%3.0f GSR:%4.1fuS", filt[0], filt[1]);
  lcdLine(1, line);
  snprintf(line, sizeof(line), "Resp:%3.0f/min", filt[2]);
  lcdLine(2, line);
  snprintf(line, sizeof(line), "Proba:%3.0f%% WiFi:%s", prob, wifiOk() ? "OK" : "--");
  lcdLine(3, line);
}

void updateOutputs(uint32_t now) {
  if (state == ST_CALIB) {
    if (now - lastBlink >= 500) { lastBlink = now; blinkOn = !blinkOn; }
    digitalWrite(PIN_LED_G, blinkOn);
    digitalWrite(PIN_LED_R, LOW);
  } else if (state == ST_CALM) {
    digitalWrite(PIN_LED_G, HIGH);
    digitalWrite(PIN_LED_R, LOW);
  } else {
    digitalWrite(PIN_LED_G, LOW);
    digitalWrite(PIN_LED_R, HIGH);
    if (now - lastAlarm >= 1500) { lastAlarm = now; beep(80); }
  }
}

// ======================= RÉSEAU =======================
void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS, WIFI_CHANNEL);
  uint32_t t0 = millis();
  lcdLine(2, "Connexion Wi-Fi...");
  while (!wifiOk() && millis() - t0 < 8000) delay(250);
  lastWifiTry = millis();
  Serial.println(wifiOk() ? F("[WIFI] Connecte") : F("[WIFI] Echec (mode hors-ligne)"));
}

void sendData() {
  if (!SEND_ENABLED) return;
  if (!wifiOk()) {
    if (millis() - lastWifiTry > 10000) {
      lastWifiTry = millis();
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASS, WIFI_CHANNEL);
    }
    return;
  }
  if (millis() < httpBlockedUntil) return;

  char payload[320];
  snprintf(payload, sizeof(payload),
           "{\"device\":\"%s\",\"uptime_ms\":%lu,\"bpm\":%.1f,\"gsr\":%.2f,\"resp\":%.1f,"
           "\"probability\":%.1f,\"state\":\"%s\",\"calibrated\":%s,"
           "\"baseline\":{\"bpm\":%.1f,\"gsr\":%.2f,\"resp\":%.1f}}",
           DEVICE_ID, (unsigned long)millis(), filt[0], filt[1], filt[2], prob,
           state == ST_CALIB ? "CALIBRATION" : (state == ST_CALM ? "CALME" : "STRESS"),
           state == ST_CALIB ? "false" : "true",
           baseMean[0], baseMean[1], baseMean[2]);

  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(1500);
  if (http.begin(client, SERVER_URL)) {
    http.addHeader("Content-Type", "application/json");
    int code = http.POST((uint8_t*)payload, strlen(payload));
    if (code <= 0) {
      httpBlockedUntil = millis() + 5000;
      Serial.printf("[HTTP] Echec (%d)\n", code);
    } else if (code == 200 && http.getString().indexOf("\"calibrate\":true") >= 0) {
      startCalibration();   // commande reçue depuis le dashboard
    }
    http.end();
  }
}

// ======================= SETUP / LOOP =======================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED_G, OUTPUT);
  pinMode(PIN_LED_R, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_BTN, INPUT_PULLUP);
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  lcd.init();
  lcd.backlight();
  lcdLine(0, "DETECTEUR MENSONGE");
  lcdLine(1, "ISI Kef - 3GLA");
  lcdLine(2, "Demarrage...");

  connectWiFi();
  startCalibration();
}

void loop() {
  uint32_t now = millis();

  if (digitalRead(PIN_BTN) == LOW && now - lastBtn > 400) {
    lastBtn = now;
    startCalibration();
  }

  if (state == ST_CALIB) {
    if (now - lastCalibSample >= CALIB_SAMPLE_MS) {
      lastCalibSample = now;
      updateFilter();
      for (int i = 0; i < 3; i++) { cSum[i] += filt[i]; cSq[i] += (double)filt[i] * filt[i]; }
      cN++;
    }
    if (now - calibStart >= CALIB_DURATION_MS && cN > 10) finishCalibration();
  } else if (now - lastSample >= SAMPLE_MS) {
    lastSample = now;
    updateFilter();
    evaluate();
  }

  if (now - lastLcd >= 250) { lastLcd = now; updateLcd(); }
  updateOutputs(now);

  if (now - lastSend >= 1000) { lastSend = now; sendData(); }

  if (now - lastSerial >= 1000) {
    lastSerial = now;
    Serial.printf("BPM=%.1f GSR=%.2f Resp=%.1f Proba=%.0f%% Etat=%s\n", filt[0], filt[1], filt[2], prob,
                  state == ST_CALIB ? "CALIB" : (state == ST_CALM ? "CALME" : "STRESS"));
  }
}