#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <DHT.h>

// ==========================================
// 1. 사용자 설정 영역 (Wi-Fi, 핀, 알람 시각)
// ==========================================
const char* ssid     = "403CLASS";      // 와이파이 이름(2.4GHz만 지원)
const char* password = "403CLASS";  // 와이파이 비밀번호

#define DHTPIN      14     // DHT11 데이터 핀 (D5 = GPIO14)
#define DHTTYPE     DHT11  // 센서 모델
#define BUZZER_PIN  12     // 알람 부저 핀 (D6 = GPIO12)

// 알람 설정 (24시간제: 시, 분) - 웹에서 변경 가능
int alarmHour        = 7;      // 알람 시 (0~23)
int alarmMinute      = 30;     // 알람 분 (0~59)
int alarmDurationSec = 10;     // 알람 자동 종료 시간(초)
bool alarmEnabled    = true;   // 알람 활성화 여부
bool lcdBacklightOn  = true;   // LCD 백라이트 상태

// I2C LCD 주소
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ==========================================
// 2. 객체 및 타이머 변수 선언
// ==========================================
DHT dht(DHTPIN, DHTTYPE);
WiFiUDP ntpUDP;
// 한국 표준시(KST = UTC+9 = 32400초), 60초마다 서버 시간 동기화
NTPClient timeClient(ntpUDP, "pool.ntp.org", 9 * 3600, 60000);
ESP8266WebServer server(80);

unsigned long prevClockMillis  = 0;
unsigned long prevDhtMillis    = 0;
unsigned long prevBuzzerMillis = 0;
unsigned long alarmStartMillis = 0;

bool alarmActive    = false;
bool buzzerToneOn   = false;
int lastTriggeredDay = -1; // 같은 날 같은 알람 중복 실행 방지

float humidity    = 0.0;
float temperature = 0.0;

void stopAlarm() {
  alarmActive = false;
  buzzerToneOn = false;
  noTone(BUZZER_PIN);
  digitalWrite(BUZZER_PIN, LOW);
}

void updateAlarmBuzzer(unsigned long currentMillis) {
  if (!alarmActive) {
    return;
  }

  // 설정한 알람 지속 시간이 지나면 자동 정지
  if (currentMillis - alarmStartMillis >= (unsigned long)alarmDurationSec * 1000UL) {
    stopAlarm();
    return;
  }

  // 250ms 간격으로 비프음 온/오프 반복
  if (currentMillis - prevBuzzerMillis >= 250) {
    prevBuzzerMillis = currentMillis;
    buzzerToneOn = !buzzerToneOn;

    if (buzzerToneOn) {
      digitalWrite(BUZZER_PIN, HIGH);
    } else {
      noTone(BUZZER_PIN);
      digitalWrite(BUZZER_PIN, LOW);
    }
  }
}

