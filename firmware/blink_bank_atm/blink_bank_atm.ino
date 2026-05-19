/*
 * Blink Bank ATM v3 — Ultra Fast Compile
 * Uses native ESP-IDF HTTP client (pre-compiled in ESP32 firmware)
 * Removes WiFiClientSecure.h + HTTPClient.h (the slow parts)
 * Expected compile time: ~40-60 seconds
 */

// ==============================
//  FAST-COMPILE INCLUDES
// ==============================
#include <WiFi.h>           // Fast — just WiFi stack
#include <Wire.h>           // Fast — I2C
#include <SPI.h>            // Fast — SPI
#include <ArduinoJson.h>    // Moderate — JSON parsing
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <MFRC522.h>
#include "esp_http_client.h" // KEY: Native ESP-IDF, already compiled in firmware!

// ==============================
//  CONFIGURATION
// ==============================
#define FIREBASE_HOST "smartatm-wifi-default-rtdb.asia-southeast1.firebasedatabase.app"
#define FIREBASE_AUTH "YOUR_FIREBASE_SECRET_HERE"

const char* ssid     = "KUNNATH 2.4Ghz";
const char* password = "9847222218";

// ==============================
//  PIN DEFINITIONS
// ==============================
const int RED_LED_PIN   = 2;
const int GREEN_LED_PIN = 4;
const int SERVO_PIN     = 13;
#define RFID_SS_PIN  5
#define RFID_RST_PIN 27

// ==============================
//  OBJECTS
// ==============================
LiquidCrystal_I2C lcd(0x27, 16, 2);
Servo             myServo;
MFRC522           rfid(RFID_SS_PIN, RFID_RST_PIN);

// ==============================
//  STATE
// ==============================
bool   lcdReady       = false;
bool   userLoggedIn   = false;
String currentUser    = "";
long   currentBalance = 0;
String lastAction     = "idle";
unsigned long lastCheck  = 0;
const  unsigned long CHECK_MS = 1500;

// ==============================
//  NATIVE ESP-IDF HTTP CLIENT
//  (No WiFiClientSecure needed!)
// ==============================

static String g_httpBuf = "";

static esp_err_t http_event_cb(esp_http_client_event_t* evt) {
  if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
    g_httpBuf += String((char*)evt->data).substring(0, evt->data_len);
  }
  return ESP_OK;
}

String fbUrl(const String& path) {
  return "https://" + String(FIREBASE_HOST) + path + ".json?auth=" + String(FIREBASE_AUTH);
}

String fbGet(const String& path) {
  g_httpBuf = "";
  String url = fbUrl(path);

  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.event_handler = http_event_cb;
  cfg.skip_cert_common_name_check = true;
  cfg.buffer_size = 2048;
  cfg.buffer_size_tx = 512;

  esp_http_client_handle_t h = esp_http_client_init(&cfg);
  esp_err_t err = esp_http_client_perform(h);
  esp_http_client_cleanup(h);

  if (err != ESP_OK) {
    Serial.print("[HTTP] GET failed: "); Serial.println(esp_err_to_name(err));
    return "";
  }
  return g_httpBuf;
}

bool fbWrite(const String& path, const String& json, esp_http_client_method_t method) {
  g_httpBuf = "";
  String url = fbUrl(path);

  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.event_handler = http_event_cb;
  cfg.method = method;
  cfg.skip_cert_common_name_check = true;
  cfg.buffer_size = 512;
  cfg.buffer_size_tx = 512;

  esp_http_client_handle_t h = esp_http_client_init(&cfg);
  esp_http_client_set_header(h, "Content-Type", "application/json");
  esp_http_client_set_post_field(h, json.c_str(), json.length());

  esp_err_t err = esp_http_client_perform(h);
  int code = esp_http_client_get_status_code(h);
  esp_http_client_cleanup(h);

  return (err == ESP_OK && code == 200);
}

bool fbSetStr(const String& path, const String& val) {
  return fbWrite(path, "\"" + val + "\"", HTTP_METHOD_PUT);
}
bool fbSetInt(const String& path, long val) {
  return fbWrite(path, String(val), HTTP_METHOD_PUT);
}
bool fbSetBool(const String& path, bool val) {
  return fbWrite(path, val ? "true" : "false", HTTP_METHOD_PUT);
}
bool fbPatch(const String& path, const String& json) {
  return fbWrite(path, json, HTTP_METHOD_PATCH);
}

String fbGetStr(const String& path) {
  String r = fbGet(path);
  r.replace("\"", "");
  if (r == "null") return "";
  return r;
}
long fbGetInt(const String& path) { return fbGet(path).toInt(); }
bool fbGetBool(const String& path) { return fbGet(path) == "true"; }

// ============================
//  HARDWARE FEEDBACK
// ============================

void flashSuccess() {
  digitalWrite(GREEN_LED_PIN, HIGH); delay(500);
  digitalWrite(GREEN_LED_PIN, LOW);
}

