#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <esp_heap_caps.h>

// ============================================================
// ESP32-S3 + Waveshare 1.69" 240x280
// MAX PERFORMANCE PARTICLE ENGINE
// ============================================================

// ---------------- DISPLAY ----------------

#define TFT_WIDTH   240
#define TFT_HEIGHT  280

#define TFT_DC   4
#define TFT_CS   5
#define TFT_SCK  6
#define TFT_MOSI 7
#define TFT_RST  8
#define TFT_BL   15

// ---------------- TOUCH ----------------

#define TP_SDA   11
#define TP_SCL   10
#define TP_RST   13
#define TP_INT   14
#define TP_ADDR  0x15

// ---------------- COLORS ----------------

// Абсолютно чёрный
#define BLACK 0x0000

// Максимально яркий белый RGB565
#define WHITE 0xFFFF

// Очень лёгкий тёплый оттенок для частицы
#define WARM_WHITE 0xFFF7

// ============================================================
// DISPLAY OBJECTS
// ============================================================

Arduino_DataBus *bus =
    new Arduino_ESP32SPI(
        TFT_DC,
        TFT_CS,
        TFT_SCK,
        TFT_MOSI,
        -1
    );

Arduino_GFX *panel =
    new Arduino_ST7789(
        bus,
        TFT_RST,
        0,
        true,
        TFT_WIDTH,
        TFT_HEIGHT,
        0,
        20,
        0,
        0
    );

Arduino_Canvas *gfx =
    new Arduino_Canvas(
        TFT_WIDTH,
        TFT_HEIGHT,
        panel
    );

// ============================================================
// PARTICLES
// ============================================================

// Можно увеличить до 500,
// но 400 — хороший баланс качества/скорости.
#define PARTICLE_COUNT 400

// Координаты в fixed point 16.16
#define FP_SHIFT 8
#define FP_ONE   (1 << FP_SHIFT)

struct Particle {

    int32_t x;
    int32_t y;

    int32_t vx;
    int32_t vy;

    uint8_t brightness;
    uint8_t size;
    uint8_t type;

};

Particle particles[PARTICLE_COUNT];

int16_t targetX[PARTICLE_COUNT];
int16_t targetY[PARTICLE_COUNT];

// ============================================================
// TOUCH
// ============================================================

int touchX = 0;
int touchY = 0;

bool touched = false;
bool previousTouch = false;

int startTouchX = 0;
int startTouchY = 0;

bool swipeTriggered = false;

// ============================================================
// ANIMATION
// ============================================================

enum AnimationStage {

    FORMED,
    SCATTERING,
    REFORMING

};

AnimationStage stage = FORMED;

uint32_t stageStart = 0;

float wind = 0.0f;

// ============================================================
// SCREENS
// ============================================================

const char *screens[] = {

    "12:45",
    "247",
    "5"

};

const int SCREEN_COUNT = 3;

int currentScreen = 0;

// ============================================================
// FPS
// ============================================================

uint32_t fpsFrames = 0;
uint32_t fpsTimer = 0;

int fps = 0;

// ============================================================
// TEXT TARGET EXTRACTION
// ============================================================

#define MAX_TARGETS 5000

int16_t targetPoolX[MAX_TARGETS];
int16_t targetPoolY[MAX_TARGETS];

int targetCount = 0;

// ============================================================
// PARTICLE SPRITES
// ============================================================

// Предрасчитанные маленькие шаблоны.
// Это намного быстрее, чем каждый кадр вычислять круг
// через dx/dy/sqrt.

const uint8_t sprite1[1] = {

    255

};

const uint8_t sprite2[4] = {

    80,  180,
    180, 255

};

const uint8_t sprite3[9] = {

     30,  100,  30,
    100,  255, 100,
     30,  100,  30

};

// ============================================================
// FAST RGB565 PARTICLE COLOR
// ============================================================

