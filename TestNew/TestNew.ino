#include <Arduino_GFX_Library.h>
#include <Wire.h>

// --- Пины дисплея (оставляем ваши) ---
#define TFT_DC   4
#define TFT_CS   5
#define TFT_SCK  6
#define TFT_MOSI 7
#define TFT_RST  8
#define TFT_BL   15

// --- Пины тача CST816T ---
#define TP_SDA 11
#define TP_SCL 10
#define TP_RST 13
#define TP_INT 14
#define TP_ADDR 0x15

// --- Константы экрана ---
#define SCR_W 240
#define SCR_H 280

Arduino_DataBus *bus = new Arduino_ESP32SPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, -1);
Arduino_GFX *panel = new Arduino_ST7789(bus, TFT_RST, 0, true, SCR_W, SCR_H, 0, 20, 0, 0);
// Используем canvas для хранения состояния песка
Arduino_Canvas *gfx = new Arduino_Canvas(SCR_W, SCR_H, panel);

// Тачскрин
int touchX = -1, touchY = -1;
bool touched = false;
bool lastTouchState = false;

// --- Параметры песка ---
// Используем 8-битную карту для хранения типов пикселей (0 - пусто, >0 - песок)
uint8_t sandMap[SCR_W * SCR_H];
unsigned long lastSpawnTime = 0;
const char* initialText = "SAND"; // Текст, который превратится в песок

// Цвета песка (палитра из 4 оттенков для реалистичности)
uint16_t sandColors[] = {0xDEFB, 0xD67A, 0xCE59, 0xC638}; 
#define NUM_SAND_COLORS 4

// --- ФПС ---
uint16_t frames = 0;
unsigned long lastFpsTime = 0;

// Прототипы функций
void generateTextTargets(const char* text);

void setup() {
  Serial.begin(115200);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);

  gfx->begin();
  gfx->fillScreen(BLACK); // BLACK определено в библиотеке как 0

  Wire.begin(TP_SDA, TP_SCL);
  pinMode(TP_RST, OUTPUT);
  digitalWrite(TP_RST, LOW);
  delay(10);
  digitalWrite(TP_RST, HIGH);
  delay(50);

  // Очищаем карту песка
  memset(sandMap, 0, sizeof(sandMap));

  // Генерируем начальную кучу в форме текста
  generateTextTargets(initialText);
  
  lastFpsTime = millis();
}

// Рисует одну «реалистичную» песчинку
inline void drawSandPixel(int x, int y, uint8_t variant) {
  // variant - это случайное число 0-3, определяющее оттенок
  uint16_t baseColor = sandColors[variant % NUM_SAND_COLORS];
  
  // Разбор цвета для добавления крошечного блика (псевдо-объем)
  // Чтобы было быстро, делаем побитовые операции
  uint8_t r = (baseColor >> 11);
  uint8_t g = (baseColor >> 5) & 0x3F;
  uint8_t b = baseColor & 0x1F;

  // Добавляем блик (делаем пиксель ярче, если это "верхний" край песчинки)
  // Упрощенно: рисуем два пикселя рядом со смещением для тени/света
  gfx->drawPixel(x, y, baseColor);
  // Добавляем блик (белее и ярче) только если есть место (не на краю экрана)
  if(x > 0 && y > 0) {
     // Это создает эффект объема
     gfx->drawPixel(x-1, y-1, ((r+4 > 31 ? 31 : r+4) << 11) | ((g+8 > 63 ? 63 : g+8) << 5) | (b+4 > 31 ? 31 : b+4));
  }
}

bool readTouch(int &x, int &y) {
  Wire.beginTransmission(TP_ADDR);
  Wire.write(0x02);
  if (Wire.endTransmission(false) != 0) return false;
  Wire.requestFrom(TP_ADDR, 6);
  if (Wire.available() < 6) return false;
  uint8_t touchPoints = Wire.read();
  if (touchPoints == 0) return false;
  x = ((Wire.read() & 0x0F) << 8) | Wire.read();
  y = ((Wire.read() & 0x0F) << 8) | Wire.read();
  // Поправка ориентации если нужно (зависит от модуля тача)
  // В данном примере предполагаем стандартную ориентацию
  return true;
}

