# AMTIS Hardware Pinout & u-blox M10 SPG 5.00 Reference (TFT-Free)

## 1. Verified Physical Pinout (ESP32-S3 SuperMini — Outer Breadboard Headers)

- **Host Serial Port (Bench):** `COM5` (Native USB CDC/JTAG)
- **GNSS Receiver — SEQURE M10-252** (u-blox M10050, 115,200 baud / 10 Hz factory default, MS621FE BBR cell):
  - `5V` (Pad `V`, Red) -> `5V` (VBUS)
  - `GND` (Pad `G`, Black) -> `GND`
  - `TX` (Pad `T`, Green) -> `GPIO 1` (`UART1 RX1`)
  - `RX` (Pad `R`, Blue) -> `GPIO 2` (`UART1 TX1`)
  - `C / D` (Pins 5 & 6) -> Unconnected (no compass, no level shifter)
- **MicroSD Breakout (Road Rev B — `SPI2_HOST` / FSPI @ 20 MHz, reserved):**
  - `VCC` -> `5V` (module onboard 3.3V LDO), `GND` -> `GND`
  - `SCK` -> `GPIO 4`, `MOSI` -> `GPIO 5`, `MISO` -> `GPIO 6`, `CS` -> `GPIO 7`
- **Onboard Status LED:** WS2812B RGB NeoPixel (`PIN_STATUS_LED` macro in `include/board_pins.h`, verify `GPIO 48` on bench).
- **TFT Display:** Explicitly removed from design.

## 2. u-blox M10 SPG 5.00 `UBX-CFG-VALSET` (`Class 0x06, ID 0x8A`)
- **Layers Byte:** `0x03` (`RAM | BBR`). **NEVER** set Flash bit (`0x04`) — M10050 has no internal Flash.
- **Forbidden Legacy Commands:** Never emit `UBX-CFG-PRT`, `UBX-CFG-RATE`, `UBX-CFG-NAV5`, or `UBX-CFG-MSG`.

| Parameter | UBX Key Name | Key ID (Hex) | Type / Size | AMTIS Target |
| :--- | :--- | :--- | :--- | :--- |
| Dynamic Model | `CFG-NAVSPG-DYNMODEL` | `0x20110021` | `E1` (1 B) | `4` (`AUTOMOT`) |
| Measurement Rate | `CFG-RATE-MEAS` | `0x30210001` | `U2` (2 B) | `100` (100 ms = 10 Hz) |
| Navigation Ratio | `CFG-RATE-NAV` | `0x30210002` | `U2` (2 B) | `1` (1 meas/nav) |
| UART1 Baud Rate | `CFG-UART1-BAUDRATE` | `0x40520001` | `U4` (4 B) | `115200` (`0x0001C200`) |
| UART1 UBX Output | `CFG-UART1OUTPROT-UBX` | `0x10740001` | `L` (1 B) | `1` (Enabled) |
| UART1 NMEA Output | `CFG-UART1OUTPROT-NMEA` | `0x10740002` | `L` (1 B) | `0` (Disabled) |
| NAV-PVT on UART1 | `CFG-MSGOUT-UBX_NAV_PVT_UART1` | `0x20910007` | `U1` (1 B) | `1` (Every nav epoch) |

## 3. UBX-NAV-PVT (`Class 0x01, ID 0x07`, 92-Byte Payload) Key Offsets
- `0..3` (`U4` `iTOW`), `4..5` (`U2` `year`), `6` (`U1` `month`), `7` (`U1` `day`), `8` (`U1` `hour`), `9` (`U1` `min`), `10` (`U1` `sec`), `11` (`X1` `valid`), `16..19` (`I4` `nano`)
- `20` (`U1` `fixType`: 0=NoFix, 2=2D, 3=3D), `21` (`X1` `flags`: Bit0=`gnssFixOK`, Bit1=`diffSoln`, Bit5=`headVehValid`), `23` (`U1` `numSV`)
- `24..27` (`I4` `lon` deg*1e7), `28..31` (`I4` `lat` deg*1e7), `36..39` (`I4` `hMSL` mm)
- `40..43` (`U4` `hAcc` mm -> divide by 10, saturate to `uint16_t` cm)
- `60..63` (`I4` `gSpeed` mm/s -> clamp >=0, divide by 10, saturate to `uint16_t` cm/s)
- `64..67` (`I4` `headMot` deg*1e5 -> normalize 0..35999 cdeg)
- `76..77` (`U2` `pDOP` * 0.01 -> store directly as `pdop_c`)
- **Checksum:** 8-bit Fletcher (`CK_A`, `CK_B`) computed over `Class`, `ID`, `Length (2B LE)`, and `Payload`.