void flashError() {
  for (int i = 0; i < 3; i++) {
    digitalWrite(RED_LED_PIN, HIGH); delay(100);
    digitalWrite(RED_LED_PIN, LOW);  delay(100);
  }
}

void dispenseMoney(long amount) {
  Serial.print("[Servo] Dispensing Rs."); Serial.println(amount);
  myServo.attach(SERVO_PIN);
  myServo.write(150); delay(1200);
  myServo.write(30);  delay(500);
  myServo.detach();
}

// ============================
//  LCD
// ============================

bool initLCD() {
  Wire.begin(21, 22);
  Wire.beginTransmission(0x27);
  if (Wire.endTransmission() == 0) {
    lcd.init(); lcd.backlight(); lcd.clear();
    return true;
  }
  Serial.println("[LCD] Not found!");
  return false;
}

void lcdShow(const char* l1, const char* l2 = nullptr) {
  if (!lcdReady) return;
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(l1);
  if (l2) { lcd.setCursor(0, 1); lcd.print(l2); }
}

void lcdShowStr(String l1, String l2 = "") {
  if (!lcdReady) return;
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(l1);
  if (l2.length()) { lcd.setCursor(0, 1); lcd.print(l2); }
}

void lcdShowUser() {
  lcdShowStr("User: " + currentUser, "Bal: Rs." + String(currentBalance));
}

void lcdShowWelcome() { lcdShow("Blink Bank v3", "Waiting..."); }

// ============================
//  RFID
// ============================

String readRfidUid() {
  String uid = "";
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (i > 0) uid += ":";
    if (rfid.uid.uidByte[i] < 0x10) uid += "0";
    uid += String(rfid.uid.uidByte[i], HEX);
  }
  uid.toUpperCase();
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  return uid;
}

String waitForCard(int sec) {
  unsigned long t = millis();
  while (millis() - t < (unsigned long)(sec * 1000)) {
    if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial())
      return readRfidUid();
    delay(100);
  }
  return "";
}

void registerRfidCard() {
  lcdShow("Tap card to", "register! (15s)");
  Serial.println("[RFID] Waiting to register...");
  String uid = waitForCard(15);
  if (uid == "") {
    lcdShow("Reg Timeout!", "Try again");
    flashError();
    fbSetStr("/atm/session/action", "idle");
    lastAction = "idle";
    delay(2000); lcdShowUser();
    return;
  }
  Serial.print("[RFID] Registering: "); Serial.println(uid);
  fbSetStr("/atm/users/" + currentUser + "/rfidUid", uid);
  fbSetStr("/atm/session/rfidStatus", "registered");
  fbSetStr("/atm/session/action", "idle");
  lastAction = "idle";
  lcdShowStr("Card Registered!", uid.substring(0, 11));
  flashSuccess(); delay(3000); lcdShowUser();
}

bool verifyRfidCard() {
  lcdShow("Tap RFID Card", "10s timeout...");
  Serial.println("[RFID] Verifying...");
  String scanned = waitForCard(10);
  if (scanned == "") {
    lcdShow("RFID Timeout!", "No card tapped");
    flashError(); delay(2000);
    return false;
  }
  String stored = fbGetStr("/atm/users/" + currentUser + "/rfidUid");
  stored.toUpperCase(); scanned.toUpperCase();
  Serial.print("[RFID] Scanned: "); Serial.println(scanned);
  Serial.print("[RFID] Stored:  "); Serial.println(stored);
  if (scanned == stored && stored.length() > 0) {
    lcdShow("RFID Verified!", "Processing...");
    flashSuccess(); delay(800);
    return true;
  }
  lcdShow("Wrong Card!", "Access Denied");
  flashError(); delay(2000);
  return false;
}

// ============================
//  FIREBASE POLLING
// ============================

