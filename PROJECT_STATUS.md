# Projektstatus – üxzView

**Version 0.6.4**

C++20 und Qt 6; inspiriert von IrfanView und nomacs. Zielplattformen sind Windows 10 ab 1809, Windows 11, Linux und macOS. Fertige Pakete werden zunächst für Windows x64 vorbereitet. Native Windows-10-/Linux-/macOS-Prüfungen bleiben offen.

## Aktueller Funktionsumfang

- Bild-/Ordnernavigation, Auswahlzoom, Vollbild, Diashow, Animationen und mehrseitige Bilder; optionale Nachbarvorschauen und rechts angeordnete Befehlssuche.
- Größenänderung einschließlich exakter Pixelverdopplung, nachjustierbare Freistellrahmen mit eigenen Seitenverhältnissen, Drehen, Farbkorrektur und Bild-Undo.
- Text einfügen mit gemeinsamer Vorschau und Farbpipette für einzelne Originalpixel.
- Visuelle Stapelverarbeitung mit Profilen, Wasserzeichen, direktem Start, automatischer Zielprüfung, Such-/Formatfiltern und optionalem CSV-Protokoll; klassische Batch-Konvertierung und Umbenennung.
- Bildverwaltung mit Bewertungen, Farbmarkierungen, Metadatensuche, identischen Dateien und Ähnlichkeitskandidaten; Systempapierkorb.
- Offline-Texterkennung und QR-/Barcode-Lesen für ganze Bilder oder eine Auswahl. Beide Engines und fünf OCR-Sprachen sind unter `tools` mitgeliefert, einzeln entfernbar und nur bei Bedarf aktiv. Speicherorte sind konfigurierbar.
- Getrennte Bildformat- und Funktionserweiterungen; Portabelmodus für Einstellungen, Profile, Bewertungen und Erweiterungen.
- Deutsche, englische, französische, japanische und koreanische Oberfläche; Windows-Dateizuordnung und native Build-Anleitungen für alle Zielplattformen.

Funktionen: [README](README.md). Bedienung und Einstellungen: [Tastatur](docs/KEYBOARD.md), [Einstellungen](docs/SETTINGS.md), [Portabelmodus](docs/PORTABLE.md), [Erweiterungen](docs/TOOL_EXTENSIONS.md).

## Letzte Änderungen

- 0.6.4 lädt geeignete JPEGs beim Windows-Start parallel zum Fensteraufbau und reduziert die Zahl der für den ersten JPEG-Export geladenen Bibliotheken. Weitere Änderungen betreffen Exportmetadaten, abweichende Dateiendungen, große Ordner, gemeinsam genutzte Profile, den Portabelmodus und die Zuordnung von Bewertungen. [Änderungsprotokoll](CHANGELOG.md)

- 0.6.0: Ein Speichern in ein anderes Verzeichnis ist jetzt ein Export statt eines Umzugs. Das bearbeitete Original bleibt geöffnetes Dokument und behält sein Arbeitsverzeichnis, sodass ein weiteres Strg+S wieder das Original schreibt; nur ein Speichern im aktuellen Verzeichnis übernimmt die neue Datei als Dokument. Der neue Ablauf ist mit `IxTests::saveIntoAnotherDirectoryKeepsTheOpenDocument` abgedeckt (Überschreibungsfrage, unverändertes Original, erneuter Save).
- 0.6.0: Duplikatergebnisse behalten ihre anwendungsweite Modalität und werden auf macOS nicht mehr durch `open()` in ein Sheet umgewandelt. Die Unterprozesstests senden jetzt tatsächlich ASCII-Aktions-IDs und prüfen Aktion, Titel, Fenstertyp und Modalität. Eine Testsperre erzwingt den bisherigen Fortschrittsdialog-Grenzfall; zwei neue Fälle schließen Ergebnisse direkt beim Einblenden. [Frische Prüfung und Grenzen](docs/REVIEW_2026-11-10.md).
- 0.6.0: jpegli ist als gemeinsamer JPEG-Encoder für Speichern und Stapelverarbeitung fest eingebaut. Einstellungen bieten Originalformat-Vorrang oder ein festes Ausgabeformat; ein Formatwechsel schlägt einen neuen Zielpfad vor. Die Einstellungsseiten sind kompakter, große Klickflächen bleiben erhalten. Lizenz-/Quellennachweise enthalten die nativen Komponenten und Build-Werkzeuge; die Paketprüfung kontrolliert die mitgelieferten Texte. Beim lokalen 24-MP-Alphaexport sank der zusätzliche Spitzenspeicher von 127 auf 32 MB bei ähnlicher Laufzeit. [Umsetzung, Messung und Grenzen](docs/JPEGLI_SAVING_REVIEW.md).
- 0.6.0: Freistellrahmen lassen sich an Kanten und Ecken nachjustieren; feste Seitenverhältnisse bleiben erhalten. Fehlgeschlagene Papierkorboperationen stellen die Auswahl wieder her. Katalogjobs vermeiden einen reproduzierten Fortschrittsdialog-Hänger. OCR-/QR-Eingaben nutzen begrenzte RGB-Streifen, temporäre Daten werden früher freigegeben. Im lokalen APNG-Komponentenvergleich sank die Lesezeit von 405 auf 161 ms. Neue Profile verwerfen Bearbeitungen wieder ohne Nachfrage; gespeicherte Einstellungen bleiben erhalten. [Umsetzung, Messung und Grenzen](docs/ROUND_REVIEW_2026-11-09.md).
- 0.6.0: Fehler beim spekulativen Vorladen werden abgefangen; zu große oder nicht im freien Cache unterbringbare Ziele werden vor dem Dekodieren ausgelassen. JPEG-Kommentare bleiben beim Öffnen und Export erhalten. Die Navigation nach dem Löschen respektiert wieder Überspringen und Ordnerumlauf; die Textvorschau verwendet originale Schriftmetriken und einen begrenzten Ausschnitt. [Umsetzung und Prüfnachweise](docs/REVIEW_FIXES_2026-11-09.md).
- 0.6.0: Windows-Befehlszustände fragen nur angebotene Zwischenablageformate ab, statt beim Fensteraufbau und Bildwechsel auf einen fremden OLE-Anbieter zu warten. Bei kontrolliert 1,5 Sekunden belegter Zwischenablage sank der vollständige Start mit dem bereitgestellten 24-MP-JPEG im Median von 1782 auf 437 ms. Tatsächliches Einfügen bleibt bei Qt; optionale Zeitmarken erfassen jetzt auch den Fensteraufbau. 718 Qt-Fälle bestehen lokal und im SDK-freien portablen Paket, dazu 47 Python-Tests. Der ursprüngliche einmalige 4,9-Sekunden-Ausreißer ist damit noch nicht vollständig erklärt. [Messung und Grenzen](docs/STARTUP_CLIPBOARD_2026-11-03.md).

