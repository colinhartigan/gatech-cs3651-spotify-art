#include <WebServer.h>
#include <Preferences.h>
#include <WifiSetup.h>
#include <globals.h>
#include <Adafruit_Protomatter.h>
#include <TJpg_Decoder.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <Spotify.h>

uint16_t albumArtBuf[ALBUM_ART_WIDTH * ALBUM_ART_HEIGHT];
size_t albumJpegSize = 0;
uint8_t *albumJpegBuffer = nullptr;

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
    uint16_t r = (((p1 >> 11) & 0x1F) + ((p2 >> 11) & 0x1F) + ((p3 >> 11) & 0x1F) + ((p4 >> 11) & 0x1F)) >> 2;
    uint16_t g = (((p1 >> 5) & 0x3F) + ((p2 >> 5) & 0x3F) + ((p3 >> 5) & 0x3F) + ((p4 >> 5) & 0x3F)) >> 2;
    uint16_t b = ((p1 & 0x1F) + (p2 & 0x1F) + (p3 & 0x1F) + (p4 & 0x1F)) >> 2;
    return (r << 11) | (g << 5) | b;
}

bool tjpgCallback(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *bitmap)
{
    if (y >= ALBUM_ART_HEIGHT || x >= ALBUM_ART_WIDTH)
    {
        return false;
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
        return false;
    }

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

void refreshSpotify()
{
    static String lastAlbumImageUrl = "";

    artist = spotify->current_artist_names();
    trackname = spotify->current_track_name();

    String currentAlbumImageUrl = spotify->get_current_album_image_url(0);

    Serial.println("Current track: " + trackname);
    Serial.println("Current artist(s): " + artist);
    Serial.println("Current album image URL: " + currentAlbumImageUrl);

    if (currentAlbumImageUrl.length() > 0 && currentAlbumImageUrl != lastAlbumImageUrl)
    {
        if (downloadImage(currentAlbumImageUrl))
        {
            if (decodeArt())
            {
                downscaleArt();
                lastAlbumImageUrl = currentAlbumImageUrl;
            }

            releaseJpegBuffer();
        }
    }
}