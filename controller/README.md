# IC-7610 über LAN abfragen

Unter Linux mit einem C++20-Compiler und Make bauen und starten.

```sh
make
./ic7610-status
```

Der Start ohne Argumente verwendet die Umgebungsvariablen `KMCONTROL_ICOM_USER` und `KMCONTROL_ICOM_PASSWORD`. Bei einem expliziten Benutzernamen fragt das Programm das Kennwort am Terminal verdeckt ab oder liest die erste Zeile von stdin. Die Zieladresse ist `192.168.10.133`. Der voreingestellte Control-Port ist UDP 50001. Bei abweichender Konfiguration kann er mit `--port PORT` angegeben werden. `--verbose` protokolliert Paketgrößen, Typen und Sequenzen.

Das Funkgerät muss im LAN erreichbar und der integrierte Server unter **MENU → SET → Network → Network Control** verfügbar sein. Der Client meldet sich an, öffnet den ausgehandelten CI-V-Kanal und sendet nur die CI-V-Leseanfragen `03` (Frequenz), `04` (Betriebsart) und `1A 06` (DATA-Modus). Die Sitzung wird danach geschlossen. Der Client öffnet keinen Audio-Stream und sendet keine PTT- oder CI-V-Schreibbefehle.

Bei einer erfolgreichen Abfrage druckt das Programm Frequenz in Hz und Betriebsart. Bei einem Verbindungs- oder Protokollfehler endet es mit Status 1.

Der [Quellenindex](../doc/Quellen.md) verlinkt die CI-V-Referenz von Icom, die wfview-Paketdefinitionen, die CardSat-Protokollnotizen und die IC-7610-Mitschnitte von RigPlane.

## Backend und WebGUI

