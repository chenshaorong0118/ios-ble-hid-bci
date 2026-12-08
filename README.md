# ios-ble-hid-bci

[English](README.md) | [简体中文](README.zh-CN.md)

> **Part of `iHIDCore`** — *Open-source HID capabilities for Apple devices.*

**Bidirectional Apple Brain-Computer Interface (BCI) HID (`Usage Page 0x60`) on an off-the-shelf ESP32-S3 over standard BLE HID — zero MFi required, zero jailbreak, 0–4 ms host-to-device UI scan state feedback (`selectedItem`, `numberOfItems`, `seed`, `itemControlType`), direct index-based UI item selection, and 1D/2D/3D pointer control.**

> Real-device verified on an unjailbroken **iPhone 17 Pro (iOS 27)** with **ESP32-S3-PICO-1** (`NimBLE-Arduino 2.5.1`, `esp32:esp32 3.3.12`).

---

## Real-Device Verification (Zero MFi!)

When an ESP32-S3 advertises Apple's official 107-byte **BCI HID Report Descriptor (`Usage Page 0x60`)** over standard encrypted BLE HOGP:
1. Pairing on iPhone prompts a native confirmation dialog — tapping **OK** immediately activates iOS BCI Switch Control mode without manually digging into Accessibility settings.
2. iOS automatically subscribes to all 4 BCI Input Reports (`subs=[1,1,1,1]`) and immediately begins pushing **6-byte `Output Report ID 4` (`BCIOutputScanInfoReport`)** back to the ESP32 whenever focus moves or UI context changes (**0–4 ms** latency; `outRx=73` reports verified with 0 drops).

<p align="center">
  <img src="assets/bci-scan-verified.png" alt="iPhone 17 Pro connected to ESP32-BCI-PoC showing Switch Control menu with item 1 (Recipes) focused" width="320" />
</p>

### Exact 1:1 Correspondence Between Screen & Wire Log
In the capture above, the highlighted bottom row of the Switch Control menu contains **5 items**: `0: Shortcuts`, **`1: Recipes` (white focus ring)**, `2: Apple Watch Mirroring`, `3: Escape`, `4: Page Indicator`.

The exact raw BLE Output Report received on the ESP32 at that moment:
```text
[BCI<-iOS] OUT ID4 len=6 hex=01 05 A4 00 00 00 | sel=1 num=5 seed=164 ctrlType=0 lat=0.000s
```
- `sel=1` → matches focused item `1: Recipes`
- `num=5` → matches the 5 items in the active scan ring
- `seed=164` → changes every time the scan group/page transitions (real-time UI state change probe)
- `ctrlType=0` → discrete item (`1` indicates continuous controls such as scroll views/sliders)

Sending `i 3` (`Report ID 4 Input`, `itemIndex=3`) directly activates `3: Escape`, closing the menu and returning `OUT ID4` to the underlying Bluetooth settings ring (`sel=0, num=3, seed=5`). Sending `p 40 40` (`Report ID 3`, 2D pointer with `z=-128`) immediately switches iOS out of discrete scanning (`num=0`).

---

## Architecture: Bidirectional HID `0x60`

```mermaid
sequenceDiagram
    participant ESP as ESP32-S3 (BLE HID 0x60)
    participant iOS as iPhone / iPad (iOS Switch Control)
    ESP->>iOS: Input ID 2 (32 Buttons: Select / Next / Prev / Menu)
    ESP->>iOS: Input ID 4 (Direct Item Selection: itemIndex 0..255)
    ESP->>iOS: Input ID 3 (1D Gliding / 2D Pointer / 3D Spatial, -128=absent)
    ESP->>iOS: Input ID 1 (Signal Quality: button_id, strength 0..255)
    iOS-->>ESP: Output ID 4 (6 B: selectedItem, numberOfItems, seed, ctrlType, latency)
```

### Report Summary (Apple Official 107-Byte Descriptor)

| Report ID | Direction | Size | Purpose | Real-Device Verified |
| :---: | :--- | :---: | :--- | :---: |
| **1** | ESP32 → iOS | 2 B | Signal Quality (`button_id`, `strength 0..255`) | `rc=0`, subscribed |
| **2** | ESP32 → iOS | 4 B | 32 BCI Buttons bitmask (default bound: `0=Select`, `1=Next`, `2=Prev`, `3=Menu`) | Verified (`b 1` steps focus) |
| **3** | ESP32 → iOS | 3 B | Pointer `x, y, z` (`-127..127`; `-128` marks axis absent for 1D/2D/3D) | Verified (`p 40 40` triggers `num=0` pointer mode) |
| **4 (In)** | ESP32 → iOS | 1 B | Direct Item Selection (`itemIndex 0..255`) | Verified (`i 0..3` drills into menus & triggers `Escape`) |
| **4 (Out)** | **iOS → ESP32** | **6 B** | `BCIOutputScanInfoReport` (`sel`, `num`, `seed`, `ctrlType`, `latInt`, `latFrac`) | **Verified (73 reports, 0–4 ms)** |

