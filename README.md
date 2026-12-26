# Voltra Remote

A dedicated Bluetooth remote for the **Beyond Power Voltra I**, built on the
[Waveshare ESP32-S3-Knob-Touch-LCD-1.8](https://www.waveshare.com/wiki/ESP32-S3-Knob-Touch-LCD-1.8):
a round touchscreen with a rotary knob and haptics. Set the weight, load and unload,
and control chains, inverse chains, mountain, and eccentric, without reaching for the
Voltra's screen or your phone.

> **Unofficial.** Voltra Remote is an independent project, not affiliated with or endorsed
> by Beyond Power. It drives the Voltra through a reverse-engineered protocol, and a
> firmware update could change that protocol. Use it at your own risk, and keep clear of
> the cable when loading.

```
            ┌──────────────────────────┐
            │       ᛒ   ▮▮▮ 78%        │   <- Voltra battery; tap: connect menu
            │      Tap to Unload       │
            │                          │
            │          45  lb          │   <- turn: weight · tap: load / unload
            │ (60)                (90) │      hold: auto load
            │                          │   <- presets: tap to send, hold to store
            │  ┌────┐  ┌────┐  ┌────┐  │
            │  │ ⩔  │  │ ⁘  │  │ 8  │  │   <- active accessories either side of
            │  │+25%│  └────┘  │10% │  │      the settings button
            │  └────┘          └────┘  │
            └──────────────────────────┘
```

## Features

- **Weight on the dial.** Turn slowly for 1 lb steps. The default Turbo setting
  adds 5 and 10 lb steps when turning quickly. While loaded the default is
  always 1 lb per detent. Weight changes wait for the device's current weight
  and limit to arrive after connecting.
- **Load, unload and auto load.** Tap the weight to load or unload. Tapping works with the
  cable already pulled out too (the Voltra's direct load): the remote checks where the
  cable is and loads either way. Press and hold it to
  start the Voltra's own auto load: pull the cable out and hold it, and it loads after a
  3-second countdown that the knob shows too.
- **Always in step with the Voltra.** The screen follows what the Voltra reports, so
  changes made on the Voltra itself show up on the knob. The weight is a dim green while
  unloaded and bright green once loaded, and resting between sets still counts as loaded.
  Each load uses the weight displayed when requested. If the device reports
  a different weight, check the value and start a new load.
  After canceling or unloading, wait for confirmation. If STOP UNCONFIRMED
  appears, check the VOLTRA and tap anywhere to retry unloading. The remote
  blocks new loads and edits until it confirms the unloaded mode.
- **Set screen.** During a set, everything else clears away and the set and rep counts
  fill the lower half. Until the first rep, the rep count pulses like the Voltra's.
- **Live weight.** With chains, inverse chains, mountain or eccentric on, the big number
  follows the actual resistance through each rep during a set, as the Voltra's own screen
  does, with the base weight shown above it.
- **Two workout presets.** Hold a side button to save weight, resistance profile,
  modifier amount and eccentric. Tap to recall without loading. Existing weight-only
  presets still work until overwritten. To save plain weight, set the chain and
  eccentric amounts to zero and hold either slot. The slot shows **lb**. Recalling
  it clears chains, inverse chains, Mountain and eccentric without loading.
  The knob converts modifier amounts to the
  current device units, rounding to the nearest whole unit.
- **Display.** By default the backlight dims immediately when VOLTRA reports rest,
  and after 10 seconds on the unloaded home screen. Resuming a set restores
  active brightness. While dimmed and loaded the first turn wakes without
  changing resistance. A single tick signals wake if haptics are enabled.
  Pause for 200 ms after the last dial movement, then turn again to adjust.
  A tap still unloads. Confirmation prompts use full
  brightness. The home screen flags a low knob or device battery at 15% or below.
- **Accessories** with the Voltra's own icons: eccentric, chains, inverse chains and
  mountain. The last three are mutually exclusive, as on the Voltra. Amounts follow the
  Voltra's lb/% setting, with the other unit shown alongside.
- **Status at a glance.** Bluetooth icon (blue when connected), the Voltra's battery, and
  the knob's own battery. A tap gives immediate feedback. A double pulse signals
  confirmation, and a buzz warns about a failed command.

## What you need

- A Beyond Power **Voltra I**. Tested against current firmware, which allows up to 250 lb.
- A **Waveshare ESP32-S3-Knob-Touch-LCD-1.8**.
- A USB-C data cable, and a computer with [PlatformIO](https://platformio.org/) (the
  VS Code extension, or the `pio` command line).
- Optional: a 3D-printed [magnetic backplate](#magnetic-backplate-optional) and three
  20 × 10 × 3 mm magnets.

## Magnetic backplate (optional)

`backplate/` holds a backplate that adds magnets to the back of the knob, so it can be
stuck to a steel surface or a matching magnet:

- `backplate.stl`: ready to print.
- `backplate.scad`: the OpenSCAD source, with every dimension as a named variable at the
  top.

It is a 60.5 mm disc, 2.5 mm thick, with three slots for magnets arranged in a triangle.
Four 4.5 mm holes on a 27.3 mm square line up with the screws on the back of the device,
so they stay reachable with the plate fitted.

**Magnets:** three **20 × 10 × 3 mm rectangular neodymium magnets**, one per slot.

- **Fit:** the slots are 19.5 × 9.7 mm, slightly smaller than the magnets, so they press
  in. If your printer prints tight or loose, adjust `slot_len` and `slot_wid` in the SCAD
  file and re-export the STL.
- **Thickness:** the magnets are 3 mm thick against the plate's 2.5 mm, so they stand
  0.5 mm proud of one face.
- **Polarity:** before pressing them in, check that all three face the same way, so the
  plate pulls evenly against whatever it attaches to.

## Installing

1. Clone this repository and open a terminal in it.
2. Connect the knob over USB-C. The board has two chips behind a USB switch: the ESP32-S3
   shows up as an Espressif USB device (VID:PID `303A:1001`). If you get a CH340 serial
   port instead, flip the USB-C plug over.
3. Build and flash:

   ```bash
   pio run -e remote -t upload
   ```

   The first build downloads the toolchain and libraries, which takes a few minutes.

**Windows:** build from PowerShell or cmd, not Git Bash/MSYS. The toolchain installer
refuses to run under MSYS and leaves the compiler missing, so the build then fails
with `'xtensa-esp32s3-elf-gcc' is not recognized`.

Each build also writes a single flashable image, `.pio/build/remote/firmware.factory.bin`,
which can be written at offset `0x0` with any ESP32 flasher, such as
[ESP Web Flasher](https://espressif.github.io/esptool-js/).

## Using it

**First connection.** Switch the Voltra on and tap the top of the knob's screen (or the
weight, while disconnected) to open the connect menu. Tap your Voltra (`VTR-…`) in the
list. The knob remembers it and reconnects by itself from then on. To disconnect, open
the connect menu again.

**Main screen**

| Do this | To |
|---|---|
| Turn the knob | adjust weight using the configured speed and loaded limit |
| Tap the weight while unloaded | load (also with the cable already pulled out) |
| Tap anywhere while loaded | unload immediately, including over counters or modifier buttons |
| Press and hold the weight | start auto load; tap again to cancel it before it loads |
| Tap a preset | recall saved settings without loading |
| Press and hold a preset | save the weight and modifiers in this slot |
| Tap an accessory bubble | adjust that accessory |
| Tap the five-dot button | open the accessory settings |

Routine weight, workout and cable checks keep the main weight visible.
Tap anywhere while loading to cancel. Auto load shows the full-screen pull
prompt and countdown when VOLTRA reports those stages. If a check times out, the
gesture expires. Check the device before tapping again. CHECK VOLTRA shows
the requested weight alongside the last base weight read from the device.
A delayed read alone cannot identify a particular safety warning.

The load/auto-load target has 15 pixels of extra touch padding on every side.
An amber progress bar confirms an auto-load hold, which stays captured if your
finger drifts. Tap anywhere on the orange auto-load screen to cancel; the original
hold must be released before a new cancel tap is accepted.

**While loaded, every screen touch unloads.** The knob hides presets and
settings until unloaded. Zero modifiers use muted icons.

**Preset labels.** CHN, INV, MTN and ECC identify the active modifiers. A plus
sign after a curve means eccentric is active too. An lb slot recalls plain
weight and clears modifiers. A legacy WT slot changes weight only. After saving
a new profile in that slot it uses the new behavior. The knob checks the base
weight, both curve flags and both amounts before reporting profile success.

### Settings and options

Open the five-dot button, then **OPTIONS**. Tap a row and turn the dial to
change it. SAVE keeps the settings across reboots. CANCEL discards the edits.

| Tab | Controls |
| --- | --- |
| Light | Rest delay (Now, 5, 10, 30 seconds or Off), unloaded idle delay (5, 10, 15, 30, 60 seconds or Off), dim brightness (5–50%), active brightness (50–100%) and first tap on the dimmed, unloaded screen (Act or Wake only). Brightness previews briefly while editing. |
| Dial | Fine (1 lb), Normal (1/5 lb) or Turbo (1/5/10 lb). Loaded can lock the dial, restrict it to 1 lb steps or follow normal speed. Set haptics to Off, Light or Strong and optionally reverse direction. |
| Device | Tap the build date to cycle through the remote firmware version and the VOLTRA firmware version if available as readable text. Check connection and both batteries. Tap the numbered command row to cycle through the last four events. Reset options then SAVE restores defaults without changing presets. |

Default brightness is 100% active and 15% dim. First tap defaults to Act.
The loaded dial defaults to 1 lb, haptics to Strong and direction to Normal.

**Accessory settings.** Four bubbles: Eccentric, Chains, Mountain and Inverse. Tap one
and turn the knob to set its amount, then tap Done. Dialling an amount into Chains,
Mountain or Inverse switches the Voltra to that style and turns the other two off. The
five-dot button turns green while any accessory is on.

**Quick adjustment.** From Home, tap the chains chip to use a signed dial: positive
values select Chains, negative values select Inverse Chains. The **MOUNTAIN ON/OFF**
button switches to Mountain while preserving the amount, then restores the previous
Chains/Inverse direction when switched off. Mountain's dial stops at zero. Switch
profiles while connected and unloaded; the button shows a hint when unavailable.
**RESET** on either the chains/Mountain or eccentric adjustment screen sets that
accessory's amount to zero without changing the base weight. **DONE** returns to the
previous screen. These edits use the same debounced device updates as the dial.


## Troubleshooting

- **The Voltra doesn't appear in the connect menu.** Make sure it is switched on, and
  close the Beyond+ app on your phone if it is connected: the Voltra may not advertise
  while another app holds the connection.
- **Turning the knob does nothing, or double-counts.** Build with `-DKNOB_QUADRATURE=1`
  in `platformio.ini`. If it counts backwards, add `-DKNOB_INVERT=1`.
- **Something on the knob disagrees with the Voltra.** The knob re-reads the Voltra
  every few seconds; if it stays wrong, open an issue with what you did on each device.

## Development

| Path | What |
|---|---|
| `src/voltra/voltra_protocol.*` | Frame builder/parser, CRCs, parameter registry. No Arduino dependencies, so it is unit-tested on the host. |
| `src/voltra/voltra_client.*` | NimBLE central: scan, connect, handshake, paced writes, load handling, device state. |
| `src/ui/ui.cpp` | LVGL 8 screens: main, set, accessory settings, adjust dial, connect menu. |
| `src/ui/knob_step.h` | Fine/coarse knob stepping and snapping (unit-tested). |
| `src/ui/fonts/` | Generated fonts: Poppins text and numbers, and the icon font. |
| `src/hw/` | Board drivers: QSPI ST77916 panel and LVGL port, CST816 touch, knob, DRV2605 haptics, battery. |
| `include/lv_conf.h` | LVGL configuration. |
| `tools/` | Font and icon generators, the diagnostic sweep generator, and the Poppins font files. |
| `test/test_protocol/` | Unity tests, mostly against frames captured from the Voltra and the official app. |
| `docs/PROTOCOL.md` | Everything known about the Voltra's BLE protocol. |
| `backplate/` | Optional magnetic backplate: printable STL and its OpenSCAD source. |

**Tests.** 28 host-side tests cover the frame builder and parser against captured
frames, the knob stepping, the load, auto-load and workout-status logic, the weight limit,
the live weight, and when the cable counts as pulled out:

```bash
pio test -e native
```

**Builds.** `remote` is the release build and prints nothing over serial. `remote_diag`
adds full logging and a register sweep for protocol work; see
[docs/PROTOCOL.md](docs/PROTOCOL.md#finding-undocumented-registers).

**Fonts and icons.** The generated files are committed; regenerate them only to change a
size or a shape. Both generators need Python with Pillow. The UI is set in Poppins:
Medium for text, Bold for numbers. The text sizes fall back to LVGL's built-in
Montserrat for the Bluetooth and battery symbols, which Poppins lacks.

```bash
# text, 14/16/18/20/22 px (16 shown)
python tools/gen_font.py --ttf tools/Poppins-Medium.ttf --size 16 --ascii \
    --fallback lv_font_montserrat_16 --name font_poppins_16 --out src/ui/fonts/font_poppins_16.c
# the weight and dial values, and the set / rep counters
python tools/gen_font.py --ttf tools/Poppins-Bold.ttf --size 96 --chars "0123456789-+" \
    --name font_poppins_96 --out src/ui/fonts/font_poppins_96.c
python tools/gen_font.py --ttf tools/Poppins-Bold.ttf --size 64 --chars "0123456789" \
    --name font_poppins_bold_64 --out src/ui/fonts/font_poppins_bold_64.c
# icons: drawn from shapes, at U+E000-U+E004 (the ICON_* macros in ui.cpp)
python tools/gen_icons.py --size 26 --name font_icons_26 --out src/ui/fonts/font_icons_26.c --preview icons.png
python tools/gen_icons.py --size 18 --name font_icons_18 --out src/ui/fonts/font_icons_18.c
```

**Board pins** (ESP32-S3 side):

| Function | GPIO |
|---|---|
| LCD QSPI CS / SCK / D0–D3 / RST / backlight | 14 / 13 / 15, 16, 17, 18 / 21 / 47 |
| I²C SDA / SCL (CST816 touch `0x15`, DRV2605 haptics `0x5A`) | 11 / 12 |
| Touch INT / RST | 9 / 10 |
| Knob A / B | 8 / 7 |
| Battery ADC (10k/10k divider) | 1 |

## License

Voltra Remote is released under the [MIT License](LICENSE). The generated font files in
`src/ui/fonts/font_poppins_*.c` embed glyphs from Poppins and remain under the SIL Open
Font License; the third-party components below keep their own licences.

## Credits

The protocol work builds on community reverse-engineering by
[dylanmaniatakes/Beyond-Power-HomeAssistant](https://github.com/dylanmaniatakes/Beyond-Power-HomeAssistant),
[dylanmaniatakes/Beyond-Power-Voltra-Android](https://github.com/dylanmaniatakes/Beyond-Power-Voltra-Android)
and [jpamorgan/voltra-sdk](https://github.com/jpamorgan/voltra-sdk). The accessory and
settings icons are redrawn after the Voltra's own.

Third-party components:

- [LVGL](https://lvgl.io/): MIT License.
- [NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino): Apache License 2.0.
- [Poppins](https://github.com/itfoundry/Poppins) (via Google Fonts) and LVGL's built-in
  Montserrat: SIL Open Font License 1.1 (`tools/Poppins-OFL.txt`).
- [Arduino core for ESP32](https://github.com/espressif/arduino-esp32): LGPL 2.1; ESP-IDF: Apache License 2.0.

Beyond Power and Voltra are trademarks of their respective owner, used here only to
identify the device this remote works with.
