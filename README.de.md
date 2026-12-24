# Adafruit M4_Eyes auf Waveshare DualEye

ESP-IDF-Port der Adafruit-Demo für das **Waveshare ESP32-S3-DualEye-LCD-1.28**, SKU **32267**. Beide runden 240 × 240-LCDs zeigen gemeinsam blickende und blinzelnde Augen. Die Firmware enthält das originale **Hazel**-Design. Mit **Creature Workshop** lassen sich eigene Profile per Bluetooth laden. [Adafruit M4_Eyes](https://github.com/adafruit/Adafruit_Learning_System_Guides/tree/main/M4_Eyes)

## Creature Workshop

1. Wähle im Repository unter **Settings → Pages → Source** den Eintrag **GitHub Actions**. Starte unter **Actions** den Workflow **Publish Creature Workshop**. Er veröffentlicht die statische App mit der Hazel-Vorlage über HTTPS.
2. Öffne die Pages-Adresse in **Chrome auf Android**. Halte die **BOOT-Taste** am laufenden DualEye etwa **1,5 Sekunden** gedrückt und lass sie los, sobald der blaue Punkt erscheint. Das Suchfenster ist bis zu **zwei Minuten** offen. Tippe auf **Verbinden → Gerät auswählen**, wähle **DualEye** und bestätige bei Bedarf die Android-Kopplung. Der Punkt verschwindet, sobald die Verbindung verschlüsselt ist oder das Zeitfenster abläuft.
3. Öffne ein Profil-ZIP mit einer `config.eye` unter **Backup** oder lade dort die Hazel-Vorlage. Im **Workshop** gibt es **Vorschau** mit fünf Blickpositionen, **Look** für die BMPs und **Tuning** für Geometrie, Pupillen-, Hintergrund- und Lidfarbe.
4. Unter **Sound** kannst du WAV, MP3, Ogg oder passendes PCM laden, einen Ausschnitt anhören und hochladen. Der Ausschnitt fürs Gerät darf bis zu **zehn Sekunden** lang sein. Bei einer positiven Pause unterdrückt die Firmware weitere Blinzeltöne während der Wiedergabe und für die gewählte Zeit danach.
5. **Auf DualEye laden** in der **Vorschau** speichert das ganze Profil. Die Schaltflächen unter **Look**, **Tuning** und **Sound** senden die jeweilige Änderung. Die Webapp komprimiert Übertragungen, wenn das Daten spart. **Fernsteuerung** bietet gemeinsames oder getrenntes Zielen und Blinzeln.
6. **ZIP speichern** sichert den App-Stand mit Tonquelle und Schnittmarken. Unter **Einstellungen** kannst du Dauerspeicher beantragen und die Sprache wechseln.

Für einen lokalen Test vom Projektordner aus `python -m http.server 8000 --bind 127.0.0.1` starten und [die App auf localhost öffnen](http://localhost:8000/docs/).

## Standby

Halte **BOOT** **5 Sekunden** gedrückt, um beide Displays auszuschalten und das Kopplungsfenster zu schließen. Lass den Taster dann los. Nach mindestens einer Sekunde mit losgelassenem Taster geht das Board in Deep Sleep. Ein kurzer Druck auf **BOOT** weckt es, und **RESET** startet die Firmware ebenfalls neu. Im Deep Sleep bleibt die Versorgung aktiv und die laufende BLE-Verbindung endet.

## Bauen und flashen

In einer ESP-IDF-6.1.1-PowerShell im Projektordner ausführen. Für die lokale Installation kann das ESP-IDF-Profil wie unten geladen werden. Der Zielchip ist im Projekt schon auf ESP32-S3 eingestellt.

```powershell
cd C:\esp\DualEye
. C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1
$env:PYTHONUTF8 = '1'
idf.py build
idf.py -p COM15 flash monitor
```

Für die Umstellung einer vorhandenen lokalen `sdkconfig` auf die neue Partitionstabelle und NimBLE die alte Datei umbenennen und den Build neu konfigurieren. Beim ersten Flashen der Workshop-Firmware wird mit `flash` auch die neue Partitionstabelle geschrieben. Der Monitor meldet beide LCD-Initialisierungen und alle fünf Sekunden die Bildrate pro Display. `Strg+]` beendet den Monitor.

Der Test auf COM15 mit ESP-IDF 6.1.1 meldete beide LCD-Initialisierungen und rund 25 Bilder pro Sekunde je Display. Farben und Ausrichtung lassen sich direkt am Board prüfen.

Die lokale Datei `backups/waveshare-com15-original.bin` enthält den vollständigen 16-MB-Flash-Inhalt vor dem ersten Flashen dieses Ports. Zum Wiederherstellen auf demselben Board den Monitor beenden und folgenden Befehl ausführen.

```powershell
python -m esptool --chip esp32s3 --port COM15 write-flash 0x0 backups/waveshare-com15-original.bin
```

## Hardware und Umsetzung

Die beiden GC9A01A-Controller teilen sich SPI2 mit 80 MHz. Die Firmware rendert mit Adafruits sphärischer Texturprojektion und sendet abwechselnd 24 Zeilen pro Display. Zwei DMA-Puffer erlauben, den nächsten Streifen zu berechnen, während der aktuelle übertragen wird. Die Texturen und Lookup-Tabellen liegen im PSRAM. [Waveshare-Dokumentation](https://docs.waveshare.com/ESP32-S3-DualEye-LCD-1.28) · [Waveshare-Referenzcode](https://github.com/waveshareteam/ESP32-S3-DualEye-LCD-1.28/tree/main/examples/esp-idf/LCD_03_Animated_Eye1)

| Signal | Gemeinsam | LCD1 | LCD2 |
| --- | ---: | ---: | ---: |
| SPI SCLK | GPIO41 | | |
| SPI MOSI | GPIO42 | | |
| LCD D/C | GPIO45 | | |
| Chip Select | | GPIO47 | GPIO38 |
| Reset | | GPIO48 | GPIO8 |
| Backlight | | GPIO46 | GPIO39 |

DualEye speichert die übertragenen Profile abwechselnd in zwei Flash-Partitionen und aktiviert ein Profil erst nach erfolgreicher Prüfung. Ohne aktives Profil startet die autonome Animation mit dem eingebetteten Hazel-Design. [Adafruit MONSTER M4SK](https://learn.adafruit.com/adafruit-monster-m4sk-eyes)

## Blinzelton

Beim Beginn jedes Lidschlags spielt die Firmware einen kurzen Ton. Schließe dafür einen Lautsprecher am zweipoligen Lautsprecheranschluss des Boards an. Die Wiedergabe läuft über den ES8311 und einen eigenen I²S-Task. Beim ersten Build lädt ESP-IDF die festgelegte Version des Codec-Treibers aus Espressifs Component Registry. [Waveshare-Dokumentation](https://docs.waveshare.com/ESP32-S3-DualEye-LCD-1.28) · [ESP Codec Device](https://components.espressif.com/components/espressif/esp_codec_dev/versions/1.6.2/readme)

Der öffentliche Build spielt einen eingebauten kurzen Ton. Für den optionalen Effekt **Cartoon Blinking** von **DRAGON-STUDIO** lade die MP3 bei Pixabay herunter und speichere sie als `_geheim/dragon-studio-cartoon-blinking-372481.mp3`. Führe die folgenden Befehle mit FFmpeg im PATH im Projektordner aus. Die Konvertierung kürzt die Stille am Anfang und Ende und erzeugt 16-Bit-Mono-PCM mit 16 kHz. [Originalsound auf Pixabay](https://pixabay.com/de/sound-effects/film-spezialeffekte-cartoon-blinking-372481/)

```powershell
ffmpeg -n -i _geheim/dragon-studio-cartoon-blinking-372481.mp3 -af "atrim=start=0.06:end=0.60" -ac 1 -ar 16000 -f s16le _geheim/blink.pcm
idf.py -p COM15 reconfigure flash
```

Für den Pixabay-Sound gilt die Pixabay Content License. Beide Audiodateien bleiben im von Git ignorierten Ordner `_geheim/`. Beim Teilen des Projekts genügt der Link zum Original. Für ein öffentliches Firmware-Release ohne den Pixabay-Sound verwende den eingebauten Ton. [Pixabay Content License](https://pixabay.com/service/terms/)

## Herkunft und Lizenzen

- **Adafruit M4_Eyes (MIT)**. Die portierte Logik in `main/m4_eyes.c` beruht auf dem Code von Phillip Burgess (© 2019 für Adafruit Industries). Die Dateien unter `main/assets/hazel/` stammen unverändert aus demselben MIT-lizenzierten Quellrepository. Bei Weitergabe gehören der MIT-Lizenztext und die Weitergabehinweise aus dem Original-README dazu. [MIT-Lizenz](licenses/Adafruit-MIT.txt) · [Originalhinweise](licenses/Adafruit-M4-Eyes.md) · [Quellstand](https://github.com/adafruit/Adafruit_Learning_System_Guides/tree/a77e51944f75e88f16cfbbb6b6dbdf5d5825de93/M4_Eyes)
- **Espressif GC9A01 2.0.4 (Apache-2.0)**. Die Treiberquellen und ihre Copyright-Vermerke stammen aus ESP-BSP. Die lokale `CMakeLists.txt` wurde für den eigenständigen Build mit ESP-IDF 6.1 angepasst. [Apache-2.0-Lizenz](components/esp_lcd_gc9a01/LICENSE) · [Quellstand](https://github.com/espressif/esp-bsp/tree/618b05297dae1aa3fab986d5ca7b89b328e1919a/components/lcd/esp_lcd_gc9a01)
- **ESP Codec Device 1.6.2 (Apache-2.0)**. Die über die Component Registry eingebundene Komponente steuert den Lautsprecherausgang des ES8311. [Lizenz](https://github.com/espressif/esp-adf/blob/af7b72fb2b73d4f513d3cede01c13518ab216735/components/esp_codec_dev/LICENSE)
- **ESP-IDF und Laufzeitbibliotheken**. ESP-IDF wird separat installiert. Bei Veröffentlichung fertiger Firmware gehören die Lizenztexte und gegebenenfalls Hinweise der im jeweiligen Release enthaltenen Komponenten, einschließlich der mitgelieferten Bootloader- und Laufzeitbestandteile, in das Release-Paket. `idf.py sbom-create` liefert eine Komponentenliste als Ausgangspunkt für die Prüfung. [ESP-IDF-Lizenz](https://github.com/espressif/esp-idf/blob/v6.1.1/LICENSE) · [ESP-IDF SBOM](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/tools/idf-sbom.html)

Der Build benötigt nur die Grafiken in `main/assets/hazel/`. Die auf dieser Seite verlinkten Herstellerquellen genügen als Referenzen für ein öffentliches Quellrepository.