inline uint16_t makeParticleColor(uint8_t brightness, uint8_t type)
{

    // Белая частица
    if (type == 0) {

        uint8_t r = brightness;
        uint8_t g = brightness;
        uint8_t b = brightness;

        return
            ((r & 0xF8) << 8) |
            ((g & 0xFC) << 3) |
            (b >> 3);
    }

    // Очень лёгкий тёплый оттенок
    if (type == 1) {

        uint8_t r = brightness;

        uint8_t g =
            brightness > 8
                ? brightness - 8
                : brightness;

        uint8_t b =
            brightness > 25
                ? brightness - 25
                : 0;

        return
            ((r & 0xF8) << 8) |
            ((g & 0xFC) << 3) |
            (b >> 3);
    }

    // Холодная белая частица
    uint8_t r =
        brightness > 12
            ? brightness - 12
            : brightness;

    uint8_t g = brightness;

    uint8_t b =
        brightness > 4
            ? brightness - 4
            : brightness;

    return
        ((r & 0xF8) << 8) |
        ((g & 0xFC) << 3) |
        (b >> 3);
}

// ============================================================
// FAST ADDITIVE BLENDING
// ============================================================

inline uint16_t addRGB565(
    uint16_t base,
    uint16_t particle
)
{

    uint32_t rb =
        (base & 0xF81F) +
        (particle & 0xF81F);

    uint32_t g =
        (base & 0x07E0) +
        (particle & 0x07E0);

    // Saturation
    if (rb & 0x10000)
        rb = 0xF81F;

    if (g & 0x0800)
        g = 0x07E0;

    return
        (uint16_t)(
            (rb & 0xF81F) |
            (g & 0x07E0)
        );
}

// ============================================================
// FAST PIXEL
// ============================================================

inline void particlePixel(
    uint16_t *fb,
    int x,
    int y,
    uint8_t alpha,
    uint8_t type
)
{

    if ((unsigned)x >= TFT_WIDTH ||
        (unsigned)y >= TFT_HEIGHT)
        return;

    if (alpha == 0)
        return;

    uint16_t *pixel =
        &fb[y * TFT_WIDTH + x];

    uint16_t color =
        makeParticleColor(alpha, type);

    // На абсолютно чёрном фоне можно писать напрямую.
    // Это значительно быстрее blending.
    if (*pixel == BLACK) {

        *pixel = color;
        return;
    }

    // Если уже есть частица —
    // используем лёгкое additive blending.
    *pixel = addRGB565(*pixel, color);
}

// ============================================================
// DRAW PARTICLE
// ============================================================

inline void drawParticle(
    Particle &p,
    uint16_t *fb
)
{

    int x = p.x >> FP_SHIFT;
    int y = p.y >> FP_SHIFT;

    // ========================================================
    // 1 PIXEL
    // ========================================================

    if (p.size == 1) {

        particlePixel(
            fb,
            x,
            y,
            p.brightness,
            p.type
        );

        return;
    }

    // ========================================================
    // 2 PIXEL
    // ========================================================

    if (p.size == 2) {

        uint8_t a = p.brightness;

        particlePixel(
            fb,
            x,
            y,
            a,
            p.type
        );

        if (p.brightness > 100) {

            particlePixel(
                fb,
                x + 1,
                y,
                a >> 2,
                p.type
            );

            particlePixel(
                fb,
                x,
                y + 1,
                a >> 2,
                p.type
            );

        }

        return;
    }

    // ========================================================
    // 3 PIXEL SOFT CORE
    // ========================================================

    uint8_t b = p.brightness;

    particlePixel(
        fb,
        x,
        y,
        b,
        p.type
    );

    particlePixel(
        fb,
        x - 1,
        y,
        b >> 2,
        p.type
    );

    particlePixel(
        fb,
        x + 1,
        y,
        b >> 2,
        p.type
    );

    particlePixel(
        fb,
        x,
        y - 1,
        b >> 2,
        p.type
    );

    particlePixel(
        fb,
        x,
        y + 1,
        b >> 2,
        p.type
    );
}