void setup() {
  Serial.begin(115200);

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  // I2C 핀 명시적 지정 (SDA = D2(GPIO4), SCL = D1(GPIO5))
  Wire.begin(4, 5);

  // LCD 초기화
  lcd.init();
  lcd.backlight();
  lcd.clear();

  // DHT11 초기화
  dht.begin();

  // Wi-Fi 연결
  lcd.setCursor(0, 0);
  lcd.print("WiFi Connecting");
  lcd.setCursor(0, 1);

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  int dotCount = 0;
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    lcd.print(".");
    dotCount++;
    if (dotCount >= 16) {
      lcd.setCursor(0, 1);
      lcd.print("                ");
      lcd.setCursor(0, 1);
      dotCount = 0;
    }
  }

  // 연결 완료 메시지 및 IP 출력
  Serial.println();
  Serial.print("WiFi Connected! IP: ");
  Serial.println(WiFi.localIP());

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("WiFi Connected!");
  lcd.setCursor(0, 1);
  lcd.print(WiFi.localIP());
  delay(2000);
  lcd.clear();

  // 웹 서버 CORS 및 API 라우트 설정
  server.on("/", HTTP_GET, []() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(200, "text/html; charset=utf-8",
      "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<title>ESP8266 Clock</title></head><body style='font-family:sans-serif;text-align:center;padding:24px;'>"
      "<h2>ESP8266 Smart Clock API</h2><p>ESP8266 웹서버가 실행 중입니다.</p>"
      "<p>PC의 <b>index.html</b>에서 이 IP(<b>" + WiFi.localIP().toString() + "</b>)를 입력해 제어하세요.</p>"
      "</body></html>");
  });

  server.on("/api/status", HTTP_GET, []() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    char json[256];
    snprintf(json, sizeof(json),
      "{\"time\":\"%02d:%02d:%02d\",\"temperature\":%.1f,\"humidity\":%.0f,"
      "\"alarmEnabled\":%s,\"alarmActive\":%s,\"alarmHour\":%d,\"alarmMinute\":%d,"
      "\"alarmDurationSec\":%d,\"lcdBacklight\":%s}",
      timeClient.getHours(), timeClient.getMinutes(), timeClient.getSeconds(),
      isnan(temperature) ? 0.0 : temperature,
      isnan(humidity) ? 0.0 : humidity,
      alarmEnabled ? "true" : "false",
      alarmActive ? "true" : "false",
      alarmHour, alarmMinute, alarmDurationSec,
      lcdBacklightOn ? "true" : "false");
    server.send(200, "application/json", json);
  });

  server.on("/api/alarm", HTTP_OPTIONS, []() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.sendHeader("Access-Control-Allow-Methods", "POST, OPTIONS");
    server.send(204);
  });

  server.on("/api/alarm", HTTP_POST, []() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    if (server.hasArg("enabled")) {
      alarmEnabled = (server.arg("enabled") == "true" || server.arg("enabled") == "1");
    }
    if (server.hasArg("hour")) {
      int h = server.arg("hour").toInt();
      if (h >= 0 && h <= 23) alarmHour = h;
    }
    if (server.hasArg("minute")) {
      int m = server.arg("minute").toInt();
      if (m >= 0 && m <= 59) alarmMinute = m;
    }
    if (server.hasArg("duration")) {
      int d = server.arg("duration").toInt();
      if (d >= 1 && d <= 300) alarmDurationSec = d;
    }
    lastTriggeredDay = -1; // 새 알람 설정 시 당일 재울림 허용
    server.send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/buzzer", HTTP_POST, []() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    String action = server.arg("action");
    if (action == "stop") {
      stopAlarm();
    } else if (action == "test") {
      alarmActive = true;
      alarmStartMillis = millis();
      prevBuzzerMillis = millis();
      buzzerToneOn = true;
      digitalWrite(BUZZER_PIN, HIGH);
    }
    server.send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/lcd", HTTP_POST, []() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    String bl = server.arg("backlight");
    if (bl == "on") {
      lcdBacklightOn = true;
      lcd.backlight();
    } else if (bl == "off") {
      lcdBacklightOn = false;
      lcd.noBacklight();
    }
    server.send(200, "application/json", "{\"ok\":true}");
  });

  server.begin();

  // NTP 시간 클라이언트 시작
  timeClient.begin();
  timeClient.update();

  // 첫 온습도 데이터 읽기
  humidity = dht.readHumidity();
  temperature = dht.readTemperature();
}

void sendStatusSerial() {
  char json[256];
  snprintf(json, sizeof(json),
    "{\"time\":\"%02d:%02d:%02d\",\"temperature\":%.1f,\"humidity\":%.0f,"
    "\"alarmEnabled\":%s,\"alarmActive\":%s,\"alarmHour\":%d,\"alarmMinute\":%d,"
    "\"alarmDurationSec\":%d,\"lcdBacklight\":%s}",
    timeClient.getHours(), timeClient.getMinutes(), timeClient.getSeconds(),
    isnan(temperature) ? 0.0 : temperature,
    isnan(humidity) ? 0.0 : humidity,
    alarmEnabled ? "true" : "false",
    alarmActive ? "true" : "false",
    alarmHour, alarmMinute, alarmDurationSec,
    lcdBacklightOn ? "true" : "false");
  Serial.println(json);
}

