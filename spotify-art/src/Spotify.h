#include <SpotifyEsp32.h>

extern Spotify *spotify;

bool tjpgCallback(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *bitmap);
void refreshSpotify();