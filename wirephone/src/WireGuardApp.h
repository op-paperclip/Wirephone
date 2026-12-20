/*
 * WiPhone Lab - WireGuard application
 *
 * Adds a WireGuard configuration selector to the Tools menu.
 * WireGuard configurations are read from the SD card as .conf files.
 */

#ifndef _WIPHONE_WIREGUARD_APP_H_
#define _WIPHONE_WIREGUARD_APP_H_

#include "../GUI.h"

class WireGuardApp : public WindowedApp, public FocusableApp {
public:
  WireGuardApp(LCD& lcd, ControlState& state, HeaderWidget* header, FooterWidget* footer);
  virtual ~WireGuardApp();

  ActionID_t getId() {
    return GUI_APP_WIREGUARD;
  }

  appEventResult processEvent(EventType event);
  void redrawScreen(bool redrawAll=false);

protected:
  enum AppState {
    MAIN,
    FILE_SELECT
  };

  void createFileMenu();
  void showMainScreen();
  void showFileSelection();
  void connect();
  void disconnect();
  bool loadConfig(const char* filename);

  AppState appState;
  bool screenInited;

  MenuWidget* fileMenu;
  ButtonWidget* fileButton;
  ButtonWidget* connectButton;
  ButtonWidget* disconnectButton;
  LabelWidget* statusLabel;

  char selectedFile[96];
};

#endif
