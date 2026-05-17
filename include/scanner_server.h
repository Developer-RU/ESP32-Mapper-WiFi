#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WebServer.h>
#include <WiFi.h>

#include <vector>

namespace esp32_mapper_wifi {

struct ScannerConfig {
  uint32_t intervalMs = 5000;
  int minRssi = -88;
  uint16_t maxResults = 80;
};

struct NetworkRecord {
  String ssid;
  String bssid;
  int rssi;
  int channel;
  int frequencyMHz;
  String security;
  String encryption;
};

class ScannerServer {
 public:
  ScannerServer();

  void begin();
  void loop();

 private:
  static constexpr const char* kAccessPointSsid = "WIFI-MAPPER-SCANNER";
  static constexpr const char* kAccessPointPassword = "12345678";
  static constexpr const char* kFirmwareVersion = "esp32-mapper-wifi-1.2.0";
  static constexpr const char* kScanNetworkTypes = "2.4 GHz";

  WebServer server_;
  ScannerConfig config_;
  std::vector<NetworkRecord> cachedNetworks_;

  bool scanInProgress_ = false;
  unsigned long lastScanFinishedAt_ = 0;
  String deviceId_;
  String lastCommand_ = "none";
  unsigned long lastCommandAt_ = 0;

  void registerRoutes();

  // HTTP helpers
  static const char* httpMethodToString(HTTPMethod method);
  void logEvent(const char* level, const char* event, const String& details = String()) const;
  void logRequest(const char* handlerName);
  String jsonBody();
  void setCorsHeaders();
  void sendJson(const JsonDocument& document, int statusCode = 200);

  // Scanner helpers
  static String securityText(wifi_auth_mode_t mode);
  static int channelToFrequencyMHz(int channel);
  bool startScan();
  void finalizeScanIfReady();

  // Route handlers
  void handleOptions();
  void handleStatus();
  void handleConfigure();
  void handleScanStart();
  void handleScanStop();
  void handleScanResults();
  void handleNotFound();
};

}  // namespace esp32_mapper_wifi