- 0.6.0: Standard-Schärfen für RGB32/ARGB32 arbeitet direkt auf Byte-Pixeln, auf x64 zusätzlich mit SSE2. Im lokalen 24-MP-Vergleich sank die Filterzeit von 633 auf 83 ms beziehungsweise mit Transparenz von 696 auf 89 ms; der zusätzliche private Prozessspeicher von rund 385 auf 96 MB. Pixel, Alpha, Metadaten und bisherige Zulassungsgrenzen bleiben erhalten. 713 Qt-Fälle bestehen im Entwicklungsbuild und SDK-freien portablen Paket, dazu 47 Python-Tests. [Messwerte und Grenzen](docs/NATIVE_SHARPEN_2026-11-03.md).

- 0.6.0: Überholte explizite Öffnungsaufträge können vor dem Lesen entfallen; nach begonnener Dekodierung werden unnötige Anzeigeaufbereitung und Einbau des alten Bildes übersprungen. Ein vorgemerkter manueller Wunsch behält Vorrang vor Hotfolder-Updates. Im kontrollierten Windows-Vergleich sank die Zeit bis zum neuesten Bild von 1058 auf 226 ms. Bearbeitungen, sichtbare RAW-Vorschauen, Animationen und relative Navigation behalten ihre Schutzregeln. 709 Qt-Fälle und 47 Python-Tests bestehen lokal. [Messwerte und Grenzen](docs/SUPERSEDED_LOADS_2026-11-03.md).

- 0.6.0: Gleichzeitig laufende native PNG-/BMP-Pixeldekodierungen für Vorschau und Bildöffnung werden gebündelt. Bei überlappenden 24-MP-Dateien sank die lokal gemessene CPU-Zeit um 39 % (PNG) beziehungsweise 50 % (BMP), der zusätzliche private Prozessspeicher von rund 193 auf 97 MB. Latenzgewinne sind kleiner und schwanken; kein allgemeiner Erstöffnungs-/JPEG-Gewinn. Abbruch, Fehler, Dateirevisionen, Cache-Generationen und wiederhergestellte Worker-Priorität sind geprüft. 701 Qt-Fälle und 47 Python-Tests bestehen lokal. [Messwerte und Grenzen](docs/CONCURRENT_DECODE_2026-11-03.md).

- 0.6.0: Bereits für statische PNG-/BMP-Nachbarvorschauen dekodierte Vollbilder werden beim Öffnen wiederverwendet. Nahe Nachbarn laden zuerst; Originale behalten Vorrang im bestehenden Cachebudget. Bei einem 24-MP-PNG nach fertiger Vorschau sank die lokale Zeit bis zur ersten Qt-Zeichnung von 335 auf 67 ms, Vorschau plus Öffnen von 659 auf 386 ms. Kein allgemeiner Erstöffnungs-/JPEG-Gewinn. 692 Qt-Fälle und 47 Python-Tests bestehen lokal. [Messwerte und Grenzen](docs/PREVIEW_HANDOFF_2026-11-03.md).

- 0.6.0: Originale und vorbereitete Farbanzeigen teilen ihr Cachebudget; Original-, Anzeigevorbereitungs- und Miniaturcache berücksichtigen gemeinsam das Bildspeicherbudget, neue Batch-Jobs zusätzlich diesen Cachebestand. Beim Wiederbesuchen farbverwalteter Bilder sank die lokale Zeit bis zur ersten Qt-Zeichnung von 39 auf 29 ms (P3-JPEG) beziehungsweise 88 auf 48 ms (6-MP-PNG). Für sRGB und erstes Öffnen ist kein allgemeiner Gewinn belegt. 687 Qt-Fälle und 47 Python-Tests bestehen lokal. [Messwerte und Grenzen](docs/EVERYDAY_PERFORMANCE_2026-11-02.md).

- 0.6.0: Verarbeitungsketten koordinieren ihren geschätzten Speicherbedarf jetzt über parallele Läufe hinweg. Wartende Jobs lassen sich ohne Dekodierung abbrechen; geänderte Quellen werden vor dem Lesen zurückgewiesen. Beim großen 16-Bit-Vergleich mit 512 MiB Bildbudget sank die private Speicherspitze um rund 53 %, bei längerer Laufzeit. 681 Qt-Fälle und 47 Python-Tests bestehen lokal. [Messwerte und Grenzen](docs/BATCH_MEMORY_2026-11-02.md).

- 0.6.0: Qt-6.8-Öffnen-Dialogtest stabilisiert, macOS-Auslagerung auf das tatsächlich geöffnete Dateisystem umgestellt, sichere Speicherabfrage bei fehlender Voreinstellung und gemeinsamer Fortschritts-Join. 676 Qt-Fälle und 47 Python-Tests bestehen lokal. Native CI-Bestätigung und weitere Architektur-/Speicher-/Format-/DLL-Arbeiten bleiben offen. [Stabilisierungsbericht und Messwerte](docs/STABILIZATION_2026-11-02.md).

- 0.6.0: Pixelverdopplung mit wiederverwendeten Ausgabezeilen, exakte
  SSE2-Byteausgabe, lazy Gamma-Tabelle und begrenzte Kacheln für breite Bilder.
  Echte proportionale Läufe bis 100000 × 53333 Pixel; benachbarte Zeilenblöcke
  reduzieren dort die Auslagerungslast. 663 Qt-Fälle und 46 Python-Tests bestehen;
  die Qt-Fälle auch im SDK-freien portablen Paket. Native Resize-/Anzeigeprüfungen
  bestehen bei vier Skalierungen. [Messwerte und Speichergrenzen](docs/RESIZE_SCALE_REVIEW.md).

- 0.6.0: Einstellungen mit größeren Klickflächen, kleiner Dropdown-Pfeilgrafik,
  eigener Vorschauseite und dynamisch umbrechenden Beschriftungen. Unfokussierte
  Zahlen-/Auswahlfelder ändern sich nicht beim Scrollen. 608 Qt-Fälle und
  46 Python-Tests bestehen; die Qt-Fälle auch im SDK-freien portablen Paket.
  [Bedienung und Prüfungen](docs/SETTINGS_COMFORT_REVIEW.md).

