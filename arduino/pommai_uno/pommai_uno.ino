// ==========================================================================
//  YUYK (PommAI) for Arduino Uno
//
//  The Uno has room for only one or two faces, so the computer keeps all 52 and
//  sends each frame over USB; the Uno draws it on the OLED and moves the head with
//  the same gestures as the ESP32 robot. Open uno/index.html in Chrome or Edge to
//  drive it. Without a computer it shows its own eyes, which blink and, in Auto,
//  glance around now and then with the head.
//
//  Wiring (more in uno/README.md):
//    OLED SSD1306 128x64, I2C   SDA A4, SCL A5, VCC 5V, GND
//    Pan servo signal           D9    } power both from 5 V, with the
//    Tilt servo signal          D10   } ground shared with the Uno
//    Touch sensor TTP223 OUT    D2    (VCC 5V, GND)
//
//  USB serial, 500000 baud, lines ending in a newline:
//    PING  INFO  SCAN  IDLE  CLS  MOV:0|1  AUTO:0|1  G:<gesture name or number>
//    SERVO:<pan>,<tilt>  SERVO:<pan>  SERVO:CENTER  SERVO:TEST  SERVO:RELAX
//    SERVO:STATUS  SERVO:MEASURE  M:<pan>,<tilt> (a gentle move, for motion that goes with a face)
//    0x01 <page 0-7> <128 bytes>   one page (8 rows) of the screen; answered "K"
//    0x02 <page> <first column> <count> <count bytes>   part of a page; answered "K"
//  Events it sends: EVENT:TOUCH:TAP, EVENT:TOUCH:LONG, EVENT:OLED:FOUND (the display came back)
// ==========================================================================

#include <Wire.h>
#include <Servo.h>
#include <avr/pgmspace.h>
#include "gestures.h"

// ---------------------------------------------------------------- settings
#define PAN_PIN        9
#define TILT_PIN       10
#define TOUCH_PIN      2
#define OLED_FLIP      0      // 1 if the picture is upside down
#define BAUD           500000   // exact on a 16 MHz Uno; the page uses the same

#define PAN_LIMIT      60     // furthest turn each way, degrees
#define TILT_LIMIT     25     // furthest tilt up and down; keeps the head off the base
#define PAN_TRIM       0      // added to every angle so that 0 faces forward
#define TILT_TRIM      0
#define PAN_REVERSED   false  // true if left and right are swapped
#define TILT_REVERSED  false
#define US_PER_DEG     10.6f  // pulse width per degree (SG90 / MG90S)

#define TICK_MS              20
#define GESTURE_DEG_PER_SEC  270   // speed cap for gestures; softens current spikes
#define FOLLOW_DEG_PER_SEC   400   // speed cap when following the slider
#define GENTLE_DEG_PER_SEC   150   // speed cap for M:, the motion that goes with a face; less current
#define SETTLE_MS            250   // pulses stop this long after a move, so the servos rest quietly

#define TOUCH_MIN_MS         40    // shorter blips are interference, not a finger
#define LONG_PRESS_MS        900
#define TOUCH_SETTLE_MS      300   // after start-up, touches count once it reads untouched this long

// ---------------------------------------------------------------- state
static Servo    panServo, tiltServo;
static bool     attached = false;
static bool     movement = true;
static bool     autoMode = true;     // own eyes glance around when the computer is not driving
static float    pos[2]  = { 0, 0 };   // pan, tilt now, degrees
static float    fromPos[2], toPos[2];

enum Mode : uint8_t { M_REST, M_FOLLOW, M_GESTURE };
static Mode     mode = M_REST;
static uint8_t  gIndex, gKey;
static int8_t   gMirror = 1;
static uint16_t keyMs;
static uint32_t keyStart, restSince, lastTick;

static uint32_t moves = 0, touches = 0, blips = 0;

static bool     oledOk   = false;
static bool     oledDirty = false;   // an I2C write failed: send the settings again
static uint16_t i2cErrors = 0;
static uint32_t lastConfig = 0, lastProbe = 0;
static uint8_t  oledAddr = 0x3C;      // or 0x3D, found at start-up
static bool     idleMode = true;      // own eyes until the computer sends a frame
static uint8_t  pageBuf[128];

