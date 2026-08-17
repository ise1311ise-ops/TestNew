#include <Arduino_GFX_Library.h>
#include <Wire.h>

#define COLOR_BLACK 0x0000
#define COLOR_WHITE 0xFFFF

// ---- Пины дисплея ----
#define TFT_DC   4
#define TFT_CS   5
#define TFT_SCK  6
#define TFT_MOSI 7
#define TFT_RST  8
#define TFT_BL   15

// ---- Пины тача CST816T ----
#define TP_SDA 11
#define TP_SCL 10
#define TP_RST 13
#define TP_INT 14
#define TP_ADDR 0x15

Arduino_DataBus *bus = new Arduino_ESP32SPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, -1);
Arduino_GFX *panel = new Arduino_ST7789(bus, TFT_RST, 0, true, 240, 280, 0, 20, 0, 0);
Arduino_Canvas *gfx = new Arduino_Canvas(240, 280, panel);

#define N_PARTICLES 160
struct Particle {
  float x, y;
  float vx, vy;
  uint8_t brightness;
  uint8_t colorVariant; // 0=светлый песок, 1=янтарный, 2=тёмная охра
  uint8_t grainSize;    // 2..4
};
Particle particles[N_PARTICLES];
float targetX[N_PARTICLES];
float targetY[N_PARTICLES];

int touchX = -1, touchY = -1;
bool touched = false;
bool lastTouchState = false;
int touchStartX = -1, touchStartY = -1;
bool swipeTriggered = false;

enum Stage { STAGE_FORMED, STAGE_SCATTERING, STAGE_REFORMING };
Stage stage = STAGE_FORMED;
unsigned long stageStartTime = 0;
float windVX = 0;

const char* screenTexts[] = {"12:45", "247", "5"};
const int numScreens = 3;
int currentScreenIndex = 0;

uint16_t frames = 0;
unsigned long lastFpsTime = 0;
int fps = 0;

#define MAX_FOUND 3000
float foundX[MAX_FOUND];
float foundY[MAX_FOUND];

void generateTextTargets(const char* text) {
  gfx->fillScreen(COLOR_BLACK);
  gfx->setTextColor(COLOR_WHITE);
  gfx->setTextSize(6);

  int16_t x1, y1;
  uint16_t tw, th;
  gfx->getTextBounds(text, 0, 0, &x1, &y1, &tw, &th);
  int cursorX = (240 - tw) / 2 - x1;
  int cursorY = (280 - th) / 2 - y1;
  gfx->setCursor(cursorX, cursorY);
  gfx->print(text);

  uint16_t *fb = gfx->getFramebuffer();
  int found = 0;
  for (int i = 0; i < 240 * 280 && found < MAX_FOUND; i++) {
    if (fb[i] != COLOR_BLACK) {
      foundX[found] = i % 240;
      foundY[found] = i / 240;
      found++;
    }
  }

  gfx->fillScreen(COLOR_BLACK);

  if (found == 0) return;
  for (int i = 0; i < N_PARTICLES; i++) {
    int idx = (i * found) / N_PARTICLES;
    targetX[i] = foundX[idx];
    targetY[i] = foundY[idx];
  }
}

void initParticlesAtTargets() {
  for (int i = 0; i < N_PARTICLES; i++) {
    particles[i].x = targetX[i];
    particles[i].y = targetY[i];
    particles[i].vx = 0;
    particles[i].vy = 0;
    particles[i].brightness = random(160, 255);
    particles[i].colorVariant = random(0, 3);
    particles[i].grainSize = random(2, 5);
  }
}

bool readTouch(int &x, int &y) {
  Wire.beginTransmission(TP_ADDR);
  Wire.write(0x02);
  if (Wire.endTransmission(false) != 0) return false;
  Wire.requestFrom(TP_ADDR, 6);
  if (Wire.available() < 6) return false;
  uint8_t touchPoints = Wire.read();
  uint8_t xh = Wire.read();
  uint8_t xl = Wire.read();
  uint8_t yh = Wire.read();
  uint8_t yl = Wire.read();
  if (touchPoints == 0) return false;
  x = ((xh & 0x0F) << 8) | xl;
  y = ((yh & 0x0F) << 8) | yl;
  return true;
}

void plotBlend(int px, int py, uint8_t add, uint8_t variant) {
  if (px < 0 || px >= 240 || py < 0 || py >= 280) return;
  uint16_t *fb = gfx->getFramebuffer();
  int idx = py * 240 + px;
  uint16_t old = fb[idx];
  uint8_t oldR = (old >> 11) & 0x1F;
  uint8_t oldG = (old >> 5) & 0x3F;
  uint8_t oldB = old & 0x1F;

  uint8_t addR, addG, addB;
  if (variant == 0) { addR = add >> 3; addG = add >> 4; addB = add >> 6; }
  else if (variant == 1) { addR = add >> 2; addG = add >> 4; addB = add >> 7; }
  else { addR = add >> 4; addG = add >> 5; addB = add >> 7; }

  fb[idx] = (min(31, oldR + addR) << 11) | (min(63, oldG + addG) << 5) | min(31, oldB + addB);
}