- 0.6.0: Große Größenänderungen nutzen wiederverwendete Filterzeilen und
  bis zu vier Rechen-Threads mit gemeinsamer Begrenzung. Pixel und Filterwahl
  bleiben erhalten; 605 Qt-Fälle bestehen im Build und portabel, dazu 46 Python-Tests.
  [Messwerte und Grenzen](docs/RESIZE_PERFORMANCE_REVIEW.md).

- 0.5.4 bündelt das dynamische RAM-Budget, dateibasierte Großbildpuffer,
  zeilenbasiertes 8-/16-Bit-Resize, PNG-/JPEG-Streaming und die bisherigen
  PDF-, Navigations- und Speicheroptimierungen. 596 Qt-Fälle und 46 Python-Tests
  bestehen; die Qt-Fälle auch im SDK-freien portablen Paket.
  [Großbildprüfung](docs/LARGE_IMAGE_REVIEW_2026-11-01.md).

- Speicherphase 1: automatisches/manuelles RAM-Budget, großere geprüfte
  Dimensionen und zeilenbasiertes Resize mit exakter Referenzprüfung. Der Dialog
  zeigt seine gültige Maximalgröße. [Vertrag und Stand](docs/LARGE_IMAGES.md).

- Graustufen für native 8-Bit-Bilder: pixelgenau, halber Bildpufferbedarf und im
  24-MP-Komponententest etwa 3× schneller. Windows-Paket rund 7,66 MB kleiner,
  14 DLLs weniger; alle Formatfähigkeiten erhalten. 551 Qt-Fälle und 46 Python-
  Tests bestehen. [Messwerte und Grenzen](docs/RESOURCE_REVIEW_2026-11-01.md).

- Mehrseitige PDFs mit separat geladenem Renderer, Seitenwechsel und Bildexport.
  Unlesbare Ordnereinträge: überspringen (Standard), Meldung mit Dateiname oder
  schwarze Anzeige mit fortgesetzter Navigation. 549 Qt-Fälle im Build und
  portablen Paket sowie 46 Python-Tests bestehen.
  [Umsetzung, Nachweise und Grenzen](docs/PDF_NAVIGATION_REVIEW_2026-11-01.md).

- Native Windows-Titelleisten folgen dem gewählten Farbschema, auch bei späteren
  Dialogen und neuen Fensterhandles; Kompatibilitätspfad für älteres Windows 10.
  Nativ unter Windows 11 bei vier Skalierungen geprüft, Windows-10-Sichtprüfung
  noch offen. Negativ/Kanalansicht/Kanaltausch für RGB32/ARGB32 benötigen einen
  kleineren Bildpuffer und sind im 24-MP-Komponententest 1,86–2,86× schneller.
  532 Qt-Fälle im Build und portablen Paket sowie 45 Python-Tests bestehen.
  [Messwerte, Umsetzung und Grenzen](docs/WINDOWS_THEME_PIXEL_REVIEW_2026-11-01.md).

- Zuverlässigkeitsprüfung: Kanal-/Menügrenzen, Bildpufferbudget, einmalige
  Katalogaktualisierung bei Batch-Umbenennungen, sichere POSIX-Zielpublikation
  und weniger blockierende GUI-Arbeit. Getrennte Glättung für Einpassen/Zoom,
  robuste Löschziele und manuelle Navigation vor Hotfolder-Automatik.
  516 Qt-Fälle im Build und portablen Paket sowie alle 45 Python-Tests bestehen;
  neue Navigationsfälle auch nativ bei vier Skalierungen. Windows-Versionsdaten
  sind konsistent, lokale Defender-Scans ohne Fund. Signierung,
  Herstellerklärung und native Linux-/macOS-Prüfung bleiben offen.
  [Befunde, Messung und Grenzen](docs/RELIABILITY_REVIEW_2026-11-01.md).

- Ordnerfilter prüfen einfache Formatendungen direkt, statt jeden Dateinamen
  gegen die gesamte Musterliste zu prüfen. Sonderfälle behalten Qt-Matching;
  Sortierung und Änderungsprüfungen bleiben erhalten. Acht neue Datenfälle
  sichern die Filterkompatibilität; 473 Qt-Fälle und 45 Python-Tests bestehen.
  Der lokale 10.000-Dateien-Vergleich mit 99 Endungen sinkt von 1.144 auf 65 ms
  Median für den vollständigen Listenaufbau ohne Suche nach der neuesten Datei.
  [Vergleich mit 10.000 gemischten Dateien](docs/DIRECTORY_FILTER_REVIEW_2026-10-31.md).

- Alle 35 Aussagen der externen Kritik gegen Code und Prüfbelege abgeglichen.
  100 MiB Pixel über die Hauptfensterpipeline geladen, freigestellt und mit Undo
  wiederhergestellt; 96 MiB begrenzen nur die zusätzliche Cacheaufnahme.
  Veraltete Batch-Sicherungsversprechen in fünf Sprachen entfernt.
  [Befunde, Prioritäten und offene Grenzen](docs/EXTERNAL_REVIEW_2026-10-31.md).

- Öffnen-Filter nutzen Formatmetadaten statt sämtliche Decoder/Encoder zu laden.
  Die erste Filtervorbereitung sinkt in drei frischen Prozessen im Median von
  275 auf 75 ms; die fünf geprüften schweren Plugins bleiben dabei ungeladen.
  Dateidialoge erhalten kurze Filtertexte und ihre Qt-Ausgangsgröße vor dem Anzeigen.
- Auswahlrahmen können auf dem Bildhintergrund beginnen und liegen am Bildrand
  an, auch bei festen Seitenverhältnissen. Rückwärtsziehen schließt beide
  Endpixel ein; reines Hintergrundziehen erzeugt keine Auswahl.
  465 Qt-Fälle im Build und portablen Paket sowie alle 45 Python-Tests bestehen.
  [Messung, Tests und offene native Sichtprüfung](docs/OPEN_SELECTION_REVIEW_2026-10-31.md).

- Navigationsprüfung: Öffnen-Aufträge behalten ihren angeforderten Dateipfad über
  Speicherabfragen hinweg. Navigation ohne tatsächlichen Datei-/Seitenwechsel
  behält Bearbeitung und Undo und startet keinen unnötigen Ladevorgang.
  Seitenziele werden vor der Abfrage und nach dem Speichern geprüft.
  Neun der elf neuen Prüffälle scheiterten vor der Korrektur; jetzt bestehen
  445 Qt-Fälle im Build und portablen Paket sowie alle 45 Python-Tests.
  [Befunde und Prüfgrenzen](docs/NAVIGATION_REVIEW_2026-10-30.md).