void loop() {
  touched = readTouch(touchX, touchY);
  
  // Логика физики "Падающего песка" (Cellular Automata)
  // Важно: проходим снизу вверх, чтобы песчинки могли падать в одном кадре
  for (int y = SCR_H - 1; y >= 0; y--) {
    for (int x = 0; x < SCR_W; x++) {
      int idx = y * SCR_W + x;
      
      // Если в этой ячейке нет песка, пропускаем
      if (sandMap[idx] == 0) continue;

      // Логика взаимодействия с пальцем (разгребаем песок)
      if (touched && abs(x - touchX) < 15 && abs(y - touchY) < 20) {
          // Толкаем песок в сторону касания
          int pushX = (x > touchX) ? 1 : -1;
          int nx = x + pushX;
          // Если есть куда толкать, перемещаем
          if (nx >= 0 && nx < SCR_W && sandMap[y * SCR_W + nx] == 0) {
             sandMap[y * SCR_W + nx] = sandMap[idx];
             sandMap[idx] = 0;
             continue; // Песок уже сдвинут, переходим к следующей клетке
          }
      }

      // --- Основная гравитация ---
      
      // 1. Пробуем упасть вниз
      if (y + 1 < SCR_H) {
        int belowIdx = (y + 1) * SCR_W + x;
        if (sandMap[belowIdx] == 0) {
          // Пусто, падаем
          sandMap[belowIdx] = sandMap[idx];
          sandMap[idx] = 0;
          continue;
        }
        // 2. Пробуем упасть по диагонали (влево или вправо случайным образом)
        else {
          // Случайный выбор направления (0 или 1)
          int dir = random(0, 2) ? 1 : -1; 
          int nx = x + dir;
          int ny = y + 1;
          
          if (nx >= 0 && nx < SCR_W) {
            if (sandMap[ny * SCR_W + nx] == 0) {
                // Можно упасть по диагонали
                sandMap[ny * SCR_W + nx] = sandMap[idx];
                sandMap[idx] = 0;
                continue;
            }
          }
          // Пробуем второе направление, если первое занято
          else {
             int nx2 = x - dir;
             if (nx2 >= 0 && nx2 < SCR_W && sandMap[ny * SCR_W + nx2] == 0) {
                sandMap[ny * SCR_W + nx2] = sandMap[idx];
                sandMap[idx] = 0;
                continue;
             }
          }
        }
      }
      // Если песок внизу экрана, он просто лежит
    }
  }

  // --- Рендеринг ---
  // Очищаем экран черным перед рисованием нового кадра
  gfx->fillScreen(BLACK);
  
  // Рисуем все песчинки из карты
  for (int i = 0; i < SCR_W * SCR_H; i++) {
    if (sandMap[i] > 0) {
      int x = i % SCR_W;
      int y = i / SCR_W;
      drawSandPixel(x, y, sandMap[i]); // sandMap[i] хранит variant цвета
    }
  }

  // Вывод кадра на дисплей
  gfx->flush();

  // Расчет FPS (для отладки)
  frames++;
  if (millis() - lastFpsTime >= 1000) {
    //Serial.printf("FPS: %d\n", frames);
    frames = 0;
    lastFpsTime = millis();
  }
}

// Функция для превращения текста в начальную кучу песка
void generateTextTargets(const char* text) {
  // Создаем временный буфер для текста
  // Используем Canvas для рендеринга текста в память
  gfx->fillScreen(BLACK);
  gfx->setTextColor(WHITE);
  gfx->setTextSize(6);

  int16_t x1, y1;
  uint16_t tw, th;
  gfx->getTextBounds(text, 0, 0, &x1, &y1, &tw, &th);
  int cursorX = (SCR_W - tw) / 2 - x1;
  int cursorY = (SCR_H - th) / 2 - y1;
  gfx->setCursor(cursorX, cursorY);
  gfx->print(text);

  // Получаем доступ к пикселям Canvas
  uint16_t *fb = gfx->getFramebuffer();
  
  // Заполняем sandMap песком там, где был текст
  for (int y = 0; y < SCR_H; y++) {
    for (int x = 0; x < SCR_W; x++) {
      // Если пиксель не черный, значит это часть текста
      if (fb[y * SCR_W + x] != BLACK) {
        // Заполняем песком с случайным вариантом цвета (1-4)
        sandMap[y * SCR_W + x] = random(1, 5); 
      }
    }
  }
  // Очищаем экран после генерации
  gfx->fillScreen(BLACK);
}
