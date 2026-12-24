# Adafruit M4_Eyes on Waveshare DualEye

[Deutsche Version](README.de.md)

An ESP-IDF port of the Adafruit demo for the **Waveshare ESP32-S3-DualEye-LCD-1.28**, SKU **32267**. The two round 240 × 240 LCDs show synchronized, blinking eyes. The firmware includes the original **Hazel** design. **Creature Workshop** loads custom profiles over Bluetooth. [Adafruit M4_Eyes](https://github.com/adafruit/Adafruit_Learning_System_Guides/tree/main/M4_Eyes)

## Creature Workshop

1. In the repository, select **GitHub Actions** under **Settings → Pages → Source**. Run **Publish Creature Workshop** from the **Actions** tab to publish the app and Hazel template over HTTPS.
2. Open the Pages URL in **Chrome on Android**. Hold **BOOT** on the running DualEye for about **1.5 seconds** and release when the blue dot appears. The device is discoverable for up to **two minutes**. Tap **Connect → Choose device**, select **DualEye**, and confirm Android pairing if prompted. The dot disappears when the encrypted connection is established or the window expires.
3. Open a ZIP with one `config.eye` under **Backup**, or open the Hazel template there. The **Workshop** has **Preview** with five gaze positions, **Look** for BMPs, and **Tweaks** for geometry and the pupil, background, and eyelid colors.
4. Under **Sound**, choose WAV, MP3, Ogg, or compatible PCM and listen to a trimmed clip before sending it. The clip sent to DualEye can be up to **ten seconds** long. A positive pause suppresses triggers during playback and for the selected time after it ends.
5. **Load onto DualEye** in **Preview** saves the entire profile. The buttons under **Look**, **Tweaks**, and **Sound** send the selected change. The app compresses transfers when that reduces their size. **Remote control** lets you steer and blink both eyes together or separately.
6. **Save ZIP** backs up the app profile with the sound source and trim points. Under **Settings**, you can request persistent storage and change the language.

For a local test, run `python -m http.server 8000 --bind 127.0.0.1` in the project directory and [open the app on localhost](http://localhost:8000/docs/).

## Standby

Hold **BOOT** for **5 seconds** to turn off both displays and close the pairing window. Release the button. The board enters deep sleep after the button has been released for at least one second. A brief press of **BOOT** wakes it, and **RESET** also restarts the firmware. Deep sleep keeps the board powered and ends the current BLE connection.

## Build and flash

Run these commands from the project directory in an ESP-IDF 6.1.1 PowerShell. The example shows how to load the profile for a local Windows installation. The project already targets the ESP32-S3. Replace `COM15` with your board's serial port if it differs.

```powershell
cd C:\esp\DualEye
. C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1
$env:PYTHONUTF8 = '1'
idf.py build
idf.py -p COM15 flash monitor
```

When upgrading an existing local `sdkconfig` to the Workshop partition layout and NimBLE, rename the old file and reconfigure the build. Use `flash` on the first Workshop installation to write the partition table as well as the app. The monitor reports initialization of both LCDs and logs the frame rate per display every five seconds. Press `Ctrl+]` to exit.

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

DualEye alternates between two flash partitions for incoming profiles and activates a profile after validation. The autonomous animation starts with the embedded Hazel design when there is no active profile. [Adafruit MONSTER M4SK](https://learn.adafruit.com/adafruit-monster-m4sk-eyes)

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