- Schließen, Escape und „Beenden“ verwerfen ungespeicherte Bearbeitungen
  standardmäßig wie der Bildwechsel. Die gemeinsame Abfrage lässt sich unter
  Navigation einschalten; sechs neue Fälle prüfen die drei Schließwege mit und
  ohne Abfrage, Abbrechen mit erhaltenem Bild-Undo und unveränderte Quelldateien.
  434 Qt-Fälle bestehen im Build und portablen Paket; alle 45 Python-Tests sowie
  die gezielten nativen Schließ-/Navigationsprüfungen bestehen ebenfalls.

- Die Bildfläche bleibt im Fenster und nach Vollbildwechseln rahmenlos;
  der Trennstrich über den Bildinformationen bleibt erhalten.

- Menü-/Einstellungsprüfung: kompakteres, beim Kategorienwechsel stabiles Fenster;
  neun Bereiche, Vorschauoptionen rahmenlos unter Anzeige, passende Feldbreiten.
  Farbkorrektur und Drehen öffnen kleiner. Sechs Menütexte sind in fünf Sprachen
  gekürzt; klassische Stapelumbenennung startet im passenden Modus.
  428 Qt-Fälle und 45 Python-Tests bestehen; native Oberflächenprüfungen umfassen
  vier Skalierungen. [Menü-/Einstellungsbericht](docs/MENU_SETTINGS_REVIEW_2026-10-29.md).

## Frühere Entwicklungsstände

- Speicherprüfung: Batch-Aufträge geben verkleinerte Originalpuffer früher frei;
  Vorschauen halten das volle Ergebnis nicht beim erneuten Decodieren fest.
  Cache-Invalidierung nutzt eine temporäre Hash-Menge statt wiederholter
  Listensuchen. 418 Qt-Fälle im Build und portablen Paket sowie 45 Python-Tests
  bestehen. [Speicherbericht](docs/MEMORY_REVIEW_2026-10-29.md).

- 0.5.0 entfernt das Dateijournal und Dateioperationen-Undo vollständig.
  Löschen nutzt den Systempapierkorb; Bildbearbeitungs-Undo bleibt erhalten.
  Umbenennen benötigt keinen vollständigen Dateihash und schreibt keine
  Verlaufsdateien. Batch-Ersetzungen verwenden direkt atomare QSaveFile-Ausgabe
  mit Ziel-/Quellprüfung und Abbruch vor Commit. CSV-Konvertierungsberichte
  bleiben optional verfügbar. Build und portable Ausgabe bestehen jeweils
  417 Qt-Fälle ohne Auslassungen; 45 Python-Tests und alle 33 lokalen Prüfschritte
  bestehen. Native Windows-Oberflächentests laufen bei 100/125/150/200 Prozent.
  QR, alle fünf OCR-Sprachen und der verschobene Portabelmodus bestehen ohne
  SDK-Pfade. [Prüfbericht 0.5.0](docs/REVIEW_0.5.0.md).
  Ältere Einträge unten dokumentieren frühere Stände.

