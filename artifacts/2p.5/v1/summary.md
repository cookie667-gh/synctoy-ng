# 2p.5 v1 | Recovery und Wiederanlauf der NTFS-Konfliktsicherung

Die Wiederaufnahme einer vorhandenen Konfliktkopie ist konservativ. Sie verlangt den genehmigten Snapshot, die protokollierte Dateiidentität und den genehmigten Inhalt. Die Bestätigung schreibt ausschließlich Journalbelege und flusht bei Bedarf die Konfliktkopie. Das Ziel bleibt unangetastet und CURRENT wird nicht fortgeschrieben. Ein byte-identischer Fremdersatz genügt nicht.

Die wichtigsten offenen Punkte liegen vor dem Identitätsbeleg und nach dem Sichern der Kopie. Ein Abbruch zwischen exklusiver Anlage und persistiertem Identitätsbeleg lässt eine Kopie zurück, die das Programm absichtlich nicht übernehmen kann. Eine gesicherte Kopie hält den Lauf weiterhin offen. Ein protokollierter manueller Abschluss fehlt. Bei einem Stromausfall ist die Dauerhaftigkeit der NTFS-Namenseinträge ungeklärt. Ein fehlendes Hauptjournal kann auf einem Neustartpfad wie ein neuer Lauf erscheinen, selbst wenn Artefakte des alten Laufs zurückbleiben. Dieser letzte Zustand wurde nicht nativ reproduziert.

Zuerst die NTFS-Abbruchmatrix erweitern und die Wiederanlaufsperre bei fehlendem Hauptjournal und verbliebenen Konfliktartefakten absichern. Danach einen expliziten manuellen Abschlussvertrag entwerfen, der den gesicherten Beleg und alle Versionen erhält. Keine automatische Übernahme oder Bereinigung einführen.

Analysierter Branch-HEAD `4dfb5c8180ee4d509f89f989922b58dc416ebed4`. Der lokale 2p.4-Quellstand lag teilweise als uncommitteter Patch vor. Der Bericht unterscheidet Quellbefunde von früheren Testergebnissen. Für 2p.5 wurden keine Tests ausgeführt und keine Quell-, Test- oder Build-Dateien geändert. [Technische Analyse und Testmatrix](recovery-analysis.md)
