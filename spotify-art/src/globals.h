#include <Preferences.h>
#include <LiquidCrystal_I2C.h>

#define ALBUM_ART_WIDTH 64
#define ALBUM_ART_HEIGHT 64
#define DISPLAY_WIDTH 32
#define DISPLAY_HEIGHT 32

extern Preferences preferences;
extern LiquidCrystal_I2C *lcd;

extern uint16_t displayState[DISPLAY_WIDTH * DISPLAY_HEIGHT];
extern uint16_t prevDisplayState[DISPLAY_WIDTH * DISPLAY_HEIGHT];
extern bool albumArtUpdated;

extern String artist;
extern String album;
extern String trackname;
extern bool hasActiveTrack;
extern bool isPlaying;