---

## Quick Start (ESP32-S3)

### Requirements
- ESP32-S3 board (tested on ESP32-S3-PICO-1, 8 MB Flash / 8 MB OPI PSRAM)
- `arduino-cli` with `esp32:esp32` (`3.3.12`) and `NimBLE-Arduino` (`2.5.1`)

### Build & Flash

```bash
FQBN="esp32:esp32:esp32s3:USBMode=default,CDCOnBoot=cdc,FlashSize=8M,PSRAM=opi,PartitionScheme=default_8MB"
arduino-cli compile -b "$FQBN" firmware/ios_ble_hid_bci
arduino-cli upload  -b "$FQBN" -p <PORT> firmware/ios_ble_hid_bci
```

### Usage
1. Pair **`iHIDCore-BCI`** in iPhone **Settings › Bluetooth** and accept the BCI prompt.
2. Open the USB CDC serial console (`115200` baud) — incoming `OUT ID4` packets print automatically as UI focus changes.
3. Available serial commands:
   - `s` — Show BLE connection, encryption, all 4 Input subscription flags, and `outRx` count
   - `b <0..31>` — Click BCI button (`0=Select`, `1=Next`, `2=Prev`, `3=Menu`; additional actions can be bound in *Settings › Accessibility › Switch Control › Switches*)
   - `i <0..255>` — Direct item selection by index (`Report ID 4 Input`)
   - `p <dx> <dy>` — 2D relative pointer (`z=-128`)
   - `p1 <dx>` — 1D gliding cursor (`y=z=-128`)
   - `q [id] [pct]` — Send Signal Quality report (`0..100%`)

---

## Honest Scope & Known Limitations
- **Not a full Accessibility Tree**: `BCIOutputScanInfoReport` provides `selectedItem`, `numberOfItems`, `seed`, `itemControlType`, and latency — it does **not** expose element text labels or screen coordinates. Software keyboard keys are zeroed out by iOS for privacy.
- **Best suited for**: Real-time UI state-change detection (`seed` / `num`), BCI hardware prototyping without MFi, and research into accessibility-native assistive interfaces. For general coordinate tapping without onscreen scanning overlays, see [`ios-ble-hid-multitouch`](https://github.com/chenshaorong0118/ios-ble-hid-multitouch).
- **Hardware identifiers & certification**: Uses the `pid.codes` test-only PnP ID (`0x1209:0x0001`) strictly for prototyping. Commercial hardware must obtain its own VID/PID and complete Bluetooth SIG Qualification and applicable regulatory certifications.

---

## iHIDCore Family

| Repository | Capability | HID Usage Page / Transport | Status |
| :--- | :--- | :--- | :--- |
| **[ios-ble-hid-bci](https://github.com/chenshaorong0118/ios-ble-hid-bci)** | Bidirectional Apple BCI UI scan feedback & index selection | `0x60` BCI (BLE / USB-compatible) | Available |
| **[ios-ble-hid-multitouch](https://github.com/chenshaorong0118/ios-ble-hid-multitouch)** | 5-finger absolute multi-touch & 4-orientation mapping | `0x0D` Digitizer + `0x0C` Consumer (BLE / USB-compatible) | Available |
| **[ios-ble-hid-unicode](https://github.com/chenshaorong0118/ios-ble-hid-unicode)** | Direct UTF-16LE Unicode & Emoji input (~184 chars/s) | `0x10` Unicode (BLE / USB-compatible) | Available |
| **[ios-ble-ancs](https://github.com/chenshaorong0118/ios-ble-ancs)** | ANCS notification/OTP/call client + HID `0x10` coexistence | BLE ANCS + `0x10` Unicode | Available |
| `ios-ble-hid-braille` | VoiceOver Braille display feedback *(research)* | `0x41` Braille | Planned |
| **[ios-ble-hid-telephony](https://github.com/chenshaorong0118/ios-ble-hid-telephony)** | Telephony & Consumer system control matrix | `0x0B` Telephony + `0x0C` Consumer (BLE / USB-compatible) | Available |

---

## License & Commercial Use

This project is licensed under **[GNU AGPL-3.0-or-later](LICENSE)**, with **commercial licensing available separately**:

- **Open Source (`AGPL-3.0-or-later`)**: Free for personal study, local private modification, and AGPL-3.0-compatible open-source projects. Distributing modified firmware or operating a modified version over a network for users (AGPL Section 13) triggers corresponding source-code obligations under AGPL-3.0. Merely communicating with other applications over the standard HID protocol does not by itself make them AGPL derivative works.
- **Commercial Licensing**: If you wish to incorporate this firmware/code into closed-source hardware, proprietary firmware, or commercial products without AGPL-3.0 obligations, please contact the author (`@chenshaorong0118`) for a separate commercial license.
