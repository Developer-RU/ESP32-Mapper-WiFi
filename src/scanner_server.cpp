#include "scanner_server.h"

#include <algorithm>

namespace esp32_mapper_wifi {

ScannerServer::ScannerServer() : server_(80) {}

void ScannerServer::begin() {
  Serial.begin(115200);
  delay(200);

  logEvent("BOOT", "Firmware boot", String(kFirmwareVersion));

  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  const bool accessPointStarted = WiFi.softAP(kAccessPointSsid, kAccessPointPassword);

  uint64_t chipId = ESP.getEfuseMac();
  char idBuffer[24];
  snprintf(idBuffer, sizeof(idBuffer), "ESP32-%04X%08X", static_cast<uint16_t>(chipId >> 32),
           static_cast<uint32_t>(chipId));
  deviceId_ = String(idBuffer);

  String setupDetails = "device_id=" + deviceId_ + ", ap_ssid=" + kAccessPointSsid +
                        ", ap_started=" + String(accessPointStarted ? "true" : "false");
  logEvent("BOOT", "WiFi initialized", setupDetails);

  registerRoutes();
  server_.begin();
  logEvent("BOOT", "HTTP server started", "port=80");
  logEvent("BOOT", "Scanner service ready",
           "AP IP=" + WiFi.softAPIP().toString() + ", mode=command-driven");
}

void ScannerServer::loop() {
  server_.handleClient();
  finalizeScanIfReady();
}

void ScannerServer::registerRoutes() {
  server_.onNotFound([this]() { handleNotFound(); });

  server_.on("/", HTTP_GET, [this]() { handleStatus(); });
  server_.on("/status", HTTP_GET, [this]() { handleStatus(); });
  server_.on("/configure", HTTP_POST, [this]() { handleConfigure(); });
  server_.on("/scan/start", HTTP_POST, [this]() { handleScanStart(); });
  server_.on("/scan/stop", HTTP_POST, [this]() { handleScanStop(); });
  server_.on("/scan/results", HTTP_GET, [this]() { handleScanResults(); });

  server_.on("/status", HTTP_OPTIONS, [this]() { handleOptions(); });
  server_.on("/configure", HTTP_OPTIONS, [this]() { handleOptions(); });
  server_.on("/scan/start", HTTP_OPTIONS, [this]() { handleOptions(); });
  server_.on("/scan/stop", HTTP_OPTIONS, [this]() { handleOptions(); });
  server_.on("/scan/results", HTTP_OPTIONS, [this]() { handleOptions(); });
}

const char* ScannerServer::httpMethodToString(HTTPMethod method) {
  switch (method) {
    case HTTP_GET:
      return "GET";
    case HTTP_POST:
      return "POST";
    case HTTP_PUT:
      return "PUT";
    case HTTP_PATCH:
      return "PATCH";
    case HTTP_DELETE:
      return "DELETE";
    case HTTP_OPTIONS:
      return "OPTIONS";
    default:
      return "UNKNOWN";
  }
}

void ScannerServer::logEvent(const char* level, const char* event, const String& details) const {
  Serial.printf("[%10lu] [%s] %s", millis(), level, event);
  if (details.length() > 0) {
    Serial.print(" | ");
    Serial.print(details);
  }
  Serial.println();
}

void ScannerServer::logRequest(const char* handlerName) {
  String details = String(httpMethodToString(server_.method())) + " " + server_.uri();
  if (server_.hasArg("plain")) {
    details += " body=";
    details += server_.arg("plain");
  }
  logEvent("REQ", handlerName, details);
}

String ScannerServer::jsonBody() {
  if (!server_.hasArg("plain")) {
    return String();
  }
  return server_.arg("plain");
}

void ScannerServer::setCorsHeaders() {
  server_.sendHeader("Access-Control-Allow-Origin", "*");
  server_.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server_.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
}

void ScannerServer::sendJson(const JsonDocument& document, int statusCode) {
  String payload;
  serializeJson(document, payload);
  setCorsHeaders();
  server_.send(statusCode, "application/json", payload);

  String details = "status=" + String(statusCode) + ", bytes=" + String(payload.length());
  logEvent("RESP", "JSON response sent", details);
}

String ScannerServer::securityText(wifi_auth_mode_t mode) {
  switch (mode) {
    case WIFI_AUTH_OPEN:
      return "Open";
    case WIFI_AUTH_WEP:
      return "WEP";
    case WIFI_AUTH_WPA_PSK:
      return "WPA";
    case WIFI_AUTH_WPA2_PSK:
      return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:
      return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE:
      return "WPA2-Enterprise";
    case WIFI_AUTH_WPA3_PSK:
      return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:
      return "WPA2/WPA3";
    default:
      return "Unknown";
  }
}

int ScannerServer::channelToFrequencyMHz(int channel) {
  if (channel >= 1 && channel <= 13) {
    return 2407 + channel * 5;
  }
  if (channel == 14) {
    return 2484;
  }
  if (channel >= 32 && channel <= 177) {
    return 5000 + channel * 5;
  }
  return 0;
}

bool ScannerServer::startScan() {
  if (scanInProgress_) {
    logEvent("DBG", "Scan start skipped", "already in progress");
    return false;
  }

  WiFi.scanDelete();
  WiFi.scanNetworks(true, true, false, 300, WIFI_ALL_CHANNEL_SCAN);
  scanInProgress_ = true;
  logEvent("SCAN", "Scan started", "async=true, hidden=true, all_channels=true");
  return true;
}

void ScannerServer::finalizeScanIfReady() {
  if (!scanInProgress_) {
    return;
  }

  const int count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING) {
    return;
  }
  if (count == WIFI_SCAN_FAILED) {
    logEvent("ERR", "Scan failed", "WiFi.scanComplete() == WIFI_SCAN_FAILED");
    WiFi.scanDelete();
    scanInProgress_ = false;
    return;
  }

