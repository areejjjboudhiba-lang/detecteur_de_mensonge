#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <math.h>

const char* WIFI_SSID = "Wokwi-GUEST";
const char* WIFI_PASS = "";

#define ENABLE_HTTP true
const char* SERVER_URL = "https://camisole-stout-lemon.ngrok-free.dev/api/data";
const char* DEVICE_ID  = "esp32-lie-01";

const int PIN_BPM    = 34;
const int PIN_GSR    = 35;
const int PIN_RESP   = 32;
const int PIN_LED_G  = 26;
const int PIN_LED_R  = 27;
const int PIN_BUZZER = 25;
const int PIN_BTN    = 14;

const uint32_t SAMPLE_PERIOD_MS = 100;
const uint32_t SEND_PERIOD_MS   = 1000;
const uint32_t LCD_PERIOD_MS    = 250;
const uint32_t CALIB_DURATION   = 10000;

const float BPM_MIN  = 40.0f,  BPM_MAX  = 180.0f;
const float GSR_MIN  = 0.5f,   GSR_MAX  = 20.0f;
const float RESP_MIN = 6.0f,   RESP_MAX = 36.0f;

const float SD_FLOOR_BPM  = 4.0f;
const float SD_FLOOR_GSR  = 0.5f;
const float SD_FLOOR_RESP = 1.5f;

const float W_BPM = 0.40f, W_GSR = 0.40f, W_RESP = 0.20f;

const float TH_STRESS_ON  = 30.0f, TH_STRESS_OFF = 22.0f;
const float TH_LIE_ON     = 55.0f, TH_LIE_OFF    = 45.0f;

enum State { ST_CALIB, ST_CALM, ST_STRESS, ST_LIE };

struct Stat {
  uint32_t n = 0;
  float mean = 0, m2 = 0;
  void reset() { n = 0; mean = 0; m2 = 0; }
  void add(float x) {
    n++;
    float d = x - mean;
    mean += d / n;
    m2 += d * (x - mean);
  }
  float sd() const { return n > 1 ? sqrtf(m2 / (n - 1)) : 0.0f; }
};

LiquidCrystal_I2C lcd(0x27, 20, 4);

Stat sBpm, sGsr, sResp;
float bpm = 0, gsr = 0, resp = 0;
bool  filterInit = false;
float score = 0;
State state = ST_CALIB;
uint32_t calibStart = 0;

uint32_t lastSample = 0, lastSend = 0, lastLcd = 0, lastWifiTry = 0;
uint32_t lastBtn = 0;
bool buzzerOn = false;

void buzzerStart() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  tone(PIN_BUZZER, 2000);
#else
  ledcWriteTone(0, 2000);
#endif
}
void buzzerStop() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  noTone(PIN_BUZZER);
#else
  ledcWriteTone(0, 0);
#endif
}

float readAdcNorm(int pin) {
  uint32_t acc = 0;
  for (int i = 0; i < 8; i++) acc += analogRead(pin);
  return (acc / 8.0f) / 4095.0f;
}

float readBpm()  { return BPM_MIN  + readAdcNorm(PIN_BPM)  * (BPM_MAX  - BPM_MIN);  }
float readGsr()  { return GSR_MIN  + readAdcNorm(PIN_GSR)  * (GSR_MAX  - GSR_MIN);  }
float readResp() { return RESP_MIN + readAdcNorm(PIN_RESP) * (RESP_MAX - RESP_MIN); }

float clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }

float zNorm(float z) { return clamp01((z - 1.0f) / 3.0f); }

float computeInstantScore() {
  float zB = (bpm  - sBpm.mean)  / fmaxf(sBpm.sd(),  SD_FLOOR_BPM);
  float zG = (gsr  - sGsr.mean)  / fmaxf(sGsr.sd(),  SD_FLOOR_GSR);
  float zR = fabsf(resp - sResp.mean) / fmaxf(sResp.sd(), SD_FLOOR_RESP);

  float s = W_BPM * zNorm(zB) + W_GSR * zNorm(zG) + W_RESP * zNorm(zR);
  return 100.0f * s;
}

