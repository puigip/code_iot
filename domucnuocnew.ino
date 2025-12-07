#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <ArduinoJson.h>
#include <PubSubClient.h>

// ================= OLED ======================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

// ================= SR04M (4 chân) =============
#define TRIG_PIN 12
#define ECHO_PIN 13

// ================= BUZZER =====================
#define BUZZER_PIN 14

// ================= NGƯỠNG =====================
const float FLOOD_WARNING_DISTANCE = 25.0; // cm

// ================= WiFi / Telegram =============
const char* ssid     = "Mely";        // <- thay bằng WiFi của bạn
const char* password = "123456a@";    // <- thay bằng mật khẩu

String botToken = "8503550565:AAG6YwVWSNZPKTKzevaF9bZY9berIUvo-YE"; // <- BOT
String chat_id  = "6452583119"; // <- chat id

// ================= ThingsBoard =================
const char* thingsboardHost = "thingsboard.cloud";
const int   thingsboardPort = 80;
const char* accessToken = "nvKsYwfvvNwJUfcKHhzS"; // <- thay bằng access token device bạn

// ================= MQTT (optional) =============
const char* mqtt_server = "broker.emqx.io";
int mqtt_port = 1883;
bool useMQTT = true; // set false nếu không muốn MQTT

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ================= Timing variables =============
unsigned long lastDistanceMillis = 0;
const unsigned long distanceInterval = 1000; // đọc sensor mỗi 1s

unsigned long lastApiPostTime = 0;
const unsigned long apiPostInterval = 3000; // 3s gửi ThingsBoard (giữ như bạn)

unsigned long lastReportTime = 0;
const unsigned long reportInterval = 3600000UL; // 1 giờ

unsigned long lastMqttPublish = 0;
const unsigned long mqttPublishInterval = 3000; // 3s

// ================= State ========================
bool dangerSent = false;     // đã gửi cảnh báo nguy hiểm (telegram)
bool lastDanger = false;     // trạng thái trước đó (để phát hiện thay đổi)

// ================= Prototypes ===================
long getDistance();
void sendTelegram(String message);
void postDataToApi(float distance, bool isDangerous);
void updateOLED(float distance, bool isDangerous);
void mqttEnsureConnected();
void mqttPublish(float distance, bool isDangerous);

void setup() {
  Serial.begin(115200);
  delay(10);

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  // OLED
  Wire.begin(26, 27); // nếu board của bạn dùng SDA=26 SCL=27 (bạn có thể để Wire.begin() nếu khác)
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED init failed");
    // không dừng; vẫn tiếp tục (nhưng không hiển thị)
  } else {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0,0);
    display.println("He thong canh bao lu");
    display.display();
  }

  // WiFi connect
  Serial.printf("Connecting to WiFi '%s' ...\n", ssid);
  WiFi.begin(ssid, password);
  unsigned long tstart = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(250);
    Serial.print(".");
    if (millis() - tstart > 20000) { // nếu 20s vẫn chưa kết nối, tiếp tục nhưng báo lỗi
      Serial.println("\nWiFi connect timeout - sẽ thử lại trong loop");
      break;
    }
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected. IP: " + WiFi.localIP().toString());
    if (display.width() > 0) {
      display.clearDisplay();
      display.setCursor(0, 0);
      display.println("WiFi OK!");
      display.display();
    }
    // gửi 1 tin nhắn khởi động (không spam nếu wifi ko connect)
    sendTelegram("Hệ thống cảnh báo lũ đã khởi động và kết nối WiFi!");
  } else {
    Serial.println("WiFi not connected yet.");
  }

  // MQTT init
  if (useMQTT) {
    mqttClient.setServer(mqtt_server, mqtt_port);
  }

  // khởi tạo timers
  lastDistanceMillis = millis();
  lastApiPostTime = millis();
  lastReportTime = millis();
  lastMqttPublish = millis();
}

// =================== MAIN LOOP ======================
void loop() {
  unsigned long now = millis();

  // Reconnect MQTT nếu cần
  if (useMQTT && !mqttClient.connected()) mqttEnsureConnected();
  if (useMQTT) mqttClient.loop();

  // 1) Đọc khoảng cách theo interval
  if (now - lastDistanceMillis >= distanceInterval) {
    lastDistanceMillis = now;

    float distance = getDistance(); // cm
    bool isDangerous = (distance < FLOOD_WARNING_DISTANCE);

    Serial.printf("Distance: %.1f cm | Danger=%d\n", distance, isDangerous);

    // Cập nhật OLED
    updateOLED(distance, isDangerous);

    // Còi: dùng digitalWrite để đơn giản (HIGH/LOW)
    if (isDangerous) digitalWrite(BUZZER_PIN, HIGH);
    else digitalWrite(BUZZER_PIN, LOW);

    // 2) Nếu trạng thái thay đổi -> gửi Telegram 1 lần
    if (isDangerous != lastDanger) {
      // trạng thái thay đổi
      if (isDangerous) {
        String msg = "⚠️ CẢNH BÁO NGẬP! Mực nuoc: " + String(distance, 1) + " cm";
        sendTelegram(msg);
        dangerSent = true;
      } else {
        // trạng thái trở về an toàn
        String msg = "✅ Mực nuoc an toan: " + String(distance, 1) + " cm";
        sendTelegram(msg);
        dangerSent = false;
      }
      lastDanger = isDangerous;
    }

    // 3) Gửi dữ liệu lên ThingsBoard theo apiPostInterval (khoảng 3s)
    if (now - lastApiPostTime >= apiPostInterval) {
      lastApiPostTime = now;
      postDataToApi(distance, isDangerous);
    }

    // 4) MQTT publish (nếu bật)
    if (useMQTT && (now - lastMqttPublish >= mqttPublishInterval)) {
      lastMqttPublish = now;
      mqttPublish(distance, isDangerous);
    }
  }

  // 5) Gửi báo cáo định kỳ (1 giờ) - nhắc lại trạng thái
  if (now - lastReportTime >= reportInterval) {
    lastReportTime = now;
    float d = getDistance();
    bool st = (d < FLOOD_WARNING_DISTANCE);
    String reportMsg = "📡 Bao cao dinh ky (1h)\nMuc nuoc: " + String(d,1) + " cm\nTrang thai: " + (st ? "⚠ NGUY HIEM" : "An toan");
    sendTelegram(reportMsg);
  }

  // vòng lặp nhẹ
  delay(20);
}