  cachedNetworks_.clear();
  cachedNetworks_.reserve(static_cast<size_t>(count));

  for (int i = 0; i < count; i++) {
    const int rssi = WiFi.RSSI(i);
    if (rssi < config_.minRssi) {
      continue;
    }

    NetworkRecord record;
    record.ssid = WiFi.SSID(i);
    record.bssid = WiFi.BSSIDstr(i);
    record.rssi = rssi;
    record.channel = WiFi.channel(i);
    record.frequencyMHz = channelToFrequencyMHz(WiFi.channel(i));
    record.security = securityText(WiFi.encryptionType(i));
    record.encryption = record.security;
    cachedNetworks_.push_back(record);
  }

  std::sort(cachedNetworks_.begin(), cachedNetworks_.end(),
            [](const NetworkRecord& lhs, const NetworkRecord& rhs) { return lhs.rssi > rhs.rssi; });

  if (cachedNetworks_.size() > config_.maxResults) {
    cachedNetworks_.resize(config_.maxResults);
  }

  WiFi.scanDelete();
  scanInProgress_ = false;
  lastScanFinishedAt_ = millis();

  String details = "raw_count=" + String(count) + ", filtered_count=" + String(cachedNetworks_.size()) +
                   ", min_rssi=" + String(config_.minRssi) + ", max_results=" + String(config_.maxResults);
  logEvent("SCAN", "Scan finished", details);
}

void ScannerServer::handleOptions() {
  logRequest("CORS preflight");
  setCorsHeaders();
  server_.send(204);
  logEvent("RESP", "CORS preflight handled", "status=204");
}

void ScannerServer::handleStatus() {
  logRequest("/status");
  JsonDocument json;
  json["ok"] = true;
  json["device_id"] = deviceId_;
  json["firmware"] = kFirmwareVersion;
  json["scan_network_types"] = kScanNetworkTypes;
  json["in_progress"] = scanInProgress_;
  json["last_command"] = lastCommand_;
  json["last_command_at_ms"] = lastCommandAt_;
  json["last_scan_finished_ms"] = lastScanFinishedAt_;
  json["last_scan_count"] = cachedNetworks_.size();
  json["uptime_ms"] = millis();
  json["ip"] = WiFi.softAPIP().toString();
  sendJson(json);
}

