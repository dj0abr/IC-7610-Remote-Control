# IC-7610 Remote Control

[🇬🇧 English](README.md)

### Icom IC-7610 Web-Fernsteuerung mit einem Raspberry PI 4

![Raspberry Pi 4 Connections](pics/rpi4conn.png)

## Das IC-7610 im Browser
Ein SSB-Signal taucht im Wasserfall auf. Du klickst es an, stimmst im Zoom fein ab und antwortest über die PTT im Browser. Dein IC-7610 steht im Shack, dein Funkplatz ist dort, wo du deinen PC, dein Tablet oder dein Smartphone nutzt – zu Hause im LAN oder unterwegs per VPN.
- Das ganze Band im Blick. Aus den I/Q-Daten des IC-7610 erzeugt der Raspberry Pi zwei Spektren mit Wasserfall. Die Bandübersicht zeigt, wo Betrieb ist. Der Zoom zeigt die Details rund um deine Empfangsfrequenz.

- SSB nach Gehör einstellen. Die **Demodulation läuft direkt auf dem Pi**. Mit einstellbaren Empfangsfiltern, Rauschunterdrückung und Auto-Notch holst du die Stimme aus dem Störpegel.

- **FT4 und FT8 direkt im Browser**. Einen CQ-Ruf im Decoder anklicken, das QSO führen und ins ADIF-Logbuch schreiben – alles in derselben Oberfläche, ohne Zusatzprogramme. **WSJT-X wird nicht benötigt**

<img src="pics/ft8.png" alt="eingebautes FT8" width="500">

## Eigenschaften:

* nutzt IQ Daten des IC-7610 für Wasserfall und Demodulatoren

* Hochwertige RX Audiofilter, Rauschunterdrückung, Auto-Notch

* vollständig integriert: FT4 und FT8, keine Zusatzprogramme erforderlich

* vollständig integriert: RTTY, keine Zusatzprogramme erforderlich

* vollständig integriert: SSTV, keine Zusatzprogramme erforderlich

* zwei Spektren/Wasserfälle für optimale Auflösung und feinfühlige Abstimmung

* Benutzeroberfläche läuft auf jedem Gerät: PC, Table, Smartphone usw.

* vollständiger ferngesteuerter QSO Betrieb in SSB oder FT4/8

* für den lokalen Betrieb zuhause oder über das Internet

![Weboberfläche mit Bandübersicht und Zoom-Wasserfall im SSB-Betrieb](pics/ssb.png)

## Installation

