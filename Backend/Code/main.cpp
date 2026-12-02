#include <Arduino.h>
#include <math.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <Adafruit_NeoPixel.h>

#include "AudioFileSourceLittleFS.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutputI2S.h"

// ---------------- PINES: ESP32 ----------------
static const uint8_t PIN_NEOPIXEL = 18;
static const uint8_t PIN_POT      = 34;
static const uint8_t PIN_BTN_POWER = 33;
static const uint8_t PIN_BTN_THEME = 27;
static const uint8_t PIN_BTN_WIFI  = 14;
static const uint8_t PIN_BTN_AUDIO = 13;

static const uint8_t PIN_I2S_BCLK = 26;
static const uint8_t PIN_I2S_LRC  = 25;
static const uint8_t PIN_I2S_DOUT = 22;

static const uint16_t LED_COUNT = 12;
static const uint32_t SESSION_MS = 30UL * 60UL * 1000UL;
static const uint32_t WIFI_RESET_HOLD_MS = 5000UL;
static const uint32_t DEBOUNCE_MS = 35UL;

Adafruit_NeoPixel leds(LED_COUNT, PIN_NEOPIXEL, NEO_GRB + NEO_KHZ800);
Preferences prefs;
WebServer server(80);

AudioGeneratorMP3 *mp3 = nullptr;
AudioFileSourceLittleFS *audioFile = nullptr;
AudioOutputI2S *audioOut = nullptr;

enum Theme : uint8_t { LLUVIA = 0, FUEGO, OCEANO, BOSQUE, PERSONALIZADO };
const char *themeNames[] = {"Lluvia", "Fuego", "Oceano", "Bosque", "Personalizado"};
const char *audioFiles[] = {
  "/lluvia.mp3", "/fuego.mp3", "/oceano.mp3", "/bosque.mp3", nullptr
};

Theme currentTheme = LLUVIA;
bool deviceOn = false;
bool audioEnabled = true;
bool audioReady = false;
uint32_t sessionStartedAt = 0;
uint32_t lastLedUpdate = 0;
uint32_t lastPotRead = 0;
uint8_t brightness = 100;

uint8_t customR = 90, customG = 120, customB = 180;
uint8_t customSpeed = 1;

struct ButtonState {
  uint8_t pin;
  bool stableState;
  bool lastReading;
  uint32_t lastChange;
  bool pressedEvent;
};
ButtonState btnAudio{PIN_BTN_AUDIO, HIGH, HIGH, 0, false};
ButtonState btnWifi{PIN_BTN_WIFI, HIGH, HIGH, 0, false};
ButtonState btnTheme{PIN_BTN_THEME, HIGH, HIGH, 0, false};
ButtonState btnPower{PIN_BTN_POWER, HIGH, HIGH, 0, false};

uint32_t wifiHoldStarted = 0;
bool wifiResetDone = false;
String savedSsid, savedPassword;

uint32_t lastAnimationStep = 0;
uint8_t animationPhase = 0;

// ---------------- UTILIDADES ----------------
void allLedsOff() {
  leds.clear();
  leds.show();
}

void stopAudio() {
  if (mp3) {
    if (mp3->isRunning()) mp3->stop();
    delete mp3;
    mp3 = nullptr;
  }
  if (audioFile) {
    delete audioFile;
    audioFile = nullptr;
  }
  audioReady = false;
}

void startAudioForTheme() {
  stopAudio();

  if (!deviceOn || !audioEnabled || currentTheme == PERSONALIZADO) return;

  const char *path = audioFiles[currentTheme];
  if (!path || !LittleFS.exists(path)) {
    Serial.printf("No se encontro el audio: %s\n", path ? path : "(sin audio)");
    return;
  }

  Serial.printf("Abriendo audio: %s\n", path);
  audioFile = new AudioFileSourceLittleFS(path);
  audioOut = audioOut ? audioOut : new AudioOutputI2S();
  audioOut->SetPinout(PIN_I2S_BCLK, PIN_I2S_LRC, PIN_I2S_DOUT);
  audioOut->SetOutputModeMono(true);
  audioOut->SetGain(0.80);

  mp3 = new AudioGeneratorMP3();
  audioReady = mp3->begin(audioFile, audioOut);
  if (audioReady) {
    Serial.printf("Audio iniciado correctamente: %s\n", path);
  }
  if (!audioReady) {
    Serial.println("No se pudo iniciar el MP3.");
    stopAudio();
  }
}

