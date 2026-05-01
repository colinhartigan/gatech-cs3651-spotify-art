
#include <WebServer.h>
#include <Preferences.h>
#include <WifiSetup.h>
#include <globals.h>
#include <Adafruit_Protomatter.h>
#include <TJpg_Decoder.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <LiquidCrystal_I2C.h>
#include <Spotify.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "SpotifyEsp32.h"

// matrix config ---------------------------------------------------------
#define R1_PIN 42
#define G1_PIN 41
#define B1_PIN 40
#define R2_PIN 38
#define G2_PIN 39
#define B2_PIN 37
#define A_PIN 45
#define B_PIN 36
#define C_PIN 48
#define D_PIN 35
#define E_PIN -1
#define LAT_PIN 47
#define OE_PIN 14
#define CLK_PIN 2

HUB75_I2S_CFG::i2s_pins _pins = {R1_PIN, G1_PIN, B1_PIN, R2_PIN, G2_PIN, B2_PIN, A_PIN, B_PIN, C_PIN, D_PIN, E_PIN, LAT_PIN, OE_PIN, CLK_PIN};

MatrixPanel_I2S_DMA *dma_display = nullptr;

uint16_t displayState[DISPLAY_WIDTH * DISPLAY_HEIGHT];
uint16_t prevDisplayState[DISPLAY_WIDTH * DISPLAY_HEIGHT];
uint16_t blendDisplayState[DISPLAY_WIDTH * DISPLAY_HEIGHT];

// button config ---------------------------------------------------------
constexpr uint8_t BUTTON_BACK_PIN = 9;
constexpr uint8_t BUTTON_PLAY_PAUSE_PIN = 10;
constexpr uint8_t BUTTON_FORWARD_PIN = 11;
constexpr uint8_t BUTTON_SHORTCUT_PIN = 3;
constexpr unsigned long BUTTON_DEBOUNCE_MS = 500;
constexpr unsigned long SHORTCUT_HOLD_CONFIG_MS = 3000;

enum ButtonIndex : uint8_t
{
    BUTTON_BACK = 0,
    BUTTON_PLAY_PAUSE,
    BUTTON_FORWARD,
    BUTTON_SHORTCUT,
    BUTTON_COUNT
};

volatile bool buttonPressedEvents[BUTTON_COUNT] = {false, false, false, false};
volatile unsigned long buttonLastIsrMs[BUTTON_COUNT] = {0, 0, 0, 0};

// LCD config ------------------------------------------------------------
#define LCD_COLUMNS 16
#define LCD_ROWS 2
LiquidCrystal_I2C *lcd = nullptr;

// general configuration -----------------------------------------------------------
constexpr unsigned long SPOTIFY_REFRESH_INTERVAL_MS = 10000;
constexpr unsigned long LOOP_DELAY_MS = 10;
constexpr unsigned long LCD_SCROLL_INTERVAL_MS = 350;
constexpr unsigned long LCD_SHORTCUT_MESSAGE_MS = 1500;
constexpr unsigned long ALBUM_CROSSFADE_MS = 500;
constexpr uint8_t ALBUM_CROSSFADE_STEPS = 40;
constexpr uint8_t DISPLAY_BRIGHTNESS_ACTIVE = 255;
constexpr uint8_t DISPLAY_BRIGHTNESS_PAUSED = 40;
constexpr bool USE_24_HOUR_TIME = true;

Preferences preferences;
Spotify *spotify = nullptr;

// state stuff (globals) ----------------------------------------------------------
String trackname = "";
String artist = "";
String album = "";
String lcdArtist = "";
String lcdTrack = "";
String lcdOverrideLine1 = "";
String lcdOverrideLine2 = "";
unsigned long lcdOverrideUntilMs = 0;
volatile bool lcdHasActiveTrack = false;
volatile bool lcdForceUpdate = false;
SemaphoreHandle_t lcdMutex = nullptr;
bool albumArtUpdated = false;
bool isPlaying = false;

// extra headers to please the compiler :)
void showLcdActionMessage(const String &line1, const String &line2);
void showLcdShortcutMessage(uint8_t shortcutIndex);

