#include <WebServer.h>
#include <Preferences.h>
#include <globals.h>
#include <Adafruit_Protomatter.h>
#include <TJpg_Decoder.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <Spotify.h>
#include <mbedtls/base64.h>
#include <string.h>

uint16_t albumArtBuf[ALBUM_ART_WIDTH * ALBUM_ART_HEIGHT];
size_t albumJpegSize = 0;
uint8_t *albumJpegBuffer = nullptr;
bool hasActiveTrack = false;

namespace
{
    bool spotifyActionSucceeded(const response &resp)
    {
        return resp.status_code >= 200 && resp.status_code < 300;
    }

    bool logSpotifyAction(const char *action, const response &resp)
    {
        if (spotifyActionSucceeded(resp))
        {
            Serial.printf("Spotify action succeeded: %s (%d)\n", action, resp.status_code);
            return true;
        }

        Serial.printf("Spotify action failed: %s (%d)\n", action, resp.status_code);
        return false;
    }

    String normalizePlaylistUri(String configuredValue)
    {
        configuredValue.trim();
        if (configuredValue.length() == 0)
        {
            return "";
        }

        if (configuredValue.startsWith("spotify:playlist:"))
        {
            return configuredValue;
        }

        int playlistPathIdx = configuredValue.indexOf("/playlist/");
        if (playlistPathIdx >= 0)
        {
            int playlistIdStart = playlistPathIdx + 10;
            int playlistIdEnd = configuredValue.indexOf('?', playlistIdStart);
            if (playlistIdEnd < 0)
            {
                playlistIdEnd = configuredValue.indexOf('/', playlistIdStart);
            }
            if (playlistIdEnd < 0)
            {
                playlistIdEnd = configuredValue.length();
            }

            String playlistId = configuredValue.substring(playlistIdStart, playlistIdEnd);
            playlistId.trim();
            if (playlistId.length() == 0)
            {
                return "";
            }

            return "spotify:playlist:" + playlistId;
        }

        if (configuredValue.startsWith("spotify:"))
        {
            return "";
        }

        return "spotify:playlist:" + configuredValue;
    }

    String getPlaylistShortcutUri(uint8_t shortcutIndex)
    {
        String key = "playlist" + String(shortcutIndex);
        preferences.begin("spotify-config", true);
        String configuredValue = preferences.getString(key.c_str(), "");
        preferences.end();
        return normalizePlaylistUri(configuredValue);
    }