void updateAudio() {
  if (!deviceOn || !audioEnabled || currentTheme == PERSONALIZADO) return;

  if (mp3 && mp3->isRunning()) {
    if (!mp3->loop()) {
      // Al terminar el archivo, reiniciarlo para repetirlo durante la sesion.
      stopAudio();
      startAudioForTheme();
    }
  } else if (!mp3) {
    startAudioForTheme();
  }
}

void saveCustomTheme() {
  prefs.begin("memot", false);
  prefs.putUChar("red", customR);
  prefs.putUChar("green", customG);
  prefs.putUChar("blue", customB);
  prefs.putUChar("speed", customSpeed);
  prefs.end();
}

void loadSettings() {
  prefs.begin("memot", true);
  savedSsid = prefs.getString("ssid", "");
  savedPassword = prefs.getString("password", "");
  customR = prefs.getUChar("red", 90);
  customG = prefs.getUChar("green", 120);
  customB = prefs.getUChar("blue", 180);
  customSpeed = prefs.getUChar("speed", 1);
  prefs.end();
}

void startWifi() {
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("MEMOT-Setup", "memot2026");
  Serial.print("Punto de acceso de configuracion: ");
  Serial.println(WiFi.softAPIP());

  if (savedSsid.length()) {
    WiFi.begin(savedSsid.c_str(), savedPassword.c_str());
    Serial.printf("Conectando a Wi-Fi: %s\n", savedSsid.c_str());
  }
}

void resetWifi() {
  Serial.println("Borrando credenciales Wi-Fi...");
  prefs.begin("memot", false);
  prefs.remove("ssid");
  prefs.remove("password");
  prefs.end();
  WiFi.disconnect(true, true);
  savedSsid = "";
  savedPassword = "";
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("MEMOT-Setup", "memot2026");
  Serial.println("Wi-Fi reiniciado. Conectate a MEMOT-Setup.");
}

