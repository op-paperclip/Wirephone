/*
 * WiPhone Lab - WireGuard application
 *
 * WireGuard configurations are read from the SD card as .conf files.
 * The WireGuard-ESP32 library is required:
 * https://github.com/ciniml/WireGuard-ESP32-Arduino
 */

#include "WireGuardApp.h"

#include <WireGuard-ESP32.h>
#include <SD.h>
#include <WiFi.h>
#include <string.h>

static WireGuard wireguard;
static bool wireguardConnected = false;

static char wgPrivateKey[96];
static char wgPublicKey[96];
static char wgEndpoint[128];
static char wgLocalAddress[64];
static uint16_t wgEndpointPort = 0;

static char selectedWireGuardFile[96] = "";

static void copyWireGuardValue(char* dst, size_t dstSize, const String& value) {
  if (dstSize == 0) {
    return;
  }
  strncpy(dst, value.c_str(), dstSize - 1);
  dst[dstSize - 1] = '\0';
}

static bool isWireGuardConfigFile(const char* name) {
  if (name == NULL) {
    return false;
  }

  const char* dot = strrchr(name, '.');
  if (dot == NULL) {
    return false;
  }

  return strcasecmp(dot, ".conf") == 0;
}

WireGuardApp::WireGuardApp(
    LCD& lcd, ControlState& state, HeaderWidget* header, FooterWidget* footer)
    : WindowedApp(lcd, state, header, footer),
      FocusableApp(3) {

  log_d("create WireGuardApp");

  appState = MAIN;
  screenInited = false;
  fileMenu = NULL;
  fileButton = NULL;
  connectButton = NULL;
  disconnectButton = NULL;
  statusLabel = NULL;

  selectedFile[0] = '\0';
  if (selectedWireGuardFile[0] != '\0') {
    snprintf(selectedFile, sizeof(selectedFile), "/%s", selectedWireGuardFile);
  }

  header->setTitle("Wireguard");
  footer->setButtons("Select", "Back");

  uint16_t yOff = header->height() + 5;
  const uint16_t spacing = 6;
  const uint16_t buttonWidth = (lcd.width() - spacing) / 2;

  fileButton = new ButtonWidget(2, yOff, "Select config", lcd.width() - 4, 35);
  yOff += fileButton->height() + spacing;

  connectButton = new ButtonWidget(2, yOff, "CONNECT", buttonWidth, 35);
  disconnectButton = new ButtonWidget(
      2 + buttonWidth + spacing, yOff, "DISCONNECT", buttonWidth, 35);
  yOff += connectButton->height() + spacing;

  statusLabel = new LabelWidget(
      2, yOff, lcd.width() - 4, 35,
      wireguardConnected ? "Status: Connected" : "Status: Disconnected",
      WP_ACCENT_1, WP_COLOR_1, fonts[AKROBAT_BOLD_18],
      LabelWidget::LEFT_TO_RIGHT, 8);

  if (selectedWireGuardFile[0] != '\0') {
    fileButton->setText(selectedWireGuardFile);
  }

  addFocusableWidget(fileButton);
  addFocusableWidget(connectButton);
  addFocusableWidget(disconnectButton);
  setFocus(fileButton);

  createFileMenu();
}

WireGuardApp::~WireGuardApp() {
  log_d("destroy WireGuardApp");

  delete fileMenu;
  delete fileButton;
  delete connectButton;
  delete disconnectButton;
  delete statusLabel;
}

void WireGuardApp::createFileMenu() {
  if (fileMenu != NULL) {
    delete fileMenu;
  }

  fileMenu = new MenuWidget(
      0, header->height(), lcd.width(),
      lcd.height() - header->height() - footer->height(),
      "No WireGuard .conf files",
      fonts[AKROBAT_EXTRABOLD_22], 7);

  fileMenu->setStyle(
      MenuWidget::DEFAULT_STYLE, WP_COLOR_0, WP_COLOR_1,
      WP_COLOR_1, WP_ACCENT_1);

  File root = SD.open("/");
  if (!root) {
    return;
  }

  uint32_t key = 1;
  File entry = root.openNextFile();

  while (entry) {
    if (!entry.isDirectory() && isWireGuardConfigFile(entry.name())) {
      fileMenu->addOption(entry.name(), key++);
    }

    entry.close();
    entry = root.openNextFile();
  }

  root.close();
}