// button interrupts ----------------------------------------------------------
void IRAM_ATTR onBackButtonIsr()
{
    unsigned long now = millis();
    if (now - buttonLastIsrMs[BUTTON_BACK] >= BUTTON_DEBOUNCE_MS)
    {
        buttonLastIsrMs[BUTTON_BACK] = now;
        buttonPressedEvents[BUTTON_BACK] = true;
    }
}

void IRAM_ATTR onPlayPauseButtonIsr()
{
    unsigned long now = millis();
    if (now - buttonLastIsrMs[BUTTON_PLAY_PAUSE] >= BUTTON_DEBOUNCE_MS)
    {
        buttonLastIsrMs[BUTTON_PLAY_PAUSE] = now;
        buttonPressedEvents[BUTTON_PLAY_PAUSE] = true;
    }
}

void IRAM_ATTR onForwardButtonIsr()
{
    unsigned long now = millis();
    if (now - buttonLastIsrMs[BUTTON_FORWARD] >= BUTTON_DEBOUNCE_MS)
    {
        buttonLastIsrMs[BUTTON_FORWARD] = now;
        buttonPressedEvents[BUTTON_FORWARD] = true;
    }
}

void IRAM_ATTR onShortcutButtonIsr()
{
    unsigned long now = millis();
    if (now - buttonLastIsrMs[BUTTON_SHORTCUT] >= BUTTON_DEBOUNCE_MS)
    {
        buttonLastIsrMs[BUTTON_SHORTCUT] = now;
        buttonPressedEvents[BUTTON_SHORTCUT] = true;
    }
}

void setupButtons()
{
    pinMode(BUTTON_BACK_PIN, INPUT_PULLUP);
    pinMode(BUTTON_PLAY_PAUSE_PIN, INPUT_PULLUP);
    pinMode(BUTTON_FORWARD_PIN, INPUT_PULLUP);
    pinMode(BUTTON_SHORTCUT_PIN, INPUT_PULLUP);

    attachInterrupt(digitalPinToInterrupt(BUTTON_BACK_PIN), onBackButtonIsr, FALLING);
    attachInterrupt(digitalPinToInterrupt(BUTTON_PLAY_PAUSE_PIN), onPlayPauseButtonIsr, FALLING);
    attachInterrupt(digitalPinToInterrupt(BUTTON_FORWARD_PIN), onForwardButtonIsr, FALLING);
    attachInterrupt(digitalPinToInterrupt(BUTTON_SHORTCUT_PIN), onShortcutButtonIsr, FALLING);
}

bool handleButtons(unsigned long now)
{
    bool pressedEvents[BUTTON_COUNT] = {false, false, false, false};
    noInterrupts();
    for (uint8_t index = 0; index < BUTTON_COUNT; index++)
    {
        pressedEvents[index] = buttonPressedEvents[index];
        buttonPressedEvents[index] = false;
    }
    interrupts();

    bool shortcutModifierHeld = (digitalRead(BUTTON_SHORTCUT_PIN) == LOW);
    bool actionTriggered = false;

    if (pressedEvents[BUTTON_BACK])
    {
        Serial.println(shortcutModifierHeld ? "[Button] BACK + SHORTCUT pressed -> playPlaylistShortcut(1)" : "[Button] BACK pressed -> skipToPreviousTrack");
        if (shortcutModifierHeld)
        {
            bool handled = playPlaylistShortcut(1);
            if (handled)
            {
                showLcdShortcutMessage(1);
            }
            actionTriggered = handled || actionTriggered;
        }
        else
        {
            bool handled = skipToPreviousTrack();
            if (handled)
            {
                showLcdActionMessage("Previous track", "");
            }
            actionTriggered = handled || actionTriggered;
        }
    }

    if (pressedEvents[BUTTON_PLAY_PAUSE])
    {
        Serial.println(shortcutModifierHeld ? "[Button] PLAY_PAUSE + SHORTCUT pressed -> playPlaylistShortcut(2)" : "[Button] PLAY_PAUSE pressed -> togglePlayback");
        bool handled = false;
        if (shortcutModifierHeld)
        {
            handled = playPlaylistShortcut(2);
            if (handled)
            {
                showLcdShortcutMessage(2);
            }
        }
        else
        {
            handled = togglePlayback();
            if (handled)
            {
                showLcdActionMessage("Playback", "Toggled");
            }
        }
        actionTriggered = handled || actionTriggered;
    }

    if (pressedEvents[BUTTON_FORWARD])
    {
        Serial.println(shortcutModifierHeld ? "[Button] FORWARD + SHORTCUT pressed -> playPlaylistShortcut(3)" : "[Button] FORWARD pressed -> skipToNextTrack");
        bool handled = false;
        if (shortcutModifierHeld)
        {
            handled = playPlaylistShortcut(3);
            if (handled)
            {
                showLcdShortcutMessage(3);
            }
        }
        else
        {
            handled = skipToNextTrack();
            if (handled)
            {
                showLcdActionMessage("Next track", "");
            }
        }
        actionTriggered = handled || actionTriggered;
    }

    return actionTriggered;
}

