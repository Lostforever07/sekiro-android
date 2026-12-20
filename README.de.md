<p align="center">
  <img src="docs/icon_512.png" width="128" alt="Shadow of the Tomb Raider Android Icon" />
</p>

# Shadow of the Tomb Raider — Android ARM64 (AOT)

**[English (README.md)](README.md)**

Eine native Android-ARM64-Portierung von **Shadow of the Tomb Raider** (PC-Steam, AppID `750920`, DirectX 11) im Aufbau — basierend auf **ausschließlich auf dem Gerät vorkompiliertem AOT** (x86-64 → ARM64 Cranelift, auf deinem Handy aus deiner eigenen Version kompiliert, bevor das Spiel startet — **kein Lazy JIT, kein JIT im Gameplay**) plus Clean-Room-Win64-Runtime und DXVK 2.7.1. Ohne Wine, ohne Box64, ohne x86-Emulator und mit **null urheberrechtlich geschützten Spieldateien** im Repository oder in der APK — du stellst deine eigene, legal erworbene PC-Version bereit.

> **Rechtlicher Hinweis:** Bringe deine eigene, legal erworbene PC-Version von *Shadow of the Tomb Raider* mit. Die saubere APK enthält ausschließlich Open-Source-Runtime-/AOT-Compiler-Code: Beim ersten Start kompiliert dein Handy deine eigene `SOTTR.exe` vor, sperrt den lokalen AOT-Cache und startet erst dann das Spiel. Es werden keine Spieldateien, kein AOT-Cache und keine Spielstände mitgeliefert oder geteilt. Gestartet wird mit `-nolauncher`, DX11 ist per Config erzwungen.

## v1.2.0 (16.12.2026) — Modernes DXVK 2.7.1

**Nur DXVK 2.7.1, ohne DXVK-Native-Fallback.** Die Treibereinstellung wählt nur den Vulkan-Treiber. Weiterhin **nur auf dem Gerät vorkompiliertes AOT**: Das Handy kompiliert deine eigene legale PC-Version vor dem Spielstart, ohne JIT im Gameplay. Saubere APK, eigenes Spiel mitbringen — keine Spieldateien, kein AOT-Cache und keine Spielstände enthalten. Spielstände bleiben im privaten App-Speicher (`data/data`); Updates behalten sie, Deinstallation löscht sie.