void updateState() {
  switch (state) {
    case ST_LIE:
      if (score < TH_LIE_OFF) state = (score >= TH_STRESS_ON) ? ST_STRESS : ST_CALM;
      break;
    case ST_STRESS:
      if (score >= TH_LIE_ON) state = ST_LIE;
      else if (score < TH_STRESS_OFF) state = ST_CALM;
      break;
    case ST_CALM:
      if (score >= TH_LIE_ON) state = ST_LIE;
      else if (score >= TH_STRESS_ON) state = ST_STRESS;
      break;
    default: break;
  }
}

const char* stateCode() {
  switch (state) {
    case ST_CALIB:  return "CALIBRATION";
    case ST_CALM:   return "CALME";
    case ST_STRESS: return "STRESS";
    case ST_LIE:    return "MENSONGE";
  }
  return "?";
}

void startCalibration() {
  sBpm.reset(); sGsr.reset(); sResp.reset();
  score = 0;
  state = ST_CALIB;
  calibStart = millis();
  filterInit = false;
  Serial.println(F("[CALIB] Debut de la calibration (10 s) - gardez le sujet calme"));
}

void sampleAndProcess() {
  float rb = readBpm(), rg = readGsr(), rr = readResp();

  const float a = 0.25f;
  if (!filterInit) { bpm = rb; gsr = rg; resp = rr; filterInit = true; }
  else {
    bpm  += a * (rb - bpm);
    gsr  += a * (rg - gsr);
    resp += a * (rr - resp);
  }

  if (state == ST_CALIB) {
    sBpm.add(bpm); sGsr.add(gsr); sResp.add(resp);
    if (millis() - calibStart >= CALIB_DURATION) {
      state = ST_CALM;
      Serial.printf("[CALIB] Termine. Baseline: BPM=%.1f (sd %.2f) | GSR=%.2f (sd %.2f) | RESP=%.1f (sd %.2f)\n",
                    sBpm.mean, sBpm.sd(), sGsr.mean, sGsr.sd(), sResp.mean, sResp.sd());
    }
    return;
  }

  float inst = computeInstantScore();
  score = 0.9f * score + 0.1f * inst;

  updateState();

  if (state == ST_CALM) {
    const float k = 0.002f;
    sBpm.mean  += k * (bpm  - sBpm.mean);
    sGsr.mean  += k * (gsr  - sGsr.mean);
    sResp.mean += k * (resp - sResp.mean);
  }
}

void updateActuators() {
  uint32_t now = millis();
  bool blink = (now / 250) % 2;

  switch (state) {
    case ST_CALIB:
      digitalWrite(PIN_LED_G, blink);
      digitalWrite(PIN_LED_R, !blink);
      if (buzzerOn) { buzzerStop(); buzzerOn = false; }
      break;
    case ST_CALM:
      digitalWrite(PIN_LED_G, HIGH);
      digitalWrite(PIN_LED_R, LOW);
      if (buzzerOn) { buzzerStop(); buzzerOn = false; }
      break;
    case ST_STRESS:
      digitalWrite(PIN_LED_G, LOW);
      digitalWrite(PIN_LED_R, (now / 500) % 2);
      if (buzzerOn) { buzzerStop(); buzzerOn = false; }
      break;
    case ST_LIE:
      digitalWrite(PIN_LED_G, LOW);
      digitalWrite(PIN_LED_R, HIGH);
      if (blink && !buzzerOn)      { buzzerStart(); buzzerOn = true; }
      else if (!blink && buzzerOn) { buzzerStop();  buzzerOn = false; }
      break;
  }
}

void lcdLine(uint8_t row, const char* txt) {
  char buf[21];
  snprintf(buf, sizeof(buf), "%-20s", txt);
  lcd.setCursor(0, row);
  lcd.print(buf);
}