// ============================================================
// TOUCH
// ============================================================

bool readTouch(int &x, int &y)
{

    Wire.beginTransmission(TP_ADDR);

    Wire.write(0x02);

    if (Wire.endTransmission(false) != 0)
        return false;

    if (Wire.requestFrom(TP_ADDR, 6) < 6)
        return false;

    uint8_t points = Wire.read();

    uint8_t xh = Wire.read();
    uint8_t xl = Wire.read();

    uint8_t yh = Wire.read();
    uint8_t yl = Wire.read();

    if (points == 0)
        return false;

    x =
        ((xh & 0x0F) << 8) |
        xl;

    y =
        ((yh & 0x0F) << 8) |
        yl;

    // Ограничение координат
    if (x < 0)
        x = 0;

    if (x >= TFT_WIDTH)
        x = TFT_WIDTH - 1;

    if (y < 0)
        y = 0;

    if (y >= TFT_HEIGHT)
        y = TFT_HEIGHT - 1;

    return true;
}

// ============================================================
// GENERATE TARGETS
// ============================================================

void generateTargets(
    const char *text
)
{

    uint16_t *fb =
        gfx->getFramebuffer();

    // Временно очищаем framebuffer
    memset(
        fb,
        0,
        TFT_WIDTH *
        TFT_HEIGHT *
        sizeof(uint16_t)
    );

    gfx->setTextColor(WHITE);

    // Большой чёткий шрифт
    gfx->setTextSize(6);

    int16_t x1;
    int16_t y1;

    uint16_t tw;
    uint16_t th;

    gfx->getTextBounds(
        text,
        0,
        0,
        &x1,
        &y1,
        &tw,
        &th
    );

    int x =
        (TFT_WIDTH - tw) / 2 -
        x1;

    int y =
        (TFT_HEIGHT - th) / 2 -
        y1;

    gfx->setCursor(x, y);

    gfx->print(text);

    targetCount = 0;

    // Ищем пиксели текста.
    // Здесь используем внутренний framebuffer,
    // это выполняется только при смене экрана.
    for (
        int y = 1;
        y < TFT_HEIGHT - 1 &&
        targetCount < MAX_TARGETS;
        y++
    ) {

        for (
            int x = 1;
            x < TFT_WIDTH - 1 &&
            targetCount < MAX_TARGETS;
            x++
        ) {

            int index =
                y * TFT_WIDTH + x;

            if (fb[index] == BLACK)
                continue;

            bool edge =

                fb[index - 1] == BLACK ||
                fb[index + 1] == BLACK ||
                fb[index - TFT_WIDTH] == BLACK ||
                fb[index + TFT_WIDTH] == BLACK;

            if (edge) {

                targetPoolX[targetCount] = x;
                targetPoolY[targetCount] = y;

                targetCount++;
            }
        }
    }

    if (targetCount == 0)
        return;

    // Равномерно распределяем частицы
    // по контуру текста.
    for (int i = 0; i < PARTICLE_COUNT; i++) {

        int index =
            ((int64_t)i *
             targetCount) /
            PARTICLE_COUNT;

        targetX[i] =
            targetPoolX[index];

        targetY[i] =
            targetPoolY[index];
    }

    // Чёрный экран
    memset(
        fb,
        0,
        TFT_WIDTH *
        TFT_HEIGHT *
        sizeof(uint16_t)
    );
}

// ============================================================
// INITIALIZE PARTICLES
// ============================================================

void initializeParticles()
{

    for (int i = 0; i < PARTICLE_COUNT; i++) {

        particles[i].x =
            targetX[i] << FP_SHIFT;

        particles[i].y =
            targetY[i] << FP_SHIFT;

        particles[i].vx = 0;
        particles[i].vy = 0;

        // Яркость преимущественно высокая
        particles[i].brightness =
            random(190, 256);

        // Большинство частиц — белые
        int r =
            random(0, 100);

        if (r < 78)
            particles[i].type = 0;
        else if (r < 94)
            particles[i].type = 1;
        else
            particles[i].type = 2;

        // Размер
        r = random(0, 100);

        if (r < 68)
            particles[i].size = 1;
        else if (r < 94)
            particles[i].size = 2;
        else
            particles[i].size = 3;
    }
}