Die USB/IQ-Bridge benötigt einen Raspberry Pi mit USB 3.0 und [Raspberry Pi OS (64 Bit)](https://www.raspberrypi.com/software/operating-systems/). Der Controller kann auf demselben Pi oder auf einem separaten Linux-Rechner laufen. Richte zuerst die [Anschlüsse](#anschlüsse) ein.

Auf Raspberry Pi OS, Debian und Ubuntu holst du das Repository so.

```bash
sudo apt update
sudo apt install -y git ca-certificates
git clone https://github.com/dj0abr/IC-7610-Remote-Control.git "$HOME/kmcontrol"
cd "$HOME/kmcontrol"
```

| Skript | Zielsystem | Installiert |
| --- | --- | --- |
| `./install_all.sh` | Raspberry Pi | USB/IQ-Bridge, Backend und WebGUI auf demselben Gerät |
| `./install_bridge.sh` | Raspberry Pi | USB/IQ-Bridge mit TCP-Port `50010` |
| `./install_controller.sh` | Linux-Rechner | Backend und WebGUI für eine separat laufende Bridge |

Die Skripte installieren ihre Abhängigkeiten per `apt`. Der Controller unterstützt außerdem `dnf`, `pacman` und `zypper` auf Distributionen, deren Paketquellen die benötigten [Build-Abhängigkeiten](controller/README.md#backend-und-webgui) führen. Auf anderen Linux-Systemen verwendet der Installer die vorhandene Toolchain und Bibliotheken. Für die Systeminstallation verwendet er bei Bedarf `sudo`.

Die Controller-Installer suchen relativ zum Projektverzeichnis unter `../libft8multi` und `../../ft8/libft8multi` nach einem lokalen Quellbaum. Falls keiner vorhanden ist, laden sie den festgelegten Commit von libft8multi 0.3.6 von GitHub und bauen die Bibliothek lokal. `LIBFT8MULTI_SOURCE_DIR` wählt einen anderen Quellbaum. `LIBFT8MULTI_ROOT` wählt eine vorhandene libft8multi-Installation ab Version 0.3.3. Ab Version 0.3.5 können parallele TX-Offsets am oberen Ende des Durchlassbereichs bei 300 Hz fortgesetzt werden. Ab Version 0.3.6 steht der Automodus für CQs und Direktanrufe mit mindestens 0 dB zur Verfügung. [libft8multi auf GitHub](https://github.com/dj0abr/libft8multi)

Die Bridge-Installer beziehen den FTDI-Treiber bei Bedarf direkt von FTDI. Optional zeigt `KMCONTROL_FTDI_ARCHIVE` auf ein vorhandenes ARMv8-Treiberarchiv.

Mit systemd richten die Installer die jeweiligen Dienste samt Autostart ein. Bei einer Controller-Installation fragen sie bei Bedarf nach den Netzwerk-Anmeldedaten des IC-7610. Alternativ kannst du `KMCONTROL_ICOM_USER` und `KMCONTROL_ICOM_PASSWORD` vorher setzen. Auf Linux ohne laufendes systemd installiert `install_controller.sh` die Programme für den manuellen Start und zeigt die Startbefehle an.

Bei einer Gesamtinstallation verbindet sich das Backend automatisch mit der lokalen Bridge. Bei getrennter Installation kannst du beispielsweise `KMCONTROL_PI_HOST=192.168.10.140 ./install_controller.sh` verwenden oder die Pi-Adresse später im **Setup** der WebGUI eintragen. `KMCONTROL_LISTEN_IP` überschreibt bei Bedarf die automatisch gewählte lokale IPv4-Adresse. Am Ende melden die Installer die Adresse der Bridge beziehungsweise die Webadresse mit Port `8086`.

## Lokaler Zugriff zuhause

Im Heimnetz bedienst du den IC-7610 direkt im Browser auf PC, Tablet oder Smartphone.

Öffne zum Beispiel [http://192.168.10.140:8086/](http://192.168.10.140:8086/) und ersetze die Beispiel-IP durch die Adresse deines Pi. Beim Wechsel auf ein anderes Gerät schließe zuerst den bisherigen Tab, damit der Bedienplatz frei wird.

## Zugriff über das Internet

Über ein VPN ins Heimnetz erreichst du die Weboberfläche von unterwegs unter derselben Adresse.

Falls dein VPN eine Portfreigabe braucht, leite den Port des VPN-Dienstes im Heimrouter weiter. Den Web-Port `8086` lässt du am Router geschlossen, da die Funksteuerung darüber ohne Anmeldung erreichbar ist.

## Anschlüsse

Über Ethernet steuerst du den IC-7610. Die I/Q-Daten für Empfang und Wasserfälle kommen per USB zum Pi.

- **IC-7610:** Schließe das Funkgerät per Ethernet ans Heimnetz an. Die Adresse steht unter **MENU → SET → Network → IP Address**. Schalte dort **Network Control** ein und richte unter **Network User1** oder **Network User2** die Anmeldedaten ein.
- **Raspberry Pi:** Verbinde den Pi mit dem Heimnetz. Die IP findest du in der DHCP-Geräteliste des Routers oder am Pi mit `hostname -I`. Reserviere die Pi-Adresse im Router, damit sie beim Neustart gleich bleibt. Danach kann der Pi ohne Monitor, Tastatur und Maus laufen.
- **USB 3.0:** Verbinde die rückseitige USB-3.0-Buchse des IC-7610 mit einem blauen USB-3.0-Port am Pi. Verwende ein USB-3.0-Kabel. USB 2.0 reicht für den I/Q-Strom nicht aus.

## Grundlegende Einstellungen

Im **Setup** legst du fest, welches Funkgerät und welche Audiogeräte die Weboberfläche verwendet.

Trage **IP des IC-7610** ein. Die Pi-Adresse ist nach der Skriptinstallation bereits gesetzt. Wähle unter **Wiedergabegerät** und **Eingabegerät** die Lautsprecher oder Kopfhörer und das Mikrofon deines Browser-Geräts. Wenn nur **Systemstandard** erscheint, gib die Geräte über die entsprechende Schaltfläche frei.

Öffne am IC-7610 **MENU → SET → Connectors → MOD Input**. Stelle für Phonie **DATA OFF MOD** auf **LAN** und für FT4, FT8, RTTY und SSTV **DATA1 MOD** auf **LAN**. Schalte zum Senden **Split** aus.

## Audio einschalten

Ein Klick auf **Audio einschalten** oben rechts startet den Empfangston und aktiviert das Mikrofon. Erlaube den Mikrofonzugriff, wenn der Browser danach fragt.

Bei Zugriff per HTTP auf die Pi-IP braucht das Mikrofon eine Browser-Ausnahme. Öffne in Chrome oder Chromium die folgende Adresse, trage die Webadresse deines Pi ein, setze die Option auf **Enabled** und starte den Browser neu.

```text
chrome://flags/#unsafely-treat-insecure-origin-as-secure
```

```text
http://192.168.10.140:8086
```

Bei HTTPS oder `localhost` genügt die normale Mikrofonfreigabe. [Chromium-Dokumentation](https://www.chromium.org/Home/chromium-security/deprecating-powerful-features-on-insecure-origins/)

## Ein typisches SSB-QSO

Mit dem Fullband-Wasserfall findest du ein Signal, im Zoom stimmst du es fein ab. Zum Senden nutzt du die PTT unter den Wasserfällen.

1. Wähle unter **Empfang** das Band und das passende Seitenband. Klicke für die Grobabstimmung in den **Fullband**-Wasserfall und für die Feinabstimmung in den **Zoom**-Wasserfall.
2. Wähle unter **Setup → PTT-Modus** zwischen **Halten** und **Rasten**. Bei **Halten** endet die Aussendung beim Loslassen, bei **Rasten** beim nächsten Druck oder nach fünf Minuten.
3. Stelle die **Sendeleistung** ein, betätige **PTT** und sprich ins Mikrofon. Außerhalb von Eingabefeldern funktioniert auch die **Leertaste**.

Bei Bedarf kannst du im **Setup** den **TX-Kompressor** zuschalten. Im Menü **Filter** stellst du die Empfangsbandbreite, die Rauschreduktion und das Notch-Filter ein.

## RTTY-Empfang und Senden

Wähle unter **Empfangsansicht** den Eintrag **RTTY**, um ITA2 mit 45,45 Baud und 170 Hz Shift zu dekodieren. Stimme MAIN so ab, dass die beiden Spuren im Audio-Wasserfall auf den Mark- und Space-Linien bei 1000 und 830 Hz liegen. Die Tasten neben dem Wasserfall, das Mausrad und die Pfeiltasten im fokussierten Wasserfall stimmen in 10-Hz-Schritten ab. **Reverse** vertauscht die beiden Töne. Der Browser speichert diese Einstellung.

Mit **Start** kannst du live im Sendefeld tippen und senden. In Tipp-Pausen sendet der IC-7610 ITA2-LTRS-Diddles. **Vorlage senden** startet eine gespeicherte Nachricht oder reiht sie in die laufende Sendung ein. **Stop** bricht ab. Mit **§** endet die Sendung nach dem gepufferten Text. Unter **Vorlagen** speichert der Browser fünf Texte und beide Rufzeichen. TX-Pegel und Reverse werden beim Sendestart übernommen.

## SSTV-Betrieb

Wähle unter **Empfangsansicht** den Eintrag **SSTV**. Die Ansicht zeigt das Sende- und das Empfangsbild sowie einen Audio-Wasserfall. Alle sechs Modi stehen für Empfang und Sendung zur Verfügung. **RX-Betriebsart** und **TX-Betriebsart** lassen sich unabhängig voneinander wählen.

| Betriebsart | Bildgröße | Ungefähre Sendedauer einschließlich Moduskennung |
| --- | --- | ---: |
| Martin 1 | 320 × 256 | 1 min 55 s |
| Martin 2 | 320 × 256 | 59 s |
| Scottie 1 | 320 × 256 | 1 min 51 s |
| Scottie 2 | 320 × 256 | 1 min 12 s |
| Robot 36 | 320 × 240 | 37 s |
| Robot 72 | 320 × 240 | 1 min 13 s |

### Ein Bild empfangen

1. Stimme **MAIN** auf das Signal ab und wähle das Seitenband der Gegenstation. Mit **RX-Betriebsart → Auto** erkennt der Decoder den Modus anhand der Tonkennung.
2. Stimme mit den Tasten am Wasserfall, dem Mausrad oder den Pfeiltasten in 10-Hz-Schritten fein ab. Der Wasserfall markiert den Sync-Ton bei 1200 Hz und den Bereich der Bildtöne von 1500 bis 2300 Hz.
3. Das Bild erscheint zeilenweise. Ist die Moduskennung schon vorbei, kannst du die Betriebsart manuell wählen und den Rest als Teilbild empfangen. Die Dekodierung funktioniert auch bei ausgeschaltetem Browser-Ton.

### Ein Bild senden

1. Wähle die **TX-Betriebsart** und ziehe eine Bilddatei auf die TX-Vorschau oder klicke darauf, um eine Datei auszuwählen. Die Vorschau passt das Bild an das gewählte Format an. Unter **Bild bearbeiten** kannst du Rufzeichen, Locator und eines von fünf wiederverwendbaren Freitextfeldern platzieren.
2. Für TX muss der IC-7610 die MAIN-Frequenz und das gewählte Seitenband mit DATA1 bestätigen. Schalte Split aus und stelle `DATA1 MOD` auf `LAN`. Mit **TX-Pegel** regelst du das SSTV-Audio, mit **Sendeleistung** die HF-Leistung.
3. Klicke auf **Start**. Nach dem Hochladen und der SSTV-Moduskennung folgt eine weiße Linie im TX-Bild den gesendeten Zeilen. **Stopp** bricht die Sendung ab.

[Details zum Controller und zum Protokoll](controller/README.md#sstv)

## FT4- und FT8-Betrieb

Für FT4 und FT8 erscheint statt des Zoom-Wasserfalls eine Ansicht mit dekodierten Meldungen und eigenem Audio-Wasserfall. Das Funkgerät stellt die Standardfrequenz des Bands automatisch ein.

1. Wähle unter **Empfangsansicht** den Eintrag **FT4/FT8** und dann die gewünschte **Betriebsart**. Trage **Eigenes Rufzeichen** und **QTH-Locator** ein. Die Uhr des Rechners, auf dem das Backend läuft, muss für die Zeitschlitze synchronisiert sein.
2. Klicke auf **CQ rufen**, um einmal CQ zu rufen, oder auf eine empfangene CQ-Zeile, um ein QSO zu starten. Wähle unter **Auto-Modus** den Eintrag **CQ rufen**, um deinen CQ-Ruf zu wiederholen, oder **CQ und Direktanrufe beantworten** für automatische Antworten.

[Details zum FT-Betrieb und ADIF-Logbuch](controller/README.md#ft4-und-ft8)