void updateLcd() {
  char l[32];
  lcdLine(0, "ISI KEF - POLYGRAPHE");

  if (state == ST_CALIB) {
    int remain = (int)((CALIB_DURATION - (millis() - calibStart)) / 1000) + 1;
    if (remain < 0) remain = 0;
    snprintf(l, sizeof(l), "BPM:%3d  GSR:%4.1fuS", (int)bpm, gsr);
    lcdLine(1, l);
    snprintf(l, sizeof(l), "Resp:%2d/min", (int)resp);
    lcdLine(2, l);
    snprintf(l, sizeof(l), "CALIBRATION... %2ds", remain);
    lcdLine(3, l);
    return;
  }

  snprintf(l, sizeof(l), "BPM:%3d  GSR:%4.1fuS", (int)bpm, gsr);
  lcdLine(1, l);
  snprintf(l, sizeof(l), "Resp:%2d/min Sc:%3d%%", (int)resp, (int)score);
  lcdLine(2, l);

  if (state == ST_CALM)        lcdLine(3, "Etat: Calme");
  else if (state == ST_STRESS) lcdLine(3, "Etat: Stress...");
  else                         lcdLine(3, "!! MENSONGE DETECTE");
}

void wifiConnect(uint32_t timeoutMs) {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS, 6);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print(F("[WIFI] Connecte, IP = "));
    Serial.println(WiFi.localIP());
  } else {
    Serial.println(F("[WIFI] Echec de connexion"));
  }
}

void sendData() {

  char json[300];
  snprintf(json, sizeof(json),
    "{\"device\":\"%s\",\"t\":%lu,\"bpm\":%.1f,\"gsr\":%.2f,\"resp\":%.1f,"
    "\"score\":%.1f,\"state\":\"%s\","
    "\"base\":{\"bpm\":%.1f,\"gsr\":%.2f,\"resp\":%.1f}}",
    DEVICE_ID, (unsigned long)millis(), bpm, gsr, resp, score, stateCode(),
    sBpm.mean, sGsr.mean, sResp.mean);

  Serial.println(json);

#if ENABLE_HTTP
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  WiFiClient plainClient;
  WiFiClientSecure secureClient;
  http.setTimeout(4000);
  bool started;
  if (strncmp(SERVER_URL, "https", 5) == 0) {
    secureClient.setInsecure();
    started = http.begin(secureClient, SERVER_URL);
  } else {
    started = http.begin(plainClient, SERVER_URL);
  }
  if (started) {
    http.addHeader("Content-Type", "application/json");
    http.addHeader("ngrok-skip-browser-warning", "1");
    int code = http.POST((uint8_t*)json, strlen(json));
    if (code <= 0) {
      Serial.printf("[HTTP] Erreur: %s\n", http.errorToString(code).c_str());
    } else if (code == 200) {

      String body = http.getString();
      if (body.indexOf("calibrate") >= 0) {
        Serial.println(F("[CMD] Recalibration demandee par le dashboard"));
        startCalibration();
      }
    }
    http.end();
  }
#endif
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED_G, OUTPUT);
  pinMode(PIN_LED_R, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_BTN, INPUT_PULLUP);

#if ESP_ARDUINO_VERSION_MAJOR < 3
  ledcSetup(0, 2000, 8);
  ledcAttachPin(PIN_BUZZER, 0);
#endif

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  Wire.begin(21, 22);
  lcd.init();
  lcd.backlight();
  lcdLine(0, "ISI KEF - POLYGRAPHE");
  lcdLine(1, "Connexion Wi-Fi...");

  digitalWrite(PIN_LED_G, HIGH); digitalWrite(PIN_LED_R, HIGH);
  delay(400);
  digitalWrite(PIN_LED_G, LOW);  digitalWrite(PIN_LED_R, LOW);

  wifiConnect(10000);
  lcdLine(1, WiFi.status() == WL_CONNECTED ? "Wi-Fi OK" : "Wi-Fi indisponible");
  delay(800);

  startCalibration();
}

void loop() {
  uint32_t now = millis();

  if (digitalRead(PIN_BTN) == LOW && now - lastBtn > 300) {
    lastBtn = now;
    startCalibration();
  }

  if (WiFi.status() != WL_CONNECTED && now - lastWifiTry > 15000) {
    lastWifiTry = now;
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS, 6);
  }

  if (now - lastSample >= SAMPLE_PERIOD_MS) {
    lastSample = now;
    sampleAndProcess();
  }
  if (now - lastLcd >= LCD_PERIOD_MS) {
    lastLcd = now;
    updateLcd();
  }
  if (now - lastSend >= SEND_PERIOD_MS) {
    lastSend = now;
    sendData();
  }
  updateActuators();
}
