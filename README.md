# Wirephone

A firmware fork of [mulfyx/wiphone-lab](https://github.com/mulfyx/wiphone-lab) with an integrated WireGuard menu and an Asterisk-based VoIP setup.

The video below demonstrates the WireGuard menu:

https://github.com/user-attachments/assets/592ba5c7-cf4c-43ab-9b38-6ea0baff43dd


## Features

- WireGuard configuration menu under **Tools**, directly below **System Benchmark**.
- Select and connect to WireGuard configuration files stored on the SD card.
- Designed to work with an Asterisk server that connects to a router (for example, a FRITZ!Box) as an IP phone.

## WireGuard

### Requirements

The following additional Arduino library is required:

- **WireGuard-ESP32**, version **0.1.5**  
  https://github.com/ciniml/WireGuard-ESP32-Arduino

Install the library in the Arduino IDE using:

**Sketch → Include Library → Add .ZIP Library**

The WiPhone project remains pinned to **Arduino-ESP32 1.0.5**, as described in the upstream [wiphone-lab project](https://github.com/mulfyx/wiphone-lab).

### Configuration and use

1. Copy one or more WireGuard `.conf` files to the root directory of the WiPhone's SD card.
2. On the WiPhone, open **Tools → Wireguard**.
3. Select the desired `.conf` file.
4. Press **CONNECT** or **DISCONNECT** to control the connection.

The parser reads the following entries:

| Section | Configuration entry |
| --- | --- |
| `[Interface]` | `PrivateKey` |
| `[Interface]` | `Address` |
| `[Peer]` | `PublicKey` |
| `[Peer]` | `Endpoint` |

See [`wg2.conf_example`](wg2.conf_example) for an example configuration.

### Current integration limitations

The WireGuard-ESP32 Arduino wrapper used by this integration does not expose DNS or `PresharedKey` configuration through its public `begin()` API. DNS is therefore handled by the existing WiPhone network configuration, and `PresharedKey` is not supported by this initial integration.

## Asterisk server

The Asterisk server setup has been tested with Docker using the following image:

- [andrius/asterisk on Docker Hub](https://hub.docker.com/r/andrius/asterisk)

Example configuration files are provided in the [`SIP-Server config files`](SIP-Server%20config%20files/) directory. Replace the placeholders in those files with the values for your setup.

In this setup, the WiPhone connects to the Asterisk server. Asterisk then connects to the router (in the documented example, a FRITZ!Box) as an **IP phone**.

## Quick start: flash the firmware

Flash `wirephone.bin` to the WiPhone.

### Linux

```bash
python3 ~/.arduino15/packages/esp32/tools/esptool_py/4.5.1/esptool.py \
  --chip esp32 \
  --port /dev/ttyUSB0 \
  --baud 460800 \
  write_flash 0x0 wirephone.bin
```

### Windows

```powershell
esptool.exe --chip esp32 --port COM3 --baud 460800 write_flash 0x0 wirephone.bin
```

Replace `/dev/ttyUSB0` on Linux or `COM3` on Windows with the serial port used by your device.