void ScannerServer::handleConfigure() {
  logRequest("/configure");
  JsonDocument json;
  const String body = jsonBody();
  if (deserializeJson(json, body) != DeserializationError::Ok) {
    logEvent("ERR", "Configure rejected", "invalid_json");
    JsonDocument error;
    error["ok"] = false;
    error["error"] = "invalid_json";
    sendJson(error, 400);
    return;
  }

  if (json["interval_ms"].is<int>()) {
    config_.intervalMs = std::max(1000, json["interval_ms"].as<int>());
  }
  if (json["min_rssi"].is<int>()) {
    config_.minRssi = json["min_rssi"].as<int>();
  }
  if (json["max_results"].is<int>()) {
    config_.maxResults = static_cast<uint16_t>(std::max(1, json["max_results"].as<int>()));
  }

  String details = "interval_ms=" + String(config_.intervalMs) + ", min_rssi=" + String(config_.minRssi) +
                   ", max_results=" + String(config_.maxResults);
  logEvent("CFG", "Scanner config updated", details);

  JsonDocument response;
  response["ok"] = true;
  response["interval_ms"] = config_.intervalMs;
  response["min_rssi"] = config_.minRssi;
  response["max_results"] = config_.maxResults;
  sendJson(response);
}

void ScannerServer::handleScanStart() {
  logRequest("/scan/start");
  const bool started = startScan();
  lastCommand_ = "start";
  lastCommandAt_ = millis();

  JsonDocument response;
  response["ok"] = true;
  response["started"] = started;
  response["last_command"] = lastCommand_;
  response["in_progress"] = scanInProgress_;
  sendJson(response);
}

void ScannerServer::handleScanStop() {
  logRequest("/scan/stop");
  WiFi.scanDelete();
  scanInProgress_ = false;
  lastCommand_ = "stop";
  lastCommandAt_ = millis();
  logEvent("SCAN", "Scan stopped", "requested by client");

  JsonDocument response;
  response["ok"] = true;
  response["stopped"] = true;
  response["last_command"] = lastCommand_;
  response["in_progress"] = false;
  sendJson(response);
}

void ScannerServer::handleScanResults() {
  logRequest("/scan/results");
  JsonDocument json;
  json["ok"] = true;
  json["in_progress"] = scanInProgress_;
  json["device_id"] = deviceId_;
  json["firmware"] = kFirmwareVersion;
  json["scan_network_types"] = kScanNetworkTypes;
  json["last_command"] = lastCommand_;
  json["last_command_at_ms"] = lastCommandAt_;
  json["last_scan_finished_ms"] = lastScanFinishedAt_;

  JsonArray networks = json["networks"].to<JsonArray>();
  for (const auto& item : cachedNetworks_) {
    JsonObject network = networks.add<JsonObject>();
    network["ssid"] = item.ssid;
    network["bssid"] = item.bssid;
    network["rssi"] = item.rssi;
    network["channel"] = item.channel;
    network["frequency_mhz"] = item.frequencyMHz;
    network["security"] = item.security;
    network["encryption"] = item.encryption;
  }

  String details = "in_progress=" + String(scanInProgress_ ? "true" : "false") +
                   ", network_count=" + String(cachedNetworks_.size());
  logEvent("SCAN", "Results requested", details);
  sendJson(json);
}

void ScannerServer::handleNotFound() {
  logEvent("WARN", "Unknown endpoint", String(httpMethodToString(server_.method())) + " " + server_.uri());
  JsonDocument json;
  json["ok"] = false;
  json["error"] = "not_found";
  sendJson(json, 404);
}

}  // namespace esp32_mapper_wifi