void showLcdActionMessage(const String &line1, const String &line2)
{
    if (!lcdMutex)
    {
        return;
    }

    if (xSemaphoreTake(lcdMutex, pdMS_TO_TICKS(50)) == pdTRUE)
    {
        lcdOverrideLine1 = line1;
        lcdOverrideLine2 = line2;
        lcdOverrideUntilMs = millis() + LCD_SHORTCUT_MESSAGE_MS;
        lcdForceUpdate = true;
        xSemaphoreGive(lcdMutex);
    }
}

void showLcdShortcutMessage(uint8_t shortcutIndex)
{
    showLcdActionMessage("Shortcut " + String(shortcutIndex), "");
}

void checkShortcutHoldForConfig(unsigned long now)
{
    static bool wasPressed = false;
    static unsigned long pressedAtMs = 0;
    static bool launchHandledForCurrentPress = false;

    bool isPressed = (digitalRead(BUTTON_SHORTCUT_PIN) == LOW);
    if (isPressed)
    {
        if (!wasPressed)
        {
            wasPressed = true;
            pressedAtMs = now;
            launchHandledForCurrentPress = false;
        }

        if (!launchHandledForCurrentPress && !isConfigPortalRunning() && (now - pressedAtMs) >= SHORTCUT_HOLD_CONFIG_MS)
        {
            Serial.println("[Button] SHORTCUT hold > 3s -> starting config portal");
            startConfigPortal(true);
            launchHandledForCurrentPress = true;
        }
    }
    else
    {
        wasPressed = false;
        launchHandledForCurrentPress = false;
    }
}

// LCD control ----------------------------------------------------------
void writeLcdRow(uint8_t row, const String &text)
{
    String line = text;
    if (line.length() < LCD_COLUMNS)
    {
        size_t padCount = LCD_COLUMNS - line.length();
        for (size_t i = 0; i < padCount; i++)
        {
            line += ' ';
        }
    }
    else if (line.length() > LCD_COLUMNS)
    {
        line = line.substring(0, LCD_COLUMNS);
    }

    lcd->setCursor(0, row);
    lcd->print(line);
}