void WireGuardApp::showMainScreen() {
  appState = MAIN;

  deactivateFocusable();
  fileButton->activate();
  connectButton->activate();
  disconnectButton->activate();
  setFocus(fileButton);

  header->setTitle("Wireguard");
  footer->setButtons("Select", "Back");

  screenInited = false;
}

void WireGuardApp::showFileSelection() {
  appState = FILE_SELECT;

  deactivateFocusable();
  fileMenu->activate();
  setFocus(fileMenu);

  header->setTitle("Wireguard config");
  footer->setButtons("Select", "Back");

  screenInited = false;
}

bool WireGuardApp::loadConfig(const char* filename) {
  if (filename == NULL || filename[0] == '\0') {
    return false;
  }

  File file = SD.open(filename, FILE_READ);
  if (!file) {
    log_e("WireGuard: cannot open config: %s", filename);
    return false;
  }

  wgPrivateKey[0] = '\0';
  wgPublicKey[0] = '\0';
  wgEndpoint[0] = '\0';
  wgLocalAddress[0] = '\0';
  wgEndpointPort = 0;

  String section;

  while (file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();

    if (line.length() == 0) {
      continue;
    }

    if (line.startsWith("#") || line.startsWith(";")) {
      continue;
    }

    int comment = line.indexOf('#');
    if (comment >= 0) {
      line = line.substring(0, comment);
      line.trim();
    }

    if (line.startsWith("[") && line.endsWith("]")) {
      section = line.substring(1, line.length() - 1);
      section.trim();
      continue;
    }

    int equals = line.indexOf('=');
    if (equals < 0) {
      continue;
    }

    String key = line.substring(0, equals);
    String value = line.substring(equals + 1);
    key.trim();
    value.trim();

    if (section.equalsIgnoreCase("Interface")) {
      if (key.equalsIgnoreCase("PrivateKey")) {
        copyWireGuardValue(wgPrivateKey, sizeof(wgPrivateKey), value);
      } else if (key.equalsIgnoreCase("Address")) {
        copyWireGuardValue(wgLocalAddress, sizeof(wgLocalAddress), value);
      }
    } else if (section.equalsIgnoreCase("Peer")) {
      if (key.equalsIgnoreCase("PublicKey")) {
        copyWireGuardValue(wgPublicKey, sizeof(wgPublicKey), value);
      } else if (key.equalsIgnoreCase("Endpoint")) {
        copyWireGuardValue(wgEndpoint, sizeof(wgEndpoint), value);
      }
    }
  }

  file.close();

  if (wgPrivateKey[0] == '\0' ||
      wgPublicKey[0] == '\0' ||
      wgEndpoint[0] == '\0' ||
      wgLocalAddress[0] == '\0') {
    log_e("WireGuard: incomplete config: %s", filename);
    return false;
  }

  String address = String(wgLocalAddress);
  int slash = address.indexOf('/');
  String localIpString = (slash >= 0) ? address.substring(0, slash) : address;
  localIpString.trim();

  IPAddress localIP;
  if (!localIP.fromString(localIpString)) {
    log_e("WireGuard: invalid local Address: %s", localIpString.c_str());
    return false;
  }

  String endpoint = String(wgEndpoint);
  int colon = endpoint.lastIndexOf(':');
  if (colon <= 0 || colon >= (int)endpoint.length() - 1) {
    log_e("WireGuard: invalid Endpoint: %s", endpoint.c_str());
    return false;
  }

  String endpointHost = endpoint.substring(0, colon);
  String endpointPort = endpoint.substring(colon + 1);
  endpointHost.trim();
  endpointPort.trim();

  long port = endpointPort.toInt();
  if (port < 1 || port > 65535) {
    log_e("WireGuard: invalid endpoint port: %ld", port);
    return false;
  }

  wgEndpointPort = (uint16_t)port;

  /*
   * WireGuard-ESP32 uses the configured [Interface] Address as the
   * tunnel address. The simplified begin() overload uses the /32
   * interface subnet expected by a typical client configuration.
   *
   * AllowedIPs is handled by the WireGuard library's peer setup.
   * DNS is intentionally not changed here; the WiPhone's existing
   * network configuration remains responsible for DNS.
   */
  bool result = wireguard.begin(
      localIP,
      wgPrivateKey,
      endpointHost.c_str(),
      wgPublicKey,
      wgEndpointPort);

  if (!result) {
    log_e("WireGuard: begin() failed");
    wgEndpointPort = 0;
    return false;
  }

  return true;
}

