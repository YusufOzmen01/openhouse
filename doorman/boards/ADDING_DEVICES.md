# Adding devices

Every doorman dongle has its own file in this folder that describes it. You can look at the examples here to see how you can add support for another dongle!
- Adafruit (UF2) bootloader for nRF52840: [generic840.json](generic840.json)
- Adafruit (UF2) bootloader for nRF52833: [generic833.json](generic833.json)
- Nordic's open DFU bootloader for nRF52840: [generic840_dfu.json](generic840_dfu.json)
- Nordic's open DFU bootloader for nRF52833: [generic833_dfu.json](generic833_dfu.json)

If the dongle you're adding can also have a SoftDevice (most Adafruit ones do, check `INFO_UF2.TXT` on its drive), you need a second file for that too, like [generic840_sd.json](generic840_sd.json)

## Entries

- `id`: the board id the dongle reports. Pick the next free one. If you have a second file for the SoftDevice, use the same id on both
- `display`: the name shown in the installer and the dongle manager
- `product`: the USB product string
- `note`: a note about the dongle. Usually it's the type of bootloader it uses
- `soc`: `nrf52840` or `nrf52833`
- `bootloader`: `nordic_dfu` for Nordic's Open DFU or `uf2` for the Adafruit (UF2) bootloader
- `softdevice`: `true` if the bootloader keeps a SoftDevice
- `led`: `{"pin": "PIN_NUMBER", "active_low": ACTIVE_LOW}` where PIN_NUMBER is the pin of the LED (like P0.06) and ACTIVE_LOW is `true` if the LED is active low, `false` if it's active high. If the board has an RGB LED, you can add `"rgb": ["R", "G", "B"]` for a 3-pin one or `"ws2812_spi": {"mosi": "P1.09", "sck": "P0.02"}` for a single WS2812B. Don't add this if the board doesn't have an LED
- `fem`: only for boards with an amplifier, like the Holyiot. It has the `ctx` and `crx` pins and the radio's `txpower`. Don't add this if your dongle doesn't have one
- `regout0_3v0`: `true` if the board runs directly off USB and its LED is dim (like the PCA10059)
- `pair_page`: where the pairings are saved. It has to be below the bootloader, so copy it from the example
- `dfu_by_pads`: `true` if you can only enter the bootloader by shorting pads on the board (like the Kuroshin)
- `dfu_by_button`: `true` if you enter the bootloader by holding the board's button while plugging it in (like the nRF52840 MDK USB Dongle)
- `slimevr_board`: optional. The exact `CONFIG_BOARD` name that SlimeVR nRF Receiver's `info` command shows. The installer uses this to detect it automatically

## Building

Run `make` in `doorman/dongle-fw`. The zip for your board will be in `build/zips/`. Then run `python3 doorman/tools/boards.py cpp src/common/doorman_boards.hpp` so the apps know about it too!
