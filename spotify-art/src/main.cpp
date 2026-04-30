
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

#include "SpotifyEsp32.h"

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
#define E_PIN 21
#define LAT_PIN 47
#define OE_PIN 14
#define CLK_PIN 2

#define LCD_COLUMNS 16
#define LCD_ROWS 2

constexpr uint8_t BUTTON_BACK_PIN = 11;
constexpr uint8_t BUTTON_PLAY_PAUSE_PIN = 10;
constexpr uint8_t BUTTON_FORWARD_PIN = 9;
constexpr uint8_t BUTTON_SHORTCUT_PIN = 3;
constexpr unsigned long BUTTON_DEBOUNCE_MS = 30;
constexpr unsigned long SPOTIFY_REFRESH_INTERVAL_MS = 10000;
constexpr unsigned long LOOP_DELAY_MS = 10;

enum ButtonIndex : uint8_t
{
    BUTTON_BACK = 0,
    BUTTON_PLAY_PAUSE,
    BUTTON_FORWARD,
    BUTTON_SHORTCUT,
    BUTTON_COUNT
};

HUB75_I2S_CFG::i2s_pins _pins = {R1_PIN, G1_PIN, B1_PIN, R2_PIN, G2_PIN, B2_PIN, A_PIN, B_PIN, C_PIN, D_PIN, E_PIN, LAT_PIN, OE_PIN, CLK_PIN};

MatrixPanel_I2S_DMA *dma_display = nullptr;

Preferences preferences;
Spotify *spotify = nullptr;
uint16_t displayState[DISPLAY_WIDTH * DISPLAY_HEIGHT];
LiquidCrystal_I2C *lcd = nullptr;

String trackname = "";
String artist = "";
String album = "";

volatile bool buttonPressedEvents[BUTTON_COUNT] = {false, false, false, false};
volatile unsigned long buttonLastIsrMs[BUTTON_COUNT] = {0, 0, 0, 0};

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

void renderNowPlaying()
{
    dma_display->drawRGBBitmap(0, 0, displayState, DISPLAY_WIDTH, DISPLAY_HEIGHT);

    lcd->clear();
    lcd->setCursor(0, 0);
    lcd->print(artist.length() > 0 ? artist : "No Artist");
    lcd->setCursor(0, 1);
    lcd->print(trackname.length() > 0 ? trackname : "No Track");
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
        actionTriggered = shortcutModifierHeld ? playPlaylistShortcut(1) : skipToPreviousTrack();
    }

    if (pressedEvents[BUTTON_PLAY_PAUSE])
    {
        Serial.println(shortcutModifierHeld ? "[Button] PLAY_PAUSE + SHORTCUT pressed -> playPlaylistShortcut(2)" : "[Button] PLAY_PAUSE pressed -> togglePlayback");
        bool handled = shortcutModifierHeld ? playPlaylistShortcut(2) : togglePlayback();
        actionTriggered = handled || actionTriggered;
    }

    if (pressedEvents[BUTTON_FORWARD])
    {
        Serial.println(shortcutModifierHeld ? "[Button] FORWARD + SHORTCUT pressed -> playPlaylistShortcut(3)" : "[Button] FORWARD pressed -> skipToNextTrack");
        bool handled = shortcutModifierHeld ? playPlaylistShortcut(3) : skipToNextTrack();
        actionTriggered = handled || actionTriggered;
    }

    return actionTriggered;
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
    dma_display = new MatrixPanel_I2S_DMA(mxconfig);
    dma_display->begin();
    dma_display->setBrightness(255);
    dma_display->setRotation(3);
    memset(displayState, 0, DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t));

    lcd = new LiquidCrystal_I2C(0x27, LCD_COLUMNS, LCD_ROWS);
    lcd->init();
    lcd->backlight();

    TJpgDec.setJpgScale(1);
    TJpgDec.setSwapBytes(false);
    TJpgDec.setCallback(tjpgCallback);

    wifiSetup();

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
        spotify->set_log_level(SPOTIFY_LOG_DEBUG);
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

    unsigned long now = millis();

    if (handleButtons(now))
    {
        refreshSpotify();
        renderNowPlaying();
        lastSpotifyRefreshMs = now;
        hasRefreshed = true;
    }

    if (!hasRefreshed || (now - lastSpotifyRefreshMs) >= SPOTIFY_REFRESH_INTERVAL_MS)
    {
        refreshSpotify();
        renderNowPlaying();
        lastSpotifyRefreshMs = now;
        hasRefreshed = true;
    }

    delay(LOOP_DELAY_MS);
}