void updateNowPlayingLcd(unsigned long now, bool force)
{
    static unsigned long lastScrollMs = 0;
    static uint8_t artistScrollOffset = 0;
    static uint8_t trackScrollOffset = 0;
    static uint8_t sharedScrollOffset = 0;
    static String lastArtist = "";
    static String lastTrack = "";

    bool artistChanged = lcdArtist != lastArtist;
    bool trackChanged = lcdTrack != lastTrack;
    if (artistChanged)
    {
        artistScrollOffset = 0;
        lastArtist = lcdArtist;
    }
    if (trackChanged)
    {
        trackScrollOffset = 0;
        lastTrack = lcdTrack;
    }

    if (!force && !artistChanged && !trackChanged && (now - lastScrollMs) < LCD_SCROLL_INTERVAL_MS)
    {
        return;
    }

    String artistText = lcdArtist.length() > 0 ? lcdArtist : "No Artist";
    String trackText = lcdTrack.length() > 0 ? lcdTrack : "No Track";

    String artistView = artistText;
    String trackView = trackText;

    if (artistText.length() > LCD_COLUMNS && trackText.length() > LCD_COLUMNS)
    {
        String artistScroll = artistText + "   ";
        String trackScroll = trackText + "   ";
        size_t maxScrollLen = artistScroll.length();
        if (trackScroll.length() > maxScrollLen)
        {
            maxScrollLen = trackScroll.length();
        }
        if (artistScroll.length() < maxScrollLen)
        {
            artistScroll.reserve(maxScrollLen);
            while (artistScroll.length() < maxScrollLen)
            {
                artistScroll += ' ';
            }
        }
        if (trackScroll.length() < maxScrollLen)
        {
            trackScroll.reserve(maxScrollLen);
            while (trackScroll.length() < maxScrollLen)
            {
                trackScroll += ' ';
            }
        }
        if (sharedScrollOffset >= maxScrollLen)
        {
            sharedScrollOffset = 0;
        }
        artistView = "";
        artistView.reserve(LCD_COLUMNS);
        for (uint8_t i = 0; i < LCD_COLUMNS; i++)
        {
            size_t idx = (sharedScrollOffset + i) % maxScrollLen;
            artistView += artistScroll.charAt(idx);
        }
        trackView = "";
        trackView.reserve(LCD_COLUMNS);
        for (uint8_t i = 0; i < LCD_COLUMNS; i++)
        {
            size_t idx = (sharedScrollOffset + i) % maxScrollLen;
            trackView += trackScroll.charAt(idx);
        }
        sharedScrollOffset = (sharedScrollOffset + 1) % maxScrollLen;
    }
    else
    {
        if (artistText.length() > LCD_COLUMNS)
        {
            String artistScroll = artistText + "   ";
            size_t artistScrollLen = artistScroll.length();
            if (artistScrollOffset >= artistScrollLen)
            {
                artistScrollOffset = 0;
            }
            artistView = "";
            artistView.reserve(LCD_COLUMNS);
            for (uint8_t i = 0; i < LCD_COLUMNS; i++)
            {
                size_t idx = (artistScrollOffset + i) % artistScrollLen;
                artistView += artistScroll.charAt(idx);
            }
            artistScrollOffset = (artistScrollOffset + 1) % artistScrollLen;
        }

        if (trackText.length() > LCD_COLUMNS)
        {
            String trackScroll = trackText + "   ";
            size_t trackScrollLen = trackScroll.length();
            if (trackScrollOffset >= trackScrollLen)
            {
                trackScrollOffset = 0;
            }
            trackView = "";
            trackView.reserve(LCD_COLUMNS);
            for (uint8_t i = 0; i < LCD_COLUMNS; i++)
            {
                size_t idx = (trackScrollOffset + i) % trackScrollLen;
                trackView += trackScroll.charAt(idx);
            }
            trackScrollOffset = (trackScrollOffset + 1) % trackScrollLen;
        }
    }

    lastScrollMs = now;
    writeLcdRow(0, artistView);
    writeLcdRow(1, trackView);
}

void updateLcdSnapshot()
{
    if (!lcdMutex)
    {
        return;
    }

    if (xSemaphoreTake(lcdMutex, pdMS_TO_TICKS(50)) == pdTRUE)
    {
        lcdArtist = artist;
        lcdTrack = trackname;
        lcdHasActiveTrack = hasActiveTrack;
        lcdForceUpdate = true;
        xSemaphoreGive(lcdMutex);
    }
}