// ============================================================
// SCATTER
// ============================================================

void startScatter()
{

    wind =
        wind > 0
            ? 3.6f
            : -3.6f;

    stage = SCATTERING;

    stageStart = millis();
}

// ============================================================
// SETUP
// ============================================================

void setup()
{

    // ========================================================
    // MAX CPU
    // ========================================================

    setCpuFrequencyMhz(240);

    Serial.begin(115200);

    // ========================================================
    // BACKLIGHT
    // ========================================================

    pinMode(
        TFT_BL,
        OUTPUT
    );

    digitalWrite(
        TFT_BL,
        HIGH
    );

    // ========================================================
    // DISPLAY
    // ========================================================

    gfx->begin(80000000);

    // ЧЁРНЫЙ
    gfx->fillScreen(BLACK);

    // ========================================================
    // TOUCH
    // ========================================================

    Wire.begin(
        TP_SDA,
        TP_SCL
    );

    Wire.setClock(400000);

    pinMode(
        TP_RST,
        OUTPUT
    );

    digitalWrite(
        TP_RST,
        LOW
    );

    delay(10);

    digitalWrite(
        TP_RST,
        HIGH
    );

    delay(50);

    // ========================================================
    // RANDOM
    // ========================================================

    randomSeed(
        micros()
    );

    // ========================================================
    // TARGETS
    // ========================================================

    generateTargets(
        screens[currentScreen]
    );

    initializeParticles();

    // ========================================================
    // FIRST FRAME
    // ========================================================

    uint16_t *fb =
        gfx->getFramebuffer();

    memset(
        fb,
        0,
        TFT_WIDTH *
        TFT_HEIGHT *
        sizeof(uint16_t)
    );

    for (
        int i = 0;
        i < PARTICLE_COUNT;
        i++
    ) {

        drawParticle(
            particles[i],
            fb
        );
    }

    gfx->flush();

    fpsTimer = millis();
}

// ============================================================
// LOOP
// ============================================================

