# Optimini ESP32-CAM

Live MJPEG stream + button photo capture firmware for the **AI Thinker ESP32-CAM** module.

## Features

- **Live MJPEG Stream** — `http://<IP>:81/stream`
- **Single Capture (HTTP)** — `GET /capture` returns a JPEG frame
- **Button Capture (GPIO13)** — Press button to save photo to SPIFFS
- **Photo Gallery API** — `GET /photos` lists saved photos; `GET /photos/<name>` downloads one
- **Auto-cleanup** — Old photos pruned when count exceeds 50

## Hardware

| Component | Pin |
|-----------|-----|
| Push button | GPIO13 → GND |
| Flash LED | GPIO4 |

## Setup

1. Open `ESP32CAM_Stream.ino` in the Arduino IDE
2. Select board: **AI Thinker ESP32-CAM**
3. Update `WIFI_SSID` and `WIFI_PASSWORD` in the sketch
4. Upload via the MB module's USB-C port

## API

| Endpoint | Description |
|----------|-------------|
| `http://<IP>:81/stream` | Live MJPEG stream |
| `http://<IP>/capture` | Single JPEG capture |
| `http://<IP>/photos` | JSON list of saved photos |
| `http://<IP>/photos/<name>` | Download a specific photo |