- Die 0.5.0-Nachprüfung korrigiert Bild- und Bewertungszuordnung bei wiederverwendeten
  Namen in Stapelumbenennungen. Unveränderte Pixel sowie Bild-Undo/Redo bleiben
  erhalten; Dateirevisionen verhindern diese Übernahme nach externen Änderungen.
  Unbeteiligte Caches bleiben bestehen, Kataloge ohne betroffenen Eintrag werden
  nicht neu geschrieben. Native Papierkorbaktionen prüfen auch Änderungen während
  der Bestätigung. Das Seitenverhältnis-Menü enthält nur Vorgaben/eigene Formate;
  normales Freistellen bleibt an eine Auswahl gebunden. Reine Anzeigeauffrischungen
  behalten Rahmen und Verhältnis. Details und Grenzen im
  [Prüfbericht](docs/REVIEW_0.5.0.md#follow-up-after-removing-the-journal).



- Noch unveröffentlicht: Direkte Dateioperationen behalten unveränderte
  Nachbarbilder, Vorschaubilder und APNG-Sitzungen im Cache. Bereits ausgeführte
  Dateiänderungen werden trotz nachträglicher Journalfehler korrekt angezeigt;
  zusätzliche Quell-/Zielrevisionen erkennen Änderungen durch andere Programme.
  438 Qt-Fälle im Build und in der portablen Ausgabe, 45 Python-Tests und alle
  33 lokalen Prüfschritte bestehen. Der Umbenennungs-Regressionsfall vermeidet
  einen zusätzlichen Decode des unveränderten Nachbarbilds.
  [Datei-/Cache-Nachprüfung](docs/UI_UX_REVIEW_2026-10-29.md#file-operation-follow-up).

- Noch unveröffentlicht: Löschen nutzt den Papierkorb des Betriebssystems;
  Wiederherstellen erfolgt dort. Die untere Bildinfo bleibt bei Befehls-Hover
  sichtbar. Das Histogramm skaliert mit Fenster, DPI und Theme; die
  Erweiterungsaktionen sind für kleinere Fenster neu gruppiert. Lesbarere
  deaktivierte Texte, zugängliche Feldnamen, Label-Verknüpfungen und gemeinsame
  Dialogabstände. 423 Qt-Fälle im Build und in der portablen Ausgabe,
  45 Python-Tests und 33 lokale Prüfschritte bestehen, einschließlich nativer
  Windows-Fenstertests bei vier Skalierungen. [UI/UX-Bericht](docs/UI_UX_REVIEW_2026-10-29.md).


- Noch unveröffentlicht: Abgeschlossene Bildaufträge halten nach Paste/New/Delete
  keine verwaisten Original-/Anzeigepixel mehr. Im kontrollierten 24-MP-Test sinkt
  der private Speicher nach Ersetzen von 131,06 auf 39,49 MiB; 30 weitere Zyklen
  bleiben bei 39–40 MiB. Fensterzerstörung wartet auf eigene Bildarbeit.
  `DocumentHistory` besitzt Undo/Redo einschließlich gemeinsamer Speicherrechnung;
  verlustfreies JPEG prüft Quelle/Ziel, ZIP begrenzt implizite Verzeichnisse.
  45 Python- und 391 Qt-Fälle, alle 29 lokalen Prüfschritte und die portable
  Ausgabe bestehen. Reduzierter Windows-Build und gezielte GCC-Analyse bestehen;
  native Windows-10-/Linux-/macOS-Prüfung und globale RAM-Koordination bleiben offen.
  [Architektur-/Ressourcenbericht mit Befunden, Messungen und offenen Risiken](docs/ARCHITECTURE_REVIEW_2026-10-28.md).

- Noch unveröffentlicht: ZIP-/CBZ-Bildsammlungen über ein separates KArchive-
  Bildformat-Plugin lesen, natürlich sortieren, durchblättern, als Vorschau
  anzeigen und einzelne Seiten exportieren, ohne Dateien zu entpacken.
  Das Windows-Paket nutzt das vorhandene KArchive; neue Decoder-DLL ca. 105 KB.
  PDF, CBR/RAR und JPEG XR bleiben offen. Archivvarianten und Grenzen stehen in
  `docs/FORMAT_COMPATIBILITY.md`; Linux/macOS bauen ohne KArchive weiterhin
  ohne diese optionale Funktion. 45 Python- und 379 Qt-Fälle bestehen lokal;
  die 14 gezielten Archivfälle bestehen auch mit nativen Windows-Fenstern.
  Die portable Ausgabe besteht dieselben 379 Qt-Fälle ohne SDK-Pfade.

- Noch unveröffentlicht: Anzeigeoptionen zeigen genau eine Auswahlmarkierung;
  Fenster-/Bildschirmvariante bleibt beim Neustart erhalten. Alle Menüs nutzen
  einheitliche Häkchen auch für die exklusive Auswahl. Die Markierung folgt
  manuellem Zoom und der Fensterrückkehr aus Vollbild, auch bei blockierten Aktionen.
  Alle 28 lokalen Prüfschritte mit 43 Python- und 367 Qt-Fällen bestehen;
  die portable Ausgabe besteht dieselben 367 Qt-Fälle ohne SDK-Pfade.

- Noch unveröffentlicht: Änderungen der Fenstereinpassung während Vollbild gelten
  beim Zurückwechseln. Ältere Fenster überschreiben beim Schließen keine neuere
  Einpassung; OK synchronisiert einen veralteten lokalen Fenstermodus. Quer- und
  Hochformatfälle mit 3331 × 2244 und 2594 × 3486 Pixeln sind als Regression erfasst.
  Alle 28 lokalen Prüfschritte bestehen mit 43 Python- und 363 Qt-Fällen,
  einschließlich der Einpassungsprüfung bei vier nativen Windows-DPI-Skalierungen.
  Auch die portable Fassung besteht alle 363 Qt-Fälle ohne SDK-Pfade.

- Noch unveröffentlicht: Automatische Fenstereinpassung bleibt beim Bildwechsel
  auch mit aktivierter Zoomsperre erhalten. Ein alter Zahlenwert schaltet Panoramen
  nicht mehr auf manuellen Zoom mit Scrollbereichen um. Bewusst gesetzter manueller
  Zoom bleibt weiterhin sperrbar; Tests decken auch den ersten Bildaufruf ab.

- Noch unveröffentlicht: Unterbrochene Dateivorgänge lassen sich im Dateijournal
  anhand von Prüfsummen abgleichen; fehlende Ziele aus geprüften Sicherungen
  wiederherstellen. Undo speichert den Ablagepfad vor dem Verschieben und setzt
  bei Wiederholung denselben Vorgang fort. Mehrdeutige/geänderte Dateien bleiben
  erhalten. Fortschrittsmeldungen großer Stapel werden pro Lauf zusammengefasst.
  Alle 24 lokalen Prüfschritte bestehen mit 43 Python- und 356 Qt-Fällen.

- Noch unveröffentlicht: Linux-Paketierung prüft die Build-Module mit vorhandenem
  SDK-Suchpfad, damit auch nur optional geladene Abhängigkeiten wie Qt Network
  mitgeliefert werden. Neuer nativer ELF-/Umzugstest im Linux-CI-Lauf;
  Bestätigung durch den nächsten GitHub-Lauf steht aus.

- Noch unveröffentlicht: Stapelverarbeitung ohne äußere Scrollleiste, mit getrennten
  Reitern für Verarbeitung und Ergebnis. Schlankes Ergebnismodell, ausgelagerte
  Schrittbearbeitung, lineare Dateiduplikatprüfung und CSV-Export im Hintergrund.
  Übersprungene Stapel laden keine Wasserzeichen und starten keine Decoderthreads.
  Alle 24 lokalen Prüfschritte mit 43 Python- und 356 Qt-Fällen bestehen,
  ebenso die portable Fassung mit 356 Qt-Fällen ohne SDK-Pfade.
  [Kritische Prüfung und verbleibende Prioritäten](docs/REVIEW_2026-10-28.md).

- Noch unveröffentlicht: Proportionale Pixelmaße aktualisieren sich beim Tippen;
  Standarddimensionen stehen in einem einzigen Dropdown. Die Stapelverarbeitung
  startet mit leerer Kette und prüft Ziele automatisch beim Start, hat Such-/Formatfilter
  und optionales CSV-Protokoll mit tatsächlichen Größen. Vollbild erhält eigene
  Anpassungsmodi und eine Bildschirmwahl. Rückkehr ins Fenster verwirft manuellen
  Zoom/Pan; die Trennlinie über Dateiinfos ist wieder sichtbar.

- Noch unveröffentlicht: Sprachwechsel ohne Neustart nach „OK“ in Einstellungen
  → Oberfläche. Menüs, Werkzeugtipps und Befehlssuche werden direkt aktualisiert;
  Bild, Bearbeitungen, Zoom, Auswahl und Undo bleiben erhalten. Unveränderliche
  Übersetzungstabellen erlauben parallele Zugriffe aus Hintergrundaufträgen.

- Noch unveröffentlicht: Batch-Dateiplanung als eigenes Kernmodul, Abbruch auch
  während Prüfsummen und frühzeitige Zielprüfung. Übersprungene Ziele werden
  nicht mehr vollständig gelesen; im dokumentierten 128-MiB-Test sinkt die
  Planungszeit von 927 auf 26 ms. Alte Vorschauen/Pläne werden bei Änderungen
  oder Abbruch verworfen. Die Architektur dokumentiert die nächsten klaren
  Zuständigkeitsgrenzen. [Wartbarkeitsprüfung](docs/REVIEW_2026-10-27.md).

- Noch unveröffentlicht: Hell-, Dunkel- und Systemdesign unter Einstellungen → Oberfläche;
  Menü- und Symbolleiste teilen dieselbe Grundfarbe. Einheitliche Dialogabstände,
  skalierbare Größen-/Farb-/Rotationsdialoge und erreichbare Dialogschaltflächen.
  Reine Oberflächenänderungen behalten Bild, Auswahl und Zoom ohne erneute
  Bildberechnung oder Ordnerindizierung. Technischer Aufbau: [UI_STYLE](docs/UI_STYLE.md).

- Noch unveröffentlicht: Feinere Icons mit 1,25 statt 1,65 Einheiten Strichstärke, dezente Trennlinien, flaches Zoomfeld mit sichtbarem Auswahlpfeil und durchgehende Statuszeile ohne versenkte Kästchen. Symbolformen, Klickflächen, Suche rechts und Tastaturbedienung bleiben erhalten. Größen 20/24/28/32 px sowie vier DPI-Skalierungen geprüft; [Gestaltungsregeln](docs/UI_STYLE.md).

- Noch unveröffentlicht: CI-Lauf `8878b46` zeigt denselben Pfadtestfehler auf Windows und beiden Macs sowie einen falschen Linux-Anzeigetreiber im Pakettest. Erwartete Pfade werden jetzt kanonisch verglichen; Linux prüft XCB über Xvfb. Alle 42 lokalen Python-Tests einschließlich acht simulierter Shell-Abläufe bestehen. Linux hat im veröffentlichten Lauf bereits gebaut und alle fünf CTest-Suiten bestanden; die korrigierten vollständigen Jobs benötigen einen neuen Lauf. [CI-Nachprüfung](docs/CI_REPAIR_2026-10-27.md).

- Noch unveröffentlicht: Standard-Nachschärfen nutzt eine pixelgleiche Ganzzahlberechnung statt der allgemeinen Faltung. Davon profitieren Bearbeitung, Größenänderung mit Nachschärfen, Standard-Stapelverarbeitung und aktivierte Anzeigeschärfung. Bei getesteten 6/24-MP-Bildern 2,8–8,3-fach schneller; kein zusätzlicher Bildpuffer oder neue Bibliothek. Alle 20 lokalen Prüfschritte mit 41 Python- und 300 Qt-Prüfungen bestehen. [Messung und Grenzen](docs/PERFORMANCE.md#exact-integer-standard-sharpening--2026-10-27).

- Noch unveröffentlicht: Build-Prüfung aus frischem Source-Archiv für Vollausbau und reduzierte Fassung; CI und Release verlangen jetzt Exiv2, LibRaw und Qt Network. Modul-Ladeprüfungen, serielle CTest-Ausführung mit Zeitlimit und zusätzliche Installations-/Paketprotokolle ergänzt. Lokal bestehen 41 Python-Tests und alle 270 Qt-Kernprüfungen mit vollständigen Testdaten; der aktuelle Linux-/macOS-Stand braucht weiterhin einen neuen GitHub-Lauf. [Build-Prüfung vom 27.10.](docs/BUILD_REVIEW_2026-10-27.md).

- Noch unveröffentlicht: Zwei Cachefehler reproduziert und korrigiert: alte Ladeabschlüsse dürfen nach dem Leeren keine neueren Einträge überschreiben; Speicherbudgets berücksichtigen jetzt auch Kommentare, Texte, ICC-Profile und native Metadaten. Inhalte bleiben erhalten, kleine Einträge werden weiter gecacht. Alle 20 lokalen Windows-Prüfschritte mit 35 Python- und 270 Qt-Prüfungen bestehen; erzwungene Überschneidungen zusätzlich 20-mal ohne Wartezeiten. [Prüfung vom 27.10.](docs/REVIEW_2026-10-27.md).

- Noch unveröffentlicht: Speichern und Undo übernehmen die Metadatenkennzeichnung des tatsächlich geschriebenen Dateistands. Ein gültiges, aber leeres Metadatenobjekt löst später keine falsche EXIF/IPTC/XMP-Verlustwarnung mehr aus.

- Noch unveröffentlicht: Die zusätzliche Metadaten-Signatursuche entfällt bei erfolgreichem Exiv2-Ergebnis. Beim Test-JPEG werden pro vollständigem Öffnen 256 KiB weniger Daten angefordert; der Rückfall samt Exportwarnungen bleibt erhalten. Kein allgemeiner Geschwindigkeits-Prozentsatz wird aus den schwankenden Zeiten abgeleitet. Lokal bestehen 35 Python- und 260 Qt-Prüfungen. [Messung](docs/PERFORMANCE.md#remove-the-redundant-metadata-header-probe--2026-10-26).

- Noch unveröffentlicht: Im GitHub-Lauf `c795e2a` kompilieren alle vier Ziele; beide macOS-Testsuitenläufe bestehen. Folgefehler in Windows-/Linux-Testdaten und im macOS-Pakettest sind lokal korrigiert: eindeutige Vorschau-Dateirevision, gepufferte Daten vor dem Test-Zeitstempel schreiben und Cocoa statt Offscreen beim Paketstart. Lokal bestehen 35 Python- und 256 Qt-Prüfungen; 140 zusätzliche Vorschaufälle bestehen ohne neue Wartezeiten. Ein neuer GitHub-Lauf bleibt erforderlich. [CI-Nachprüfung](docs/CI_REPAIR_2026-10-26.md).

- Noch unveröffentlicht: PNG-/BMP-Vorschaubilder nutzen unveränderte Originale aus dem vorhandenen RAM-Cache. Gemessen bei 12 MP: 5–10 statt 154–322 ms pro Miniatur bei bereits geladenem Original, ohne neue Bibliotheken oder zusätzliches Cache-Budget. JPEG/RAW/Animationen behalten ihre Decoderpfade. Alle 20 lokalen Windows-Prüfschritte mit 35 Python- und 256 Qt-Prüfungen bestehen. [Messung und Grenzen](docs/PERFORMANCE.md#avoid-repeat-decoding-for-cached-pngbmp-previews--2026-10-26).

- Noch unveröffentlicht: Die Statusleiste verwendet den Zeitstempel der geladenen Dateirevision ohne erneute Dateisystemabfragen beim Zoomen/Auswählen. Speichern und Umbenennen liefern Dateistand und Attribute aus dem Worker; Undo behält den Zielbezug. Neue begrenzte Lade-Diagnosen sichern auch bei Prozessfehlern Teilprotokolle und Checkpoints. Alle 20 Windows-Prüfschritte mit 35 Python- und 248 Qt-Prüfungen bestehen, einschließlich vier DPI-Skalierungen. [Prüfung vom 26.10.](docs/REVIEW_2026-10-26.md).

- Noch unveröffentlicht: Die Formatliste für die erste Ordnerindizierung wird im Worker statt vor der Bildanzeige im GUI-Thread ermittelt. Verlauf und letzter Ordner werden gemeinsam und nur bei Änderungen geschrieben. Gemessene erste Zeichnung im Windows-Fenster: PNG 141 → 69 ms, JPEG 152 → 84 ms (je drei Vergleichsläufe, begrenzte Stichprobe). Alle 30 Python- und 246 Qt-Prüfungen des lokalen Kernlaufs bestehen. README-Bilder bleiben auch in Export und mitgelieferter Dokumentation erhalten. [Messung und Grenzen](docs/PERFORMANCE.md#first-image-in-an-already-running-window-2026-10-25).

- Noch unveröffentlicht: Python-Release-Tests ohne vorhandenes Ausgabeverzeichnis, Exiv2-0.27-Zeigerprüfung und plattformfeste Dialogautomatisierung korrigiert; vollständige CI-Testprotokolle ergänzt. Lokal bestehen 29 Python-Tests und 245 Qt-Prüfungen. Die Bestätigung durch Linux-/macOS-CI und die konkrete Ursache des bisherigen macOS-Workflow-Fehlers bleiben offen. [CI-Prüfung](docs/CI_REPAIR_2026-10-25.md).

- 0.4.8 hält die Befehlsliste beim Tippen stabil und aktualisiert ihre Zustände direkt. Leeres Enter löst keinen alten Treffer mehr aus. Bildverwaltung und Vorschaumarkierung sind gestrafft, Farbnamen übersetzt; abgebrochene Indizierungen melden keinen Erfolg. [Effizienz- und Stilprüfung](docs/REVIEW_0.4.8.md).

- 0.4.7 bricht überholte Ordnersuchen ab und behält nur die neueste wartende Anfrage. Der neue DirectoryIndexService besitzt Worker, Abbruch und Lebensdauer; das Hauptfenster übernimmt weiterhin die fertigen Listen und Navigation. [Prüfung der Ordneraufträge](docs/REVIEW_0.4.7.md).

- 0.4.6 schützt Speicherziele mit Dateirevisionen vor und nach dem Encoderlauf, verweigert unbekannte Journal-Undo-Typen und prüft Batch-Quellen nach dem Lesen sowie vor der Ausgabe. DPI-Grenzen und Speicherabschätzungen der Größenänderung sind abgesichert. Leertaste/Rücktaste besitzen einen direkten Navigationspfad. [Prüfung der Datenpfade](docs/REVIEW_0.4.6.md).
- 0.4.5 korrigiert widersprüchliche Größen-/DPI-Eingaben, das Speichern von Vorgaben trotz Abbrechen, Dezimaleingaben und Rotationsoptionen. Bildschirm-Vorgaben greifen nicht mehr mit negativen Button-IDs auf die Größentabelle zu. Filterbezeichnungen und Profilbearbeitung sind vereinheitlicht. [Konsistenzprüfung](docs/REVIEW_0.4.5.md).
- Pixel-Art steht direkt im Dropdown der Größenänderungsfilter. Die koreanische Oberfläche verwendet eine passende UI-Schrift; kleine koreanische und japanische Dialogtexte bleiben mindestens 9 Punkt groß.
- 0.4.4: Abgebrochene Nachbarvorschauen starten beim Wiedereinblenden zuverlässig neu. Bereits vollständig gecachte RAWs lösen keine unnötige kleinere Vorschau mehr aus. Zufallsdiashows überspringen das gerade manuell gewählte Bild. Drei reproduzierte Fehler und ihre Regressionen: [Review 0.4.4](docs/REVIEW_0.4.4.md).

- Alle 19 Kontursymbole vereinheitlicht; Rückgängig, Einstellungen und Bildinformationen deutlicher unterscheidbar. Helle/dunkle Darstellung, DPI-Rasterung und stabile Toolbar-Zustände geprüft.
- Überholte Öffnungsaufträge werden durch neuere Entscheidungen ersetzt. EXIF-gedrehte Miniaturen behalten ihre Details. Externe Dateiänderungen während Umbenennungsdialogen werden vor der Dateioperation erneut geprüft.
- Zufallsdiashows mischen einmal pro Runde; Exporte ohne Metadaten-Nachbearbeitung vermeiden einen vollständigen zusätzlichen Ausgabepuffer.
- RAW-Vorschauen werden beim JPEG-Decodieren verkleinert; veraltete Vorschauaufträge werden vor dem Start verworfen. Lade-/Anzeigeaufbereitung und Erkennungseingaben besitzen eigenständige Kernfunktionen.
- Die Windows-Vollbildabdeckung erhält ihr vollständiges Bild vor dem Anzeigen. Native Geometrie-/Lebensdauerprüfungen bestehen; sie garantieren keine flackerfreie Darstellung auf jeder GPU.

Die Änderungshistorie steht im [Changelog](CHANGELOG.md). Befunde, Messwerte und Grenzen: [Review 24.10.](docs/REVIEW_2026-10-24.md), [Review 23.10.](docs/REVIEW_2026-10-23.md), [Performance](docs/PERFORMANCE.md).

## Prüfung

Für 0.6.0 wurden auf Windows 11 die zehn Qt-Suiten mit den RAW- und Werkzeug-Testdaten geprüft. Die Dialogprüfung bei 200 % Skalierung deckt alle fünf Sprachen ab. Der Windows-Starter und der Viewer tragen beide die Dateiversion 0.6.0.0.

Der Prüfstand vom 10.11.2026 auf Windows 11 umfasste **905 Qt-Prüfungen in zehn Suiten** sowohl im Entwicklungsbuild als auch im portablen Paket ohne SDK-Pfade. Enthalten sind 302 Kern-, 189 Ablauf-, 152 Qualitäts-, 12 Profilspeicher-, 29 Dateioperations-, 31 Erweiterungs-, 52 Wartungs-, 56 Oberflächen-, 50 Großbild- und 32 Speicher-/Exportfälle einschließlich Setup/Cleanup und datengetriebener Fälle. Dazu bestehen 50 Python-Tests. Keine Fehler oder übersprungenen Fälle; RAW-/Erkennungsdaten sind verpflichtend. Weitere sieben native Katalog-/Dialogfälle bestehen jeweils bei 100, 150 und 200 Prozent Windows-Skalierung. Frühere native Einstellungs-, Freistell- und Vollbildprüfungen wurden in diesem Durchlauf nicht vollständig wiederholt. OCR mit fünf Sprachen, QR-Erkennung, verschobene portable Profile und installierte Module bestehen ohne SDK-Pfade; 41 vorhandene persönliche Profil-/Tooldateien bleiben beim Deployment per Hashvergleich unverändert. [Aktuelle Umsetzung und Nachweise](docs/REVIEW_2026-11-10.md), [JPEG-/Speicherintegration](docs/JPEGLI_SAVING_REVIEW.md). Erfolgreiche Fensterprüfungen auf diesem Rechner garantieren keine flackerfreie Ausgabe auf jeder GPU.

Die aktuelle SDK-freie portable Fassung besteht auch echte OCR-/QR-Prozesse mit allen fünf Modellen und den Profil-/Werkzeugumzug. Die bisherigen Datei-/Navigationsregressionen bleiben Bestandteil des Ablaufs. Der frühere einzelne native Mess-Timeout bleibt ungeklärt; sechs neue Diagnoseprozesse liefen erfolgreich durch und erhalten künftig bei Fehlern Checkpoints und Teilprotokolle.

Fünf echte CR2-/NEF-/ARW-/PEF-/DNG-Dateien, vier unabhängige LittleCMS-Referenzen, HDR-/HEIC- und PSD-Composites sowie echte OCR-/QR-Prozesse sind enthalten. Der aktuelle Windows-Codec-Bericht enthält 96 Fähigkeitseinträge mit 99 Endungsschlüsseln; JPEG-Schreibaliasnamen werden gemeinsam erfasst. 32 synthetische Encoder-Rundläufe bestehen. Das belegt keine vollständige Unterstützung sämtlicher Formatvarianten. Details: [Qualität](docs/QUALITY.md), [Formate](docs/FORMAT_COMPATIBILITY.md), [Plattformen](docs/PLATFORMS.md).

## Offene Grenzen und nächste Arbeit

1. Native Windows-10-/Linux-/macOS-Läufe, breitere RAW-/OCR-/Barcode-Stichproben, kalibrierte Monitorprofile, HDR-Desktop und Mehrmonitorverhalten prüfen. Wayland-Screenshots benötigen noch die Portal-Anbindung. Muttersprachliche Prüfung der Übersetzungen steht aus.
2. Die Auftragssteuerung der Ordnerindizierung ist ausgelagert. Laden, Navigation, Speichern und Dateiverwaltung aus dem weiterhin großen Hauptfenster weiter schrittweise entflechten. Fertige PNG-/BMP-Vorschaupixel und passende gleichzeitig laufende native Dekodierungen werden wiederverwendet; gerichtetes Vorladen weiterer Formate und das Bündeln weiterer Ladephasen bleiben offen.
3. Ein gemeinsames RAM-Budget für aktive Decoder, Undo, Caches, Anzeige und Export schaffen. Die einzelnen Budgets sind keine Gesamtgrenze. Dynamisches RAM-Budget, dateibasierte Pixelpuffer und zeilenbasiertes 8-/16-Bit-Resize sind umgesetzt. PNG und sequenzielle JPEGs können direkt in ausgelagerte Originalpuffer lesen; progressive JPEGs und weitere riesige Codec-Varianten bleiben begrenzt. Siehe [Großbilder](docs/LARGE_IMAGES.md).
4. Dateioperationen nutzen den Systempapierkorb; ein internes Journal oder Datei-Undo existiert nicht mehr. Revisionstest und Dateisystemmutation sind gegenüber anderen Programmen nicht atomar. Große JSON-Kataloge und synchrone Formatpaket-Installation benötigen weitere Arbeit.
5. Paketgröße bleibt erheblich: rund 183,5 MB entpackt, davon etwa 24 MB Erkennungswerkzeuge. Weitere Einsparungen erfordern geprüfte optionale Formatpakete oder einen kleineren Qt-/ICU-Build.

Weitere technische Einschränkungen: Export speichert nur die aktuelle Seite bzw. den aktuellen Frame; kein Animations-/Mehrseitenencoder. ICNS-Schreiben bleibt wegen stiller Größenänderungen gesperrt. PSD zeigt gespeicherte Composites; Ebenen/PSB/CMYK sind nicht umfassend geprüft. MakerNotes, große Metadaten und HDR-Bearbeitung sind nicht vollständig abgesichert. JPEG-Verlustfreioperationen unterstützen EXIF-Ausrichtung ungleich 1 noch nicht. Einzelne Decoder und Operationen sind nicht sofort abbrechbar. Ein vollständiger manueller Druck-/Zwischenablage-/Drag-and-drop-Durchlauf und sämtliche Referenzdialoge sind nicht nachgewiesen.

Eine große Effektgalerie, 8BF, Audio/Video und KI-Dienste gehören nicht zum aktuellen Kernumfang. Weitere optionale Funktionen und frühere Referenzbeobachtungen stehen unter [Erweiterungsideen](docs/EXTENSION_IDEAS.md) und [Referenz](reference/REFERENCE.md); sie sind keine fertig implementierten Zusagen.

## Entwicklung und Auslieferung

[Architektur](docs/ARCHITECTURE.md) beschreibt Zuständigkeiten, Threads und Speicherverträge. [Entwicklung](docs/DEVELOPMENT.md) dokumentiert die reproduzierbaren Prüfabläufe. `CMakeLists.txt` ist die maßgebliche Versionsquelle. Der aktuelle Wartungsstand trägt 0.6.4. Bestehende Profile und Werkzeugpakete bleiben kompatibel.

Die gemeinsamen Ausgaben liegen unter `dist/uxzView`, `dist/uxzView-win64.zip` und `dist/uxzView-source.zip`; Quellhinweise und Prüfsummen liegen ebenfalls direkt unter `dist`. Die Release-Paketierung prüft eigene Binärdateien und Drittanbieter-Quellen und schließt private Profile aus. Werkzeugpakete unter `dist/tools` sind eigenständige optionale Downloads. Kein zusätzliches Release- oder GitHub-Quellverzeichnis. [Release-Anleitung](docs/RELEASING.md), [GitHub-Vorbereitung](docs/GITHUB.md).
