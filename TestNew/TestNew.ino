#include <Arduino_GFX_Library.h>
#include <Wire.h>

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

#define SCR_W 240
#define SCR_H 280

// ---- Предвычисленный градиентный фон (не пересчитывается каждый кадр) ----
uint16_t *bgBuffer;

#define N_PARTICLES 400
#define R_MAX 3
struct Particle {
  float x, y;
  float vx, vy;
  uint8_t brightness;
  uint8_t colorVariant;
  uint8_t grainSize;
  int prevMinX, prevMaxX, prevMinY, prevMaxY; // для стирания только своей зоны
};
Particle particles[N_PARTICLES];
float targetX[N_PARTICLES];
float targetY[N_PARTICLES];

// таблица затухания: index = dx*dx+dy*dy, без sqrtf в горячем цикле
uint8_t falloffTable[R_MAX * R_MAX + 1];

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

void initFalloffTable() {
  for (int d2 = 0; d2 <= R_MAX * R_MAX; d2++) {
    float dist = sqrtf((float)d2);
    float f = 1.0f - dist / R_MAX;
    if (f < 0) f = 0;
    falloffTable[d2] = (uint8_t)(255 * f * f);
  }
}

void buildGradientBackground() {
  for (int y = 0; y < SCR_H; y++) {
    uint8_t r = 3 + (uint8_t)(6 * (y / (float)SCR_H));
    uint8_t g = (2 + (uint8_t)(3 * (y / (float)SCR_H))) * 2;
    uint16_t color = (r << 11) | (g << 5) | 1;
    for (int x = 0; x < SCR_W; x++) bgBuffer[y * SCR_W + x] = color;
  }
}