String makePage() {
  String page = R"HTML(
<!doctype html><html lang="es"><head><meta name="viewport" content="width=device-width,initial-scale=1">
<meta charset="utf-8"><title>Memot</title>
<style>
body{font-family:Arial,sans-serif;background:#edf3f5;color:#24343a;margin:0;padding:20px}
main{max-width:520px;margin:auto;background:white;padding:22px;border-radius:18px}
h1{margin-top:0;color:#315d68}label{display:block;margin:14px 0 6px}
input,button{box-sizing:border-box;width:100%;padding:12px;border:1px solid #b8c9ce;border-radius:9px;font-size:16px}
button{background:#477e8b;color:white;border:0;margin-top:14px}
.small{color:#61747a;font-size:14px}section{border-top:1px solid #dce6e8;margin-top:20px;padding-top:12px}
</style></head><body><main><h1>Memot</h1>
<p class="small">Configuracion local del dispositivo.</p>
<section><h2>Wi-Fi</h2><form action="/wifi" method="POST">
<label>Nombre de la red</label><input name="ssid" maxlength="63" required>
<label>Contrasena</label><input name="password" type="password" maxlength="63">
<button type="submit">Guardar Wi-Fi</button></form></section>
<section><h2>Tema personalizado</h2><form action="/custom" method="POST">
<label>Color</label><input type="color" name="color" value="#5a78b4">
<label>Velocidad del movimiento</label><input type="range" name="speed" min="1" max="3" value="1">
<button type="submit">Guardar tema personalizado</button></form>
<p class="small">El tema personalizado usa luces y no reproduce un audio predeterminado.</p></section>
<section><p id="status" class="small">Tema actual y controles físicos: usá los botones del dispositivo.</p></section>
</main></body></html>
)HTML";
  return page;
}

void setupWebServer() {
  server.on("/", HTTP_GET, []() {
    server.send(200, "text/html; charset=utf-8", makePage());
  });

  server.on("/wifi", HTTP_POST, []() {
    String ssid = server.arg("ssid");
    String password = server.arg("password");
    prefs.begin("memot", false);
    prefs.putString("ssid", ssid);
    prefs.putString("password", password);
    prefs.end();
    server.send(200, "text/html; charset=utf-8",
      "<meta charset='utf-8'><p>Wi-Fi guardado. Memot intentara conectarse. Podes cerrar esta pagina.</p><a href='/'>Volver</a>");
    delay(150);
    WiFi.begin(ssid.c_str(), password.c_str());
  });

  server.on("/custom", HTTP_POST, []() {
    String color = server.arg("color");
    if (color.startsWith("#") && color.length() == 7) {
      long value = strtol(color.substring(1).c_str(), nullptr, 16);
      customR = (value >> 16) & 0xFF;
      customG = (value >> 8) & 0xFF;
      customB = value & 0xFF;
    }
    int speed = server.arg("speed").toInt();
    customSpeed = constrain(speed, 1, 3);
    saveCustomTheme();
    server.send(200, "text/html; charset=utf-8",
      "<meta charset='utf-8'><p>Tema personalizado guardado.</p><a href='/'>Volver</a>");
  });

  server.begin();
}

void updateButton(ButtonState &button) {
  bool reading = digitalRead(button.pin);
  button.pressedEvent = false;

  if (reading != button.lastReading) {
    button.lastChange = millis();
    button.lastReading = reading;
  }

  if (millis() - button.lastChange > DEBOUNCE_MS && reading != button.stableState) {
    button.stableState = reading;
    if (button.stableState == LOW) button.pressedEvent = true;
  }
}

void setDevicePower(bool on) {
  if (deviceOn == on) return;

  deviceOn = on;
  if (deviceOn) {
    sessionStartedAt = millis();
    animationPhase = 0;
    Serial.println("Memot encendido. Comienza el temporizador de 30 minutos.");
    startAudioForTheme();
  } else {
    stopAudio();
    allLedsOff();
    Serial.println("Memot apagado.");
  }
}

void handleButtons() {
  updateButton(btnAudio);
  updateButton(btnWifi);
  updateButton(btnTheme);
  updateButton(btnPower);

  // Boton 4: encendido/apagado.
  if (btnPower.pressedEvent) setDevicePower(!deviceOn);

  // Boton 1: silencia/activa audio sin afectar luces ni temporizador.
  if (btnAudio.pressedEvent) {
    audioEnabled = !audioEnabled;
    if (audioEnabled) startAudioForTheme();
    else stopAudio();
    Serial.printf("Audio: %s\n", audioEnabled ? "activado" : "silenciado");
  }

  // Boton 2 (GPIO27): cinco temas en orden; personalizado siempre al final.
  if (btnTheme.pressedEvent) {
    currentTheme = static_cast<Theme>((static_cast<uint8_t>(currentTheme) + 1) % 5);
    Serial.printf("Tema: %s\n", themeNames[currentTheme]);
    if (deviceOn) {
      startAudioForTheme();
      animationPhase = 0;
    }
  }

  // Boton 3 (GPIO14): mantener 5 segundos para borrar Wi-Fi.
  if (btnWifi.stableState == LOW) {
    if (wifiHoldStarted == 0) {
      wifiHoldStarted = millis();
      wifiResetDone = false;
    } else if (!wifiResetDone && millis() - wifiHoldStarted >= WIFI_RESET_HOLD_MS) {
      wifiResetDone = true;
      resetWifi();
    }
  } else {
    wifiHoldStarted = 0;
    wifiResetDone = false;
  }
}

uint32_t scaleColor(uint8_t r, uint8_t g, uint8_t b, float factor) {
  factor = constrain(factor, 0.0f, 1.0f);
  return leds.Color((uint8_t)(r * factor), (uint8_t)(g * factor), (uint8_t)(b * factor));
}

void renderTheme() {
  if (!deviceOn) {
    allLedsOff();
    return;
  }

  uint32_t now = millis();
  if (now - lastLedUpdate < 45) return;
  lastLedUpdate = now;

  int pot = analogRead(PIN_POT);
  brightness = map(pot, 0, 4095, 8, 180);
  leds.setBrightness(brightness);

  float t = now / 1000.0f;
  for (uint8_t i = 0; i < LED_COUNT; i++) {
    float wave = (sin(t * 0.65f + i * 0.55f) + 1.0f) * 0.5f;
    float shimmer = 0.35f + wave * 0.45f;
    uint32_t color = 0;

    switch (currentTheme) {
      case LLUVIA: {
        // Grises y blancos azulados, como lluvia suave.
        uint8_t v = 65 + (uint8_t)(wave * 95);
        color = leds.Color(v * 0.72, v * 0.82, v);
        break;
      }
      case FUEGO: {
        // Variaciones cálidas entre rojo, naranja y ámbar.
        uint8_t red = 150 + (uint8_t)(wave * 105);
        uint8_t green = 22 + (uint8_t)(wave * 95);
        uint8_t blue = (uint8_t)(wave * 8);
        color = leds.Color(red, green, blue);
        break;
      }
      case OCEANO: {
        // Azules y turquesas con una ola lenta.
        uint8_t blue = 120 + (uint8_t)(wave * 115);
        uint8_t green = 35 + (uint8_t)(wave * 90);
        color = leds.Color(8, green, blue);
        break;
      }
      case BOSQUE: {
        // Verdes de distintas intensidades.
        uint8_t green = 95 + (uint8_t)(wave * 130);
        color = leds.Color(18 + (uint8_t)(wave * 20), green, 35 + (uint8_t)(wave * 35));
        break;
      }
      case PERSONALIZADO: {
        float speed = 0.35f + customSpeed * 0.18f;
        float customWave = (sin(t * speed + i * 0.42f) + 1.0f) * 0.5f;
        float factor = 0.35f + customWave * 0.55f;
        color = scaleColor(customR, customG, customB, factor);
        break;
      }
    }

    if (currentTheme != PERSONALIZADO) {
      // Variacion gradual por LED, sin destellos bruscos.
      float factor = shimmer * (0.82f + 0.18f * sin(t * 0.25f + i * 0.3f));
      uint8_t r = (color >> 16) & 0xFF;
      uint8_t g = (color >> 8) & 0xFF;
      uint8_t b = color & 0xFF;
      color = scaleColor(r, g, b, factor);
    }

    leds.setPixelColor(i, color);
  }
  leds.show();
}

void setup() {
  Serial.begin(115200);

  pinMode(PIN_BTN_AUDIO, INPUT_PULLUP);
  pinMode(PIN_BTN_WIFI, INPUT_PULLUP);
  pinMode(PIN_BTN_THEME, INPUT_PULLUP);
  pinMode(PIN_BTN_POWER, INPUT_PULLUP);

  analogReadResolution(12);
  leds.begin();
  leds.setBrightness(brightness);
  allLedsOff();

  if (!LittleFS.begin(true)) {
    Serial.println("ERROR: no se pudo montar LittleFS.");
  } else {
    Serial.println("LittleFS listo.");
  }

  loadSettings();
  startWifi();
  setupWebServer();

  Serial.println();
  Serial.println("MEMOT listo.");
  Serial.println("Conectate al Wi-Fi MEMOT-Setup (clave: memot2026) y entra a http://192.168.4.1");
  Serial.println("Pulsa el boton 1 (GPIO33) para iniciar una sesion de 30 minutos.");
}

void loop() {
  server.handleClient();
  handleButtons();

  // Apagado automatico: cambiar tema o silenciar audio NO reinicia este contador.
  if (deviceOn && millis() - sessionStartedAt >= SESSION_MS) {
    Serial.println("Se cumplieron los 30 minutos.");
    setDevicePower(false);
  }

  if (deviceOn) {
    renderTheme();
    updateAudio();
  }

  delay(1);
}