static char     line[48];
static uint8_t  lineLen = 0;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---------------------------------------------------------------- OLED (SSD1306, no library)
static const uint8_t OLED_INIT[] PROGMEM = {
    0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
    OLED_FLIP ? 0xA0 : 0xA1, OLED_FLIP ? 0xC0 : 0xC8,
    0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0x2E, 0xA4, 0xA6, 0xAF,
};

// The display answers at 0x3C or 0x3D, depending on the module.
static bool oledInit() {
    for (uint8_t addr = 0x3C; addr <= 0x3D; addr++) {
        Wire.beginTransmission(addr);
        Wire.write(0x00);   // commands follow
        for (uint8_t i = 0; i < sizeof(OLED_INIT); i++) Wire.write(pgm_read_byte(&OLED_INIT[i]));
        if (Wire.endTransmission() == 0) {
            oledAddr = addr;
            return true;
        }
    }
    return false;
}

// The display's settings again, without the display-off at the start, so nothing flickers.
// A power dip, from servos starting up, can reset the display: it then switches itself off and
// forgets its settings, and the picture freezes. Sending these every second brings it back.
static void oledConfig() {
    Wire.beginTransmission(oledAddr);
    Wire.write(0x00);
    for (uint8_t i = 1; i < sizeof(OLED_INIT); i++) Wire.write(pgm_read_byte(&OLED_INIT[i]));
    if (Wire.endTransmission() != 0) i2cErrors++;
}

// Lists every device that answers on SDA (A4) and SCL (A5).
static void i2cScan() {
    Serial.print(F("I2C:"));
    bool any = false;
    for (uint8_t addr = 1; addr < 127; addr++) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission() != 0) continue;
        if (any) Serial.print(',');
        if (addr < 16) Serial.print('0');
        Serial.print(addr, HEX);
        any = true;
    }
    if (!any) Serial.print(F("none"));
    Serial.print('\n');
}

// Part of a page: 8 rows, columns first .. first + count - 1, one byte per column,
// top row in bit 0.
static void oledColumns(uint8_t page, uint8_t first, uint8_t count, const uint8_t *data) {
    Wire.beginTransmission(oledAddr);
    Wire.write(0x00);
    Wire.write(0x21); Wire.write(first); Wire.write(first + count - 1);
    Wire.write(0x22); Wire.write(page); Wire.write(page);
    uint8_t failed = Wire.endTransmission();
    for (uint8_t i = 0; i < count; i += 16) {             // the Wire buffer holds 32 bytes
        const uint8_t n = count - i < 16 ? count - i : 16;
        Wire.beginTransmission(oledAddr);
        Wire.write(0x40);   // data follows
        Wire.write(data + i, n);
        failed |= Wire.endTransmission();
    }
    if (failed) {
        i2cErrors++;
        oledDirty = true;
    }
}

static void oledPage(uint8_t page, const uint8_t *data) { oledColumns(page, 0, 128, data); }

static void oledClear() {
    memset(pageBuf, 0, sizeof(pageBuf));
    for (uint8_t p = 0; p < 8; p++) oledPage(p, pageBuf);
}

// ---------------------------------------------------------------- own eyes, when no computer drives the screen
static uint32_t nextBlink = 2000, blinkStart = 0;
static uint8_t  shownEyes = 0;
static int8_t   eyeShift = 0, shownShift = 0;   // eyes looking left (-) or right (+)
static uint32_t nextLook = 6000, lookUntil = 0;

static void followTo(float pan, float tilt, bool soft);

static bool inEye(int x, int y, int cx, uint8_t h) {
    const int w = 26, left = cx - w / 2, top = 32 - h / 2;
    if (x < left || x >= left + w || y < top || y >= top + h) return false;
    const int r = h / 2 < 6 ? h / 2 : 6;   // rounded corners
    const int dx = x < left + r ? left + r - x : x > left + w - 1 - r ? x - (left + w - 1 - r) : 0;
    const int dy = y < top + r ? top + r - y : y > top + h - 1 - r ? y - (top + h - 1 - r) : 0;
    return dx * dx + dy * dy <= r * r;
}

static void drawEyes(uint8_t h, int8_t shift) {
    for (uint8_t p = 0; p < 8; p++) {
        for (uint8_t x = 0; x < 128; x++) {
            uint8_t b = 0;
            for (uint8_t k = 0; k < 8; k++) {
                const int y = p * 8 + k;
                if (inEye(x, y, 40 + shift, h) || inEye(x, y, 88 + shift, h)) b |= 1 << k;
            }
            pageBuf[x] = b;
        }
        oledPage(p, pageBuf);
    }
}

