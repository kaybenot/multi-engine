# Co widzi źródło, cel i widz

W szybkiej walce przez sieć każdy gracz widzi świat trochę inaczej: siebie teraz, innych z małym opóźnieniem. Silnik nie udaje, że tego nie ma. Mówi za to dokładnie, kto co widział i kiedy, a gra decyduje, czyj widok się liczy. Ta strona pokazuje to na jednym ciosie.

## Jeden cios na osi czasu

Manekin (AI, liczony na serwerze) wyprowadza cios w gracza **B** (ping 150 ms). Gracze **E** i **O** mają ping 40 ms: E stoi obok (Engaged), O patrzy z daleka (Observing). `C` to chwila kontaktu na osi serwera: ostrze dochodzi do celu. Liczby to milisekundy po `C`.

```text
              C
              │  0        50       100      150      200      250
              ├──┴────────┴────────┴────────┴────────┴────────┴──▶ czas serwera
serwer        ● cios w C: interakcja czeka na wejścia B ...
                                       ... są (C+165) ●  rozstrzyga i wysyła wynik
cel B         ·····················● C+90: B widzi kontakt — sędziuje (TargetView),
              (D = 90)               jego klient zna wynik od razu
widz E        ············● C+50: kontakt na ekranie E — zatrzymanie elastyczne ...
(Engaged,                                  ... wynik przychodzi (C+185) ●  135 ms później
 D = 50)
widz O        ·························································● C+250: kontakt na ekranie O
(Observing,                                ● wynik był już w C+185
 D = 250)
```

- **Cel** widzi źródło z opóźnieniem swojej grupy (`D`): kontakt pokazuje mu się `D` po chwili `C`. Z polityką `TargetView` sędziuje on: liczy się to, co zrobił do chwili, w której zobaczył kontakt (`ctx.JudgeTime`). Jego klient zna wynik od razu, bo liczy tę samą regułę na tych samych danych.
- **Serwer** czeka na wejścia celu do tej chwili, ale nie dłużej niż limit kompensacji typu (np. 200 ms). Gracz, który wstrzymuje pakiety (lag switch), dostaje rozstrzygnięcie bez wejść, których zabrakło.
- **Widz blisko** (Engaged) pokazuje grupę z małym opóźnieniem, więc wynik przychodzi zwykle chwilę po kontakcie: zatrzymanie elastyczne ([Presentation.HitStop](api:Presentation.HitStop)) wypełnia tę chwilę i nikt nie widzi zmiany wyniku.
- **Widz daleko** (Observing) pokazuje grupę z większym opóźnieniem: wynik zwykle już jest, zanim kontakt się pokaże.

## Kto sędziuje

| Polityka | Kto sędziuje | Kiedy |
|---|---|---|
| `TargetView` | cel (gracz): czy zdążył się zasłonić, uskoczyć, odbić | reakcje obronne; domyślna dla ciosów i pocisków w gracza |
| `SourceView` | źródło (gracz): gdzie był cel, gdy celował | celowanie, strzał z łuku w przeciwnika |
| `ServerTime` | serwer, na swoim czasie | strony bez gracza (AI kontra AI, otoczenie) |

Silnik sam przechodzi na `ServerTime`, gdy po stronie sędziego nie ma gracza. Gdy dwóch graczy walczy ze sobą, każdy ma swoją grupę i swoje `D`; trzeci gracz, który przerwie atakującego, liczy się tak, jak widział to cel: przerwanie przed kontaktem na ekranie celu unieważnia cios (`ctx.SourceInterrupted` i `ctx.SourceInterruptedAfterView`).

## Własne encje

Swoją postać gracz widzi **teraz**: ruch, akcje i własne komponenty są przewidywane (Predicted), a serwer je potwierdza. Dlatego Twój blok działa w tej samej klatce, w której go wciśniesz, a serwer i tak uruchamia go od chwili wciśnięcia (`Actions.Start(..., at: e.Time)`).

## Gdzie to zobaczyć

- **Okno → Network → Interaction Debugger**: każde rozstrzygnięcie z chwilą kontaktu, chwilą, w której sędzia go zobaczył, kompletem jego wejść, powodem i tym, co przewidział jego klient; nagrywanie i odtwarzanie sesji.
- **Gizmos → Pokaż grupy wysokiej wierności / Pokaż ostatnie interakcje**: grupy z poziomem widoku i opóźnieniem `D`, strony ostatnich interakcji tam, gdzie były w chwili kontaktu.
- Samouczek [Szybkie interakcje w sieci](fast-interactions.md) i przykład **Interaction Sandbox** pakietu [Interactions](package:me.interactions).
