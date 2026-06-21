/*
  ESP32-CAM Live Stream + Button Photo Capture  [INDUSTRIAL]
  ==========================================================
  Board  : AI Thinker ESP32-CAM (with MB module)
  Upload : Use the MB module's USB-C port

  HARDWARE:
    - Push button: GPIO13 → GND  (press to capture)
    - Flash LED:   GPIO4        (blinks on capture)

  URLs:
    Stream  : http://<IP>:81/stream
    Capture : http://<IP>/capture
    Photos  : http://<IP>/photos          (JSON list)
    Photos  : http://<IP>/photos/<name>   (download)
*/

#include "esp_camera.h"
#include <WiFi.h>
#include "esp_http_server.h"
#include <SPIFFS.h>

// ═══════ CONFIG ═════════════════════════════════════════════════════════════
const char* WIFI_SSID     = "cam";
const char* WIFI_PASSWORD = "123456789";

#define BUTTON_PIN      13
#define FLASH_PIN        4
#define DEBOUNCE_MS     250
#define PHOTO_DIR       "/photos"
#define MAX_PHOTOS      50

// ═══════ AI-Thinker ESP32-CAM pin map ═══════════════════════════════════════
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

// ═══════ MJPEG boundary ═════════════════════════════════════════════════════
#define PART_BOUNDARY "123456789000000000000987654321"
static const char* STREAM_CONTENT_TYPE =
  "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char* STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char* STREAM_PART =
  "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

httpd_handle_t stream_httpd = NULL;
httpd_handle_t camera_httpd = NULL;
bool serverStarted = false;

// ═══════ Button state ═══════════════════════════════════════════════════════
volatile unsigned long lastPressTime = 0;
volatile bool buttonPressed = false;

void IRAM_ATTR buttonISR() {
  unsigned long now = millis();
  if (now - lastPressTime > DEBOUNCE_MS) {
    buttonPressed = true;
    lastPressTime = now;
  }
}

// ═══════ Flash LED ══════════════════════════════════════════════════════════
void flashLED(int times, int durationMs) {
  for (int i = 0; i < times; i++) {
    digitalWrite(FLASH_PIN, HIGH);
    vTaskDelay(durationMs / portTICK_PERIOD_MS);
    digitalWrite(FLASH_PIN, LOW);
    if (i < times - 1) {
      vTaskDelay(durationMs / portTICK_PERIOD_MS);
    }
  }
}

// ═══════ SPIFFS helpers ═════════════════════════════════════════════════════
void cleanupOldPhotos() {
  File root = SPIFFS.open(PHOTO_DIR);
  if (!root) return;

  // Count files
  int count = 0;
  File file = root.openNextFile();
  while (file) { count++; file.close(); file = root.openNextFile(); }
  root.close();

  if (count <= MAX_PHOTOS) return;

  // Delete oldest (SPIFFS openNextFile returns in alphabetical order)
  root = SPIFFS.open(PHOTO_DIR);
  file = root.openNextFile();
  int toDelete = count - MAX_PHOTOS;
  while (file && toDelete > 0) {
    Serial.printf("[SPIFFS] Removing %s\n", file.name());
    SPIFFS.remove(file.path());
    toDelete--;
    file.close();
    file = root.openNextFile();
  }
  root.close();
}

bool savePhotoToSPIFFS() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("[ERR] Button capture - no frame");
    return false;
  }

  size_t fbLen = fb->len;

  static uint16_t photoCounter = 0;
  char filename[32];
  snprintf(filename, sizeof(filename), "%s/img_%05d.jpg", PHOTO_DIR, photoCounter++);

  File file = SPIFFS.open(filename, FILE_WRITE);
  if (!file) {
    Serial.printf("[ERR] Cannot write %s\n", filename);
    esp_camera_fb_return(fb);
    return false;
  }

  file.write(fb->buf, fbLen);
  file.close();
  esp_camera_fb_return(fb);

  Serial.printf("[OK] Saved: %s (%u bytes)\n", filename, fbLen);
  cleanupOldPhotos();
  return true;
}

