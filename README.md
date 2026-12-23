# Adafruit M4_Eyes on Waveshare DualEye

[Deutsche Version](README.de.md)

An ESP-IDF port of the Adafruit demo for the **Waveshare ESP32-S3-DualEye-LCD-1.28**, SKU **32267**. The two round 240 × 240 LCDs show the original **Hazel** design. The eyes move together, blink, and change pupil size. The graphics are embedded in the firmware. [Adafruit M4_Eyes](https://github.com/adafruit/Adafruit_Learning_System_Guides/tree/main/M4_Eyes)

## Build and flash

Run these commands from the project directory in an ESP-IDF 6.1.1 PowerShell. The example shows how to load the profile for a local Windows installation. The project already targets the ESP32-S3. Replace `COM15` with your board's serial port if it differs.

```powershell
cd C:\esp\DualEye
. C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1
$env:PYTHONUTF8 = '1'
idf.py build
idf.py -p COM15 flash monitor
```

The monitor reports initialization of both LCDs and logs the frame rate per display every five seconds. Press `Ctrl+]` to exit.

The test on COM15 with ESP-IDF 6.1.1 confirmed initialization of both LCDs and measured about 25 frames per second per display. Check colors and orientation on the board itself.

The local file `backups/waveshare-com15-original.bin` contains the full 16 MB of flash read from the test board before the port was first flashed. To restore that backup to the same board, close the monitor and run the following command.

```powershell
python -m esptool --chip esp32s3 --port COM15 write-flash 0x0 backups/waveshare-com15-original.bin
```

## Hardware and implementation

The two GC9A01A controllers share the 80 MHz SPI2 bus. The firmware renders the eyes using Adafruit's spherical texture mapping and alternates between the displays, sending 24 rows at a time. Two DMA buffers let the renderer prepare the next stripe while the current one is being transferred. Textures and lookup tables are stored in PSRAM. [Waveshare documentation](https://docs.waveshare.com/ESP32-S3-DualEye-LCD-1.28) · [Waveshare reference code](https://github.com/waveshareteam/ESP32-S3-DualEye-LCD-1.28/tree/main/examples/esp-idf/LCD_03_Animated_Eye1)

| Signal | Shared | LCD1 | LCD2 |
| --- | ---: | ---: | ---: |
| SPI SCLK | GPIO41 | | |
| SPI MOSI | GPIO42 | | |
| LCD D/C | GPIO45 | | |
| Chip Select | | GPIO47 | GPIO38 |
| Reset | | GPIO48 | GPIO8 |
| Backlight | | GPIO46 | GPIO39 |

The port runs the autonomous animation with the embedded Hazel profile. The original project documents USB file access, additional Adafruit profiles, and M4SK-specific sensor and audio features. [Adafruit MONSTER M4SK](https://learn.adafruit.com/adafruit-monster-m4sk-eyes)

## Blink sound

The firmware plays a short sound when both lids start to close. Connect a speaker to the board's two-pin speaker header. Playback uses the ES8311 codec and an independent I²S task. ESP-IDF fetches the pinned Espressif codec driver from its component registry on the first build. [Waveshare board documentation](https://docs.waveshare.com/ESP32-S3-DualEye-LCD-1.28) · [ESP Codec Device](https://components.espressif.com/components/espressif/esp_codec_dev/versions/1.6.2/readme)

The public build plays a built-in chirp. To use the optional **Cartoon Blinking** effect by **DRAGON-STUDIO**, download the MP3 from Pixabay and save it as `_geheim/dragon-studio-cartoon-blinking-372481.mp3`. With FFmpeg on your PATH, run the following from the project directory. The conversion trims leading and trailing silence and writes 16-bit mono PCM at 16 kHz. [Original sound on Pixabay](https://pixabay.com/de/sound-effects/film-spezialeffekte-cartoon-blinking-372481/)

```powershell
ffmpeg -n -i _geheim/dragon-studio-cartoon-blinking-372481.mp3 -af "atrim=start=0.06:end=0.60" -ac 1 -ar 16000 -f s16le _geheim/blink.pcm
idf.py -p COM15 reconfigure flash
```

The Pixabay recording is under the Pixabay Content License. Keep both audio files in the Git-ignored `_geheim/` directory and link to the original page when sharing the project. Build public firmware with the built-in sound if you want to ship a release without the Pixabay recording. [Pixabay Content License](https://pixabay.com/service/terms/)

## Sources and licenses

- **Adafruit M4_Eyes (MIT)**. The ported logic in `main/m4_eyes.c` is based on code by Phillip Burgess (© 2019 for Adafruit Industries). The files in `main/assets/hazel/` are verbatim copies from the same MIT-licensed source repository. Include the MIT license text and the redistribution notices from the original README when redistributing. [MIT license](licenses/Adafruit-MIT.txt) · [Original notices](licenses/Adafruit-M4-Eyes.md) · [Source revision](https://github.com/adafruit/Adafruit_Learning_System_Guides/tree/a77e51944f75e88f16cfbbb6b6dbdf5d5825de93/M4_Eyes)
- **Espressif GC9A01 2.0.4 (Apache-2.0)**. The driver sources and copyright notices come from ESP-BSP. The local `CMakeLists.txt` was adapted for a standalone build with ESP-IDF 6.1. [Apache-2.0 license](components/esp_lcd_gc9a01/LICENSE) · [Source revision](https://github.com/espressif/esp-bsp/tree/618b05297dae1aa3fab986d5ca7b89b328e1919a/components/lcd/esp_lcd_gc9a01)
- **ESP Codec Device 1.6.2 (Apache-2.0)**. The managed component drives the ES8311 speaker output. [License](https://github.com/espressif/esp-adf/blob/af7b72fb2b73d4f513d3cede01c13518ab216735/components/esp_codec_dev/LICENSE)
- **ESP-IDF and runtime libraries**. Install ESP-IDF separately. When publishing firmware binaries, include the license texts and any applicable notices for the components shipped in that release, including any bundled bootloader and runtime code. Use `idf.py sbom-create` to generate a component inventory as a starting point for the review. [ESP-IDF license](https://github.com/espressif/esp-idf/blob/v6.1.1/LICENSE) · [ESP-IDF SBOM](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/tools/idf-sbom.html)

The build uses the graphics in `main/assets/hazel/`. The vendor links on this page provide the hardware references for the public source repository.