- Echte SOTTR-Registry-Presets Niedrig/Ausgeglichen/Hoch und einzelne Grafikschalter; AA Aus/SMAA/TAA, Bewegungsunschärfe, Tiefenschärfe, Auflösungsskala, echte Pixel-Rendergrößen und 30/60/90/120-FPS-Caps.
- **Win-FG x2** ersetzt ZeroFG, mit ehrlichem gemessenem HUD (nur erfolgreiche Presents; echte und Ausgabe-FPS im selben Fenster gemessen). **SGSR1 / FSR1** plus Schärfen, ohne falsches FSR2/FSR3-Label.
- Sprache, externe Maus, Gamepad-Navigation im Launcher, Native/Classic Touch und Rumble nur für schwere Aktionen.
- **Code-Fix für Issue #2:** Hardware-Pads spiegeln keine Buttons mehr auf Tastaturtasten; B ist nur XInput/WGI statt zusätzlich Esc. Android-L2/R2-Tasten und Trigger-Achsen werden unabhängig neben SDL-Analogtriggern in XInput/WGI zusammengeführt. Abseilen ist LT **oder** RT, kein LT+RT-Akkord.
- Gerätebeleg vor dem Release (CI #127, Redmi Turbo 4 Pro / Adreno 825, importierter Turnip, 1560×720 Ausgeglichen/TAA): Win-FG + SGSR1 AKTIV, 4.800 echte Input-Presents → 9.595 Ausgabe, Fallback 0, Lara in den getesteten Szenen sauber; Screenshots 21→42 FPS bei GPU 98 % und schwere Szene 12→24 FPS. Echtes Gameplay lag bei diesen Pixeln/Einstellungen ungefähr bei 12–25 FPS. Der Autor spielte außerdem den CI-#131-Input-Fix vor diesem Release; Log oder Einstellungen dieser Sitzung werden hier nicht behauptet.

**Bekannte Probleme / unbewiesen:** Hitze ist nicht gelöst und das Spiel ist GPU-gebunden. DXVK 2.7.1 auf dem Qualcomm-Systemtreiber und die OFF-Baseline in derselben Szene sind noch unbewiesen; importierter Turnip ist der getestete Weg. FSR1-Aussehen/-Kosten, andere Handys/Pads/Spielversionen und Langzeitstabilität brauchen Berichte. Die AYN-Thor-Bestätigung für Issue #2 steht noch aus. Ein späterer benannter AOT-Miss ist möglich; nur das exportierte Log melden, nie Spieldateien, Spielstände oder Caches. Logger sind im Release aus (DXVK none, Routine-Belege/Diagnostik nur mit `W64_LOG=1`; Crash/Fatal/Backtrace, fataler AOT-Miss, Start-Identität/Diagnose-Header und seltene Fehler bleiben).

Credits: **zwaetschge** (`resident-evil-2-android`), **DXVK**, Win-FG von **The412Banner**, **AMD FidelityFX** FSR1, **SnapdragonGameStudios/Qualcomm** SGSR1. Lizenzen stehen in `THIRD_PARTY_NOTICES.md`.

## Historischer v1.1.0-Status (15.12.2026) — NUR AUF DEM GERÄT VORKOMPILIERTES AOT

**v1.1.0 ist eine große Änderung: Lazy JIT ist weg.** Beim ersten Start sammelt und kompiliert das Handy deine eigene importierte `SOTTR.exe` nach ARM64 vor, sperrt den Cache und betritt erst dann das Spiel. Die Suche zur Laufzeit geht nur in den Cache — kein Compile-on-Miss, kein JIT-Fallback und keine Env-Variable/Einstellung, die einen wieder einschalten könnte; ein nicht gesammeltes Ziel scheitert laut mit Namen (`AOT miss: unharvested guest target …`). Die erste Vorkompilierung dauert eine Weile und das Handy wird warm: am Ladegerät lassen, mit freiem Speicher und RAM. Spätere Starts laden aus dem Cache. Kalte Shader-/Pipeline-Caches können Texturen in der allerersten Gameplay-Sitzung noch langsam laden lassen; das ist nur beim ersten Mal, und v1.1.0 behauptet keinen Textur-/Cache-Fix.

### Auf dem Gerät verifiziert

- **Gerät:** Redmi Turbo 4 Pro (Xiaomi 25053RT47C) · Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12 GB RAM / 256 GB Speicher · Android 17 (API 37)
- **AOT (CI #112, 15.12.2026):** 151.829 / 151.836 Ziele kompiliert und gesperrt (`locked=1`), 7 schlechte/falsche Ziele einzeln isoliert statt die Vorkompilierung abzustürzen, kein AOT-Miss im Gameplay; Start mit leerem Cache ebenfalls getestet (Cache in den Optionen geleert, neu aufgebaut, Spiel gestartet). Beispiel, keine Garantie für andere Handys: 540p/Niedrig/60, System-Vulkan, ZeroFG aus — 28-FPS-Gameplay-Screenshot, CPU 43 %, GPU 97 %, Akku 39 °C. Die GPU ist jetzt der Hauptbegrenzer; Hitze ist noch ungelöst. **FPS-Verbesserung (v1.1.0 AOT gegenüber Lazy JIT, auf dem Gerät getestet):** Smoothness und FPS haben sich auf dem Testhandy verbessert; echtes Gameplay-Beispiel 28 FPS mit ZeroFG aus (540p/Niedrig/60, System-Vulkan, CPU 43 %, GPU 97 %, Akku 39 °C), über den historischen Lazy-JIT-Gameplay-/Kletter-Screenshots mit 18–26 FPS. Szene und Einstellungen unterscheiden sich, daher ein Gerätebeispiel, keine Garantie für jedes Handy.
- **Spielstände/Profil:** privater App-Speicher (`data/data`), automatisch vom alten Ort migriert. Achtung: Deinstallation löscht diese privaten Spielstände; In-Place-Updates behalten sie
- **Physisches Y behoben:** Y ist nur Gamepad, kein doppeltes Tab/Karte
- **Frame Generation:** ZeroFG (Aus / x2 / x3 / x4, standardmäßig aus, hy300leosquizz-ctrl, Apache-2.0) in v1.0.2 auf dem Gerät verifiziert (Log `sottr-log-20261213-153015`: `ZeroFG ready 960x448 format 37 x2`, 1201 generiert bei 3694 Presents, 0 übersprungen; 30-FPS-Cap empfohlen, HUD-FPS zählt nur echte Frames). Im AOT-Build noch nicht erneut verifiziert
- **Performance-/Grafik-Schalter:** 5 Performance- + 12 Grafik-Kompressions-Schalter einzeln; Standard 540p + 30-FPS-Cap. Logger aus (nur Fehler)

### Neu in v1.1.0

- **Eclipse-Launcher:** Dschungel-/Gold-Eclipse-Design mit dem freigegebenen Titelbild (nie neu gesetzt), eine gebündelte Schrift überall, Start / Grafik / Steuerung / Optionen / Beenden und **Gamepad-Navigation im Launcher** (D-Pad/Stick, A bestätigen, B zurück, links/rechts Werte ändern, LB/RB Bildschirme wechseln)
- **Native dynamische Touch-Steuerung** (Standard, für Spieler ohne Gamepad): Zustände NAV / GAME / AIM / WEAPON, die nur zeigen, was zum Moment passt — Bogen-Cluster um den Kamera-Stick, Waffen-Chip/-Leiste, echt gehaltenes HERBS-Rad (HEAL/ENDURANCE/FOCUS/PERCEPTION), voller Editor mit Tabs. **Classic Layout A bleibt erhalten.** Touch bleibt an und versteckt sich nur bei einem echten externen Gamepad
- **Rumble nur für schwere Aktionen** (`sottr-rumble-v1`): XInput- + Windows.Gaming.Input-Motoren auf den Handy-Vibrator, schwache Effekte unter Schwelle 128 werden komplett ignoriert. Welche Werte das Spiel selbst sendet, ist unbewiesen, bis ein Geräte-Log sie zeigt
- **Noch nicht bewiesen:** Gefühl von Launcher/Native-Touch/Gamepad-Nav und Rumble in der finalen v1.1.0-APK, Touch-Verstecken bei echtem Gamepad, ZeroFG-Generierung im AOT-Build, andere Handys und andere Spielversionen/Store-Builds (derselbe Steam-Build ist am sichersten). Ein späterer AOT-Miss ist noch möglich; falls er passiert, Log aus Download exportieren und melden.

Historischer Hinweis: v1.0.3 und früher waren wirklich Lazy-JIT-Builds; alte Changelog-/Status-Einträge, die das sagen, sind historisch, nicht aktuell.

## Screenshots — Beleg auf dem Gerät

### Neuester: v1.1.0 Eclipse-Grafik-Launcher (15.12.2026)

Echter Geräte-Screenshot aus dem v1.1.0-Test (540p / Niedrig / 60 FPS / ZeroFG x2). Der veröffentlichte Build fügt außerdem den goldenen Touch-Button **← Zurück** in Grafik, Steuerung und Optionen hinzu.

![v1.1.0 Eclipse-Grafik-Launcher](docs/screenshots/12-v1.1.0-graphics-launcher.jpg)

### Historischer Gameplay-Beleg (2026-12-12)

**Test device: Redmi Turbo 4 Pro (Xiaomi 25053RT47C) · Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12 GB RAM / 256 GB storage · Android 17 (API 37).**

Echte Aufnahmen von diesem Gerät (historischer v1.0-Lazy-JIT-Build, `com.sottr.android`). Das HUD zeigt in jedem Bild live FPS / CPU / GPU / Akkutemperatur: Hauptmenü 22 FPS, Cutscenes 24–26 FPS, Gameplay/Klettern 18–26 FPS (GPU 84–100 %, GPU-gebunden, Akku 34–42 °C), Stadt-Panorama 16 FPS.

| Launcher | Main menu (22 FPS) |
|---|---|
| ![Launcher](docs/screenshots/01-launcher.jpg) | ![Main menu](docs/screenshots/02-main-menu-22fps.jpg) |
| Cutscene (24 FPS) | Cutscene (26 FPS) |
| ![Cutscene](docs/screenshots/03-cutscene-24fps.jpg) | ![Cutscene](docs/screenshots/04-cutscene-26fps.jpg) |
| Gameplay (24 FPS) | Gameplay (26 FPS) |
| ![Gameplay](docs/screenshots/05-gameplay-24fps.jpg) | ![Gameplay](docs/screenshots/06-gameplay-26fps.jpg) |
| Climb (22 FPS) | Axe climb (22 FPS) |
| ![Climb](docs/screenshots/07-climb-22fps.jpg) | ![Axe climb](docs/screenshots/08-axe-climb-22fps.jpg) |
| Rock climb (18 FPS) | Town vista (16 FPS) |
| ![Rock climb](docs/screenshots/09-rock-climb-18fps.jpg) | ![Town](docs/screenshots/10-town-16fps.jpg) |
| Town gameplay (26 FPS) | |
| ![Town gameplay](docs/screenshots/11-town-26fps.jpg) | |

## Architektur

- **CPU:** Nur auf dem Gerät vorkompiliertes AOT (`jit/` und `libsottrjit.a` sind alte interne Namen; Cache `sottrjit-v7` in `aot_cache`). Rust `iced-x86` + Cranelift: vollständiges Sammeln der Ziele (logische Funktionen, Entry/Exports/TLS, direkte Closure, Sprungtabellen, blinde RVA-Dispatch-Läufe, EH/SEH, Vtable-/RTTI-/Datenzeiger, Ziele mitten in Funktionen), Fehler-/Panic-Isolation pro Ziel mit Negativ-Cache, dann sperrt der Cache vor dem Spieleintritt. Kein Lazy JIT, kein Compile-on-Miss, kein JIT-Fallback im Gameplay; ein gesperrter Miss ist ein lauter Fehler mit Namen. Die `SOTTR.exe` ist ~38 MB groß, nur SSE2/XMM (kein AVX)
- **Grafik:** Direct3D 11 + DXGI → DXVK-Native 1.9.2b (`gfx/dxvk/`, `gfx/hp_d3d11.cpp`) → Vulkan. DXVK ist nur die D3D11→Vulkan-Übersetzungsschicht; Spiel-CPU-Code läuft als natives ARM64. Optionale ZeroFG Frame Generation (Aus / x2 / x3 / x4, standardmäßig aus) im DXVK-Vulkan-Presenter (`gfx/dxvk/zerofg_presenter.cpp`); x2 am 13.12.2026 auf dem Gerät verifiziert.
- **Audio:** WASAPI → SDL3 AAudio (läuft im Gameplay; Qualität wird noch abgestimmt).
- **Eingabe:** XInput + Windows.Gaming.Input + Win32 Raw Input; native dynamische Touch-Steuerung (`NativePadView.java`, Standard) + Classic Layout A (`PadView.java`); Gamepad-Navigation im Launcher; Rumble nur für schwere Aktionen (`sottr-rumble-v1`, Schwelle 128, auf dem Gerät unbewiesen). Touch versteckt sich nur bei einem echten externen Gamepad
- **Win64-Runtime:** Clean-Room-Implementierungen in `runtime/src/` (kernel32/user32/MSVCP/UCRT/Steam/EOS-offline/Bink nach Bedarf dieses Spiels). Steam wird offline gefakt (AppID `750920`); EOS läuft offline/ohne Plattform.
- **Launcher:** Eclipse-Dschungel-/Gold-Design, freigegebenes Titelbild, Start / Grafik / Steuerung / Optionen / Beenden; Spielordner-/ZIP-Import, Auflösungs-/Preset-/FPS-/HUD-/Treiber-Auswahl, Custom-Vulkan-Treiber-Import, Touch-Editor, Log-Export, Gamepad-Navigation. APKs sind stabil signiert, Updates installieren sich ohne erneutes Kopieren der Spieldaten

## Benötigte PC-Dateien

Dein eigener PC-Installationsordner mit mindestens:
- `SOTTR.exe` (~38 MB, x86-64)
- Die `.tiger`-Bigfile-Archive (voller Import ~37,8 GB)

## Spieldaten, Spielstände und Speicher

- **Der Import kopiert dein Spiel in den App-Speicher** (`Android/data/com.sottr.android/files/game` auf internem Speicher oder SD-Karte — gewählt wird das Laufwerk mit dem meisten freien Platz) und prüft jede kopierte Datei in ihrer erwarteten Größe, bevor er Erfolg meldet. Das Spiel läuft aus dieser importierten Kopie, nicht aus dem gewählten Ordner/der gewählten ZIP.
- **Nach „Import fertig" / „Bereit zum Spielen" kannst du den Original-Ordner außerhalb des App-Speichers löschen**, um Platz freizugeben; du brauchst keine zwei Kopien. Lösche die importierte Kopie selbst nicht. Eine im Launcher gewählte ZIP wird nach erfolgreichem Entpacken automatisch entfernt (der Launcher sagt das; schlägt das Entfernen fehl, sagt er dir, dass du sie selbst löschen kannst). Kopierst du den Ordner stattdessen direkt per USB/SD in den App- oder OBB-Ordner, ist diese direkte Kopie selbst die Spieldaten — nicht löschen.
- **Spielstände/Profil liegen im privaten App-Speicher** (`data/data`), getrennt von den importierten Spieldaten. Konfig-Overlay und AOT-Cache liegen im externen `user`-Ordner der App.
- **Deinstallation löscht die importierten Spieldaten, Konfig-/AOT-Cache und private Spielstände** — nach einer Neuinstallation musst du erneut importieren. In-Place-Updates behalten alles.

## Selbst bauen

CI baut die saubere AOT-APK über GitHub Actions (`.github/workflows/build-lazy-apk.yml` — der Dateiname ist absichtlich alt, weil `versionCode = 1000 + run_number` weiter steigen muss) und lädt sie als Artefakt `shadow-of-the-tomb-raider-android-aot-apk` hoch (`ShadowOfTheTombRaider-Android-AOT-1.2.0.apk`). Lokaler Docker-Build:

```sh
./build.sh --clean
```

Vor dem Commit den Clean-Tree-Check ausführen:

```sh
python3 tools/audit_clean_tree.py
```

## Lizenz

Originale Runtime, AOT-Compiler-Glue, Android-Launcher und Tools stehen unter der [MIT-Lizenz](LICENSE). Geforkt/angepasst von **zwaetschges** `resident-evil-2-android`-Runtime; ZeroFG Frame Generation von **hy300leosquizz-ctrl**; Grafik über DXVK-Native. Drittanbieter-Abhängigkeiten (`dxvk-native`, `SDL3`, `libadrenotools`, `Mesa Turnip`, `Cranelift`, `iced-x86`) behalten ihre jeweiligen Open-Source-Lizenzen. Siehe [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) und [port/RECOMP_STATUS.md](port/RECOMP_STATUS.md).

https://github.com/Rinto02/shadow-of-the-tomb-raider-android