void checkFirebase() {
  if (millis() - lastCheck < CHECK_MS) return;
  lastCheck = millis();
  if (WiFi.status() != WL_CONNECTED) return;

  String raw = fbGet("/atm/session");
  if (raw == "" || raw == "null") return;

  JsonDocument doc;
  if (deserializeJson(doc, raw)) return;

  String action = doc["action"] | "idle";
  if (action == lastAction) return;
  lastAction = action;
  Serial.print("[FB] Action: "); Serial.println(action);

  // ---- LOGIN ----
  if (action == "login") {
    currentUser    = doc["username"] | "";
    currentBalance = doc["balance"]  | 0;
    userLoggedIn   = true;
    digitalWrite(GREEN_LED_PIN, HIGH);
    lcdShowUser(); flashSuccess();
    Serial.print("[Login] "); Serial.print(currentUser);
    Serial.print(" Rs."); Serial.println(currentBalance);
    fbSetStr("/atm/session/action", "idle");
    lastAction = "idle";
  }

  // ---- REGISTER RFID ----
  else if (action == "register_rfid") {
    if (doc.containsKey("username")) currentUser = doc["username"].as<String>();
    registerRfidCard();
  }

  // ---- DEPOSIT ----
  else if (action == "deposit") {
    long amt = doc["amount"] | 0;
    currentBalance = doc["balance"] | currentBalance;
    if (amt > 0) {
      flashSuccess();
      lcdShowStr("Deposited Rs." + String(amt), "Bal: Rs." + String(currentBalance));
      Serial.print("[Deposit] Rs."); Serial.println(amt);
      delay(3000); lcdShowUser();
    } else flashError();
    fbSetStr("/atm/session/action", "idle");
    lastAction = "idle";
  }

  // ---- WITHDRAW (+ RFID) ----
  else if (action == "withdraw") {
    long amt = doc["amount"] | 0;
    currentBalance = doc["balance"] | currentBalance;

    if (amt > 0) {
      bool rfidOn = fbGetBool("/atm/users/" + currentUser + "/rfidEnabled");
      if (rfidOn) {
        if (!verifyRfidCard()) {
          long restored = currentBalance + amt;
          fbSetInt("/atm/users/" + currentUser + "/balance", restored);
          fbPatch("/atm/session", "{\"action\":\"rfid_failed\",\"balance\":" + String(restored) + "}");
          lastAction = "rfid_failed";
          delay(1500);
          currentBalance = restored;
          fbSetStr("/atm/session/action", "idle");
          lastAction = "idle";
          lcdShowUser(); return;
        }
      }
      dispenseMoney(amt); flashSuccess();
      lcdShowStr("Withdrew Rs." + String(amt), "Bal: Rs." + String(currentBalance));
      Serial.print("[Withdraw] Rs."); Serial.println(amt);
      delay(3000); lcdShowUser();
    } else {
      flashError();
      lcdShow("Withdraw Failed!", "Invalid amount");
      delay(2000); lcdShowUser();
    }
    fbSetStr("/atm/session/action", "idle");
    lastAction = "idle";
  }

  // ---- CHECK BALANCE ----
  else if (action == "check") {
    currentBalance = doc["balance"] | currentBalance;
    lcdShowUser(); flashSuccess();
    fbSetStr("/atm/session/action", "idle");
    lastAction = "idle";
  }

  // ---- LOGOUT ----
  else if (action == "logout") {
    userLoggedIn = false; currentUser = ""; currentBalance = 0;
    digitalWrite(GREEN_LED_PIN, LOW);
    lcdShowWelcome();
    fbPatch("/atm/session", "{\"action\":\"idle\",\"active\":false}");
    lastAction = "idle";
    Serial.println("[Logout] Done");
  }
}

// ============================
//  SETUP
// ============================

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=========================");
  Serial.println("  Blink Bank ATM v3");
  Serial.println("=========================");

  pinMode(RED_LED_PIN,   OUTPUT); digitalWrite(RED_LED_PIN,   LOW);
  pinMode(GREEN_LED_PIN, OUTPUT); digitalWrite(GREEN_LED_PIN, LOW);

  ESP32PWM::allocateTimer(0); ESP32PWM::allocateTimer(1);
  ESP32PWM::allocateTimer(2); ESP32PWM::allocateTimer(3);
  myServo.setPeriodHertz(50);
  Serial.println("[Servo]   OK");

  lcdReady = initLCD();
  Serial.println(lcdReady ? "[LCD]     OK" : "[LCD]     NOT FOUND");
  if (lcdReady) lcdShow("Blink Bank v3", "Starting...");

  SPI.begin();
  rfid.PCD_Init(); delay(50);
  byte v = rfid.PCD_ReadRegister(rfid.VersionReg);
  Serial.print("[RFID]    v0x"); Serial.println(v, HEX);
  Serial.println((v == 0x91 || v == 0x92) ? "[RFID]    OK" : "[RFID]    CHECK WIRING");

  Serial.print("[WiFi]    Connecting");
  WiFi.begin(ssid, password);
  int tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries++ < 40) {
    delay(500); Serial.print(".");
    digitalWrite(RED_LED_PIN, !digitalRead(RED_LED_PIN));
  }
  digitalWrite(RED_LED_PIN, LOW);

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n[WiFi]    FAILED");
    lcdShow("WiFi Failed!", "Check settings");
    flashError(); return;
  }
  Serial.print("\n[WiFi]    OK — http://"); Serial.println(WiFi.localIP());

  if (lcdReady) lcdShow("Connecting...", "Firebase");
  fbPatch("/atm/session", "{\"action\":\"idle\",\"active\":false}");
  Serial.println("[Firebase] OK");

  flashSuccess(); lcdShowWelcome();
  Serial.println("\n=========================");
  Serial.println("   ATM Ready!");
  Serial.println("=========================\n");
}

// ============================
//  LOOP
// ============================

void loop() {
  checkFirebase();
}