// ================= getDistance (improved) =================
long getDistance() {
  // Ensure trigger low
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(5);
  // Send 10us pulse
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  // wait for echo with timeout (microseconds)
  unsigned long duration = pulseIn(ECHO_PIN, HIGH, 30000UL); // 30ms timeout ~ 510 cm (but sensor range smaller)
  if (duration == 0) {
    // no echo (timeout) => treat as far / invalid
    return 999; // sentinel (means invalid / too far)
  }
  float distance_cm = duration * 0.034 / 2.0;
  if (distance_cm > 100.0) distance_cm = 100.0; // clamp for sanity
  return (long)distance_cm;
}

// ================= sendTelegram (secure, robust) ================
void sendTelegram(String message) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("sendTelegram: WiFi not connected, skip");
    return;
  }

  // Use secure client but skip certificate check (setInsecure)
  WiFiClientSecure secureClient;
  secureClient.setInsecure();

  HTTPClient https;
  String url = "https://api.telegram.org/bot" + botToken + "/sendMessage";

  Serial.println("Sending Telegram...");
  https.begin(secureClient, url);
  https.addHeader("Content-Type", "application/x-www-form-urlencoded");

  String payload = "chat_id=" + chat_id + "&text=" + message;

  int httpCode = https.POST(payload);
  Serial.printf("Telegram HTTP code: %d\n", httpCode);
  if (httpCode > 0) {
    String resp = https.getString();
    Serial.println("Telegram resp: " + resp);
  } else {
    Serial.println("Telegram POST failed");
  }
  https.end();
}

// ================= postDataToApi (ThingsBoard) =================
void postDataToApi(float distance, bool isDangerous) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("postDataToApi: WiFi not connected, skip");
    return;
  }

  // Build JSON payload
  StaticJsonDocument<128> doc;
  doc["distance"] = distance;
  doc["status"] = isDangerous ? 1 : 0;

  String payload;
  serializeJson(doc, payload);

  // Telemetry (history)
  String telemetryUrl = String("http://") + thingsboardHost + ":" + String(thingsboardPort) + "/api/v1/" + String(accessToken) + "/telemetry";
  HTTPClient http1;
  http1.begin(telemetryUrl);
  http1.addHeader("Content-Type", "application/json");
  int code1 = http1.POST(payload);
  if (code1 > 0) {
    Serial.printf("ThingsBoard telemetry HTTP: %d\n", code1);
  } else {
    Serial.println("ThingsBoard telemetry failed");
  }
  http1.end();

  // Attributes (for quick read)
  String attrUrl = String("http://") + thingsboardHost + ":" + String(thingsboardPort) + "/api/v1/" + String(accessToken) + "/attributes";
  HTTPClient http2;
  http2.begin(attrUrl);
  http2.addHeader("Content-Type", "application/json");
  int code2 = http2.POST(payload);
  if (code2 > 0) {
    Serial.printf("ThingsBoard attributes HTTP: %d\n", code2);
  } else {
    Serial.println("ThingsBoard attributes failed");
  }
  http2.end();
}

// ================= OLED update =================
void updateOLED(float distance, bool isDangerous) {
  if (display.width() == 0) return; // OLED not initialized

  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("He thong canh bao lu");

  display.setTextSize(1);
  display.setCursor(0, 20);
  display.print("Khoang cach: ");
  if (distance >= 999) display.print("N/A");
  else display.print(String(distance, 1) + " cm");

  display.setCursor(0, 40);
  display.print("Trang thai: ");
  display.println(isDangerous ? "NGUY HIEM" : "An toan");

  display.display();
}

// ================= MQTT helpers =================
void mqttEnsureConnected() {
  if (!useMQTT) return;

  if (mqttClient.connected()) return;

  Serial.print("Connecting MQTT...");
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println(" no wifi");
    return;
  }

  // create client id based on MAC
  String clientId = "esp32-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  if (mqttClient.connect(clientId.c_str())) {
    Serial.println("connected");
    // subscribe if you want commands
    // mqttClient.subscribe("/iot/water/cmd");
  } else {
    Serial.print("failed, rc=");
    Serial.println(mqttClient.state());
  }
}

void mqttPublish(float distance, bool isDangerous) {
  if (!useMQTT) return;
  if (!mqttClient.connected()) return;

  StaticJsonDocument<128> doc;
  doc["station"] = "địa điểm 02";
  if (distance >= 999) doc["distance"] = nullptr;
  else doc["distance"] = distance;
  doc["danger"] = isDangerous ? 1 : 0;

  char buf[128];
  serializeJson(doc, buf);
  mqttClient.publish("/iot/water", buf);
}