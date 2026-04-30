#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <globals.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mbedtls/base64.h>
#include <ArduinoJson.h>
#include <vector>

WebServer server(80);
DNSServer dnsServer;
const byte dnsPort = 53;

// AP SSID
const char *apSSID = "spotifart";
bool configPortalRunning = false;
bool captivePortalRunning = false;

void handleConfigPortalClient();

namespace
{
    struct PlaylistOption
    {
        String name;
        String uri;
    };

    String htmlEscape(const String &value)
    {
        String escaped = value;
        escaped.replace("&", "&amp;");
        escaped.replace("\"", "&quot;");
        escaped.replace("<", "&lt;");
        escaped.replace(">", "&gt;");
        escaped.replace("'", "&#39;");
        return escaped;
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

    String requestAccessToken(const String &clientId, const String &clientSecret, const String &refreshToken)
    {
        if (clientId.length() == 0 || clientSecret.length() == 0 || refreshToken.length() == 0)
        {
            return "";
        }

        String authHeader = base64Encode(clientId + ":" + clientSecret);
        if (authHeader.length() == 0)
        {
            Serial.println("Failed to encode Spotify auth header");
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

    std::vector<PlaylistOption> fetchUserPlaylists(const String &accessToken)
    {
        std::vector<PlaylistOption> playlists;
        if (accessToken.length() == 0)
        {
            return playlists;
        }

        WiFiClientSecure client;
        client.setInsecure();

        HTTPClient http;
        if (!http.begin(client, "https://api.spotify.com/v1/me/playlists?limit=50"))
        {
            Serial.println("Failed to open Spotify playlists request");
            return playlists;
        }

        http.addHeader("Authorization", "Bearer " + accessToken);
        int httpCode = http.GET();
        String body = http.getString();
        http.end();

        if (httpCode != HTTP_CODE_OK)
        {
            Serial.printf("Spotify playlists request failed (%d): %s\n", httpCode, body.c_str());
            return playlists;
        }

        JsonDocument playlistsDoc;
        DeserializationError error = deserializeJson(playlistsDoc, body);
        if (error)
        {
            Serial.printf("Failed to parse Spotify playlists response: %s\n", error.c_str());
            return playlists;
        }

        JsonArray items = playlistsDoc["items"].as<JsonArray>();
        for (JsonVariant item : items)
        {
            String uri = item["uri"].as<String>();
            String name = item["name"].as<String>();
            uri.trim();
            name.trim();
            if (uri.length() == 0 || name.length() == 0)
            {
                continue;
            }

            PlaylistOption option;
            option.name = name;
            option.uri = uri;
            playlists.push_back(option);
        }

        return playlists;
    }

    String playlistValueFromRequest(uint8_t shortcutIndex)
    {
        String selectArg = "playlist" + String(shortcutIndex) + "_select";
        String textArg = "playlist" + String(shortcutIndex) + "_text";

        String selected = server.hasArg(selectArg) ? server.arg(selectArg) : "";
        String typed = server.hasArg(textArg) ? server.arg(textArg) : "";
        selected.trim();
        typed.trim();

        if (typed.length() > 0)
        {
            return typed;
        }

        return selected;
    }

    String buildPlaylistInput(uint8_t shortcutIndex, const String &currentValue, const std::vector<PlaylistOption> &playlists, bool spotifyConfigured)
    {
        String normalizedCurrent = normalizePlaylistUri(currentValue);
        String escapedCurrent = htmlEscape(currentValue);
        String section = "<div class='playlist-card'><h3>Shortcut " + String(shortcutIndex) + "</h3>";

        if (spotifyConfigured && !playlists.empty())
        {
            section += "<label>Spotify playlist</label>";
            section += "<select name='playlist" + String(shortcutIndex) + "_select'>";
            section += "<option value=''>-- Select playlist --</option>";
            for (size_t i = 0; i < playlists.size(); i++)
            {
                String selected = (playlists[i].uri == normalizedCurrent) ? " selected" : "";
                section += "<option value='" + htmlEscape(playlists[i].uri) + "'" + selected + ">" + htmlEscape(playlists[i].name) + "</option>";
            }
            section += "</select>";
            section += "<label>Manual playlist link/URI (optional override)</label>";
            section += "<input type='text' name='playlist" + String(shortcutIndex) + "_text' placeholder='https://open.spotify.com/playlist/... or spotify:playlist:...' value='" + escapedCurrent + "'>";
        }
        else
        {
            section += "<label>Playlist link / URI / ID</label>";
            section += "<input type='text' name='playlist" + String(shortcutIndex) + "_text' placeholder='https://open.spotify.com/playlist/... or spotify:playlist:...' value='" + escapedCurrent + "'>";
            if (spotifyConfigured)
            {
                section += "<p class='help'>Could not load your playlist list, so manual entry is enabled.</p>";
            }
            else
            {
                section += "<p class='help'>Save Spotify credentials first, then reopen this page to pick from your playlists.</p>";
            }
        }

        section += "</div>";
        return section;
    }

    void registerConfigRoutes()
    {
        server.on("/", []()
                  {
    preferences.begin("wifi-config", true);
    String savedSSID = preferences.getString("ssid", "");
    String savedPass = preferences.getString("password", "");
    preferences.end();

    preferences.begin("spotify-config", true);
    String clientId = preferences.getString("clientid", "");
    String clientSecret = preferences.getString("clientsecret", "");
    String refreshToken = preferences.getString("refresh_token", "");
    String playlist1 = preferences.getString("playlist1", "");
    String playlist2 = preferences.getString("playlist2", "");
    String playlist3 = preferences.getString("playlist3", "");
    preferences.end();

    bool spotifyConfigured = clientId.length() > 0 && clientSecret.length() > 0 && refreshToken.length() > 0;
    std::vector<PlaylistOption> playlists;
    if (spotifyConfigured)
    {
      String accessToken = requestAccessToken(clientId, clientSecret, refreshToken);
      playlists = fetchUserPlaylists(accessToken);
    }

    String page = "<!DOCTYPE html><html><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width, initial-scale=1.0'><title>spotify-art setup</title>";
    page += "<style>";
    page += "body{font-family:Verdana,sans-serif;background:linear-gradient(160deg,#f6f9ff,#e9fff2);margin:0;padding:18px;color:#1e2a35;}";
    page += ".wrap{max-width:780px;margin:0 auto;background:#fff;border-radius:14px;padding:20px;box-shadow:0 10px 25px rgba(0,0,0,.08);}";
    page += "h1{margin:0 0 8px;} h2{margin:20px 0 10px;} h3{margin:0 0 10px;font-size:16px;}";
    page += ".meta{font-size:13px;color:#42515e;margin-bottom:10px;}";
    page += "label{display:block;font-size:13px;margin:10px 0 4px;font-weight:600;}";
    page += "input,select{width:100%;box-sizing:border-box;border:1px solid #c8d3df;border-radius:8px;padding:10px;font-size:14px;background:#fff;}";
    page += "button{margin-top:16px;background:#0c7c59;color:#fff;border:none;border-radius:10px;padding:12px 16px;font-weight:700;cursor:pointer;width:100%;}";
    page += ".grid{display:grid;grid-template-columns:1fr;gap:12px;}";
    page += ".playlist-grid{display:grid;grid-template-columns:1fr;gap:12px;}";
    page += ".playlist-card{border:1px solid #dce6ef;border-radius:10px;padding:12px;background:#fdfefe;}";
    page += ".help{margin:8px 0 0;font-size:12px;color:#4f6272;}";
    page += "@media(min-width:740px){.playlist-grid{grid-template-columns:1fr 1fr 1fr;}}";
    page += "</style></head><body><div class='wrap'>";
    page += "<h1>spotify-art setup</h1>";
    page += "<div class='meta'>Device MAC: " + htmlEscape(WiFi.macAddress()) + "</div>";
    page += "<div class='meta'>AP URL: http://" + WiFi.softAPIP().toString() + "</div>";
    if (WiFi.status() == WL_CONNECTED)
    {
      page += "<div class='meta'>LAN URL: http://" + WiFi.localIP().toString() + "</div>";
    }

    page += "<form action='/save' method='POST'>";
    page += "<h2>WiFi config</h2><div class='grid'>";
    page += "<label>SSID</label><input type='text' name='ssid' value='" + htmlEscape(savedSSID) + "' placeholder='WiFi name'>";
    page += "<label>Password</label><input type='password' name='password' value='" + htmlEscape(savedPass) + "' placeholder='WiFi password'>";
    page += "</div>";

    page += "<h2>Spotify connection config</h2><div class='grid'>";
    page += "<label>Client ID</label><input type='text' name='clientid' value='" + htmlEscape(clientId) + "' placeholder='Spotify Client ID'>";
    page += "<label>Client Secret</label><input type='text' name='clientsecret' value='" + htmlEscape(clientSecret) + "' placeholder='Spotify Client Secret'>";
    page += "</div>";

    page += "<h2>Playlist shortcut selector</h2><div class='playlist-grid'>";
    page += buildPlaylistInput(1, playlist1, playlists, spotifyConfigured);
    page += buildPlaylistInput(2, playlist2, playlists, spotifyConfigured);
    page += buildPlaylistInput(3, playlist3, playlists, spotifyConfigured);
    page += "</div>";

    page += "<button type='submit'>Save and restart</button></form></div></body></html>";

        server.send(200, "text/html", page); });

        server.on("/generate_204", HTTP_GET, []()
                  { server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
                                        server.send(302, "text/plain", ""); });

        server.on("/hotspot-detect.html", HTTP_GET, []()
                  { server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
                                        server.send(302, "text/plain", ""); });

        server.onNotFound([]()
                          {
                                                            server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
                                                            server.send(302, "text/plain", ""); });

        server.on("/save", HTTP_POST, []()
                  {
    String ssid = server.hasArg("ssid") ? server.arg("ssid") : "";
    String password = server.hasArg("password") ? server.arg("password") : "";
    String spotifyClientId = server.hasArg("clientid") ? server.arg("clientid") : "";
    String spotifyClientSecret = server.hasArg("clientsecret") ? server.arg("clientsecret") : "";
    String playlist1 = playlistValueFromRequest(1);
    String playlist2 = playlistValueFromRequest(2);
    String playlist3 = playlistValueFromRequest(3);

    preferences.begin("wifi-config", false);
    preferences.putString("ssid", ssid);
    preferences.putString("password", password);
    preferences.end();

    preferences.begin("spotify-config", false);
    preferences.putString("clientid", spotifyClientId);
    preferences.putString("clientsecret", spotifyClientSecret);
    preferences.putString("playlist1", playlist1);
    preferences.putString("playlist2", playlist2);
    preferences.putString("playlist3", playlist3);
    preferences.end();

    Serial.println("Saved configuration from web portal");
    Serial.println("SSID: " + ssid);
    Serial.println("clientid: " + spotifyClientId);
    Serial.println("playlist1: " + playlist1);
    Serial.println("playlist2: " + playlist2);
    Serial.println("playlist3: " + playlist3);

    server.send(200, "text/plain", "Configuration saved. Restarting...");
    delay(1000);
    ESP.restart(); });
    }
}

void startConfigPortal(bool blockingMode)
{
    if (configPortalRunning)
    {
        return;
    }

    bool hasStaConnection = WiFi.status() == WL_CONNECTED;
    WiFi.mode(hasStaConnection ? WIFI_AP_STA : WIFI_AP);
    WiFi.softAP(apSSID);

    registerConfigRoutes();
    server.begin();
    configPortalRunning = true;
    dnsServer.start(dnsPort, "*", WiFi.softAPIP());
    captivePortalRunning = true;

    lcd->clear();
    lcd->setCursor(0, 0);
    lcd->print("config portal");
    lcd->setCursor(0, 1);
    lcd->print("192.168.4.1");

    Serial.print("Config portal ready at AP URL: http://");
    Serial.println(WiFi.softAPIP());
    if (hasStaConnection)
    {
        Serial.print("Config portal LAN URL: http://");
        Serial.println(WiFi.localIP());
    }

    if (blockingMode)
    {
        while (true)
        {
            handleConfigPortalClient();
            delay(10);
        }
    }
}

void handleConfigPortalClient()
{
    if (!configPortalRunning)
    {
        return;
    }

    if (captivePortalRunning)
    {
        dnsServer.processNextRequest();
    }
    server.handleClient();
}

bool isConfigPortalRunning()
{
    return configPortalRunning;
}

void wifiSetup()
{
    lcd->setCursor(0, 0);
    lcd->print("loading...");

    Serial.println("setting up wifi...");

    // check for saved creds
    preferences.begin("wifi-config", true); // True = Read-only mode
    String savedSSID = preferences.getString("ssid", "");
    String savedPass = preferences.getString("password", "");
    preferences.end();

    if (savedSSID != "" && savedPass != "")
    {
        WiFi.mode(WIFI_STA); // Set Wi-Fi to station mode (client mode)
        lcd->clear();
        lcd->setCursor(0, 0);
        lcd->print("connecting...");
        Serial.println("found saved credentials. attempting to connect...");
        Serial.println("SSID: " + savedSSID);
        Serial.println("Password: " + savedPass);

        WiFi.begin(savedSSID, savedPass);

        int attempts = 0;
        while (WiFi.status() != WL_CONNECTED && attempts < 50)
        { // Try for ~10 seconds
            delay(500);
            Serial.print(".");
            attempts++;
        }

        if (WiFi.status() == WL_CONNECTED)
        {
            Serial.println("\nconnected to Wi-Fi!");
            Serial.print("IP Address: ");
            Serial.println(WiFi.localIP());
            Serial.print("MAC Address: ");
            Serial.println(WiFi.macAddress());
            return;
        }
        else
        {
            Serial.println("\nfailed to connect. falling back to AP mode.");
        }
    }

    WiFi.mode(WIFI_AP); // Set Wi-Fi to AP mode (Access Point mode)

    // start AP
    Serial.println("starting AP...");
    startConfigPortal(true);
}