Für die [automatische Installation](../README.md#installation) auf einem Linux-Rechner steht im Hauptverzeichnis `./install_controller.sh` bereit. Das Skript baut libft8multi aus lokalen Quellen oder lädt dafür den festgelegten Stand von GitHub. Es installiert Backend und WebGUI und richtet auf Systemen mit systemd den Autostart ein.

Das Backend und die HTTP-/WebSocket-Bridge sind C++20-Programme. Der Build verwendet CMake ab 3.20, libft8multi ab Version 0.3.3, Boost, Qt 5.15, FFTW für einfache Genauigkeit (fftw3f), LiquidDSP und SpeexDSP. GNU Fortran wird beim separaten Bau von libft8multi benötigt. CMake verwendet standardmäßig die vorhandene LiquidDSP-Installation des QO100-Transceivers und das SpeexDSP-Bundle aus QO100_TRX2. Andere Pfade lassen sich mit `-DLIQUID_ROOT=/pfad/zu/libs` und `-DSPEEXDSP_ROOT=/pfad/zum/bundle` setzen. Ohne passendes SpeexDSP-Bundle verwendet der Build das per pkg-config installierte SpeexDSP-Entwicklungspaket.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Bei einer Einrichtung mit privatem Neustartskript startet `./restart-local.sh` die vorgebauten Programme im Projektordner neu. Das private Skript übergibt die Funkgeräte-Zugangsdaten an das Backend. Die Startprotokolle stehen unter `.kmcontrol-run/`. Mit `-Dlibft8multi_ROOT=/pfad/zu/libft8multi/build/install` kann das Installationspräfix von libft8multi explizit angegeben werden.

Für einen manuellen Start `KMCONTROL_ICOM_USER` und `KMCONTROL_ICOM_PASSWORD` in der Umgebung von `./build/kmcontrol-backend` setzen. In einem zweiten Terminal `./build/kmcontrol-web` starten und [kmcontrol im Browser öffnen](http://127.0.0.1:8086/). `kmcontrol-web --port PORT` wählt einen anderen HTTP-/WebSocket-Port. Standardmäßig lauscht die Web-Bridge lokal auf `127.0.0.1`. Sie liefert die eingebetteten Browserdateien und verbindet `/ws` mit dem TCP-Backend auf `127.0.0.1:50020`. Die Browseroberfläche gibt Bedienbefehle als JSON weiter und zeichnet beide FFT-Ansichten mit Canvas.

Für direkten Zugriff im LAN die Web-Bridge mit `kmcontrol-web --listen 192.168.10.140 --port 8086` auf der lokalen IPv4-Adresse starten. Die Oberfläche ist dann unter `http://192.168.10.140:8086/` erreichbar. Der Browser verlangt für das Mikrofon einen sicheren Kontext oder eine entsprechende Ausnahme für diese Adresse. Der Webserver erlaubt den Gerätezugriff aus dem LAN ohne Anmeldung.

Backend und Web-Bridge können zusammen mit der USB-I/Q-Bridge auf dem Raspberry Pi 4 (ARM64) laufen. `--pi` beziehungsweise **Setup → Raspberry Pi** erhält in diesem Fall die eigene IPv4-Adresse des Pi, auf der die USB-I/Q-Bridge lauscht. Linux leitet den I/Q-Strom intern weiter. Der Browser kann von einem anderen Rechner im LAN zugreifen.

Der IC-7610 hat pro Backend einen Bedienplatz. Das Backend gibt den I/Q-Strom beim Schließen des aktiven Browser-Clients an den Pi zurück. Der Backend-Parameter `--pi HOST` übersteuert beim Start die gespeicherte Pi-Adresse. Die Vorgaben für IC-7610 und Pi sind 192.168.10.133 und 192.168.10.140.

### Bedienung

Die Anzeige zeigt MAIN und SUB oben, die aufklappbaren Einstellungen links und Bandübersicht und Zoom rechts. Auf schmalen Bildschirmen stehen die Einstellungen über den Diagrammen und sind beim Laden eingeklappt. Die WebGUI wählt beim ersten Start 40 m. Ein Link wie `/?band=80m` öffnet direkt das 80-m-Band. Die letzte Bandauswahl bleibt im Browser gespeichert.

Unter **Setup → Sprache** lässt sich die Anzeige sofort auf Deutsch oder Englisch umstellen. Der Browser speichert die Auswahl lokal. Funknachrichten und Rufzeichen werden in ihrer ursprünglichen Form angezeigt.

Bei der Bandauswahl stimmt das Backend MAIN direkt per CI-V auf die Bandmitte ab, sofern MAIN am Gerät noch außerhalb des gewählten Bands liegt. Parallel stimmt der Pi SUB auf die I/Q-Mitte des Bands ab. Ein Klick oder Tipp in das Spektrum oder den Wasserfall setzt MAIN auf die Frequenz an der gewählten Position. Das Mausrad verstellt MAIN je Rastschritt um 50 Hz. MAIN-Anzeige und Markierungen folgen sofort der Softwarefrequenz. Ein eigener Thread synchronisiert sie per CI-V mit dem Funkgerät und liest Änderungen am Abstimmknopf zurück.

Für beide Ansichten wertet das Backend dieselbe Hann-gefensterte FFT mit 131.072 komplexen I/Q-Samples aus. Bei 1,92 MS/s beträgt der Binabstand rund 14,65 Hz. Die FFT-Fenster überlappen sich. Aus den I/Q-Daten entsteht alle 50 ms ein neues FFT-Fenster. Ein eigener Thread berechnet die FFT und leitet daraus Fullband und Zoom ab. Bei Rückstau kann er Fenster überspringen. Fullband zeigt den Maximalpegel je Anzeigespalte. Der Zoom zeigt die FFT-Bins im Bereich MAIN ±30 kHz, auf den nächstgelegenen Bin zentriert. Die Spektrumkurve mittelt die lineare Leistung über bis zu acht Messungen und zeigt das Ergebnis in dBFS an. Die Wasserfälle schieben ihre vorhandenen Pixel zeilenweise nach unten. Beim Abstimmen richtet der Zoom den Verlauf an den ursprünglichen Empfangsfrequenzen aus.

#### RX-Messungen

**RX Messungen** im Kopf der WebGUI öffnet den Assistenten. Vor dem Anschließen aktiviert er TX Inhibit am IC-7610 und setzt RF POWER auf MAIN und SUB auf 0 %. Er liest alle drei Werte über CI-V zurück. Erst nach erfolgreicher Prüfung zeigt er den SUB-Antenneneingang an. Wenn der IC-7610 **INH** anzeigt, dort einen 50-Ω-HF-Abschluss anschließen. Mit **Abschluss angeschlossen · Messreihe starten** beginnt die Reihe auf 1,8, 3,5, 7, 14, 28 und 50 MHz. Den Abschluss und die Einstellungen am Gerät während der Reihe beibehalten.

Der Controller stimmt SUB nacheinander auf die sechs Mittenfrequenzen ab und verwendet jeweils den beim Start gelesenen SUB-Antenneneingang. Er kombiniert P.AMP Aus/1/2, ATT 0/6 dB und IP+ Aus/Ein. Er schaltet SUB-DIGI-SEL für die Reihe aus, liest die Einstellungen per CI-V zurück und erfasst je bestätigter Kombination zwei Sekunden rohe I/Q-Samples. Vom Gerät abgewiesene oder abweichend zurückgemeldete Kombinationen werden übersprungen und in der Tabelle markiert. Der Controller stellt vor jedem Frequenzwechsel die Einstellungen des gerade gemessenen Bands wieder her. Nach Abschluss oder Abbruch stimmt er SUB auf die Ausgangsfrequenz zurück und meldet fehlgeschlagene Wiederherstellungen.

Die Detailansicht zeigt den digitalen Rauschboden als Median des gemittelten Hann-FFT-Spektrums im nutzbaren I/Q-Bereich (dBFS je FFT-Messbandbreite, bei 1,92 MS/s rund 22 Hz). Der I/Q-RMS-Pegel gibt die gesamte komplexe Leistung nach Abzug der I- und Q-Mittelwerte an und enthält verbleibende Störlinien. 0 dBFS entspricht einem komplexen Ton mit Amplitude 32768. Die Mittelwerte geben den DC-Offset in Rohzählwerten (LSB) an. Das Verhältnis der I- und Q-Standardabweichungen liefert die geschätzte Amplitudenabweichung, ihre Korrelation die geschätzte Phasenabweichung. Einzelne starke Störlinien können diese Schätzungen beeinflussen. Die Punktwolke zeigt eine Stichprobe mit identischer I-/Q-Skalierung und markiert den Mittelwert. Das Histogramm zählt alle erfassten Samples auf einer gemeinsamen Skala für I und Q.

Die Störlinientabelle zeigt bis zu zwölf Peaks ab 12 dB über dem lokalen Rauschboden mit Frequenz, SUB-Abstand und Pegel. Die DC-Umgebung wird beim Suchen ausgeklammert. Mit abgeschlossenem Eingang können sichtbare Linien auch durch lokale Einstrahlung entstehen.

Bei 1,8 und 3,5 MHz wird jede Aufnahme zusätzlich nach Trägerabzug ausgewertet. Die FFT-Suche verwendet einen Bereich von ±100 Hz um 122,88 MHz / 90 (rund 1.365.333 Hz) beziehungsweise um dessen zweite Harmonische (rund 2.730.667 Hz). Die Phasenentwicklung blockweiser I/Q-Korrelationen verfeinert die Frequenz über die gesamte Aufnahme. Aus der Korrelation bei dieser Frequenz folgt die komplexe Amplitude. Der rekonstruierte Träger wird von den Samples subtrahiert. Daraus entstehen ein neues Histogramm, eine neue I/Q-Punktwolke und ein neuer I/Q-RMS-Wert. Rohmessung und Trägerabzug bleiben separat sichtbar und verwenden dieselbe Aufnahme. Wenn die FFT keinen ausreichend starken Kandidaten liefert oder die Korrelation keinen stabilen Träger bestätigt, zeigt der Controller den Grund an.

Nach Abschluss bietet **PDF-Bericht herunterladen** die Übersicht aller Frequenzen, die Messwerttabellen und pro gemessener Kombination die beiden I/Q-Diagramme und Störlinien als A4-Bericht an. Der Browser erzeugt den Bericht lokal. Bei einem Abbruch nach den ersten Ergebnissen kennzeichnet das PDF die Reihe als unvollständig. Der Download bleibt beim Schließen und erneuten Öffnen des Dialogs verfügbar, solange die Seite geöffnet ist.

#### Generator-Messungen bei 14 MHz

Nach der 50-Ω-Messreihe bietet der Assistent die Generator-Messungen an. Er prüft den Sendeschutz erneut und führt durch den Anschluss am selben SUB-Eingang. Vor jeder Aufnahme zeigt er Frequenz und Pegel **am Eingang** an und wartet auf die Bestätigung. Der Controller versucht bei der 14-MHz-Rauschmessung und für die Generator-Aufnahmen, RF-Gain auf Maximum und AGC auf Aus zu stellen. Er liest beide Werte zurück und stellt die ursprünglichen Einstellungen wieder her. Fehlt die Bestätigung, bleiben die digitalen Pegel gekennzeichnet und die absolute Auswertung entfällt.

- **Pegelkalibrierung und NF.** SUB 14,000 MHz, Generator 14,050 MHz, standardmäßig −80 dBm. Der komplexe Träger liefert je Profil `K = P(I/Q in dBFS) − P(Generator in dBm)`. Das 50-Ω-Rauschen wird in einem 5-kHz-Fenster um 14,050 MHz mit Hann-Messbandbreite in dBFS/Hz bestimmt. Bei übereinstimmendem Eingang und bestätigten Einstellungen liefert die Paarauswertung `N(Eingang) = N(I/Q) − K` in dBm/Hz, Rauschleistung in 1 kHz und die geschätzte NF `N(Eingang) + 174` bei 290 K. Der Träger muss mindestens 30 dB über dem lokalen FFT-Rauschboden liegen. Die Eingangsreferenz gilt für das jeweilige 14-MHz-Profil. [ITU-R SM.1838-1](https://www.itu.int/rec/R-REC-SM.1838-1-202308-I/en)
- **Linearität.** Generator 14,050 MHz. Jeden Generatorpegel vor dem Messpunkt manuell einstellen. Der Dialog beginnt mit −100 dBm und führt in 5-dB-Schritten bis −40 dBm. Wenn sich ein Kompressionsintervall ergibt, folgen Messungen in 1-dB-Schritten. Der Vergleich je Profil zeigt I/Q-Pegel, Abweichung von der Kleinsignal-Referenz und etwaige Anschläge im digitalen Sampleformat.
- **Frequenzgang.** Generator 14,000 MHz bei −80 dBm. SUB durchläuft 193 Positionen von 13,040 bis 14,960 MHz in 10-kHz-Schritten. Jede Aufnahme dauert 250 ms. Die Kurve zeigt relative Pegel und obere Pegelgrenzen, wobei DC und Nyquist als Messlücken ausgewiesen werden. Für den Vergleich mit DIGI-SEL gilt dasselbe Profil (P.AMP Aus, ATT 0 dB und IP+ Aus). Die analogen HF-Filter wirken in beiden Kurven mit.
- **Spiegelunterdrückung.** SUB 14,000 MHz, Generator 14,200 MHz bei −60 dBm. Der gemessene Nutzton bestimmt den negativen Offset für die Spiegelkorrelation. Die Tabelle gibt je Profil die IRR oder eine Untergrenze aus der lokalen Messgrenze an.

Der PDF-Bericht wird nach jedem erfassten Generator-Schritt aktualisiert. Der Generator wird am Messplatz bedient. Der Controller schaltet die Empfangsprofile und SUB-Frequenzen automatisch.

Beim Abschluss oder nach einem Abbruch führt der Assistent durch das Entfernen des Messaufbaus. Auch nach einer getrennten Browserverbindung öffnet er diesen Schritt erneut, solange der Sendeschutz aktiv ist. Nach der Bestätigung stellt er den vorherigen Zustand von TX Inhibit wieder her. RF POWER bleibt bei 0 %.

Im Menü **Wasserfall** setzen **Untere Schwelle** und **Obere Schwelle** den gemeinsamen dBFS-Anzeigebereich und färben vorhandene Zeilen entsprechend ein. Der Browser speichert beide Schwellen pro Band und stellt sie beim Bandwechsel wieder her. Für Bänder ohne eigene Werte gelten die früher global gespeicherten Schwellen oder standardmäßig −120 und −25 dBFS. Die **Diagrammfarbe** gilt für alle Bänder und für beide Spektren und Wasserfälle.

**Audio einschalten** oben rechts neben der Empfangsanzeige aktiviert den Empfangston und öffnet das gewählte Mikrofon. Wenn der Browser den Mikrofonzugriff blockiert, bleibt der Empfangston verfügbar. **Audio ausschalten** beendet beides. Nach einer Verbindungsunterbrechung lässt sich Audio mit demselben Button wieder einschalten. Unter **Setup → Wiedergabegerät** stehen der Systemstandard und die vom Browser freigegebenen lokalen Audioausgänge zur Auswahl. Die Auswahl schaltet auch bei laufendem Empfang sofort um und wird im Browser gespeichert.

Unter **Setup → Eingabegerät** lässt sich das Mikrofon auswählen. Steht zunächst nur **Systemstandard** zur Auswahl, zeigt der Browser nach **Soundkarten freigeben …** oder **Mikrofone freigeben …** seine Geräte an. Die Auswahl wird im Browser gespeichert. Im Empfangsbetrieb wechselt ein bereits geöffnetes Mikrofon sofort auf das neu gewählte Gerät.

Unter dem Zoom-Wasserfall stehen Empfangslautstärke, Sendeleistung und PTT. Der Regler **Sendeleistung** zeigt den RF-POWER-Sollwert des IC-7610 in Prozent. Im Empfang sendet die WebGUI Änderungen beim Loslassen des Reglers und zeigt den zurückgelesenen Wert. Änderungen direkt am Funkgerät übernimmt sie im Empfang etwa alle 500 ms. Während TX ist der Regler gesperrt und nach der Rückkehr zu RX wird der Wert neu gelesen. PTT ist verfügbar, sobald das Mikrofon geöffnet ist, der Icom RX meldet und der LAN-Audiokanal bereit ist. Unter **Setup → PTT-Modus** speichert der Browser die Wahl zwischen **Halten** und **Rasten**. Im Haltemodus endet TX beim Loslassen. Im Rastmodus endet TX bei der nächsten Betätigung oder nach fünf Minuten. Die **Leertaste** arbeitet außerhalb von Eingabefeldern im gewählten Modus.

Unter **Empfang → RX-Vorverstärker (SUB)** stehen Aus, Stufe 1 und Stufe 2 zur Auswahl. Das betrifft den SUB-Empfänger, der die I/Q-Daten liefert. Unter **Setup → TX-Kompressor** lässt sich der Sprachkompressor ein- und ausschalten. Die WebGUI übernimmt im Empfang den jeweils vom IC-7610 bestätigten Zustand.

Beim Aufbau der LAN-CI-V-Verbindung und bei jedem Bandwechsel setzt das Backend **MIC GAIN** auf 50 % (CI-V-Wert 128). Falls das Gerät sendet, wartet das Backend damit bis zur Rückkehr zu RX.

Für Phonie-TX müssen DATA und Split ausgeschaltet sein. Im Gerätemenü unter **Connectors → MOD Input** muss **DATA OFF MOD** auf **LAN** stehen. Der separate **LAN MOD Level** bestimmt den Sendepegel. Der Browser überträgt während Software-PTT Mono-PCM16 mit 16 kHz. Der IC-7610 bestätigt TX und RX über CI-V.

Neben der **PTT** zeigt die WebGUI beim Empfang das S-Meter des auf die Empfangsfrequenz abgestimmten MAIN-Empfängers. Der Balken reicht von S0 bis S9 +60 dB. Der Zahlenwert wird zwischen den dokumentierten CI-V-Kennpunkten angenähert. Beim Senden wechselt die Anzeige auf die vom IC-7610 gemeldete Ausgangsleistung und das SWR. Die Wattangabe ist aus den Kennpunkten der Po-Anzeige abgeleitet. Das SWR erscheint bei gemeldeter HF-Leistung und wird oberhalb des letzten dokumentierten Kennpunkts als **> 3:1** angezeigt.

Die Wasserfälle halten während TX an. Fokusverlust, fehlende Audiodaten und ein ausbleibendes PTT-Lebenszeichen lösen die Software-PTT in beiden Modi. Bei Rast-PTT erzwingt das Backend nach fünf Minuten die Rückkehr zu RX. Der **Time-Out Timer (CI-V)** am Icom begrenzt die Sendedauer auch bei einem Ausfall der LAN-Strecke zum Gerät.

Wenn Chromium zunächst nur den Systemstandard anzeigt, öffnet **Soundkarten freigeben …** den Freigabedialog für die Geräteliste. Chromium verwendet hierfür die Mikrofonberechtigung. kmcontrol schließt den Mikrofonstream sofort und verarbeitet daraus keine Audiodaten. Browser mit einem eigenen Freigabedialog für Audioausgänge bieten **Wiedergabegerät freigeben …** an. Browser ohne direkte Geräteauswahl verwenden den Systemstandard.

Die IPv4-Adressen des IC-7610 und des Raspberry Pi stehen ebenfalls direkt unter **Setup**. Enter oder das Verlassen des jeweiligen Felds übernimmt eine gültige Adresse und baut die entsprechende Verbindung neu auf. Das Backend speichert Adressen und Lautstärke benutzerspezifisch. Es speichert USB oder LSB pro Band und stellt die Auswahl beim Bandwechsel wieder her. Im Sprachbetrieb gilt das Seitenband für die Software-Demodulation und für MAIN am IC-7610. Für Bänder ohne eigene Einstellung gilt die früher global gespeicherte Auswahl oder standardmäßig LSB. Bei RTTY und SSTV schaltet der Controller im gewählten Seitenband zusätzlich DATA1 ein. FT4 und FT8 verwenden USB-D1. In der Zoom-Ansicht gilt wieder das gespeicherte Seitenband mit DATA aus. Für Digital-TX muss **DATA1 MOD** auf **LAN** stehen und Split ausgeschaltet sein.

Unter **Filter** stehen wie bei QO100 die Presets **3,9**, **2,7** und **2,4 kHz**, die beiden Filtergrenzen und **Rauschreduktion**. Die Grenzen liegen im Bereich 100–4000 Hz, lassen sich in 0,5-Hz-Schritten einstellen und bleiben mindestens 500 Hz auseinander. Ein Preset behält die untere Grenze, soweit seine Bandbreite Platz hat. Der Zoom markiert den Durchlass bei USB rechts und bei LSB links von MAIN. Das Backend speichert die Filtergrenzen und Rauschreduktion gemeinsam für alle Bänder. Die Vorgabe lautet 100–4000 Hz und 0 % Rauschreduktion.

Das Backend mischt die Differenz zwischen der MAIN-Softwarefrequenz und der bestätigten SUB-Frequenz aus dem I/Q-Strom auf Basisband. LiquidDSP dezimiert auf 12 kSamples/s und filtert das gewählte Seitenband mit dem 513-Tap-Kaiser-FIR aus dem QO100-Konzept. Bei einer Änderung der Filtergrenzen überblendet das Backend zwischen den Filtern über 20 ms. Die automatische Verstärkungsregelung nutzt den mittleren Pegel hinter dem Seitenbandfilter und kann schwache Signale um bis zu 72 dB anheben. SpeexDSP verarbeitet das Audio bei 12 kHz mit bis zu 30 dB eingestellter Rauschdämpfung und überblendet beim Aktivieren oder Deaktivieren. Bei 0 % bleibt das trockene Audio erhalten. Anschließend wird Mono-Audio mit 48 kSamples/s und Spitzenbegrenzung an den Browser geliefert.

Unter **Filter → Notch** stehen **Aus**, **Man** und **Auto** zur Auswahl. Im manuellen Modus stellt der kleine Regler die Sperrfrequenz von 100 bis 4000 Hz in 1-Hz-Schritten ein. Im Auto-Modus sucht das Backend bei eingeschaltetem Audio nach einem schmalen, stabilen Ton im Durchlassbereich und zeigt dessen Frequenz an. In beiden Modi dämpft ein LiquidDSP-Notch mit 400 Hz Bandbreite bei −3 dB den Ton nach dem Seitenbandfilter und vor der Verstärkungsregelung. Das Backend speichert Modus und manuelle Frequenz gemeinsam für alle Bänder. Die Voreinstellung ist Aus mit 1000 Hz für Man.

Die Empfangsausschnitte folgen dem [IARU-Region-1-HF-Bandplan](https://www.iaru-r1.org/wp-content/uploads/2019/08/hf_r1_bandplan.pdf). 10 m verwendet die gewünschten Anzeigeabschnitte 28–29 und 29–30 MHz. Der CB-Ausschnitt umfasst [alle 80 deutschen CB-Kanäle](https://www.bundesnetzagentur.de/865198). Die Ränder sind mit 5 bis 25 kHz Reserve schattiert. Bei 160 bis 12 m liegt die Mitte 15 kHz unter dem unteren Anzeigerand. Bei 10 m und CB liegt die Mitte innerhalb des Ausschnitts. Bei CB ist sie mit 26,620 MHz nahe am unteren Bandrand.

### SSTV

Die SSTV-Ansicht dekodiert Martin 1, Martin 2, Scottie 1, Scottie 2, Robot 36 und Robot 72 aus dem digitalen MAIN-Audio mit 12 kHz in USB oder LSB. Bei **Auto** identifiziert die VIS-Tonkennung die Betriebsart. Der Decoder kann außerdem anhand der Sync-Impulse in ein laufendes Bild einsteigen. Die empfangenen Zeilen erscheinen dann als Teilbild. Der Browser-Ton kann beim Empfang ausgeschaltet bleiben.

Martin und Scottie übertragen 320 × 256 Pixel im RGB-Verfahren. Robot 36 und 72 übertragen 320 × 240 Pixel mit Helligkeits- und Farbdifferenzsignalen. Robot 36 verteilt die beiden Farbkomponenten auf benachbarte Zeilen. Der Decoder setzt jeweils beide Zeilen zusammen, sobald ihre Farbdaten vorliegen.

Die **TX-Betriebsart** wird separat gewählt und bestimmt das Raster im Bildeditor sowie beim Upload. Nach Bestätigung aller Bildzeilen erzeugt das Backend PCM16-Mono bei 16 kHz und nutzt die PTT- und LAN-Audiosteuerung des IC-7610 wie bei RTTY. Die weiße Linie folgt der vom Audiostrom gemeldeten Zeile unter Berücksichtigung des Sendepuffers. Sie erscheint nach der Moduskennung und verschwindet bei Ende oder Abbruch.

Der SSTV-Codec und der Bildeditor gehen auf `QO100_TRX2` zurück. Die Tonfolgen und Zeitwerte beruhen auf den von N7CXI dokumentierten Betriebsarten. [SSTV-Spezifikation von N7CXI](https://www.classicsstv.com/downloads/daytonpaper.pdf)

### FT4 und FT8

Unter **Empfangsansicht → FT4/FT8** erscheinen Wasserfall, UTC-Slotfortschritt, alle Decodes und die Nachrichten mit eigenem Rufzeichen. Beim Öffnen, bei Betriebsart- oder Bandwechsel stimmt MAIN auf die hinterlegte Standardfrequenz ab. **CQ-only** filtert die obere Liste.

Die WebGUI speichert gültige Änderungen an Rufzeichen, QTH-Locator, Audiooffset, TX-Pegel und FT8-QSO-Anzahl nach einer Sekunde ohne Eingabe. Sind im Backend noch keine Stationsdaten gespeichert, übernimmt es beim Öffnen die gültigen Angaben aus dem Browser. Änderungen an Rufzeichen, Locator, Audiooffset oder der aktiven QSO-Anzahl beenden laufende QSOs. Ein neuer TX-Pegel wirkt ab dem nächsten Audiopaket.

Das Backend übergibt das USB-Audio aus dem I/Q-Strom als 12-kHz-Mono-PCM an libft8multi. Der Pi liefert den I/Q-Samplezähler. Das Backend verankert ihn anhand der UTC-Ankunftszeit und zählt die Samples über TCP-Blöcke und Empfangslücken hinweg. Für FT4 und FT8 muss die Systemuhr am Backend synchronisiert sein. Die Dekodierung läuft auch ohne Stationsdaten und bei ausgeschaltetem Browser-Audio. Sie verwendet die wirksame MAIN-Frequenz der Software. Für FT-TX muss der IC-7610 diese Frequenz über LAN bestätigen.

Die FT-Ansicht schaltet Notch und Rauschreduktion vorübergehend aus. Am IC-7610 stellt der Controller MAIN auf USB-D1 mit 3,6 kHz Filterbreite und zentriert Twin PBT. Der IC-7610 deaktiviert den Sprachkompressor im DATA-Modus. Beim Verlassen der FT-Ansicht stellt der Controller die vorherigen USB-D-Filtereinstellungen wieder her.

FT-TX wird automatisch freigegeben, sobald die Stationsdaten gültig sind und der Sendeweg bereit ist. Ein Klick auf einen Decode übergibt die Station und den Empfangsslot an libft8multi. **Auto-Modus** bietet **Aus**, **CQ rufen** und **CQ und Direktanrufe beantworten**. Beim automatischen Antworten überspringt libft8multi fremde CQs von Stationen, mit denen in den letzten 72 Stunden bereits ein QSO abgeschlossen wurde. Ab libft8multi 0.3.6 beantwortet **CQ und Direktanrufe >=0dB beantworten** CQs und Direktanrufe automatisch, wenn das dekodierte Signal mindestens 0 dB erreicht und mit der Station in den letzten 72 Stunden kein QSO abgeschlossen wurde. Der Filter greift bei der Auswahl neuer Stationen. **Abbrechen** stoppt die Aussendung, alle QSOs und die Automatik. Das Backend beendet den FT-Sendebetrieb auch beim Verlassen der FT-Ansicht, bei Umstimmung und bei Verbindungsverlust.

Mit **Auf RX-Offset antworten** sendest du nach einem Stationsklick oder bei einer automatischen CQ- oder Direktantwort auf dem gehörten Audiooffset. Jeder Kontakt behält seinen auf ganze Hertz gerundeten Empfangsoffset bis zum QSO-Ende. Bei parallelen Kontakten prüft libft8multi einen Mindestabstand von 250 Hz für FT4 und von 50 Hz für FT8. Bei zu geringem Abstand überspringt die Automatik den Anruf. Beim Stationsklick meldet der Controller den Konflikt. Bei eingeschalteter Option richtet sich der Dekodierbereich nach den zulässigen Sendeoffsets. Ältere libft8multi-Versionen unterstützen auf RX-Offsets ein QSO gleichzeitig. Nach einer Änderung kannst du den gewünschten Auto-Modus erneut auswählen.

Mit **Parallele QSOs** legst du für FT4 und FT8 getrennt fest, wie viele Stationen im selben TX-Slot bedient werden können. Der Standardwert ist jeweils 1, die Obergrenze ist 3. Für mehrere QSOs liegt der höchste Sendeoffset bei 2.830 Hz. Bei ausgeschalteter RX-Offset-Option belegen neue QSOs feste Offsets ab dem eingestellten Audiooffset, im Abstand von 250 Hz bei FT4 und 50 Hz bei FT8. Ab libft8multi 0.3.5 setzt sich die Folge bei 300 Hz fort, sobald ein geplanter Offset über 2.830 Hz läge. Bei 2.800 Hz ergeben sich für FT4 2.800, 300 und 550 Hz. Das GUI zeigt die geplanten festen TX-Offsets nach dem Speichern an. Eigene CQ-Rufe und Freitext verwenden den ersten festen Offset. Die Töne müssen außerdem in die am Funkgerät eingestellte Sende-TBW passen. Die Statuszeile zeigt die aktiven Stationen mit ihrem jeweiligen Offset. [IC-7610-Bedienungsanleitung zur Sende-TBW](https://www.icomeurope.com/wp-content/uploads/2026/01/IC-7610_GER_BM_8.pdf#page=54)

In beiden automatischen Antwortmodi kann ein passender CQ- oder Direktanruf einen frei gewordenen QSO-Platz belegen, während andere QSOs noch laufen. Die Antwort verwendet deren gemeinsamen Sende-Slot.

Neben der nächsten Aktion zählt **TX in …** bis zum eingeplanten Start. Solange der Decoder noch das Antwortfenster auswertet, zeigt **TX frühestens in …** den frühestmöglichen Start an.

**Einmal senden** sendet bis zu 13 Zeichen FT-Freitext. Die Slotwahl daneben gilt für einen manuellen CQ-Ruf. **TX-Pegel** regelt die Tonamplitude und **Sendeleistung** die HF-Leistung. Das Backend resampelt das Audio für den 16-kHz-LAN-Kanal. `--ft-ptt-lead-ms` konfiguriert den PTT-Vorlauf. Der Standardwert ist 280 ms.

libft8multi schreibt abgeschlossene QSOs in `ft4-ft8.adi` im lokalen Datenverzeichnis des Backends. Unter Linux ist das standardmäßig `~/.local/share/kmcontrol/kmcontrol-backend/`. Neue Einträge verwenden die bestätigte Dial-Frequenz in `FREQ`. Über **ADIF:** im FT-Fenster lässt sich das gesamte Logbuch herunterladen.

Das Backend prüft das Logbuch beim Start und danach stündlich. Es entfernt QSOs, deren UTC-Endzeit mehr als sieben Tage zurückliegt, und wartet dabei gegebenenfalls das laufende FT-QSO ab. Fehlt die Endzeit, verwendet es die Startzeit. Einträge ohne auswertbaren Zeitstempel bleiben erhalten. Die Erkennung der letzten 72 Stunden funktioniert weiterhin über dieses Logbuch.

Für den automatischen Upload neuer QSOs hinterlegst du unter **Setup → QRZ.com-Logbuchschlüssel** den API-Schlüssel. Das Backend speichert ihn mit Dateirechten `600` als `ft4-ft8.adi.qrz-key` neben dem Logbuch. Die Kachel zeigt nach dem Öffnen den Status an und lässt das Eingabefeld leer. **Schlüssel entfernen** deaktiviert den Upload dauerhaft. Ein bereits gesetzter `KMCONTROL_QRZ_API_KEY` gilt bis zum ersten Speichern oder Entfernen in der Kachel. Ein geänderter Schlüssel wirkt sofort und beendet einen laufenden FT-Austausch. Die FT-Ansicht zeigt Ergebnis oder Fehler für ADIF und QRZ an.

### TCP-Schnittstelle der Web-Bridge

Das Backend lauscht auf `127.0.0.1:50020` (TCP). Nachrichten sind UTF-8-JSON-Objekte, jeweils mit einem LF abgeschlossen. Frequenzen werden in Hz angegeben.

- Nach Verbindungsaufbau sendet das Backend `{"type":"bands","version":1,"zoom_half_span_hz":30000,"bands":[…]}`. Jedes Band enthält `id`, `label`, `low_hz`, `high_hz`, `display_low_hz`, `display_high_hz` und `center_hz`.
- Die GUI wählt ein Band mit `{"op":"band","id":"40m"}`. Die anderen IDs kommen aus der Bandliste.
- Der Status hat die Form `{"type":"state","phase":"live","band":"40m","text":"Live"}`. Phasen sind `idle`, `connecting`, `tuning`, `live` und `error`. Das Feld `band` fehlt bei Meldungen ohne Bezug zu einer Bandauswahl.
- `{"type":"spectrum","band":"40m","levels_db10":[…]}` enthält von links nach rechts gleichmäßig verteilte Maximalpegel pro Anzeigespalte. Die Werte in `levels_db10` sind Zehntel-dBFS.
- `{"type":"zoom-spectrum","band":"40m","center_hz":7100000,"levels_db10":[…]}` übergibt 4.097 FFT-Bins von links nach rechts. Die Mitte ist der FFT-Bin, der MAIN am nächsten liegt. Außerhalb des nutzbaren I/Q-Bereichs stehen die Pegel auf −160 dBFS.
- Die GUI fordert mit `{"op":"set_main","hz":7100000}` eine MAIN-Frequenz in Hz innerhalb des aktuellen Spektrums an.
- `{"op":"step_main","steps":3}` verstellt MAIN innerhalb des aktuellen Spektrums relativ um drei Schritte zu je 50 Hz. Negative Schritte senken die Frequenz. Mehrere Eingaben werden lokal zusammengezählt. Der CI-V-Thread übernimmt jeweils den neuesten Sollwert.
- `{"type":"main","hz":7100000,"confirmed":false}` meldet die sofort aktive Softwarefrequenz. `confirmed:true` liegt nach der CI-V-Rückmeldung vor. `hz:0` steht für einen unbekannten Wert. `{"type":"main-status","text":"…"}` enthält die Rückmeldung der MAIN-Steuerung. Das Backend setzt und liest MAIN per CI-V `25 00`. Ein vorübergehender LAN-Ausfall lässt die Demodulation auf der zuletzt bekannten Softwarefrequenz weiterlaufen.

- `{"op":"get_setup"}` fordert die Einstellungen erneut an. Das Backend sendet sie auch beim Verbindungsaufbau.
- `{"type":"setup","radio_ip":"192.168.10.133","pi_ip":"192.168.10.140","mode":"LSB","volume":35,"qrz_configured":false}` enthält die aktiven Einstellungen und den Status des QRZ-Schlüssels.
- `{"op":"setup","pi_ip":"192.168.10.140","request_id":1}` übernimmt eine oder beide mitgegebenen IPv4-Adressen (`radio_ip` und `pi_ip`). Das Backend meldet das Ergebnis mit `{"type":"setup-result","request_id":1,"ok":true,"text":""}` und spiegelt dabei die optionale `request_id`.
- `ft_qrz_key` setzt mit `key` den QRZ-Logbuchschlüssel. Ein leerer String entfernt ihn. `setup-result` meldet das Ergebnis.
- `{"op":"rx_filter","low_hz":300,"high_hz":2700,"nr_percent":30,"request_id":1}` setzt den RX-Filter und die Rauschreduktion. Das Backend meldet seine Werte bei Verbindungsaufbau und nach Änderungen als `type:"rx-filter"`, mit der Request-ID und bei Bedarf einer Meldung in `text`.
- Derselbe Befehl akzeptiert optional `"notch_mode":"off"` (oder `"manual"`, `"auto"`) und `"notch_hz":1000`. Die Antwort enthält die Notch-Einstellungen und `notch_detected_hz`. Im Auto-Modus signalisiert `{"type":"notch-frequency","hz":1234}` eine neue erkannte Frequenz. Ohne erkannten Ton ist der Wert `null`.
- `ft_mode` wählt `FT4`, `FT8` oder `off`. `ft_config` speichert `callsign`, `locator`, `tx_hz`, `tx_level`, optional die gemeinsame Einstellung `reply_on_rx_frequency` (Boolean) und optional `max_parallel_qsos` von 1 bis 3 für die gewählte FT-Betriebsart. `ft-state` meldet `reply_on_rx_frequency`, die Unterstützung für parallele RX-Offsets in `reply_on_rx_frequency_parallel`, die wirksame QSO-Anzahl, `parallel_qso_spacing_hz`, `parallel_max_offset_hz` und mit libft8multi ab 0.3.5 die geplanten festen `tx_offsets_hz`. Bei Antworten auf dem RX-Offset enthält `active_qsos` die tatsächlich zugewiesenen Sendeoffsets. `ft_auto` wählt mit `auto` zwischen `off`, `call-cq` und `answer-cq`. Wenn `ft-state` die Unterstützung mit `answer_cq_min_0db: true` meldet, steht auch `answer-cq-min-0db` zur Wahl. `ft-reply` bestätigt diese Auswahl nach Verarbeitung durch die Bibliothek. `ft_cq` akzeptiert optional `parity` (0 oder 1). `ft_start_qso` übernimmt `peer` und optional die `decode_id` aus einem `ft-decode`. `ft_free_text` sendet `text`, `ft_abort` bricht ab.
- `ft-state` meldet die Einstellungen, Betriebsart, UTC-Zeit und den QSO-Zustand. `active_qsos` enthält `peer`, `state`, `tx_hz` und `retries` für jeden aktiven Kontakt. `next_tx_ms` enthält den nächsten Audiostart in UTC-Millisekunden oder `null`. `next_tx_planned` kennzeichnet einen eingeplanten Start. `ft-decode` und `ft-tx` enthalten UTC-Slot in Millisekunden, Dial-Frequenz, Audiooffset und strukturierte Nachricht. `ft-notice` meldet QSO-Ergebnis, Slot- und Funkgerätefehler sowie ADIF- und QRZ-Status. `ft-reply` bestätigt die Eingabe oder Warteschlangenannahme mit der mitgeschickten `request_id`.
- `{"type":"tx-meters","po":143,"swr":48}` enthält die CI-V-Rohwerte des Po- und SWR-Meters während TX. Fehlende Werte sind `null`. Der Po-Messwert entspricht bei 143 ungefähr 50 W, SWR 48 entspricht 1,5:1.
- `{"type":"rx-meter","level":120}` enthält im Empfang den CI-V-Rohwert des MAIN-S-Meters (`29 00 15 02`). 0 entspricht S0, 120 entspricht S9 und 241 entspricht S9 +60 dB. Bei fehlender Antwort steht dort `null`.
- `{"op":"rf_power","percent":25}` setzt den RF-POWER-Sollwert im Bereich 0 bis 100 über CI‑V. `{"type":"rf-power","percent":25,"text":""}` meldet den am IC-7610 gelesenen Wert. Bei fehlendem Rücklesewert steht dort `null`.
- `{"op":"compressor","value":1}` schaltet den TX-Kompressor ein (`0` aus). `{"op":"preamp","value":2}` setzt den SUB-Vorverstärker (`0` aus, `1` Stufe 1, `2` Stufe 2). Das Backend meldet den Rücklesewert mit `{"type":"compressor","value":1,"text":""}` beziehungsweise `{"type":"preamp","value":2,"text":""}`. Bei fehlendem Rücklesewert steht dort `null`.
- `{"op":"sideband","band":"40m","mode":"USB"}` wählt und speichert USB oder LSB für das ausgewählte Band. Beim Bandwechsel meldet das Backend die wiederhergestellte Einstellung mit `{"type":"sideband","band":"40m","mode":"USB"}`. `main-sideband` meldet das per CI-V bestätigte Seitenband mit `data:true` für DATA1 oder einen Fehler in `text`. `{"op":"volume","percent":35}` setzt die Lautstärke im Bereich 0 bis 100.
- `{"op":"audio_output","output":"browser"}` schaltet Browser-Audio ein. `off` schaltet den Ton aus. Eine neue TCP-Verbindung beginnt mit ausgeschaltetem Ton.
- `{"type":"audio","pcm":"…"}` enthält genau 960 Mono-Samples in PCM16 Little Endian, Base64-kodiert. `{"type":"audio-reset"}` verwirft gepuffertes Browser-Audio, etwa beim Wechsel der I/Q-Mitte.
- `{"op":"ptt","action":"start","id":1,"mode":"toggle"}` fordert Rast-PTT mit Fünf-Minuten-Timeout an. `hold` ist der Standardmodus. `keepalive` und `stop` verwenden dieselbe ID. `{"op":"tx_audio","id":1,"pcm":"…"}` übergibt einen Base64-kodierten Block mit 320 PCM16-Mono-Samples bei 16 kHz. `{"type":"tx","phase":"tx","ready":true,"text":""}` meldet bestätigtes TX. Die Phase `rx` meldet bestätigten Empfang.

- `sstv_mode` wählt `auto`, `M1`, `M2`, `S1`, `S2`, `R36`, `R72` oder `off`. `sstv_step` stimmt MAIN mit `steps` in 10-Hz-Schritten ab. Auf `sstv-begin` folgen `sstv-line` mit Zeilennummer und Base64-kodiertem RGB24 sowie `sstv-end`.
- `sstv_tx_prepare` übergibt `id`, `mode` (`M1`, `M2`, `S1`, `S2`, `R36` oder `R72`), `dial_hz` und `level` (1–100). Nach `sstv-tx-upload` mit `next_row` sendet der Browser vier aufeinanderfolgende `sstv_tx_chunk` mit je zwei Base64-kodierten RGB24-Zeilen. Nach Bestätigung aller Zeilen (240 bei Robot, sonst 256) fordert `sstv_tx_start` PTT an. `sstv_tx_keepalive` und `sstv_tx_stop` verwenden dieselbe ID. `sstv-tx-state` meldet Beginn, Ende oder Fehler. `sstv-tx-progress` meldet während der Bildausgabe die aktuelle Zeile als nullbasierte `row`.

### Browser-WebSocket

`/ws` akzeptiert JSON-Objekte als Textnachrichten. Statusmeldungen des Backends kommen ebenfalls als JSON-Text. Die Bridge sendet Spektren und Browser-Audio als Binärnachrichten mit 28 Byte Kopf und anschließenden vorzeichenbehafteten 16-Bit-Werten. Mehrbytefelder sind Little Endian.

| Offset | Inhalt |
| --- | --- |
| 0 | ASCII `IC76` |
| 4 | Formatversion 1 als Byte |
| 5 | 1 für Fullband, 2 für MAIN-Zoom, 3 für Browser-Audio |
| 6 | Anzahl der Werte als uint16 |
| 8 | MAIN-Mitte in Hz für Zoom, 0 für Fullband, Samplefrequenz 48000 für Audio, jeweils uint32 |
| 12 | Band-ID mit bis zu 15 ASCII-Zeichen und Nullauffüllung, bei Audio nullgefüllt |
| 28 | FFT-Pegel in Zehntel-dBFS oder PCM-Samples als int16 |

Für Browser-Mikrofondaten nimmt die Bridge 648 Byte lange Binärnachrichten an. Auf `ICTX` und die vier Byte lange PTT-ID in Little Endian folgen 640 Byte Mono-PCM16 in Little Endian.

Der Backend-Anschluss zum Pi folgt dem [bestehenden I/Q-Protokoll](../raspberry/README.md#tcp-format).