void drawSandGrain(float cx, float cy, float vx, float vy, uint8_t brightness, uint8_t variant, uint8_t grainSize) {
  float speed = sqrtf(vx * vx + vy * vy);
  int trailLen = constrain((int)(speed * 1.5f), 0, 6);

  for (int t = 0; t <= trailLen; t++) {
    float tx = cx - vx * t * 0.4f;
    float ty = cy - vy * t * 0.4f;
    uint8_t fade = brightness * (trailLen - t + 1) / (trailLen + 1);

    int r = grainSize;
    for (int dy = -r; dy <= r; dy++) {
      for (int dx = -r; dx <= r; dx++) {
        float dist = sqrtf(dx * dx + dy * dy);
        if (dist > r) continue;
        float falloff = 1.0f - (dist / r);
        uint8_t add = (uint8_t)(fade * falloff * falloff);
        plotBlend((int)tx + dx, (int)ty + dy, add, variant);
      }
    }
  }
}

void drawDustyBackground() {
  uint16_t *fb = gfx->getFramebuffer();
  for (int y = 0; y < 280; y++) {
    float t = y / 280.0f;
    uint8_t r = 3 + (uint8_t)(6 * t);
    uint8_t g = 2 + (uint8_t)(3 * t);
    uint16_t color = (r << 11) | ((g * 2) << 5) | 1;
    for (int x = 0; x < 240; x++) fb[y * 240 + x] = color;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  gfx->begin();
  gfx->fillScreen(COLOR_BLACK);

  Wire.begin(TP_SDA, TP_SCL);
  pinMode(TP_RST, OUTPUT);
  digitalWrite(TP_RST, LOW);
  delay(10);
  digitalWrite(TP_RST, HIGH);
  delay(50);

  generateTextTargets(screenTexts[currentScreenIndex]);
  initParticlesAtTargets();
  stage = STAGE_FORMED;
  lastFpsTime = millis();
}

void loop() {
  touched = readTouch(touchX, touchY);

  if (touched && !lastTouchState) {
    touchStartX = touchX;
    touchStartY = touchY;
    swipeTriggered = false;
  }

  if (touched && stage == STAGE_FORMED && !swipeTriggered) {
    int dx = touchX - touchStartX;
    if (abs(dx) > 35) {
      swipeTriggered = true;
      windVX = dx > 0 ? 3.0f : -3.0f;
      stage = STAGE_SCATTERING;
      stageStartTime = millis();
    }
  }
  lastTouchState = touched;

  drawDustyBackground();

  if (stage == STAGE_SCATTERING) {
    for (int i = 0; i < N_PARTICLES; i++) {
      Particle &p = particles[i];
      p.vx += windVX * 0.06f + (random(-15, 15) / 100.0f);
      p.vy += (random(-15, 15) / 100.0f);
      p.vx *= 0.98f;
      p.vy *= 0.98f;
      p.x += p.vx;
      p.y += p.vy;
      drawSandGrain(p.x, p.y, p.vx, p.vy, p.brightness, p.colorVariant, p.grainSize);
    }
    if (millis() - stageStartTime > 900) {
      currentScreenIndex = (currentScreenIndex + 1) % numScreens;
      generateTextTargets(screenTexts[currentScreenIndex]);
      for (int i = 0; i < N_PARTICLES; i++) {
        particles[i].x = windVX > 0 ? random(-40, -5) : random(245, 280);
        particles[i].y = targetY[i] + random(-20, 20);
        particles[i].vx = 0;
        particles[i].vy = 0;
      }
      stage = STAGE_REFORMING;
      stageStartTime = millis();
    }
  } else if (stage == STAGE_REFORMING) {
    bool allArrived = true;
    for (int i = 0; i < N_PARTICLES; i++) {
      Particle &p = particles[i];
      float dx = targetX[i] - p.x;
      float dy = targetY[i] - p.y;
      p.vx = dx * 0.10f;
      p.vy = dy * 0.10f;
      p.x += p.vx;
      p.y += p.vy;
      if (fabsf(dx) > 1.5f || fabsf(dy) > 1.5f) allArrived = false;
      drawSandGrain(p.x, p.y, p.vx, p.vy, p.brightness, p.colorVariant, p.grainSize);
    }
    if (allArrived || millis() - stageStartTime > 2500) {
      stage = STAGE_FORMED;
    }
  } else {
    for (int i = 0; i < N_PARTICLES; i++) {
      Particle &p = particles[i];
      p.vx = (random(-10, 10) / 100.0f) + (targetX[i] - p.x) * 0.05f;
      p.vy = (random(-10, 10) / 100.0f) + (targetY[i] - p.y) * 0.05f;
      p.x += p.vx;
      p.y += p.vy;
      drawSandGrain(p.x, p.y, p.vx, p.vy, p.brightness, p.colorVariant, p.grainSize);
    }
  }

  gfx->setCursor(4, 4);
  gfx->setTextSize(1);
  gfx->setTextColor(COLOR_WHITE);
  gfx->print("FPS: ");
  gfx->print(fps);

  gfx->flush();

  frames++;
  if (millis() - lastFpsTime >= 1000) {
    fps = frames;
    frames = 0;
    lastFpsTime = millis();
  }
}
