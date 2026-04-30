
extern WebServer server;

void wifiSetup();
void startConfigPortal(bool blockingMode = false);
void handleConfigPortalClient();
bool isConfigPortalRunning();