    String urlEncodeComponent(const String &value)
    {
        String encoded = "";
        const char *hexDigits = "0123456789ABCDEF";
        for (size_t index = 0; index < value.length(); index++)
        {
            unsigned char ch = (unsigned char)value[index];
            if ((ch >= 'a' && ch <= 'z') ||
                (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') ||
                ch == '-' || ch == '_' || ch == '.' || ch == '~')
            {
                encoded += (char)ch;
            }
            else
            {
                encoded += '%';
                encoded += hexDigits[(ch >> 4) & 0x0F];
                encoded += hexDigits[ch & 0x0F];
            }
        }

        return encoded;
    }

    String base64Encode(const String &value)
    {
        size_t encodedLength = 0;
        int sizeResult = mbedtls_base64_encode(nullptr, 0, &encodedLength, (const unsigned char *)value.c_str(), value.length());
        if (sizeResult != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL || encodedLength == 0)
        {
            return "";
        }

        unsigned char *encodedBuffer = (unsigned char *)malloc(encodedLength + 1);
        if (!encodedBuffer)
        {
            return "";
        }

        int encodeResult = mbedtls_base64_encode(encodedBuffer, encodedLength, &encodedLength, (const unsigned char *)value.c_str(), value.length());
        if (encodeResult != 0)
        {
            free(encodedBuffer);
            return "";
        }

        encodedBuffer[encodedLength] = '\0';
        String encodedValue = String((char *)encodedBuffer);
        free(encodedBuffer);
        return encodedValue;
    }

    String requestShortcutAccessToken()
    {
        preferences.begin("spotify-config", true);
        String clientId = preferences.getString("clientid", "");
        String clientSecret = preferences.getString("clientsecret", "");
        String refreshToken = preferences.getString("refresh_token", "");
        preferences.end();

        if (clientId.length() == 0 || clientSecret.length() == 0 || refreshToken.length() == 0)
        {
            Serial.println("Spotify shortcut auth is missing config");
            return "";
        }

        String authHeader = base64Encode(clientId + ":" + clientSecret);
        if (authHeader.length() == 0)
        {
            Serial.println("Failed to encode Spotify shortcut auth header");
            return "";
        }

        WiFiClientSecure client;
        client.setInsecure();

        HTTPClient http;
        if (!http.begin(client, "https://accounts.spotify.com/api/token"))
        {
            Serial.println("Failed to open Spotify token request");
            return "";
        }

        http.addHeader("Content-Type", "application/x-www-form-urlencoded");
        http.addHeader("Authorization", "Basic " + authHeader);

        String payload = "grant_type=refresh_token&refresh_token=" + urlEncodeComponent(refreshToken);
        int httpCode = http.POST(payload);
        String body = http.getString();
        http.end();

        if (httpCode != HTTP_CODE_OK)
        {
            Serial.printf("Spotify token request failed (%d): %s\n", httpCode, body.c_str());
            return "";
        }

        JsonDocument tokenDoc;
        DeserializationError error = deserializeJson(tokenDoc, body);
        if (error)
        {
            Serial.printf("Failed to parse Spotify token response: %s\n", error.c_str());
            return "";
        }

        return tokenDoc["access_token"].as<String>();
    }

    bool startPlaylistPlayback(const String &playlistUri)
    {
        // unfrotunately the library doesn't natively support this so we do it manually :(
        String accessToken = requestShortcutAccessToken();
        if (accessToken.length() == 0)
        {
            return false;
        }

        WiFiClientSecure client;
        client.setInsecure();
        client.setTimeout(5000);

        HTTPClient http;
        if (!http.begin(client, "https://api.spotify.com/v1/me/player/play"))
        {
            Serial.println("Failed to open Spotify playback request");
            return false;
        }

        http.setTimeout(5000);
        http.addHeader("Content-Type", "application/json");
        http.addHeader("Authorization", "Bearer " + accessToken);

        String payload = "{\"context_uri\":\"" + playlistUri + "\"}";
        http.setReuse(false);
        int httpCode = http.PUT(payload);
        if (httpCode >= 200 && httpCode < 300)
        {
            http.end();
            Serial.printf("Spotify action succeeded: playlist shortcut (%d)\n", httpCode);
            return true;
        }

        String body = http.getString();
        http.end();
        Serial.printf("Spotify action failed: playlist shortcut (%d): %s\n", httpCode, body.c_str());
        return false;
    }
}

// image handling ----------------------------------------------------------
void releaseJpegBuffer()
{
    if (albumJpegBuffer)
    {
        free(albumJpegBuffer);
        albumJpegBuffer = nullptr;
    }
    albumJpegSize = 0;
}

uint16_t averageRgb565(uint16_t p1, uint16_t p2, uint16_t p3, uint16_t p4)
{
    // for downscaling from 64x64 to 32x32
    uint16_t r = (((p1 >> 11) & 0x1F) + ((p2 >> 11) & 0x1F) + ((p3 >> 11) & 0x1F) + ((p4 >> 11) & 0x1F)) >> 2;
    uint16_t g = (((p1 >> 5) & 0x3F) + ((p2 >> 5) & 0x3F) + ((p3 >> 5) & 0x3F) + ((p4 >> 5) & 0x3F)) >> 2;
    uint16_t b = ((p1 & 0x1F) + (p2 & 0x1F) + (p3 & 0x1F) + (p4 & 0x1F)) >> 2;
    return (r << 11) | (g << 5) | b;
}

bool tjpgCallback(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *bitmap)
{
    if (y >= ALBUM_ART_HEIGHT || x >= ALBUM_ART_WIDTH)
    {
        return true;
    }

    for (int16_t row = 0; row < h; row++)
    {
        int16_t dstY = y + row;
        if (dstY >= ALBUM_ART_HEIGHT)
        {
            break;
        }

        for (int16_t col = 0; col < w; col++)
        {
            int16_t dstX = x + col;
            if (dstX >= ALBUM_ART_WIDTH)
            {
                break;
            }

            albumArtBuf[(dstY * ALBUM_ART_WIDTH) + dstX] = bitmap[(row * w) + col];
        }
    }

    return true;
}

bool downloadImage(const String &url)
{
    if (url.length() == 0)
    {
        return false;
    }

    WiFiClientSecure client;
    client.setInsecure();

    HTTPClient http;
    if (!http.begin(client, url))
    {
        Serial.println("Failed to start HTTP request");
        return false;
    }

    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    int httpCode = http.GET();
    if (httpCode != HTTP_CODE_OK)
    {
        Serial.printf("Album image request failed, HTTP code: %d\n", httpCode);
        http.end();
        return false;
    }

    releaseJpegBuffer();

    WiFiClient *stream = http.getStreamPtr();
    int contentLength = http.getSize();

    size_t capacity = 4096;
    if (contentLength > 0)
    {
        capacity = (size_t)contentLength;
    }

    albumJpegBuffer = (uint8_t *)malloc(capacity);
    if (!albumJpegBuffer)
    {
        Serial.println("Failed to allocate album JPEG buffer");
        http.end();
        return false;
    }

    while (http.connected() && (contentLength > 0 || contentLength == -1))
    {
        size_t availableBytes = stream->available();
        if (availableBytes)
        {
            size_t wanted = availableBytes;
            if ((albumJpegSize + wanted) > capacity)
            {
                size_t newCapacity = capacity;
                while ((albumJpegSize + wanted) > newCapacity)
                {
                    newCapacity *= 2;
                }

                uint8_t *resized = (uint8_t *)realloc(albumJpegBuffer, newCapacity);
                if (!resized)
                {
                    Serial.println("Failed to grow album JPEG buffer");
                    free(albumJpegBuffer);
                    albumJpegBuffer = nullptr;
                    albumJpegSize = 0;
                    http.end();
                    return false;
                }
                albumJpegBuffer = resized;
                capacity = newCapacity;
            }

            int bytesRead = stream->readBytes(albumJpegBuffer + albumJpegSize, wanted);
            if (bytesRead > 0)
            {
                albumJpegSize += (size_t)bytesRead;
                if (contentLength > 0)
                {
                    contentLength -= bytesRead;
                }
            }
        }
        delay(1);
    }

    http.end();
    if (albumJpegSize == 0)
    {
        Serial.println("Downloaded album JPEG was empty");
        free(albumJpegBuffer);
        albumJpegBuffer = nullptr;
        return false;
    }

    Serial.printf("Downloaded album JPEG bytes: %u\n", (unsigned int)albumJpegSize);
    return true;
}

bool decodeArt()
{
    memset(albumArtBuf, 0, sizeof(albumArtBuf));
    if (!albumJpegBuffer || albumJpegSize == 0)
    {
        Serial.println("jpeg buff empty");
        return false;
    }

    JRESULT decodeResult = TJpgDec.drawJpg(0, 0, albumJpegBuffer, albumJpegSize);
    if (decodeResult != 0)
    {
        Serial.printf("Album JPEG decode failed: %d (bytes=%u)\n", decodeResult, (unsigned int)albumJpegSize);
        return false;
    }

    Serial.printf("Album JPEG decoded OK (bytes=%u)\n", (unsigned int)albumJpegSize);
    return true;
}

void downscaleArt()
{
    for (int y = 0; y < DISPLAY_HEIGHT; y++)
    {
        int srcY = y * 2;
        for (int x = 0; x < DISPLAY_WIDTH; x++)
        {
            int srcX = x * 2;
            uint16_t p1 = albumArtBuf[(srcY * ALBUM_ART_WIDTH) + srcX];
            uint16_t p2 = albumArtBuf[(srcY * ALBUM_ART_WIDTH) + srcX + 1];
            uint16_t p3 = albumArtBuf[((srcY + 1) * ALBUM_ART_WIDTH) + srcX];
            uint16_t p4 = albumArtBuf[((srcY + 1) * ALBUM_ART_WIDTH) + srcX + 1];
            displayState[(y * DISPLAY_WIDTH) + x] = averageRgb565(p1, p2, p3, p4);
        }
    }
}

// spotify management ----------------------------------------------------------
void refreshSpotify()
{
    static String lastAlbumImageUrl = "";
    static String lastTrackId = "";

    if (!spotify)
    {
        return;
    }

    artist = spotify->current_artist_names();
    trackname = spotify->current_track_name();

    artist.trim();
    trackname.trim();
    if (artist.equalsIgnoreCase("null"))
    {
        artist = "";
    }
    if (trackname.equalsIgnoreCase("null"))
    {
        trackname = "";
    }

    hasActiveTrack = trackname.length() > 0;
    isPlaying = hasActiveTrack ? spotify->is_playing() : false;

    String currentAlbumImageUrl = spotify->get_current_album_image_url(2);
    String currentTrackId = spotify->current_track_id();
    currentTrackId.trim();
    if (currentTrackId.equalsIgnoreCase("null"))
    {
        currentTrackId = "";
    }

    Serial.println("Current track: " + trackname);
    Serial.println("Current artist(s): " + artist);
    Serial.println("Current album image URL: " + currentAlbumImageUrl);

    if (!hasActiveTrack)
    {
        return;
    }

    if (currentTrackId.length() > 0 && currentTrackId == lastTrackId)
    {
        return;
    }

    if (currentAlbumImageUrl.length() > 0 && currentAlbumImageUrl != lastAlbumImageUrl)
    {
        if (downloadImage(currentAlbumImageUrl))
        {
            if (decodeArt())
            {
                memcpy(prevDisplayState, displayState, sizeof(displayState));
                downscaleArt();
                albumArtUpdated = true;
                lastAlbumImageUrl = currentAlbumImageUrl;
                lastTrackId = currentTrackId;
            }

            releaseJpegBuffer();
        }
    }
}

bool skipToPreviousTrack()
{
    if (!spotify)
    {
        return false;
    }

    return logSpotifyAction("skip previous", spotify->skip_to_previous());
}

bool togglePlayback()
{
    if (!spotify)
    {
        return false;
    }

    response resp = spotify->is_playing() ? spotify->pause_playback() : spotify->start_a_users_playback();
    return logSpotifyAction("toggle playback", resp);
}

bool skipToNextTrack()
{
    if (!spotify)
    {
        return false;
    }

    return logSpotifyAction("skip next", spotify->skip_to_next());
}

bool playPlaylistShortcut(uint8_t shortcutIndex)
{
    if (!spotify)
    {
        return false;
    }

    String playlistUri = getPlaylistShortcutUri(shortcutIndex);
    if (playlistUri.length() == 0)
    {
        Serial.printf("Playlist shortcut %u is not configured\n", shortcutIndex);
        return false;
    }

    return startPlaylistPlayback(playlistUri);
}