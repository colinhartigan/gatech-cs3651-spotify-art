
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

HUB75_I2S_CFG::i2s_pins _pins = {R1_PIN, G1_PIN, B1_PIN, R2_PIN, G2_PIN, B2_PIN, A_PIN, B_PIN, C_PIN, D_PIN, E_PIN, LAT_PIN, OE_PIN, CLK_PIN};

MatrixPanel_I2S_DMA *dma_display = nullptr;

Preferences preferences;
Spotify *spotify = nullptr;
uint16_t displayState[DISPLAY_WIDTH * DISPLAY_HEIGHT];
LiquidCrystal_I2C *lcd = nullptr;

String trackname = "";
String artist = "";
String album = "";

void setup()
{
    Serial.begin(115200);
    delay(1000);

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
    refreshSpotify();
    dma_display->drawRGBBitmap(0, 0, displayState, DISPLAY_WIDTH, DISPLAY_HEIGHT);

    lcd->clear();
    lcd->setCursor(0, 0);
    lcd->print(artist.length() > 0 ? artist : "No Artist");
    lcd->setCursor(0, 1);
    lcd->print(trackname.length() > 0 ? trackname : "No Track");

    delay(10000);
}