void handleSerialCommand() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd.length() == 0) return;

  if (cmd == "STATUS") {
    sendStatusSerial();
  } else if (cmd.startsWith("ALARM:")) {
    // 형식: ALARM:enabled,hour,minute,duration (예: ALARM:1,7,30,10)
    int c1 = cmd.indexOf(',');
    int c2 = cmd.indexOf(',', c1 + 1);
    int c3 = cmd.indexOf(',', c2 + 1);
    if (c1 > 0 && c2 > c1 && c3 > c2) {
      alarmEnabled = (cmd.substring(6, c1).toInt() == 1);
      int h = cmd.substring(c1 + 1, c2).toInt();
      int m = cmd.substring(c2 + 1, c3).toInt();
      int d = cmd.substring(c3 + 1).toInt();
      if (h >= 0 && h <= 23) alarmHour = h;
      if (m >= 0 && m <= 59) alarmMinute = m;
      if (d >= 1 && d <= 300) alarmDurationSec = d;
      lastTriggeredDay = -1;
    }
    sendStatusSerial();
  } else if (cmd == "BUZZER:stop") {
    stopAlarm();
    sendStatusSerial();
  } else if (cmd == "BUZZER:test") {
    alarmActive = true;
    alarmStartMillis = millis();
    prevBuzzerMillis = millis();
    buzzerToneOn = true;
    tone(BUZZER_PIN, 2200);
    sendStatusSerial();
  } else if (cmd == "LCD:on") {
    lcdBacklightOn = true;
    lcd.backlight();
    sendStatusSerial();
  } else if (cmd == "LCD:off") {
    lcdBacklightOn = false;
    lcd.noBacklight();
    sendStatusSerial();
  }
}

void loop() {
  server.handleClient();
  handleSerialCommand();
  unsigned long currentMillis = millis();

  // 알람 부저 패턴 갱신
  updateAlarmBuzzer(currentMillis);

  // 1) 1초마다 시간 갱신 및 LCD 첫째 줄 출력
  if (currentMillis - prevClockMillis >= 1000) {
    prevClockMillis = currentMillis;
    timeClient.update();

    int hours   = timeClient.getHours();
    int minutes = timeClient.getMinutes();
    int seconds = timeClient.getSeconds();
    int dayKey  = timeClient.getDay(); // 요일(0~6) 기준 당일 중복 방지

    // 설정한 알람 시각(시:분, 0초 진입 시)에 알람 시작
    if (alarmEnabled && !alarmActive && hours == alarmHour && minutes == alarmMinute && seconds == 0 && lastTriggeredDay != dayKey) {
      alarmActive = true;
      lastTriggeredDay = dayKey;
      alarmStartMillis = currentMillis;
      prevBuzzerMillis = currentMillis;
      buzzerToneOn = true;
      digitalWrite(BUZZER_PIN, HIGH);
    }

    // 시:분:초 포맷팅 (예: 09:05:03)
    char timeStr[17];
    snprintf(timeStr, sizeof(timeStr), "TIME:  %02d:%02d:%02d ", hours, minutes, seconds);

    lcd.setCursor(0, 0);
    lcd.print(timeStr);
    sendStatusSerial();
  }

  // 2) 2.5초마다 DHT11 온습도 갱신 및 LCD 둘째 줄 출력
  if (currentMillis - prevDhtMillis >= 2500) {
    prevDhtMillis = currentMillis;

    float h = dht.readHumidity();
    float t = dht.readTemperature();

    lcd.setCursor(0, 1);
    if (isnan(h) || isnan(t)) {
      lcd.print("Sensor Error!   ");
    } else {
      humidity = h;
      temperature = t;

      char envStr[17];
      snprintf(envStr, sizeof(envStr), "T:%4.1fC  H:%3d%%  ", temperature, (int)humidity);
      lcd.print(envStr);
    }
  }
}