static void idleTick(uint32_t now) {
    if (!idleMode) return;
    uint8_t h = 28;
    if (blinkStart) {
        const uint32_t t = now - blinkStart;
        if (t >= 180) {
            blinkStart = 0;
            nextBlink = now + 2500 + random(3000);
        } else {
            h = 28 - (uint8_t)(24 * (t < 90 ? t : 180 - t) / 90);
        }
    } else if ((int32_t)(now - nextBlink) >= 0) {
        blinkStart = now;
    }
    // Auto: now and then the eyes and the head glance to a side, then come back.
    if (autoMode && lookUntil && (int32_t)(now - lookUntil) >= 0) {
        lookUntil = 0;
        eyeShift = 0;
        if (movement) followTo(0, 0, true);
        nextLook = now + 4000 + random(6000);
    } else if (autoMode && !lookUntil && (int32_t)(now - nextLook) >= 0) {
        const int8_t dir = random(2) ? 1 : -1;
        eyeShift = dir * 12;
        if (movement) followTo(dir * 18, 4, true);
        lookUntil = now + 800 + random(800);
    }
    if (oledOk && (h != shownEyes || eyeShift != shownShift)) {
        drawEyes(h, eyeShift);
        shownEyes = h;
        shownShift = eyeShift;
    }
}

// ---------------------------------------------------------------- servos
static uint16_t pulseFor(float deg, int limit, int trim, bool reversed) {
    deg = clampf(deg + trim, -limit, limit);
    if (reversed) deg = -deg;
    return (uint16_t)(1500.0f + deg * US_PER_DEG);
}

static void writePose() {
    // Set the pulse first: attaching sends it straight away, with no jump to the centre.
    panServo.writeMicroseconds(pulseFor(pos[0], PAN_LIMIT, PAN_TRIM, PAN_REVERSED));
    tiltServo.writeMicroseconds(pulseFor(pos[1], TILT_LIMIT, TILT_TRIM, TILT_REVERSED));
    if (!attached) {
        panServo.attach(PAN_PIN);
        tiltServo.attach(TILT_PIN);
        attached = true;
    }
}

static void relax() {
    if (!attached) return;
    panServo.detach();
    tiltServo.detach();
    attached = false;
}

static void startKey() {
    Key k = { 0, 0, 0 };
    if (gKey < GESTURE_MAX_KEYS) memcpy_P(&k, &GESTURES[gIndex][gKey], sizeof(k));
    if (k.ms == 0) {   // gesture finished
        mode = M_REST;
        restSince = millis();
        return;
    }
    fromPos[0] = pos[0];
    fromPos[1] = pos[1];
    toPos[0] = clampf(k.pan * gMirror, -PAN_LIMIT, PAN_LIMIT);
    toPos[1] = clampf(k.tilt, -TILT_LIMIT, TILT_LIMIT);
    const float widest = max(fabs(toPos[0] - pos[0]), fabs(toPos[1] - pos[1]));
    const uint16_t minMs = (uint16_t)(widest * 1000.0f / GESTURE_DEG_PER_SEC);
    const uint16_t quickerMs = (uint16_t)(k.ms * 0.9f);
    keyMs = quickerMs > minMs ? quickerMs : minMs;
    keyStart = millis();
}

static bool playGesture(uint8_t g) {
    if (!movement || g >= GESTURE_COUNT) return false;
    gIndex  = g;
    gKey    = 0;
    gMirror = (g == GESTURE_TEST || g == GESTURE_CENTER || random(2)) ? 1 : -1;   // left or right, for variety
    mode    = M_GESTURE;
    moves++;
    startKey();
    lastTick = 0;   // start on this loop
    return true;
}

// Follow a target: start at once and close part of the gap each tick. Gentle moves, for
// motion that goes with a face, are slower and softer, so the servos draw less current.
static bool gentle = false;
static void followTo(float pan, float tilt, bool soft = false) {
    toPos[0] = clampf(pan, -PAN_LIMIT, PAN_LIMIT);
    toPos[1] = clampf(tilt, -TILT_LIMIT, TILT_LIMIT);
    gentle = soft;
    mode = M_FOLLOW;
    moves++;
    lastTick = 0;
}

