#include "scanner_server.h"

namespace {
esp32_mapper_wifi::ScannerServer scannerServer;
}

void setup() {
  scannerServer.begin();
}

void loop() {
  scannerServer.loop();
}