#include <WiFi.h>
#include <WebServer.h>
#include <globals.h>

WebServer server(80);

// AP SSID
const char *apSSID = "spotifart";

// html for webserver
const char *htmlPage = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <title>configuration</title>
  <style>
    body { font-family: Arial, sans-serif; text-align: center; margin-top: 50px; }
    input { padding: 10px; margin: 5px; width: 200px; }
    input[type="submit"] { background-color: #4CAF50; color: white; border: none; cursor: pointer; }
  </style>
</head>
<body>
  <h2>Enter credentials</h2>
  
  <div>
    Device MAC Address: <span>%MACADDRESS%</span>
  </div>

  <form action="/save" method="POST">
    <input type="text" name="ssid" placeholder="Wi-Fi SSID" required><br>
    <input type="password" name="password" placeholder="Password" required><br>
    <input type="text" name="clientid" placeholder="Spotify Client ID" required><br>
    <input type="text" name="clientsecret" placeholder="Spotify Client Secret" required><br>
    <input type="text" name="playlist1" placeholder="Shortcut 1 Playlist ID / URI / URL" value="%PLAYLIST1%"><br>
    <input type="text" name="playlist2" placeholder="Shortcut 2 Playlist ID / URI / URL" value="%PLAYLIST2%"><br>
    <input type="text" name="playlist3" placeholder="Shortcut 3 Playlist ID / URI / URL" value="%PLAYLIST3%"><br>
    <input type="submit" value="Save & Restart">
  </form>
</body>
</html>
)rawliteral";

// Serve the HTML page dynamically
void handleRoot()
{
    String page = htmlPage; // Load the raw HTML into a String object

  preferences.begin("spotify-config", true);
  String playlist1 = preferences.getString("playlist1", "");
  String playlist2 = preferences.getString("playlist2", "");
  String playlist3 = preferences.getString("playlist3", "");
  preferences.end();

    // Replace the placeholder with the ESP32's actual MAC address
    page.replace("%MACADDRESS%", WiFi.macAddress());
  page.replace("%PLAYLIST1%", playlist1);
  page.replace("%PLAYLIST2%", playlist2);
  page.replace("%PLAYLIST3%", playlist3);

    server.send(200, "text/html", page);
}

// Handle the form submission
void handleSave()
{
    if (server.hasArg("ssid") && server.hasArg("password") && server.hasArg("clientid") && server.hasArg("clientsecret"))
    {
        String ssid = server.arg("ssid");
        String password = server.arg("password");
        String spotify_clientid = server.arg("clientid");
        String spotify_clientsecret = server.arg("clientsecret");
    String playlist1 = server.arg("playlist1");
    String playlist2 = server.arg("playlist2");
    String playlist3 = server.arg("playlist3");

        preferences.begin("wifi-config", false);
        preferences.putString("ssid", ssid);
        preferences.putString("password", password);
        preferences.end();
        preferences.begin("spotify-config", false);
        preferences.putString("clientid", spotify_clientid);
        preferences.putString("clientsecret", spotify_clientsecret);
    preferences.putString("playlist1", playlist1);
    preferences.putString("playlist2", playlist2);
    preferences.putString("playlist3", playlist3);
        preferences.end();

        Serial.println("Received credentials:");
        Serial.println("SSID: " + ssid);
        Serial.println("Password: " + password);
        Serial.println("clientid: " + spotify_clientid);
        Serial.println("clientsecret: " + spotify_clientsecret);
        Serial.println("playlist1: " + playlist1);
        Serial.println("playlist2: " + playlist2);
        Serial.println("playlist3: " + playlist3);

        server.send(200, "text/plain", "creds saved, restarting...");
        Serial.println("creds saved, restarting...");

        delay(2000);
        ESP.restart(); // Restart to apply new credentials
    }
    else
    {
        server.send(400, "text/plain", "fill in all fields!");
    }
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
    WiFi.softAP(apSSID);

    lcd->clear();
    lcd->setCursor(0, 0);
    lcd->print("spotifart");
    lcd->setCursor(0, 1);
    lcd->print("192.168.4.1");

    Serial.print("AP SSID: ");
    Serial.println(apSSID);
    Serial.print("open browser: http://");
    Serial.println(WiFi.softAPIP());
    Serial.print("MAC addr: ");
    Serial.println(WiFi.macAddress());

    // start web server
    server.on("/", handleRoot);
    server.on("/save", HTTP_POST, handleSave);
    server.begin();

    while (true)
    {
        server.handleClient();
        delay(10);
    }
}