static void motionTick(uint32_t now) {
    if (now - lastTick < TICK_MS) return;
    lastTick = now;
    if (mode == M_FOLLOW) {
        const float maxStep = (gentle ? GENTLE_DEG_PER_SEC : FOLLOW_DEG_PER_SEC) * TICK_MS / 1000.0f;
        const float share = gentle ? 0.3f : 0.5f;
        const float d0 = toPos[0] - pos[0], d1 = toPos[1] - pos[1];
        if (fabs(d0) < 0.25f && fabs(d1) < 0.25f) {
            pos[0] = toPos[0];
            pos[1] = toPos[1];
            mode = M_REST;
            restSince = now;
        } else {
            pos[0] += clampf(d0 * share, -maxStep, maxStep);
            pos[1] += clampf(d1 * share, -maxStep, maxStep);
        }
        writePose();
    } else if (mode == M_GESTURE) {
        const uint32_t e = now - keyStart;
        const float x = e >= keyMs ? 1.0f : (float)e / keyMs;
        const float s = x * x * (3 - 2 * x);   // smoothstep: ease in and out
        pos[0] = fromPos[0] + (toPos[0] - fromPos[0]) * s;
        pos[1] = fromPos[1] + (toPos[1] - fromPos[1]) * s;
        writePose();
        if (x >= 1.0f) {
            gKey++;
            startKey();
        }
    } else if (attached && now - restSince >= SETTLE_MS) {
        relax();
    }
}

// ---------------------------------------------------------------- touch
static uint8_t  touchState = 0;   // 0 up, 1 down, 2 long press sent
static bool     touchSettled = false;
static uint32_t highSince = 0, lowSince = 0, downAt = 0;

static void touchTick(uint32_t now) {
    const bool high = digitalRead(TOUCH_PIN) == HIGH;
    if (!touchSettled) {   // the sensor can read as touched for a while after power on
        if (high) lowSince = 0;
        else if (lowSince == 0) lowSince = now ? now : 1;
        else if (now >= 2000 && now - lowSince >= TOUCH_SETTLE_MS) touchSettled = true;
        return;
    }
    if (touchState == 0) {
        if (!high) {
            if (highSince) blips++;   // on, but too briefly for a finger
            highSince = 0;
        } else if (highSince == 0) {
            highSince = now ? now : 1;
        } else if (now - highSince >= TOUCH_MIN_MS) {
            touchState = 1;
            downAt = highSince;
            highSince = 0;
            touches++;
            playGesture(GESTURE_PERK);   // the head perks up at once, as on the ESP32
        }
    } else if (touchState == 1) {
        if (!high) {
            touchState = 0;
            Serial.print(F("EVENT:TOUCH:TAP\n"));
        } else if (now - downAt >= LONG_PRESS_MS) {
            touchState = 2;
            Serial.print(F("EVENT:TOUCH:LONG\n"));
        }
    } else if (!high) {
        touchState = 0;
    }
}

// ---------------------------------------------------------------- commands
extern int __heap_start, *__brkval;
static int freeRam() {
    int v;
    return (int)&v - (__brkval == 0 ? (int)&__heap_start : (int)__brkval);
}

// Whole-string number. False, and value untouched, if it is not one.
static bool parseNumber(const char *s, long &value) {
    char *end;
    const long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return false;
    value = v;
    return true;
}

static void servoStatus() {
    Serial.print(F("OK:SERVO:STATUS pan=GPIO9:ready tilt=GPIO10:ready movement="));
    Serial.print(movement ? F("on") : F("off"));
    Serial.print(F(" hold=off moves="));
    Serial.print(moves);
    Serial.print(F(" touches="));
    Serial.print(touches);
    Serial.print(F(" blips="));
    Serial.print(blips);
    Serial.print('\n');
}

// Measures the pulses really on the servo pins, as the ESP32's SERVO:MEASURE does.
static void servoMeasure() {
    followTo(20, 10);
    const uint32_t until = millis() + 330;
    while ((int32_t)(millis() - until) < 0) motionTick(millis());
    const uint16_t panWant  = pulseFor(20, PAN_LIMIT, PAN_TRIM, PAN_REVERSED);
    const uint16_t tiltWant = pulseFor(10, TILT_LIMIT, TILT_TRIM, TILT_REVERSED);
    const unsigned long panGot  = pulseIn(PAN_PIN, HIGH, 40000UL);
    const unsigned long tiltGot = pulseIn(TILT_PIN, HIGH, 40000UL);
    Serial.print(F("OK:SERVO:MEASURE pan want "));
    Serial.print(panWant);
    Serial.print(F(" got "));
    Serial.print(panGot);
    Serial.print(F(", tilt want "));
    Serial.print(tiltWant);
    Serial.print(F(" got "));
    Serial.print(tiltGot);
    Serial.print(F(" us, PWM 50 and 50 Hz\n"));
    followTo(0, 0);
}