void WireGuardApp::connect() {
  if (selectedWireGuardFile[0] == '\0') {
    statusLabel->setText("Status: Select a config first");
    return;
  }

  if (!WiFi.isConnected()) {
    statusLabel->setText("Status: WiFi not connected");
    return;
  }

  if (wireguardConnected) {
    statusLabel->setText("Status: Connected");
    return;
  }

  statusLabel->setText("Status: Connecting...");
  screenInited = false;

  if (loadConfig(selectedFile)) {
    wireguardConnected = true;
    statusLabel->setText("Status: Connected");
  } else {
    wireguardConnected = false;
    statusLabel->setText("Status: Connection failed");
  }
}

void WireGuardApp::disconnect() {
  if (wireguardConnected || wireguard.is_initialized()) {
    wireguard.end();
  }

  wireguardConnected = false;
  statusLabel->setText("Status: Disconnected");
  screenInited = false;
}

appEventResult WireGuardApp::processEvent(EventType event) {
  if (appState == FILE_SELECT) {
    if (LOGIC_BUTTON_BACK(event)) {
      showMainScreen();
      return REDRAW_ALL;
    }

    if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
      fileMenu->processEvent(event);
      return REDRAW_ALL;
    }

    if (LOGIC_BUTTON_OK(event) || event == WIPHONE_KEY_SELECT) {
      fileMenu->processEvent(event);
      const char* title = fileMenu->readChosenTitle();

      if (title != NULL) {
        if (title != NULL) {
          strncpy(selectedWireGuardFile, title,
                  sizeof(selectedWireGuardFile) - 1);
          selectedWireGuardFile[sizeof(selectedWireGuardFile) - 1] = '\0';

          snprintf(selectedFile, sizeof(selectedFile), "/%s",
                   selectedWireGuardFile);

          fileButton->setText(selectedWireGuardFile);
          showMainScreen();
        }
      }

      return REDRAW_ALL;
    }

    fileMenu->processEvent(event);
    return REDRAW_ALL;
  }

  if (LOGIC_BUTTON_BACK(event)) {
    return EXIT_APP;
  }

  FocusableWidget* focusedWidget = getFocused();

  if (event == WIPHONE_KEY_UP || event == WIPHONE_KEY_DOWN) {
    nextFocus(event == WIPHONE_KEY_DOWN);
  } else if (LOGIC_BUTTON_OK(event)) {
    if (focusedWidget == fileButton) {
      createFileMenu();
      showFileSelection();
    } else if (focusedWidget == connectButton) {
      connect();
    } else if (focusedWidget == disconnectButton) {
      disconnect();
    }
  } else {
    if (focusedWidget != NULL) {
      focusedWidget->processEvent(event);
    }
  }

  return REDRAW_ALL;
}

void WireGuardApp::redrawScreen(bool redrawAll) {
  if (appState == FILE_SELECT) {
    ((GUIWidget*) fileMenu)->redraw(lcd);
    return;
  }

  if (!screenInited || redrawAll) {
    lcd.fillRect(
        0, header->height(),
        lcd.width(),
        lcd.height() - header->height() - footer->height(),
        WP_COLOR_1);
  }

  ((GUIWidget*) fileButton)->redraw(lcd);
  ((GUIWidget*) connectButton)->redraw(lcd);
  ((GUIWidget*) disconnectButton)->redraw(lcd);
  ((GUIWidget*) statusLabel)->redraw(lcd);

  screenInited = true;
}