// ═══════ Stream handler ═════════════════════════════════════════════════════
static esp_err_t stream_handler(httpd_req_t* req) {
  camera_fb_t* fb = NULL;
  esp_err_t res = ESP_OK;
  char part_buf[64];

  res = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
  if (res != ESP_OK) return res;
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

  while (true) {
    fb = esp_camera_fb_get();
    if (!fb) {
      vTaskDelay(10 / portTICK_PERIOD_MS);
      continue;
    }

    res = httpd_resp_send_chunk(req, STREAM_BOUNDARY, strlen(STREAM_BOUNDARY));
    if (res == ESP_OK) {
      size_t hlen = snprintf(part_buf, sizeof(part_buf), STREAM_PART, fb->len);
      res = httpd_resp_send_chunk(req, part_buf, hlen);
    }
    if (res == ESP_OK) {
      res = httpd_resp_send_chunk(req, (const char*)fb->buf, fb->len);
    }

    esp_camera_fb_return(fb);
    if (res != ESP_OK) break;
    vTaskDelay(1 / portTICK_PERIOD_MS);
  }
  return res;
}

// ═══════ Capture handler ════════════════════════════════════════════════════
static esp_err_t capture_handler(httpd_req_t* req) {
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    httpd_resp_send_500(req);
    return ESP_FAIL;
  }

  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

  esp_err_t res = httpd_resp_send(req, (const char*)fb->buf, fb->len);
  esp_camera_fb_return(fb);
  return res;
}

// ═══════ List saved photos (JSON) ═══════════════════════════════════════════
static esp_err_t list_photos_handler(httpd_req_t* req) {
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

  File root = SPIFFS.open(PHOTO_DIR);
  if (!root || !root.isDirectory()) {
    httpd_resp_sendstr(req, "[]");
    return ESP_OK;
  }

  String json = "[";
  File file = root.openNextFile();
  bool first = true;
  while (file) {
    String fullPath = String(file.name());
    int lastSlash = fullPath.lastIndexOf('/');
    String baseName = (lastSlash >= 0) ? fullPath.substring(lastSlash + 1) : fullPath;

    if (!first) json += ",";
    json += "{\"name\":\"";
    json += baseName;
    json += "\",\"size\":";
    json += file.size();
    json += "}";
    first = false;

    file.close();
    file = root.openNextFile();
  }
  root.close();
  json += "]";

  httpd_resp_send(req, json.c_str(), json.length());
  return ESP_OK;
}

// ═══════ Serve single photo ═════════════════════════════════════════════════
static esp_err_t get_photo_handler(httpd_req_t* req) {
  // URI: /photos/img_00001.jpg  →  filename = /img_00001.jpg
  // filepath = /photos/img_00001.jpg
  const char* filename = req->uri + strlen(PHOTO_DIR);

  char filepath[64];
  snprintf(filepath, sizeof(filepath), "%s%s", PHOTO_DIR, filename);

  File file = SPIFFS.open(filepath, FILE_READ);
  if (!file) {
    httpd_resp_send_404(req);
    return ESP_FAIL;
  }

  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

  size_t fileSize = file.size();
  uint8_t* buffer = (uint8_t*)ps_malloc(fileSize);
  if (!buffer) {
    char buf[512];
    size_t bytesRead;
    while ((bytesRead = file.read((uint8_t*)buf, sizeof(buf))) > 0) {
      httpd_resp_send_chunk(req, buf, bytesRead);
    }
    httpd_resp_send_chunk(req, NULL, 0);
    file.close();
    return ESP_OK;
  }

  file.read(buffer, fileSize);
  file.close();

  esp_err_t res = httpd_resp_send(req, (const char*)buffer, fileSize);
  free(buffer);
  return res;
}

// ═══════ Start / restart HTTP servers ═══════════════════════════════════════
void startCameraServer() {
  if (serverStarted) return;

  httpd_config_t stream_cfg = HTTPD_DEFAULT_CONFIG();
  stream_cfg.server_port = 81;
  stream_cfg.ctrl_port   = 32769;
  stream_cfg.max_open_sockets = 1;
  stream_cfg.recv_wait_timeout = 5;
  stream_cfg.send_wait_timeout = 5;
  stream_cfg.lru_purge_enable = true;

  httpd_uri_t stream_uri = {
    .uri       = "/stream",
    .method    = HTTP_GET,
    .handler   = stream_handler,
    .user_ctx  = NULL
  };

  if (httpd_start(&stream_httpd, &stream_cfg) == ESP_OK) {
    httpd_register_uri_handler(stream_httpd, &stream_uri);
    Serial.println("[OK] Stream server on port 81");
  }

  httpd_config_t cam_cfg = HTTPD_DEFAULT_CONFIG();
  cam_cfg.server_port = 80;
  cam_cfg.ctrl_port   = 32768;
  cam_cfg.max_open_sockets = 4;
  cam_cfg.recv_wait_timeout = 5;
  cam_cfg.send_wait_timeout = 5;
  cam_cfg.lru_purge_enable = true;

  httpd_uri_t capture_uri = {
    .uri       = "/capture",
    .method    = HTTP_GET,
    .handler   = capture_handler,
    .user_ctx  = NULL
  };

  httpd_uri_t list_photos_uri = {
    .uri       = "/photos",
    .method    = HTTP_GET,
    .handler   = list_photos_handler,
    .user_ctx  = NULL
  };

  httpd_uri_t get_photo_uri = {
    .uri       = "/photos/*",
    .method    = HTTP_GET,
    .handler   = get_photo_handler,
    .user_ctx  = NULL
  };

  if (httpd_start(&camera_httpd, &cam_cfg) == ESP_OK) {
    httpd_register_uri_handler(camera_httpd, &capture_uri);
    httpd_register_uri_handler(camera_httpd, &list_photos_uri);
    httpd_register_uri_handler(camera_httpd, &get_photo_uri);
    Serial.println("[OK] Capture server on port 80");
  }

  serverStarted = true;
}