// M:<pan>,<tilt>: a gentle move, for the motion that goes with a face. No reply, as it comes
// several times a second.
static void gentleCommand(char *arg) {
    if (!movement) return;
    long pan, tilt;
    char *comma = strchr(arg, ',');
    if (!comma) return;
    *comma = '\0';
    if (!parseNumber(arg, pan) || !parseNumber(comma + 1, tilt)) return;
    followTo(constrain(pan, -PAN_LIMIT, PAN_LIMIT), constrain(tilt, -TILT_LIMIT, TILT_LIMIT), true);
}

static void servoCommand(char *arg) {
    if (!strcasecmp_P(arg, PSTR("STATUS"))) { servoStatus(); return; }
    if (!strcasecmp_P(arg, PSTR("RELAX"))) {
        mode = M_REST;
        relax();
        Serial.print(F("OK:SERVO:RELAX\n"));
        return;
    }
    if (!movement) { Serial.print(F("ERR:SERVO_OFF\n")); return; }
    if (!strcasecmp_P(arg, PSTR("MEASURE"))) { servoMeasure(); return; }
    if (!strcasecmp_P(arg, PSTR("TEST"))) { playGesture(GESTURE_TEST); Serial.print(F("OK:SERVO:TEST\n")); return; }
    if (!strcasecmp_P(arg, PSTR("CENTER"))) { followTo(0, 0); Serial.print(F("OK:SERVO:0,0\n")); return; }

    long pan, tilt;
    char *comma = strchr(arg, ',');
    if (comma) *comma = '\0';
    if (!parseNumber(arg, pan) || (comma && !parseNumber(comma + 1, tilt))) {
        Serial.print(F("ERR:SERVO_ARG\n"));
        return;
    }
    pan = constrain(pan, -PAN_LIMIT, PAN_LIMIT);
    if (comma) tilt = constrain(tilt, -TILT_LIMIT, TILT_LIMIT);
    else tilt = (long)(mode == M_FOLLOW ? toPos[1] : pos[1]);   // pan only: keep the tilt
    followTo(pan, tilt);
    Serial.print(F("OK:SERVO:"));
    Serial.print(pan);
    Serial.print(',');
    Serial.print(tilt);
    Serial.print('\n');
}

static void gestureCommand(const char *arg) {
    long n;
    int g = -1;
    if (parseNumber(arg, n)) {
        g = (n >= 0 && n < GESTURE_COUNT) ? (int)n : -1;
    } else {
        for (uint8_t i = 0; i < GESTURE_COUNT; i++) {
            if (!strcasecmp_P(arg, (const char *)pgm_read_ptr(&GESTURE_NAMES[i]))) g = i;
        }
    }
    if (g < 0) { Serial.print(F("ERR:NO_GESTURE\n")); return; }
    if (!playGesture(g)) { Serial.print(F("ERR:SERVO_OFF\n")); return; }
    Serial.print(F("OK:G:"));
    Serial.print((const __FlashStringHelper *)pgm_read_ptr(&GESTURE_NAMES[g]));
    Serial.print('\n');
}