void lcdTask(void *param)
{
    (void)param;
    String lastOverrideLine1 = "";
    String lastOverrideLine2 = "";
    for (;;)
    {
        unsigned long now = millis();
        if (!lcd || !lcdMutex)
        {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (isConfigPortalRunning())
        {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        bool active = false;
        bool force = false;
        bool overrideActive = false;
        String overrideLine1 = "";
        String overrideLine2 = "";
        if (xSemaphoreTake(lcdMutex, pdMS_TO_TICKS(50)) == pdTRUE)
        {
            active = lcdHasActiveTrack;
            force = lcdForceUpdate;
            lcdForceUpdate = false;
            if (lcdOverrideUntilMs != 0 && (long)(lcdOverrideUntilMs - now) > 0)
            {
                overrideActive = true;
                overrideLine1 = lcdOverrideLine1;
                overrideLine2 = lcdOverrideLine2;
            }
            else if (lcdOverrideUntilMs != 0)
            {
                lcdOverrideUntilMs = 0;
                lcdOverrideLine1 = "";
                lcdOverrideLine2 = "";
            }
            xSemaphoreGive(lcdMutex);
        }

        if (overrideActive)
        {
            if (overrideLine1 != lastOverrideLine1 || overrideLine2 != lastOverrideLine2)
            {
                lcd->clear();
                writeLcdRow(0, overrideLine1);
                writeLcdRow(1, overrideLine2);
                lastOverrideLine1 = overrideLine1;
                lastOverrideLine2 = overrideLine2;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        lastOverrideLine1 = "";
        lastOverrideLine2 = "";

        if (active)
        {
            updateNowPlayingLcd(now, force);
        }
        else if (force)
        {
            lcd->clear();
            writeLcdRow(0, "No Artist");
            writeLcdRow(1, "No Track");
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

// display control ----------------------------------------------------------
void renderNowPlaying(unsigned long now, bool force)
{
    (void)now;
    (void)force;

    if (albumArtUpdated)
    {
        albumArtUpdated = false;
        unsigned long stepDelayMs = ALBUM_CROSSFADE_MS / ALBUM_CROSSFADE_STEPS;
        if (stepDelayMs == 0)
        {
            stepDelayMs = 1;
        }

        for (uint8_t step = 0; step <= ALBUM_CROSSFADE_STEPS; step++)
        {
            uint8_t alpha = (uint8_t)((step * 255UL) / ALBUM_CROSSFADE_STEPS);
            for (size_t i = 0; i < (DISPLAY_WIDTH * DISPLAY_HEIGHT); i++)
            {
                // blend prevDisplayState and displayState based on alpha
                uint16_t from = prevDisplayState[i];
                uint16_t to = displayState[i];

                uint8_t fr = (from >> 11) & 0x1F;
                uint8_t fg = (from >> 5) & 0x3F;
                uint8_t fb = from & 0x1F;

                uint8_t tr = (to >> 11) & 0x1F;
                uint8_t tg = (to >> 5) & 0x3F;
                uint8_t tb = to & 0x1F;

                uint8_t r = (uint8_t)((fr * (255 - alpha) + tr * alpha + 127) / 255);
                uint8_t g = (uint8_t)((fg * (255 - alpha) + tg * alpha + 127) / 255);
                uint8_t b = (uint8_t)((fb * (255 - alpha) + tb * alpha + 127) / 255);

                blendDisplayState[i] = (uint16_t)((r << 11) | (g << 5) | b);
            }

            dma_display->drawRGBBitmap(0, 0, blendDisplayState, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            delay(stepDelayMs);
        }

        return;
    }

    dma_display->drawRGBBitmap(0, 0, displayState, DISPLAY_WIDTH, DISPLAY_HEIGHT);
}

void renderIdleClock()
{
    time_t now = time(nullptr);
    struct tm timeinfo;
    if (now < 100000 || !localtime_r(&now, &timeinfo))
    {
        return;
    }

    int hour = timeinfo.tm_hour;
    if (!USE_24_HOUR_TIME)
    {
        hour = hour % 12;
        if (hour == 0)
        {
            hour = 12;
        }
    }

    char hourText[3];
    char minuteText[3];
    snprintf(hourText, sizeof(hourText), "%02d", hour);
    snprintf(minuteText, sizeof(minuteText), "%02d", timeinfo.tm_min);

    dma_display->fillScreen(0);
    dma_display->setTextWrap(false);
    dma_display->setTextSize(2);
    dma_display->setTextColor(dma_display->color565(255, 255, 255));

    int16_t x = (DISPLAY_WIDTH - (6 * 2 * 2)) / 2;
    if (x < 0)
    {
        x = 0;
    }

    dma_display->setCursor(x, 2);
    dma_display->print(hourText);
    dma_display->setCursor(x, 17);
    dma_display->print(minuteText);
    dma_display->setCursor(0, 0);
}

void setup()
{
    Serial.begin(115200);
    delay(1000);
    setupButtons();

    HUB75_I2S_CFG mxconfig(
        32,   // module width
        32,   // module height
        1,    // Chain length
        _pins // Pin mapping
    );
    mxconfig.clkphase = false;
    dma_display = new MatrixPanel_I2S_DMA(mxconfig);
    dma_display->begin();
    dma_display->setBrightness(DISPLAY_BRIGHTNESS_ACTIVE);
    dma_display->setRotation(3);
    // dma_display->setLatBlanking(4);
    memset(displayState, 0, DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t));

    lcd = new LiquidCrystal_I2C(0x27, LCD_COLUMNS, LCD_ROWS);
    lcd->init();
    lcd->backlight();

    lcdMutex = xSemaphoreCreateMutex();
    if (lcdMutex)
    {
        xTaskCreatePinnedToCore(lcdTask, "LcdScroll", 4096, nullptr, 1, nullptr, 1);
    }

    TJpgDec.setJpgScale(1);
    TJpgDec.setSwapBytes(false);
    TJpgDec.setCallback(tjpgCallback);

    wifiSetup();

    configTzTime("EST5EDT,M3.2.0/2,M11.1.0/2", "pool.ntp.org", "time.nist.gov");
    for (uint8_t attempt = 0; attempt < 10; attempt++)
    {
        if (time(nullptr) > 100000)
        {
            break;
        }
        delay(500);
    }

    preferences.begin("spotify-config", true);
    String client_id = preferences.getString("clientid");
    String client_secret = preferences.getString("clientsecret");
    String refresh_token = preferences.getString("refresh_token");
    preferences.end();
    Serial.println("spotify client ID: " + client_id);
    Serial.println("spotify secret: " + client_secret);
    if (refresh_token != "")
    {
        Serial.println("using saved refresh token: " + refresh_token);
        spotify = new Spotify(client_id.c_str(), client_secret.c_str(), refresh_token.c_str());
        spotify->begin();
        // spotify->set_log_level(SPOTIFY_LOG_DEBUG);
    }
    else
    {
        Serial.println("no refresh token found, starting new authentication flow");
        spotify = new Spotify(client_id.c_str(), client_secret.c_str());

        spotify->begin();
        while (!spotify->is_auth())
        {
            spotify->handle_client();
        }

        Serial.printf("authenticated! refresh token: %s\n", spotify->get_user_tokens().refresh_token);

        preferences.begin("spotify-config", false);
        preferences.putString("refresh_token", spotify->get_user_tokens().refresh_token);
        preferences.end();
    }
    Serial.println("ready!");
}

void loop()
{
    static unsigned long lastSpotifyRefreshMs = 0;
    static bool hasRefreshed = false;
    static unsigned long lastClockRenderMs = 0;
    static bool lastPlaybackPaused = false;

    unsigned long now = millis();

    checkShortcutHoldForConfig(now);
    handleConfigPortalClient();

    if (handleButtons(now))
    {
        refreshSpotify();
        updateLcdSnapshot();
        bool paused = hasActiveTrack && !isPlaying;
        if (paused != lastPlaybackPaused)
        {
            dma_display->setBrightness(paused ? DISPLAY_BRIGHTNESS_PAUSED : DISPLAY_BRIGHTNESS_ACTIVE);
            if (paused)
            {
                lcd->noBacklight();
            }
            else
            {
                lcd->backlight();
            }
            lastPlaybackPaused = paused;
        }
        if (hasActiveTrack)
        {
            renderNowPlaying(now, true);
        }
        else
        {
            renderIdleClock();
        }
        lastSpotifyRefreshMs = now;
        hasRefreshed = true;
    }

    if (!hasRefreshed || (now - lastSpotifyRefreshMs) >= SPOTIFY_REFRESH_INTERVAL_MS)
    {
        refreshSpotify();
        updateLcdSnapshot();
        bool paused = hasActiveTrack && !isPlaying;
        if (paused != lastPlaybackPaused)
        {
            dma_display->setBrightness(paused ? DISPLAY_BRIGHTNESS_PAUSED : DISPLAY_BRIGHTNESS_ACTIVE);
            if (paused)
            {
                lcd->noBacklight();
            }
            else
            {
                lcd->backlight();
            }
            lastPlaybackPaused = paused;
        }
        if (hasActiveTrack)
        {
            renderNowPlaying(now, true);
        }
        else
        {
            renderIdleClock();
        }
        lastSpotifyRefreshMs = now;
        hasRefreshed = true;
    }

    if (!hasActiveTrack && (now - lastClockRenderMs) >= 1000)
    {
        renderIdleClock();
        lastClockRenderMs = now;
    }

    delay(LOOP_DELAY_MS);
}