void stopCameraServer() {
  if (stream_httpd) { httpd_stop(stream_httpd); stream_httpd = NULL; }
  if (camera_httpd) { httpd_stop(camera_httpd); camera_httpd = NULL; }
  serverStarted = false;
}

// ═══════ Setup ══════════════════════════════════════════════════════════════
void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(false);
  Serial.println("\n\n=== ESP32-CAM Starting ===");

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), buttonISR, FALLING);
  Serial.println("[OK] Button on GPIO13 (press to capture)");

  pinMode(FLASH_PIN, OUTPUT);
  digitalWrite(FLASH_PIN, LOW);
  flashLED(2, 50);  // power-on blink

  if (!SPIFFS.begin(true)) {
    Serial.println("[ERR] SPIFFS mount failed");
  } else {
    Serial.println("[OK] SPIFFS mounted");
    if (!SPIFFS.exists(PHOTO_DIR)) {
      SPIFFS.mkdir(PHOTO_DIR);
    }
  }

  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sscb_sda = SIOD_GPIO_NUM;
  config.pin_sscb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size   = FRAMESIZE_VGA;
    config.jpeg_quality = 10;
    config.fb_count     = 1;
  } else {
    config.frame_size   = FRAMESIZE_QVGA;
    config.jpeg_quality = 12;
    config.fb_count     = 1;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("[ERR] Camera init failed: 0x%x\n", err);
    while (true) { vTaskDelay(1000 / portTICK_PERIOD_MS); }
  }

  sensor_t* s = esp_camera_sensor_get();
  if (s) {
    s->set_framesize(s, FRAMESIZE_VGA);
    s->set_quality(s, 10);
    s->set_brightness(s, 1);
    s->set_saturation(s, -1);
  }
  Serial.println("[OK] Camera ready");
  delay(500);

  WiFi.disconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_17dBm);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED) {
    vTaskDelay(500 / portTICK_PERIOD_MS);
    Serial.print(".");
    if (++attempts > 40) {
      Serial.println("\n[WiFi] Timeout - restarting");
      ESP.restart();
    }
  }

  Serial.println();
  Serial.printf("[WiFi] Connected! IP: %s  RSSI: %d dBm\n",
                WiFi.localIP().toString().c_str(), WiFi.RSSI());

  startCameraServer();

  Serial.println("═══════════════════════════════════");
  Serial.printf("  Stream  → http://%s:81/stream\n",  WiFi.localIP().toString().c_str());
  Serial.printf("  Capture → http://%s/capture\n",    WiFi.localIP().toString().c_str());
  Serial.printf("  Photos  → http://%s/photos\n",      WiFi.localIP().toString().c_str());
  Serial.println("═══════════════════════════════════");
  Serial.println("Press the button on GPIO13 to capture a photo!");
}

// ═══════ Loop ═══════════════════════════════════════════════════════════════
void loop() {
  if (buttonPressed) {
    buttonPressed = false;
    Serial.println("[BTN] Capturing photo...");
    flashLED(1, 80);
    if (savePhotoToSPIFFS()) {
      flashLED(1, 120);
    }
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Lost connection - reconnecting...");
    stopCameraServer();
    WiFi.disconnect(true);
    WiFi.reconnect();
    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(500 / portTICK_PERIOD_MS);
      if (++attempts > 20) {
        ESP.restart();
      }
    }
    Serial.printf("[WiFi] Reconnected! IP: %s\n", WiFi.localIP().toString().c_str());
    startCameraServer();
  }

  vTaskDelay(50 / portTICK_PERIOD_MS);
}