void loop()
{

    // ========================================================
    // TOUCH
    // ========================================================

    touched =
        readTouch(
            touchX,
            touchY
        );

    if (
        touched &&
        !previousTouch
    ) {

        startTouchX = touchX;
        startTouchY = touchY;

        swipeTriggered = false;
    }

    if (
        touched &&
        stage == FORMED &&
        !swipeTriggered
    ) {

        int dx =
            touchX -
            startTouchX;

        if (abs(dx) > 35) {

            swipeTriggered = true;

            wind =
                dx > 0
                    ? 3.6f
                    : -3.6f;

            stage =
                SCATTERING;

            stageStart =
                millis();
        }
    }

    previousTouch =
        touched;

    // ========================================================
    // FRAMEBUFFER
    // ========================================================

    uint16_t *fb =
        gfx->getFramebuffer();

    // ========================================================
    // ABSOLUTELY BLACK BACKGROUND
    //
    // ВАЖНО:
    // Вместо 400 eraseBox()
    // очищаем framebuffer один раз.
    //
    // На ESP32-S3 это быстрее и главное —
    // устраняет артефакты пересекающихся областей.
    // ========================================================

    memset(
        fb,
        0,
        TFT_WIDTH *
        TFT_HEIGHT *
        sizeof(uint16_t)
    );

    // ========================================================
    // SCATTERING
    // ========================================================

    if (stage == SCATTERING) {

        for (
            int i = 0;
            i < PARTICLE_COUNT;
            i++
        ) {

            Particle &p =
                particles[i];

            // Небольшой хаос
            int noiseX =
                random(-8, 9);

            int noiseY =
                random(-6, 7);

            // Fixed-point acceleration
            p.vx +=
                (int32_t)(
                    wind * 8.0f
                ) +
                noiseX;

            p.vy +=
                noiseY;

            // Сопротивление
            p.vx =
                (p.vx * 250) >> 8;

            p.vy =
                (p.vy * 250) >> 8;

            // Ограничение скорости
            if (p.vx > 900)
                p.vx = 900;

            if (p.vx < -900)
                p.vx = -900;

            if (p.vy > 700)
                p.vy = 700;

            if (p.vy < -700)
                p.vy = -700;

            p.x +=
                p.vx;

            p.y +=
                p.vy;

            // Рисуем
            drawParticle(
                p,
                fb
            );
        }

        // Через 850 ms начинаем новое число
        if (
            millis() -
            stageStart >
            850
        ) {

            currentScreen++;

            if (
                currentScreen >=
                SCREEN_COUNT
            )
                currentScreen = 0;

            generateTargets(
                screens[currentScreen]
            );

            // Новая форма появляется
            for (
                int i = 0;
                i < PARTICLE_COUNT;
                i++
            ) {

                Particle &p =
                    particles[i];

                if (wind > 0) {

                    p.x =
                        random(
                            -60,
                            -5
                        ) << FP_SHIFT;

                } else {

                    p.x =
                        random(
                            TFT_WIDTH + 5,
                            TFT_WIDTH + 60
                        ) << FP_SHIFT;
                }

                p.y =
                    (
                        targetY[i] +
                        random(-35, 36)
                    ) << FP_SHIFT;

                p.vx = 0;
                p.vy = 0;
            }

            stage =
                REFORMING;

            stageStart =
                millis();
        }
    }

    // ========================================================
    // REFORMING
    // ========================================================

    else if (
        stage ==
        REFORMING
    ) {

        bool arrived = true;

        for (
            int i = 0;
            i < PARTICLE_COUNT;
            i++
        ) {

            Particle &p =
                particles[i];

            int32_t tx =
                targetX[i] <<
                FP_SHIFT;

            int32_t ty =
                targetY[i] <<
                FP_SHIFT;

            int32_t dx =
                tx -
                p.x;

            int32_t dy =
                ty -
                p.y;

            // Spring
            p.vx =
                dx >> 3;

            p.vy =
                dy >> 3;

            p.x +=
                p.vx;

            p.y +=
                p.vy;

            if (
                abs(dx) >
                    (FP_ONE * 2) ||
                abs(dy) >
                    (FP_ONE * 2)
            ) {

                arrived = false;
            }

            drawParticle(
                p,
                fb
            );
        }

        if (
            arrived ||
            millis() -
            stageStart >
            2200
        ) {

            stage =
                FORMED;
        }
    }

    // ========================================================
    // FORMED
    // ========================================================

    else {

        for (
            int i = 0;
            i < PARTICLE_COUNT;
            i++
        ) {

            Particle &p =
                particles[i];

            int32_t tx =
                targetX[i] <<
                FP_SHIFT;

            int32_t ty =
                targetY[i] <<
                FP_SHIFT;

            int32_t dx =
                tx -
                p.x;

            int32_t dy =
                ty -
                p.y;

            // Очень маленькое живое движение
            p.vx =
                (dx >> 5) +
                random(-3, 4);

            p.vy =
                (dy >> 5) +
                random(-3, 4);

            p.x +=
                p.vx;

            p.y +=
                p.vy;

            drawParticle(
                p,
                fb
            );
        }
    }

    // ========================================================
    // SEND FRAME TO DISPLAY
    // ========================================================

    gfx->flush();

    // ========================================================
    // FPS
    // ========================================================

    fpsFrames++;

    uint32_t now =
        millis();

    if (
        now -
        fpsTimer >=
        1000
    ) {

        fps =
            fpsFrames;

        fpsFrames = 0;

        fpsTimer =
            now;

        Serial.printf(
            "FPS: %d | stage: %d\n",
            fps,
            stage
        );
    }
}
