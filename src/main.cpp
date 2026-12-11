#include <Arduino.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <time.h>

#include "AppConfig.h"
#include "AppDataWorker.h"
#include "AppShell.h"
#include "BambuApp.h"
#include "BambuCloudClient.h"
#include "BambuConfig.h"
#include "BambuConfigStore.h"
#include "BambuMqttService.h"
#include "ConfigStore.h"
#include "DeviceInfoApp.h"
#include "DeviceLayer.h"
#include "HomeAssistantConfig.h"
#include "HomeAssistantConfigStore.h"
#include "IntegrationConfigPortal.h"
#include "NetworkArbiter.h"
#include "ProvisioningService.h"
#include "StockApp.h"
#include "WeatherApp.h"

namespace {
AppConfig appConfig;
HomeAssistantConfig homeAssistantConfig;
BambuConfig bambuConfig;
ConfigStore configStore;
HomeAssistantConfigStore homeAssistantConfigStore;
BambuConfigStore bambuConfigStore;
ProvisioningService provisioning;
IntegrationConfigPortal integrationConfigPortal;
BambuCloudClient bambuCloudClient;
BambuMqttService bambuMqttService;
DeviceLayer device;
AppDataWorker appDataWorker;
StockApp stockApp(device);
WeatherApp weatherApp(device, appDataWorker);
BambuApp bambuApp(device, bambuMqttService);
DeviceInfoApp deviceInfoApp(device);
AppManager appManager({&weatherApp, &stockApp, &bambuApp, &deviceInfoApp});
bool appReady = false;
uint32_t nextResourceLogMs = 0;

void startChinaTimeSync() { configTzTime("CST-8", "ntp.aliyun.com", "pool.ntp.org", "time.nist.gov"); }

void logNetworkConfig() {
  const String ip = WiFi.localIP().toString();
  const String mask = WiFi.subnetMask().toString();
  const String gateway = WiFi.gatewayIP().toString();
  const String dns1 = WiFi.dnsIP(0).toString();
  const String dns2 = WiFi.dnsIP(1).toString();
  const String bssid = WiFi.BSSIDstr();
  Serial.printf(
      "[netcfg] ip=%s mask=%s gateway=%s dns1=%s dns2=%s bssid=%s ch=%d wifi=%d\n",
      ip.c_str(), mask.c_str(), gateway.c_str(), dns1.c_str(), dns2.c_str(), bssid.c_str(),
      static_cast<int>(WiFi.channel()), static_cast<int>(WiFi.status()));
}

const char* appName(AppId id) {
  switch (id) {
    case AppId::MENU: return "MENU";
    case AppId::STOCK: return "STOCK";
    case AppId::WEATHER: return "WEATHER";
    case AppId::BAMBU: return "BAMBU";
    case AppId::HOME_ASSISTANT: return "HOME_ASSISTANT";
    case AppId::DEVICE_INFO: return "DEVICE_INFO";
  }
  return "UNKNOWN";
}

void logResourceSnapshot(uint32_t nowMs) {
  Serial.printf("[sys] app=%s page=%u heap_free=%u heap_min=%u psram_free=%u psram_total=%u main_stack_hwm=%u\n",
                appName(appManager.activeAppId()), static_cast<unsigned>(appManager.activePageIndex()),
                static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMinFreeHeap()),
                static_cast<unsigned>(ESP.getFreePsram()), static_cast<unsigned>(ESP.getPsramSize()),
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  nextResourceLogMs = nowMs + 60000U;
}
}  // namespace

void setup() {
  Serial.begin(115200);
  delay(50);
  Serial.println("[boot] T-Display GP starting");
  device.begin();
  configStore.load(appConfig);
  homeAssistantConfigStore.load(homeAssistantConfig);
  bambuConfigStore.load(bambuConfig);
  Serial.println("[boot] provisioning start");
  if (!provisioning.ensureConnected(appConfig)) {
    Serial.println("Provisioning failed; restarting");
    delay(1000);
    ESP.restart();
    return;
  }
  Serial.println("[boot] provisioning complete; starting shared services");
  logNetworkConfig();
  startChinaTimeSync();
  provisioning.beginWebPortal(appConfig);
  if (!sharedNetworkArbiter().begin()) {
    Serial.println("Network arbiter failed to start");
    return;
  }
  if (!appDataWorker.begin()) {
    Serial.println("App-data worker failed to start");
    return;
  }
  if (!bambuMqttService.begin(bambuConfig, bambuConfigStore)) {
    Serial.println("Bambu MQTT service failed to start");
    return;
  }
  integrationConfigPortal.begin(homeAssistantConfig, bambuCloudClient, bambuMqttService, appConfig,
                                configStore);
  if (!stockApp.begin(appConfig)) { Serial.println("Stock app failed to start"); return; }
  if (!weatherApp.begin(appConfig)) { Serial.println("Weather app failed to start"); return; }
  if (!bambuApp.begin()) { Serial.println("Bambu app failed to start"); return; }
  if (!deviceInfoApp.begin()) { Serial.println("Device info app failed to start"); return; }
  if (!appManager.begin()) { Serial.println("App manager failed to start"); return; }
  appReady = true;
  Serial.println("[boot] direct-page loop ready");
  logResourceSnapshot(millis());
}

void loop() {
  provisioning.process();
  integrationConfigPortal.process();
  if (!appReady) { delay(1); return; }
  const uint32_t nowMs = millis();
  // Weather fetch/retry runs in the background regardless of the active page,
  // so leaving the weather page never silences its refresh cadence.
  weatherApp.tickBackground(nowMs);
  // Stock quotes/intraday run in the background too: one-shot overview
  // failures retry on the market-status cadence even when another page shows.
  stockApp.tickBackground(nowMs);
  appManager.onInput(device.pollButtons(nowMs));
  appManager.tick(nowMs);
  appManager.render();
  if (static_cast<int32_t>(nowMs - nextResourceLogMs) >= 0) logResourceSnapshot(nowMs);
  delay(1);
}