void generateTextTargets(const char* text) {
  gfx->fillScreen(0x0000);
  gfx->setTextColor(COLOR_WHITE);
  gfx->setTextSize(6);
  int16_t x1, y1;
  uint16_t tw, th;
  gfx->getTextBounds(text, 0, 0, &x1, &y1, &tw, &th);
  int cursorX = (SCR_W - tw) / 2 - x1;
  int cursorY = (SCR_H - th) / 2 - y1;
  gfx->setCursor(cursorX, cursorY);
  gfx->print(text);

  uint16_t *fb = gfx->getFramebuffer();
  int found = 0;
  // только контур символа (сосед — чёрный) — даёт чёткий, ажурный силуэт
  for (int y = 1; y < SCR_H - 1 && found < MAX_FOUND; y++) {
    for (int x = 1; x < SCR_W - 1 && found < MAX_FOUND; x++) {
      int idx = y * SCR_W + x;
      if (fb[idx] == 0x0000) continue;
      bool isEdge = fb[idx - 1] == 0x0000 || fb[idx + 1] == 0x0000 ||
                    fb[idx - SCR_W] == 0x0000 || fb[idx + SCR_W] == 0x0000;
      if (isEdge) {
        foundX[found] = x;
        foundY[found] = y;
        found++;
      }
    }
  }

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
    particles[i].brightness = random(180, 255);
    particles[i].colorVariant = random(0, 3);
    particles[i].grainSize = random(1, R_MAX + 1);
    particles[i].prevMinX = particles[i].prevMaxX = (int)particles[i].x;
    particles[i].prevMinY = particles[i].prevMaxY = (int)particles[i].y;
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

inline void plotBlendFast(uint16_t *fb, int px, int py, uint8_t add, uint8_t variant) {
  if ((unsigned)px >= SCR_W || (unsigned)py >= SCR_H) return;
  int idx = py * SCR_W + px;
  uint16_t old = fb[idx];
  int oldR = (old >> 11) & 0x1F;
  int oldG = (old >> 5) & 0x3F;
  int oldB = old & 0x1F;

  int addR, addG, addB;
  if (variant == 0) { addR = add >> 3; addG = add >> 4; addB = add >> 6; }
  else if (variant == 1) { addR = add >> 2; addG = add >> 4; addB = add >> 7; }
  else { addR = add >> 4; addG = add >> 5; addB = add >> 7; }

  int nR = oldR + addR; if (nR > 31) nR = 31;
  int nG = oldG + addG; if (nG > 63) nG = 63;
  int nB = oldB + addB; if (nB > 31) nB = 31;
  fb[idx] = (nR << 11) | (nG << 5) | nB;
}

// стираем только прямоугольник, где реально рисовали в прошлом кадре
void eraseBox(uint16_t *fb, int minX, int maxX, int minY, int maxY) {
  minX = max(0, minX); maxX = min(SCR_W - 1, maxX);
  minY = max(0, minY); maxY = min(SCR_H - 1, maxY);
  for (int y = minY; y <= maxY; y++) {
    memcpy(&fb[y * SCR_W + minX], &bgBuffer[y * SCR_W + minX], (maxX - minX + 1) * 2);
  }
}

void drawSandGrain(Particle &p) {
  uint16_t *fb = gfx->getFramebuffer();
  float speed = sqrtf(p.vx * p.vx + p.vy * p.vy);
  int trailLen = constrain((int)(speed * 1.2f), 0, 4);
  int r = p.grainSize;
  int rr = r * r;

  int minX = SCR_W, maxX = 0, minY = SCR_H, maxY = 0;

  for (int t = 0; t <= trailLen; t++) {
    int tx = (int)(p.x - p.vx * t * 0.4f);
    int ty = (int)(p.y - p.vy * t * 0.4f);
    uint8_t fade = p.brightness * (trailLen - t + 1) / (trailLen + 1);

    for (int dy = -r; dy <= r; dy++) {
      for (int dx = -r; dx <= r; dx++) {
        int d2 = dx * dx + dy * dy;
        if (d2 > rr) continue;
        uint8_t f = falloffTable[min(d2, R_MAX * R_MAX)];
        uint8_t add = (uint8_t)(((uint16_t)fade * f) >> 8);
        plotBlendFast(fb, tx + dx, ty + dy, add, p.colorVariant);
      }
    }
    minX = min(minX, tx - r); maxX = max(maxX, tx + r);
    minY = min(minY, ty - r); maxY = max(maxY, ty + r);
  }

  p.prevMinX = minX; p.prevMaxX = maxX;
  p.prevMinY = minY; p.prevMaxY = maxY;
}

void setup() {
  setCpuFrequencyMhz(240); // максимальная частота CPU ESP32-S3
  Serial.begin(115200);

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  gfx->begin(80000000); // максимальный SPI-клок для дисплея; если пойдут артефакты — снизь до 40000000
  gfx->fillScreen(0x0000);

  bgBuffer = (uint16_t*)heap_caps_malloc(SCR_W * SCR_H * 2, MALLOC_CAP_SPIRAM);
  buildGradientBackground();
  initFalloffTable();

  Wire.begin(TP_SDA, TP_SCL);
  Wire.setClock(400000); // быстрый I2C для тача
  pinMode(TP_RST, OUTPUT);
  digitalWrite(TP_RST, LOW);
  delay(10);
  digitalWrite(TP_RST, HIGH);
  delay(50);

  generateTextTargets(screenTexts[currentScreenIndex]);
  initParticlesAtTargets();

  // первичная заливка канваса фоном
  memcpy(gfx->getFramebuffer(), bgBuffer, SCR_W * SCR_H * 2);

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

  uint16_t *fb = gfx->getFramebuffer();

  // стираем только зоны, где были частицы в прошлом кадре — не весь экран
  for (int i = 0; i < N_PARTICLES; i++) {
    Particle &p = particles[i];
    eraseBox(fb, p.prevMinX, p.prevMaxX, p.prevMinY, p.prevMaxY);
  }

  if (stage == STAGE_SCATTERING) {
    for (int i = 0; i < N_PARTICLES; i++) {
      Particle &p = particles[i];
      p.vx += windVX * 0.06f + (random(-15, 15) / 100.0f);
      p.vy += (random(-15, 15) / 100.0f);
      p.vx *= 0.98f;
      p.vy *= 0.98f;
      p.x += p.vx;
      p.y += p.vy;
      drawSandGrain(p);
    }
    if (millis() - stageStartTime > 900) {
      currentScreenIndex = (currentScreenIndex + 1) % numScreens;
      generateTextTargets(screenTexts[currentScreenIndex]);
      // после generateTextTargets fb перезаписан текстом-сканером — восстановим фон
      memcpy(gfx->getFramebuffer(), bgBuffer, SCR_W * SCR_H * 2);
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
      drawSandGrain(p);
    }
    if (allArrived || millis() - stageStartTime > 2500) stage = STAGE_FORMED;
  } else {
    for (int i = 0; i < N_PARTICLES; i++) {
      Particle &p = particles[i];
      p.vx = (random(-10, 10) / 100.0f) + (targetX[i] - p.x) * 0.05f;
      p.vy = (random(-10, 10) / 100.0f) + (targetY[i] - p.y) * 0.05f + 0.02f;
      p.x += p.vx;
      p.y += p.vy;
      drawSandGrain(p);
    }
  }

  gfx->flush();

  frames++;
  if (millis() - lastFpsTime >= 1000) {
    fps = frames;
    frames = 0;
    lastFpsTime = millis();
    Serial.printf("FPS: %d\n", fps); // смотри в Serial Monitor, счётчик на экране убран ради чистоты картинки
  }
}
