# 2p.7 v2 – Machbarkeit der Konfliktauflösung

Für die atomare Ersetzung einer vorher geprüften Zieldatei unter Windows liegt weiterhin kein belastbarer Nachweis vor. Der NTFS-Prototyp prüft einen alternativen Ablauf mit zwei Umbenennungen ohne Überschreiben. Dabei kann der Zielname zwischenzeitlich fehlen. Eine fremde Datei, die in dieser Lücke angelegt wird, muss am Ziel bleiben und die Installation blockieren.

Der Patch erweitert ausschließlich den separaten NTFS-Prüfstand aus 2n.6. Er ergänzt den Wiederanlauf nach einem gezielten Prozessabbruch, eine Kollision mit einer byte-identischen Datei und die wiederholte Prüfung einer bereits installierten Datei. Der Patch ist auf der veröffentlichten Basis `c838566b7d61e08e88714f6c7f7ba9dd65ea1336` anwendbar. Das Testprogramm wurde mit LLVM-MinGW für Windows x64 kompiliert. Native MSVC-Builds und NTFS-Laufzeittests stehen aus.

Für SyncToy NG bleibt die mutierende Konfliktauflösung gesperrt. Konflikte können angezeigt und übersprungen werden. Bei einem ungelösten Konflikt bleibt die gemeinsame Basis unverändert. Der nächste Nachweis ist der native Lauf der drei Prototypfälle in Debug und Release.