static void handleLine(char *s) {
    if (!*s) return;
    if (!strcasecmp_P(s, PSTR("PING"))) {
        Serial.print(F("PONG:YUYK-Uno\n"));
    } else if (!strcasecmp_P(s, PSTR("INFO"))) {
        Serial.print(F("INFO:NAME=YUYK-Uno;VER=1.4.0;UP="));
        Serial.print(millis() / 1000);
        Serial.print(F(";HEAP="));
        Serial.print(freeRam());
        Serial.print(F(";OLED="));
        if (oledOk) Serial.print(oledAddr, HEX);
        else Serial.print(F("missing"));
        Serial.print(F(";I2CERR="));
        Serial.print(i2cErrors);
        Serial.print('\n');
    } else if (!strcasecmp_P(s, PSTR("SCAN"))) {
        i2cScan();
    } else if (!strncasecmp_P(s, PSTR("SERVO:"), 6)) {
        servoCommand(s + 6);
    } else if (!strncasecmp_P(s, PSTR("M:"), 2)) {
        gentleCommand(s + 2);
    } else if (!strncasecmp_P(s, PSTR("G:"), 2)) {
        gestureCommand(s + 2);
    } else if (!strncasecmp_P(s, PSTR("MOV:"), 4)) {
        movement = s[4] == '1';
        if (!movement) followTo(0, 0);   // face forward, then let go
        Serial.print(movement ? F("OK:MOV:1\n") : F("OK:MOV:0\n"));
    } else if (!strncasecmp_P(s, PSTR("AUTO:"), 5)) {
        autoMode = s[5] == '1';
        if (!autoMode && lookUntil) {   // stop a glance in progress
            lookUntil = 0;
            eyeShift = 0;
            if (movement && idleMode) followTo(0, 0, true);
        }
        Serial.print(autoMode ? F("OK:AUTO:1\n") : F("OK:AUTO:0\n"));
    } else if (!strcasecmp_P(s, PSTR("IDLE"))) {
        idleMode = true;
        shownEyes = 0;   // redraw
        nextLook = millis() + 2000;
        Serial.print(F("OK:IDLE\n"));
    } else if (!strcasecmp_P(s, PSTR("CLS"))) {
        idleMode = false;
        if (oledOk) oledClear();
        Serial.print(F("OK:CLS\n"));
    } else {
        Serial.print(F("ERR:COMMAND\n"));
    }
}

// A page of the screen from the computer: page number, then 128 bytes.
static void readPage() {
    uint8_t page;
    if (Serial.readBytes(&page, 1) != 1 || page > 7 || Serial.readBytes(pageBuf, 128) != 128) {
        Serial.print(F("ERR:PAGE\n"));
        return;
    }
    idleMode = false;
    if (oledOk) oledPage(page, pageBuf);
    Serial.print(F("K\n"));   // ready for the next one
}

// Part of a page: page number, first column, count, then that many bytes. Only what
// changed is sent, so a blink or a moving eye costs a few bytes instead of a page.
static void readColumns() {
    uint8_t head[3];
    if (Serial.readBytes(head, 3) != 3 || head[0] > 7 || head[2] == 0 || head[1] + head[2] > 128 ||
        Serial.readBytes(pageBuf, head[2]) != head[2]) {
        Serial.print(F("ERR:PAGE\n"));
        return;
    }
    idleMode = false;
    if (oledOk) oledColumns(head[0], head[1], head[2], pageBuf);
    Serial.print(F("K\n"));
}

// ---------------------------------------------------------------- setup and loop
void setup() {
    Serial.begin(BAUD);
    Serial.setTimeout(100);
    Wire.begin();
    Wire.setClock(400000);
    Wire.setWireTimeout(3000, true);   // never hang if the display is missing
    pinMode(TOUCH_PIN, INPUT);
    randomSeed(analogRead(A0));

    oledOk = oledInit();
    if (oledOk) oledClear();
    writePose();   // face forward, then let go
    restSince = millis();
    Serial.print(oledOk ? F("READY:YUYK-Uno\n") : F("READY:YUYK-Uno (no display found: check SDA on A4 and SCL on A5)\n"));
}

void loop() {
    while (Serial.available()) {
        if (lineLen == 0 && (Serial.peek() == 0x01 || Serial.peek() == 0x02)) {
            if (Serial.read() == 0x01) readPage();
            else readColumns();
            continue;
        }
        const char c = Serial.read();
        if (c == '\n') {
            line[lineLen] = '\0';
            handleLine(line);
            lineLen = 0;
        } else if (c != '\r' && lineLen < sizeof(line) - 1) {
            line[lineLen++] = c;
        }
    }
    const uint32_t now = millis();
    if (oledOk && (oledDirty || now - lastConfig >= 1000)) {
        oledConfig();
        oledDirty = false;
        lastConfig = now;
    }
    // No display at start-up, from a loose wire perhaps: keep looking, and use it when it answers.
    if (!oledOk && now - lastProbe >= 2000) {
        lastProbe = now;
        if (oledInit()) {
            oledOk = true;
            oledClear();
            shownEyes = 0;   // own eyes are drawn again
            lastConfig = now;
            Serial.print(F("EVENT:OLED:FOUND\n"));
        }
    }
    motionTick(now);
    touchTick(now);
    idleTick(now);
}
