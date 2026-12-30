# Roadmapa Roundie do 1.0

Plan rozwoju platformy po audycie Phosphora. Stan odniesienia dla faktów z kodu to `e4a3041`. Opisane niżej kontrakty, limity i progi bramek są propozycjami wdrożeniowymi. Wyniki będą zapisywane przy odpowiednim etapie wraz z wersją firmware, wersją aplikacji i płytką.

## Zasady dostaw

- Każdy enabler dostarczamy z najmniejszą działającą aplikacją, która go używa. Istniejący przykład wystarcza, jeśli sprawdza cały nowy kontrakt. Nagłówek przyszłej usługi powstaje z pierwszym konsumentem.
- Raport rozdziela fakty ze źródeł, decyzje, założenia i eksperymenty. Wyniki hosta, kompilacji Xtensa, prób na 1.85B i 1.75C oraz prób długich lub z wstrzykiwaniem błędów mają osobne statusy. Kompilacja potwierdza zgodność narzędziową. Bramka sprzętowa wymaga działania aplikacji na 1.85B oraz na 1.75C, jeśli etap jej dotyczy.
- Brak pomiaru, płytki lub wymaganej interakcji oznacza **PENDING**. Wstrzyknięcie zdarzenia przez USB sprawdza logikę po stronie urządzenia. Dotyk, obraz na panelu, słyszalność i prąd wymagają własnych prób.
- Każdy etap raportuje deltę względem E0 tej samej płytki, przy porównywalnych warunkach. Etapy dotyczące snu, IMU lub sieci mają bramkę prądową. Pomiar długi i działania na sprzęcie wymagają autoryzacji właściwej dla danego etapu.
- Do 1.0 firmware obsługuje jedną bieżącą wersję ABI i jedną bieżącą wersję pakietu. Zmiana publicznego kontraktu podbija wspólny numer ABI, a zmiana layoutu kontenera podbija wersję formatu. CI przebudowuje przykłady. Samo dołożenie usługi w ramach istniejących konwencji nie wymaga sztucznej zmiany layoutu. Kontrakty zamrażamy przy 1.0.
- Limity widgetów, alokacji, danych, kodu i kolejek wynikają z pomiarów i są niezależne od wersji kontenera. Zmiana ABI nie podnosi ich automatycznie.
- Jeden AppExecutor, bez prywatnych tasków i kodu ELF działającego w tle. I/O wykonują systemowi workerzy, a LVGL należy do GUI. Uchwyt ma typ, właściciela i generację. Współdzielenie kodu z desktopem zachowuje te same granice.

### Strategia walidacji (decyzja użytkownika, 2026-12-16)

Do zamrożenia ABI 4 zmienia się harmonogram egzekwowania kryteriów, nie same kryteria ani progi bramek. Niewykonana bramka jest **odroczona** i pozostaje jawnym zobowiązaniem; nigdy nie jest raportowana jako zaliczona.

| Poziom | Kiedy | Zawartość |
|---|---|---|
| Smoke | po każdej istotnej zmianie | testy hosta dotkniętych modułów, build zmienionego wariantu; na płytce start, HEALTH i jeden cykl zmienionej usługi, jeśli zmiana dotyczy firmware |
| Regresja funkcjonalna | po spójnym podetapie | pełne testy hosta, sześć wariantów firmware i desktop bez nowych ostrzeżeń, pełny runner REP4, zestawy usług, benchmarki dispatch i GUI |
| Soak 8–12 h | po istotnej zmianie runtime'u, najlepiej w nocy | `soak_e5b2.py` z telemetrią; wynik to walidacja częściowa |
| ~~Soak 72 h~~ | **zniesiony decyzją użytkownika 2026-12-29** („Nie będziemy robić żadnego soaka 72h, nie ma opcji.”): nie jest zaliczony ani odroczony, nie jest warunkiem żadnej bramki | — |
| Pełna kwalifikacja | przed zamrożeniem ABI 4 i wydaniem stabilnym | wszystkie odroczone bramki wszystkich etapów, na jednym obrazie |

**Unieważnienie wyników.** Wynik dotyczy obrazu, na którym go uzyskano. Zmiana unieważnia wcześniejsze wyniki tych prób, które obejmuje:

- runtime ELF, executor, ścieżki wybudzeń, kolejki, priorytety lub afiniczność tasków, watchdog, alokatory, `sdkconfig`, układ pamięci, sterowniki wspólnej magistrali I²C lub wersje IDF/komponentów: soaki, benchmarki dispatch i GUI oraz testy usług, których dotyczy;
- publiczne nagłówki ABI lub loader: testy layoutu ABI i wszystkie próby ELF na płytce;
- sama usługa lub jej sterownik: zestaw tej usługi i soak;
- narzędzia hosta, runnery i dokumentacja: żadnych wyników z płytki, o ile narzędzie nie zmieniło tego, co mierzy (wtedy tylko wyniki tego pomiaru).

Długie próby planujemy tak, by nie blokowały implementacji: soak działa na płytce, a w tym czasie trwają prace hostowe i buildy; pomiary wymagające płytki kolejkujemy po soaku.

**Zniesienie soaku 72 h (decyzja użytkownika 2026-12-29).** Wszystkie wcześniejsze zapisy w tym dokumencie, które wymagają soaku 72 h (E5b.2, zamrożenie ABI 4, pełna kwalifikacja), przestają go wymagać. Pozostałe bramki i kryteria bez zmian. **Ryzyko, które przez to zostaje, jest otwarte:** panic LVGL (spinner, firmware 0.3.174) po ok. 66 h pracy nie ma ustalonej przyczyny i nie ma już próby, która by go wykryła; tak samo niewykryte pozostają wycieki, fragmentacja sterty i inne błędy ujawniające się po wielu dniach.

**Odroczone bramki (stan 2026-12-16):** E5b.2: soak 72 h (przebieg 20,6 h z 2026-12-16 to walidacja częściowa: 0 resetów, ale FAIL kroków audio i stosu `ipc0`), bramka dispatch `callback_max_us` (otwarta; obraz bazowy E5b.1 też przekracza 311 µs w 15 z 18 przebiegów), rozliczenie aktywności CPU, fizyczne próby dotyku i BOOT. Recovery QMI8658 na płytce: 16 PASS (2026-12-16).

**Otwarte zobowiązania walidacyjne (decyzja użytkownika 2026-12-17).** Błędy z soaku 20,6 h pozostają otwarte, bez kolejnego wielodniowego testu na obecnym etapie: audio_in `tone-heard` (4 z 193 rund; hipoteza: hałas otoczenia, niezweryfikowana) i audio_out `end-unexpected` (1 z 193; nieprzeanalizowany). **Analiza 2026-12-29** (logi `trace-archive/e5b2/reg200/soak/`): w 4 porażkach `tone-heard` ton miał zwykły poziom (1 kHz 417–572; w udanych rundach 386–934), a pomiar ciszy przed tonem był podniesiony szerokopasmowo (quiet_1k 85–104 przy medianie 2, quiet_abs 292–575 przy medianie 11), tylko w rundach dziennych; to wskazuje na zakłócenie referencji ciszy przez otoczenie, nie na błąd firmware (kryterium `best_tone >= 8 × best_quiet` bez zmian; zmiana projektu testu czeka na decyzję). **Zmiana pomiaru (decyzja użytkownika 2026-12-29 „uodpornij test głośnika na hałas otoczenia”):** poziom 1 kHz ciszy i tonu to teraz najcichsze okno ~100 ms, a nie średnia; kryterium `ton ≥ 8 × cisza` bez zmian. Niesprawny głośnik nadal nie przechodzi, bo najcichsze okno „tonu” to wtedy tło. Smoke 0.3.242 (1.85B): cisza 4 (średnia 7), ton 678 (średnia 679), 469 PASS, 0 FAIL. `end-unexpected`: sesja zakończona `REP_ERR_IO`/`END_FAILED` w fazie REFEED po PAUSE, czyli przy ponownym otwarciu kodeka albo zapisie I2S; brak logu urządzenia z tej chwili. Audyt kodu znalazł realny błąd: po nieudanym `esp_codec_dev_open` (esp_codec_dev 1.6.2 oznacza urządzenie jako otwarte przed konfiguracją kodeka po I2C) firmware nie zamykał kodeka, więc kolejne otwarcie zwracało OK bez konfiguracji. Poprawione (zamknięcie po błędzie w `audio.c` i `capture.c`, log ze wskazaniem kroku i kodu). Wyzwalacz (prawdopodobnie przejściowy błąd wspólnej magistrali I2C) pozostaje **PENDING**: potwierdzenie wymaga długiego przebiegu, nowy log wskaże wywołanie. Smoke na 0.3.232-audio (1.85B, 2026-12-29, `trace-archive/e5b2/fix232/`): audio_out i audio_in po jednym cyklu, 6 PASS, 0 FAIL, bez logów błędu kodeka. Każdy wymaga przyczyny albo powtarzalnego testu wykluczającego regresję przed GO E5b.2; nie są liczone jako PASS. Stos IPC: `CONFIG_ESP_IPC_TASK_STACK_SIZE` +256 B (1536) zatwierdzone pod warunkiem zachowania budżetów pamięci wewnętrznej, kryterium 512 B bez wyjątków. Bramka dispatch: propozycja metodologii statystycznej w [performance-tracing.md §10.8](performance-tracing.md) czeka na akceptację; do tego czasu obowiązuje bramka jak wyżej.

**Decyzje użytkownika 2026-12-17 (12:33Z).** IPC 1536 B: GO produkcyjne, bez wyjątków dla tasków IDF poniżej 512 B. Naruszenie rezerwy M9 (≥64 KiB wolnej pamięci wewnętrznej; minimum około 40–44 KB wobec 123 KB w M9) to osobny problem **P1 i blocker zamrożenia ABI 4**: audyt budżetu ze źródeł, map linkera i telemetrii, bez obniżania budżetu i bez przenoszenia do PSRAM bez sprawdzenia wymagań. Bramka dispatch: metodologia statystyczna zatwierdzona co do zasady, poprawiona definicja do akceptacji. QMI8658 `gyro-rest`: najbliższe zadanie sprzętowe, diagnoza surowych rejestrów, bez maskowania.

**Stan zadań z 2026-12-17 (2026-12-18).** QMI8658: przyczyna „wstrzymanych startów” potwierdzona: pierwszy odczyt po stopie zwraca ostatnią próbkę poprzedniego przebiegu (STATUSINT 0x03, znacznik 250), 6 z 60 takich startów; poprawka (odczyt do GZ_H po włączeniu czujników, datasheet §11.5 4c) dała 0 z 60, 121 PASS / 0 FAIL. Słowa 0x8000 ani `gyro-rest` nie wystąpiły w 300 startach z zapisem surowym, więc związek `gyro-rest` z tą blokadą pozostaje hipotezą, a pozycja otwarta ([postęp](progress.md)). Pamięć wewnętrzna: audyt w [internal-heap-audit.md](internal-heap-audit.md); około 58 KiB wzrostu statycznego i 24 KiB dynamicznego względem M9, 91 % deficytu powstaje w pierwszych 1,45 s rozruchu; propozycje odzyskania czekają na pomiary i decyzję, P1 otwarty. Bramka dispatch v2: [performance-tracing.md §10.9](performance-tracing.md), czeka na akceptację.

**Decyzje użytkownika 2026-12-28.** Bramka dispatch v2 ([performance-tracing.md §10.9](performance-tracing.md)) zaakceptowana w całości; zastępuje względne kryterium dispatch bramki E5b.2, wymagania bezwzględne (0 przekroczeń budżetu, 0 zgubionych) zostają. Pamięć wewnętrzna: najpierw pomiar (szczytowe zużycie puli LVGL i koszt renderowania), potem decyzja o drodze odzyskania; bez zmian w budżecie 64 KiB.

**Wynik bramki dispatch v2 (2026-12-28): PASS** ([performance-tracing.md §10.9](performance-tracing.md)); 10 bootów na obraz, wymagania bezwzględne spełnione. Niebramkowane: pojedyncze wywołania 1,5–1,65 ms w 6 z 10 bootów kandydata; źródło: natychmiastowe zatrzymanie czujnika ruchu przy stopie (EABI-F D1) w wątku o wyższym priorytecie na rdzeniu executora; trafienie w `on_stop` to hipoteza (performance-tracing §10.9). E5b.2 pozostaje NO-GO z innych powodów (soak 72 h odroczony). Pula LVGL w PSRAM: implementacja na gałęzi `lvgl-psram-pool` (2ac96d2), nie na `eabi`; test GUI podczas zapisu Flash 2026-12-29: **FAIL** (kryterium 2, maks. okres klatki przy OTA 1,18× > 1,10×), pula zostaje wewnętrzna ([internal-heap-audit.md §8](internal-heap-audit.md)). Stan importu USB alokowany tylko w trybie pamięci USB (5296bed), +20 KiB wolnej pamięci wewnętrznej. Pula LVGL 48 KiB wewnętrzna (opcja B): minimum wolnej pamięci wewnętrznej w pełnym zestawie REP4 60 028 → 76 540 B, **rezerwa M9 (≥64 KiB) spełniona** na 1.85B `rep` w tym obciążeniu ([internal-heap-audit.md §8](internal-heap-audit.md)).

**Co może iść dalej mimo odroczonej bramki 72 h.** EABI-F (przegląd kontraktu, testy hosta i buildy) nie zależy od długiej próby. E6 może ruszyć po EABI-F; jego bramka sprzętowa jest osobna. Rzeczywiste zależności zostają: pełne GO E5b.2 wymaga soaku 72 h, a zamrożenie ABI 4 wymaga pełnej kwalifikacji wraz z walidacją współbieżności usług.

## Priorytet P0: model pamięci (decyzja użytkownika, 2026-12-30)

- Bez wymagań zgodności wstecznej ABI, również ABI 4.
- Nowe funkcje (w tym E7 poza pomiarami) czekają, aż będzie zapas pamięci wewnętrznej; bramek nie obniżamy.
- Aktualizacja 2026-12-30: po zmierzonym zapasie (HTTPS 96 KB) i audio na żądanie użytkownik wznowił E7 od kroku N1 ([device-services.md §12.14](device-services.md)).
- Kolejność, zyski i ryzyka: [internal-heap-audit.md §9](internal-heap-audit.md). Jeden krok naraz: pomiary, przeniesienia do PSRAM, pula LVGL w PSRAM, kod poza pamięcią wewnętrzną, audio na żądanie.
- Nowe wymaganie: podczas aktualizacji firmware ekran pokazuje statyczny widok aktualizacji, a próg czasu klatki obowiązuje poza aktualizacją. Niezaimplementowane (krok 2).

## E0 — baza obu płytek i runner

**Fakt.** Istnieją `RS1 HEALTH`, `RP1 PERF/BENCH` i skrypty prób sprzętowych. `BENCH` mierzy pracę GUI, z pomiarami DMA w diagnostyce, lecz sam nie mierzy scanoutu. Manager ma już korelację żądań po Web Serial. [Diagnostyka GUI](../main/gui_diagnostics.c) · [Runner sprzętowy](../tools/hardware_validation/README.md)

**Zakres.** Uruchamianie i zamykanie istniejącego stopera, semantyczne `PRESS/VALUE`, statusy, raport i kontrolowany scenariusz light sleep. Wykonawcą jest runner Pythona (`tools/hardware_validation/run_e0.py`, jedna komenda na płytkę: `e0_board.py --board 1.85b|1.75c`), a nie tryb deweloperski Managera. Użyć istniejących protokołów i procedur testowych.

**Decyzja (domknięcie E0, 2026-11-26): runner zamiast trybu deweloperskiego Managera.** Uzasadnienie:
- runner działa bez obecności użytkownika, a Web Serial wymaga gestu użytkownika przy każdym otwarciu portu;
- obsługuje oczekiwaną utratę USB w light sleep i powrót przez ponowne otwarcie ścieżki `/dev/serial/by-id`;
- jego logika ma testy hosta w CI (`tests/test_run_e0*.py`, `tests/test_e0_board.py`);
- raporty JSON zapisuje w repozytorium roboczym obok obrazu i commitu.

Manager zachowuje swoją rolę (instalacja, pakiety, w EABI prezentacja formatu i wymagań). Tryb deweloperski Managera nie jest warunkiem żadnej bramki. Jeśli okaże się potrzebny do prób z użytkownikiem (PENDING), zostanie dodany jako cienka nakładka na te same protokoły. W scenariuszu snu tolerować oczekiwaną utratę USB, a po powrocie odczytać stan urządzenia. Pomiary czasu wake opierać na niezależnym odniesieniu.

**Bramka.** Dla Home, stopera, pełnego odświeżania i stanu po zamknięciu zebrać bieżący i minimalny wolny heap wewnętrzny/PSRAM, największe bloki, zapas stosów, czasy GUI/DMA i wolne miejsce LittleFS. Zmierzyć prąd średni i szczytowy w pracy, przy zgaszonym ekranie i w light sleep. Na obu płytkach zapisać jasność, rodzaj zasilania, stan ładowania i podłączenie USB. Zmierzyć osobno odczyt, SHA-256 i czas łączny dla 64, 512 i 1024 KiB danych testowych w LittleFS, ze szczególnym uwzględnieniem wpływu na system worker.

**Odłożone pomiary.** Pomiary prądu i próby fizyczne (dotyk palcem, ocena obrazu, słyszalność, czas wake względem niezależnego zegara) są w pierwszym przebiegu E0 oznaczone jako **PENDING**. Przed ich zebraniem trzeba ustalić przyrząd i punkt pomiaru, osobno dla średniej w light sleep i dla szczytów przy wake i starcie, bo wymagają innego zakresu i próbkowania. Odczyty BQ27220 i AXP2101 nie są metodą pomiarową prądu dla tej bramki.

**Zależności i nakład.** Brak zależności, **M**. Ryzyka to porównywalność pomiarów LCD i AMOLED oraz pomylenie czasu wybudzenia z ponownym pojawieniem się USB.

## EABI — ABI 4, minimalny RPK2 i reinstalacja

**Zakres.** Jeden lifecycle i wspólne typy, uchwyty i zdarzenia w `include/rep/`. Przyjąć główne tablice core, UI, audio oraz istniejące storage. W audio uwzględnić stan i powód zakończenia. Używać modułowych getterów usług oraz jednego numeru ABI. E2 dostarcza nowe gesty i pierścień w głównym UI, a E4c wdraża arbitraż audio.

**Katalog usług urządzenia (decyzja użytkownika i przegląd, 2026-12-08).** Użytkownik przyjął katalog 17 usług i ich ID jako podstawę ABI 4 oraz pięć decyzji pierwszej wersji. Wymagania:

- ID są trwałe i nigdy nie są ponownie używane.
- Mikrofon ma obowiązkowy systemowy wskaźnik nagrywania i globalny wyłącznik.
- Aplikacje mogą prosić o włączony ekran, jasność i blokadę snu, ale system zachowuje nadrzędną kontrolę.
- Etap mikrofonu następuje po E4c i ma wspólny arbitraż wejścia i wyjścia audio.
- Limity są mierzone i odczytywane w runtime.

Po przeglądzie architektonicznym [device-services.md](device-services.md) jest kontraktem normatywnym z oznaczeniami VERIFIED/SPECIFIED/PENDING/BLOCKED. Opisuje wersjonowanie usług, przenośność, uprawnienia, maszyny stanów, zdarzenia, bufory, dzierżawy zasilania, model współbieżności, testy zgodności i warunki zamrożenia. **ABI 4 nie jest zamrożone** (decyzja użytkownika: NO-GO do spełnienia F1–F8). Użytkownik zaakceptował decyzje z §18 z zastrzeżeniami. Brak audio w tle jest ograniczeniem implementacji. Polityka dostępu jest oddzielona od izolacji, a sandbox pozostaje możliwy. Po RESUME aplikacja może ponownie pozyskać zasoby. Publiczne ABI nie zależy od ESP-IDF, FreeRTOS, LVGL, architektury ani płytki. Warunki F1–F8 (§17) blokują zamrożenie. Usługi spoza fundamentu zamrażają swój major 1 we własnych etapach.

Zdarzenie ma proponowane 64 B. Pola obejmują usługę i rodzaj zdarzenia, flagi, uchwyt z generacją, rewizję, długość payloadu, korelację operacji lub gestu, czas monotoniczny oraz 24 B danych. ABI wynika z kontekstu aplikacji. 24 B mieszczą sześć wartości IMU po 32 bity, a także typowe wyniki UI, audio i HTTP. Większe odpowiedzi oraz stan odtwarzany po ponownym starcie mają ograniczony odczyt z usługi. Routing sprawdza import oraz aktywną subskrypcję lub operację, właściciela i generację. Ścieżka lifecycle zachowuje pierwszeństwo.

**Fakt i decyzja dotycząca importów.** Walidator Xtensa sprawdza nazwę i ABI przy `SHN_UNDEF` bez rozróżnienia `STB_WEAK` i `STB_GLOBAL`. Resolver runtime dostaje tylko nazwę. Loader IDF odmawia przy nierozwiązanym symbolu w używanej ścieżce relokacji. Walidator x86-64 jawnie wymaga `STB_GLOBAL` dla niezdefiniowanego importu. Słaby symbol mógłby opisać opcjonalność całej nazwy po zmianie loaderów. Manifest dodatkowo wyraża `feature_mask` i pozwala Managerowi porównać wymagania z capabilities urządzenia przed transferem. Zachowujemy manifest jako deklarację wymagań i zweryfikowane importy jako deklarację użycia SDK. Firmware sprawdza zgodność obu przy instalacji i uruchomieniu. **Rewizja dla ABI 4 (decyzja użytkownika, 2026-12-08):** ELF ABI 4 nie ma nierozwiązanych zależności od symboli firmware'u. Biblioteki statyczne, helpery kompilatora i obsługiwane relokacje są dozwolone. Tabele usług pobiera w runtime przez `core->service_get`, a użycie deklaruje w manifeście (`requires`, `uses`, uprawnienia). Powód: nierozwiązany import odrzuca cały ELF, co uniemożliwia opcjonalne użycie usługi i wycofanie wersji major bez łamania aplikacji ([device-services.md](device-services.md) §3.2). ABI 1–3 zachowują importy. Kontrola importów dotyczy kontraktu SDK zaufanego ELF. [Xtensa](../components/roundie_elf/validate.c) · [Resolver](../components/roundie_elf/manager.c) · [x86-64](../components/roundie_elf/validate_x86_64.c)

**RPK2.** Bieżący kontener zawiera jeden ELF. Minimalne metadane to format, ABI, target, długość i SHA-256 ELF, ID, jedna nazwa UTF-8, wersja aplikacji i ograniczona lista twardych wymagań `(service_id, feature_mask)`. Builder jest deterministyczny. Parser sprawdza kanoniczne pola, kolejne offsety wyliczane z layoutu, dokładną długość i uporządkowane wymagania bez duplikatów. Padding wynika z wyrównania. Katalog sekcji i ikony trafią do formatu wraz z pierwszym konsumentem, domyślnie w E6. Projekt podpisów jest częścią przygotowania 1.0.

Instalacja weryfikuje pełny SHA-256 i ELF w stagingu, zapisuje nowy artefakt i atomowo przełącza rekord aktywacji. Rekord przechowuje pełny skrót jako identyfikator instalacji i skrót metadanych jako kotwicę. Skan sprawdza strukturę i zakotwiczone metadane. Start dodatkowo czyta, haszuje i waliduje wybrany ELF. Budżet obejmuje użycie całego LittleFS, miejsce na staging, narzut commitu i wspólną rezerwę. Manager pokazuje wolne i wymagane miejsce, ABI, target, wymagania, deklarowane usługi oraz powód odmowy. Instalacja pokazuje postęp (zapisane bajty / długość pakietu) i pozwala anulować przed przełączeniem rekordu aktywacji. **Fakt (E0 §14):** zapis na LittleFS osiąga 121–122 KiB/s z workera i 83–98 KiB/s z `io_worker` poniżej GUI, czyli ok. 4–6 s na 512 KiB i ok. 8–12 s na 1 MiB. Bez postępu taka instalacja wygląda jak zawieszenie.

**Rejestr i dane.**

- Firmware używa jednego `/storage/packages`. Skan rozpoznaje identyfikator katalogu i klasyfikuje wpis, którego rekord aktywacji lub kontener nie daje się odczytać według bieżącego formatu, jako `OBSOLETE`. Wpis w bieżącym formacie z błędnym hashem jest `CORRUPT`. Błąd I/O zgłasza błąd odczytu, żeby chwilowa niedostępność nie udawała wpisu do sprzątnięcia.
- Instalator może zastąpić `OBSOLETE` pod tym samym ID po pełnej walidacji nowego pakietu, także przy braku porównywalnej starej wersji. `REMOVE` może jawnie usunąć taki wpis. Skan i start pozostają operacjami odczytu, także po potwierdzeniu OTA. W razie automatycznego rollbacku przed potwierdzeniem stary firmware zastaje swój rejestr. Po ręcznym powrocie ze zmienionym rejestrem trzeba ponownie zainstalować starsze pakiety. Obecny stary skaner klasyfikuje nieczytelne wpisy jako `CORRUPT` i jego instalator wymaga wcześniejszego jawnego `REMOVE` dla kolidującego ID. [PackageManager](../components/roundie_packages/manager.c) · [Polityka OTA](ota.md)
- `rep_storage` używa `/storage/app-data/<id>`, początkowo pustego. Dane są identyfikowane przez ID aplikacji. Wersję schematu nosi payload i interpretuje aplikacja. Dalsza reinstalacja, zmiana formatu i usunięcie pakietu zachowują ten magazyn. Dawne bloby przy RPK1 nie są importowane do nowego magazynu.

**Ponowna instalacja.** Skrypt `reinstall-all <katalog-CI>` weryfikuje cały zestaw, ABI, target i unikalność ID przed pierwszą zmianą. Instaluje sekwencyjnie przez staging, potwierdza wynik każdego pakietu i pomija identyczny aktywny artefakt. Raport pokazuje wynik częściowy i umożliwia ponowienie. Domyślnie zastępuje `OBSOLETE` atomowo przy instalacji tego samego ID. `--clean` usuwa przed instalacją wszystkie wpisy `OBSOLETE`, także o ID spoza zestawu, co może zwolnić miejsce na staging. Wpisy w bieżącym formacie o ID spoza zestawu zostają, dopóki użytkownik nie poda `--prune`. Przed usuwaniem skrypt pokazuje listę ID. Obie flagi zachowują `/storage/app-data`.

**Lifecycle zatrzymania.** Stany instancji to RUNNING → STOPPING → UNLOADED. STOP zlecony przez system (EXIT, przełączenie aplikacji, Safe Mode) przełącza instancję w STOPPING. W tym stanie operacje UI i inne operacje usług zwracają udokumentowany, niekrytyczny kod „zatrzymywanie”. Aplikacja może go zignorować, a SDK nie traktuje go jak błędu. Callback, który już trwa albo ma pobrane zdarzenie, kończy się normalnie. Nowe zdarzenia poza ścieżką lifecycle nie są dostarczane. Wynik aplikacji po STOP zleconym przez system nie jest pokazywany jako błąd. Wyjątkiem jest crash, przekroczenie limitu czasu albo błąd zwolnienia zasobów, które launcher nadal pokazuje. **Fakt (E0, `baseline/e0-1.85b.md` §8.6, §11):** dziś STOP zamyka admisję UI asynchronicznie wobec wykonawcy. Odrzucony `ui_update` stoper zwraca jako −23/−24, a runtime pokazuje RESULT z błędem. Z diagnostycznym opóźnieniem dostarczenia (`RP1 ELFDELAY 300`, build deweloperski) dzieje się tak w 10 z 10 prób. Odrzucenie trafia w różne wywołania UI, zależnie od tego, w którym miejscu callbacku nastąpi zamknięcie admisji. Zaobserwowano −23 (`set_text` etykiety okrążeń w `show_laps`) i −24 (pierwsze z czterech wywołań w `show_state`), [stoper](../examples/stopwatch_elf/stopwatch.c). Ten scenariusz (`run_e0_stall.py --only race`) jest testem regresji EABI. Test obejmuje odrzucenie w każdym z tych miejsc, a nie tylko w pierwszym wywołaniu callbacku. Opóźnienie dostarczenia przesuwa moment zamknięcia admisji przez kolejne wywołania UI, a raport zlicza kody wyniku. Kryterium: 0 widoków RESULT w 100 powtórzeniach z opóźnieniem i bez niego, przy czym każdy kod odrzucenia zaobserwowany przed poprawką (−23, −24) musi wystąpić w przebiegu z opóźnieniem jako obsłużony STOP. **Fakt (E0 A6):** stoper 1.1.1 toleruje każde odrzucenie (backpressure, poniżej), więc sam już nie pokazuje RESULT. Sonda liczy wyścig po `rejected_admission` mostu UI (10/10 z opóźnieniem na 0.3.87-e0). Test EABI potrzebuje aplikacji testowej, która zwraca kod odrzucenia jako wynik, albo licznika kodów „zatrzymywanie” zwróconych aplikacji. **Decyzja (użytkownik, 2026-11-26):** test regresji STOP opiera się na aplikacji testowej `examples/lifecycle_probe` (tylko build deweloperski), a nie na stoperze. Aplikacja zapisuje każdy zwrócony kod operacji UI i stan lifecycle, a runner je odczytuje.

**Backpressure UI (P2).** Kolejka poleceń UI ma 12 pozycji i GUI opróżnia ją raz na iterację. Gdy jest pełna, `ui_create`/`ui_update`/`ui_destroy` zwracają udokumentowany, niekrytyczny kod „zajęte”. Ten kod różni się od kodu „zatrzymywanie” i od błędu żądania. Dziś wszystkie trzy przypadki zwracają −1 i aplikacja nie odróżni przyczyny. Odrzucenie „zajęte” nie zmienia stanu widżetu. Aplikacja ponawia je później (np. przy następnym ticku timera) albo rysuje cały stan od nowa. SDK nie traktuje tego kodu jak błędu. Diagnostyka `RW1 STATUS` zlicza odrzucenia według przyczyny (`rejected_full`, `rejected_admission`, `rejected_request`) oraz podaje ostatnią przyczynę, głębokość kolejki i wiek ostatniego opróżnienia przez GUI. **Fakt (E0 A6, `docs/progress.md`):** w `worst_stack` STOP i reset obsłużone 10 ms po sobie, przed kolejną iteracją GUI, dają 13 poleceń. Odrzucenie trafiło na 13. polecenie (`reject_reason=FULL`, `reject_depth=12`, ostatnie opróżnienie 26 ms wcześniej), stoper zwrócił −24 i został wyładowany. Ten sam błąd występuje na 0.3.84-e0 i 0.3.86-e0, ze starym i nowym runnerem. To defekt kontraktu, który ujawnił timing, a nie regresja. Do czasu EABI stoper traktuje odrzucenie jako „nieaktualny widok” i rysuje cały stan przy następnym ticku. Za błąd uznaje dopiero odrzucenie trwające 50 ticków (5 s). Test regresji: blok „Backpressure” w `tests/test_app_round.c` (`stopwatch_runtime_tests`, uruchamiany przez `tests/test_app_ui.py`). Przepełnia kolejkę STOP-em i resetem przed opróżnieniem i wymaga, żeby aplikacja działała dalej, a następny tick odtworzył stan wyzerowany. W EABI test dodatkowo sprawdza kod „zajęte”.

**Koalescencja aktualizacji UI (P2).** Decyzja użytkownika z 2026-11-26. `ui_update` tego samego widżetu i tej samej właściwości nadpisuje oczekującą wartość zamiast dokładać wpis do kolejki. Kolejka przechowuje tylko operacje niekoalescowalne (tworzenie, usuwanie, dialogi itp.) i dla nich zostaje kod „zajęte”. Test hosta odtwarza sekwencję stop+lap w 10 ms (13 poleceń) i po zmianie wymaga zera odrzuceń. Runner po scenariuszach z kolejką UI odczytuje liczniki odrzuceń według przyczyny i zapisuje je w raporcie.

**Model priorytetów I/O.** Decyzja na podstawie E0 §10 i §14. Zastępuje regułę „kawałki 16 KiB + `vTaskDelay`”.
- `io_worker`: zadanie z prio 0, czyli poniżej GUI (prio 1), bez przypięcia. Wykonuje wszystkie długie operacje na `/storage`: odczyt, hash, zapis, instalację i usuwanie pakietów, skan rejestru, `esp_littlefs_info`, odczyt tarcz i blobów aplikacji. Nie oddaje CPU jawnie, bo wywłaszcza je każde zadanie wyższego priorytetu. Rozmiar pojedynczego wywołania VFS jest ograniczony do 4 KiB, bo ogranicza czas trzymania blokady LittleFS (`chunk_max` 58–80 ms przy 4 KiB i 184–240 ms przy 16 KiB).
- `system_worker` (prio 4) pozostaje nad GUI, ale wykonuje tylko krótkie operacje: polecenia sterujące, stan, kolejkowanie zadań do `io_worker` i odbiór wyników. **Nie bierze blokad LittleFS ani VFS `/storage`.** Pojemność, listę pakietów i stan instalacji czyta z pamięci, uzupełnianej przez `io_worker`.
- **Fakt (E0 §14):** w `io_worker` z prio 0 GUI nie stoi, a `system_worker` odpowiada w ≤ 13,4 ms zamiast 0,69 s (odczyt) i 4,27 s (zapis). Wyniki przy odczycie 1 MiB: przerwa GUI 20–30 ms, 2,5 MiB/s. Wyniki przy zapisie: przerwa 10,5 ms, 83–98 KiB/s (wariant z oddawaniem CPU: 122 KiB/s, przerwa do 51 ms). Jedno wywołanie LittleFS z `system_worker` w trakcie zapisu `io_worker` dało 145–228 ms przerwy GUI. Mutex `esp_littlefs` ma dziedziczenie priorytetu, więc `io_worker` przejmuje prio 4 na czas wywołania. Stąd zakaz dostępu do `/storage` poza `io_worker`.
- **Próg.** Przerwa GUI ≤ **33 ms**, czyli jeden okres odświeżania LVGL (`CONFIG_LV_DEF_REFR_PERIOD=33`, ok. 30 kl./s). Taka przerwa gubi co najwyżej jedną klatkę, czego przy animacji i przewijaniu nie widać jako szarpnięcia. Ten sam próg dotyczy sondy prio 1 na CPU1 (wykonawca) i odpowiedzi `system_worker` na polecenie sterujące w trakcie I/O. Poprzedni próg 50 ms dopuszczał utratę dwóch klatek.
- Przypięcia I/O do CPU1 z prio nad wykonawcą nie stosujemy, bo głodzi wykonawcę (241 ms). Przypięcie `io_worker` do CPU0 (`L0`) daje zapis 98 zamiast 84 KiB/s, ale odczyt 1,7 zamiast 2,5 MiB/s. To otwarta optymalizacja, nie wymóg. Mapowanie Flash (`mmap_remain=1`) wymaga ponownego pomiaru zapisu, bo zapis wyłączy wtedy cache obu rdzeni.
- Test akceptacyjny: `run_e0_stall.py --only lowprio`, czyli odczyt 1 MiB przy działającej aplikacji i zapis 512 KiB z odpytywaniem `system_worker` co 200 ms, w tym jeden skan rejestru w trakcie zapisu. Kryterium: wszystkie trzy wielkości ≤ 33 ms.

**Wpięcie.** Nagłówki i runtime REP, oba walidatory ELF, PackageManager, integracja storage w firmware i na Linuksie, Manager, builder, USB i CI. Przebudować istniejące przykłady. `package-format.md` opisuje nowy format. Tarcze RWF zachowują własny format i katalog.

**Usługi urządzenia — stan (2026-12-09).** `power` 1.0 zaimplementowana: odczyt baterii, zdarzenia zmian z histerezą i strefami martwymi, wykrywalne cechy płytki, mechanizm subskrypcji w rdzeniu ABI 4 bez zmiany `rep4.h`. Fakt: 1.85B, `0.3.113-eabi`, 21/21 PASS aplikacji `rep4_power` (tylko publiczne SDK) i diagnostyki, odczyt zgodny z gaugem, przepustowość i opóźnienia executora bez zmian, −432 B wewnętrznego heapu. PENDING: zdarzenia przy podłączaniu i odłączaniu USB oraz pomiar prądu na baterii. 1.75C: BLOCKED (brak płytki). Szczegóły: [device-services.md](device-services.md) §12.10. `power` 1.1 dodaje dzierżawy keep-on i jasności jako operacje rdzenia (§11.3), a `display` 1.0 udostępnia geometrię logiczną, stan ekranu i subskrypcję (§12.3); również bez zmiany `rep4.h`. Fakt: 1.85B, `0.3.115-eabi`, 7/7 PASS aplikacji `rep4_display` (efekt dzierżawy w stanie po 7–9 ms, wyłączenie ekranu przez użytkownika kończy keep-on z `USER`, ponowna dzierżawa `DENIED`), regresja `power,diag` 21/21 PASS, executor bez zmian, −192 B heapu, poll GUI 17–26 µs. PENDING: wygaśnięcie i LOW/CRITICAL na płytce, pobór prądu. Zależność: `input` i `draw` wymagają usługi `ui` (widok lub canvas aplikacji), której ABI 4 jeszcze nie ma.

**Bramka.** Na 1.85B i 1.75C stoper instaluje się, działa i wyładowuje, przykład dźwiękowy potwierdza PCM, a `watch` odczytuje nowo zapisany motyw po usunięciu i reinstalacji. Uruchomienie i skan z wpisem `OBSOLETE` zachowują jego pliki. Osobne próby potwierdzają zastąpienie i `REMOVE`, ochronę wpisów spoza CI bez `--prune`, zachowanie danych przy obu flagach oraz odporność atomowego commitu na przerwanie. Ogólny przypadek złego magic lub wersji daje odmowę instalacji i wykonania. Weryfikacja bramki OTA obejmuje brak operacji kasowania i przenoszenia przy starcie. Raport zawiera deltę E0.

**Zależności i nakład.** Po E0, **M** w dolnej części zakresu. Główny koszt to migracja kodu i narzędzi, w tym normalna ścieżka instalacji i wyładowania. Wypadają koszty przenoszenia zapisów i automatycznego resetu rejestru.

## E1 — losowość

**Stan (2026-12-29): wykonane na 1.85B.** Usługa `random` 1.0 w ABI 4 (nie `rep_random` z ABI 3), aplikacja Moneta (`examples/coin_elf`) i diagnostyka `rep4_random` (15 PASS, 0 FAIL, 6000 rzutów; 0.3.237-e1, `trace-archive/e1/`); Moneta: 6 wstrzykniętych naciśnięć, obie strony monety. Otwarte: prawdziwy dotyk, 1.75C (brak płytki), deklaracje usług w Managerze były otwarte, od 2026-12-29 Manager pokazuje wymagane i opcjonalne usługi oraz uprawnienia wybranej paczki (test hosta; widoku w przeglądarce nie sprawdzono).

**Zakres.** Moduł `rep_random` z ograniczonym `fill` i równomiernym losowaniem z podanego zakresu. Backend platformowy działa także przy wyłączonym RF. Deklaracje wymagań i użycia usługi są widoczne w Managerze. Aplikacją jest Moneta.

**Bramka.** Obie płytki działają offline. Aplikacja losuje wynik, a testy sprawdzają za małe bufory i błędne zakresy. Brak pozostawionych zasobów po wyładowaniu. Test rozkładu nie stanowi oceny entropii kryptograficznej.

**Zależności i nakład.** EABI, **S**. Ryzyko dotyczy źródła ziarna i zachowania offline.

## E2 — wejście i postęp

**Zakres.** W głównym `rep_ui` dodać pierścień postępu oraz naciśnięcie, puszczenie, długie przytrzymanie i anulowanie dla własnego widgetu. Gest ma identyfikator i stan do odczytu po przepełnieniu kolejki. Pierścień liczy się do limitu widgetów. Aplikacja Oddech pokazuje fazę, postęp i reset przytrzymaniem. Integracja w UI bridge i GUI.

**Bramka.** Na obu panelach sprawdzić krótki dotyk, przytrzymanie, anulowanie przez nawigację, skrajne wartości postępu i powrót do poprawnego stanu po przeciążeniu. Na 1.75C sprawdzić skalowanie i mapowanie dotyku 360 → 466. Runner pokrywa logikę gestu, a próba palcem potwierdza dotyk.

**Zależności i nakład.** EABI, **M**. Ryzyka to kolejność zdarzeń wejścia i kolizja z nawigacją.

## E4a — terminy po wyładowaniu

**Stan (2026-12-29): wykonane na 1.85B, bramka częściowo.** Usługi `time` 1.0 (`now`) i `deadline` 1.0 w ABI 4, komunikat systemowy z dźwiękiem, aplikacja Minutnik (`examples/timer_elf`) i diagnostyka `rep4_deadline` (19 PASS, 0 FAIL; termin odpalił po zamknięciu aplikacji; Minutnik: minuta od wstrzykniętego naciśnięcia; 0.3.238-e4a, `trace-archive/e4a/`). Otwarte: obraz komunikatu i potwierdzenie dotykiem, trwałość po restarcie na płytce (tylko test hosta), wygaszony ekran nie włącza się, 1.75C (brak płytki).

**Zakres.** `rep_deadline` przy `roundie_time`. System przechowuje ograniczoną liczbę terminów w RAM, z właścicielem określonym przez ID pakietu i logiczny klucz. Po zamknięciu ELF rekord nadal należy do systemu. Systemowy komunikat pokazuje wynik, a stan oczekuje na potwierdzenie. Minutnik tekstowy uzbraja, odczytuje i anuluje termin względny. Do E4b uzbrojony termin ma jawną politykę odmowy wejścia w light sleep.

**Bramka.** Na obu płytkach komunikat pojawia się raz po wyjściu do Home albo przełączeniu aplikacji. Test obejmuje anulowanie, przepełnienie, powrót do stanu uzbrojenia oraz odrzucenie zdarzeń starej instancji.

**Zależności i nakład.** EABI, **M**. E2 jest opcjonalnym ulepszeniem widoku. Ryzyko dotyczy wyścigu anulowanie–wykonanie.

## E4b — termin ze snu i sygnał po wybudzeniu

**Test 25 min na 1.85B (2026-12-29, 0.3.247-e4b, za zgodą użytkownika; `trace-archive/sleep25/`).** Komunikat: 17 ms po wybudzeniu (kryterium 500 ms spełnione), użytkownik widział go na ekranie. Czas wybudzenia: **niespełnione** (cel ±2 s): zegar RC we śnie spieszy o ok. 0,6 % (płytka obudziła się ok. 9 s przed terminem, zegar systemowy po śnie wyprzedzał PCF85063 o 9 s). Dźwięk: firmware go odtworzył (1 odtworzenie, 0 błędów), użytkownik go **nie usłyszał**; ton miał 1 s i głośność kodeka 20. Poprawka (0.3.248): 3 s na pełnym limicie systemu; mikrofon słyszy alarm bez usypiania. Dźwięk po wybudzeniu nie jest potwierdzony. Korekta z PCF (kod i test hosta, 0.3.249, bez próby z usypianiem): na płytce z PCF wybudzenie na termin jest wcześniejsze o 2 s albo 2 %, po wybudzeniu dryf zegara snu (odczyt PCF na zmianie sekundy przed i po) jest odejmowany od czasu systemowego i terminów względnych, a reszta czekana na jawie; RW1 `clock_correction_ms`. 1.75C nie ma PCF i nie ma korekty. **Potwierdzenie na 1.85B (2026-12-29, 0.3.250, za zgodą użytkownika, `trace-archive/sleep2/`):** termin 150 s, sen 108,1 s zakończony timerem, korekta zegara −520 ms (RC szybszy o ok. 0,5 %), komunikat i ton 2,7 s po wybudzeniu (zapas 2 s plus doczekanie na jawie), czyli w przybliżeniu o czasie terminu (±1 s z zegara hosta); **użytkownik usłyszał alarm**. Otwarte: długi sen z korektą (25 min), dokładny moment sygnału w logu, kryterium 500 ms w brzmieniu bramki (mierzone teraz od terminu, nie od wybudzenia — do decyzji), pobór prądu, 1.75C.

**Stan (2026-12-29):** każdy light sleep ustawia timer na najbliższy termin albo alarm. Jeden test na 1.85B za zgodą użytkownika (0.3.242, `trace-archive/sleep/`): alarm na pełną minutę, potem `SLEEP 600`; płytka obudziła się timerem po 79 991 ms, czyli w chwili alarmu, ekran był włączony (sam timer wake zostawia go zgaszonym). Log odpalenia przepadł z rozłączonym USB, obrazu nikt nie widział. Otwarte: sygnał po wybudzeniu z menu „Uśpij” palcem, pobór prądu, 1.75C. Kod (2026-12-29, test hosta, bez próby na płytce): wybudzenie na termin jest odróżniane od technicznego (licznik `deadline_wakes` w RW1), a log `deadline: notification N ms after the wake` mierzy kryterium 500 ms. Dokładność zegara RC przy 25 min i pierwszy słyszalny dźwięk po śnie wymagają pomiaru na płytce; wcześniejszego wybudzenia z korektą z PCF nie dodano przed tym pomiarem.

**Fakt.** Oba dostępne buildy REP ustawiają `RTC_SLOW_CLK` na wewnętrzny RC z kalibracją 1024 cykli. 1.85B ma niezależny PCF85063, a 1.75C nie ma zewnętrznego RTC. Obecny timerowy wake pozostawia ekran zgaszony. BSP tworzy kodek raz, odtwarzanie ponownie otwiera go, a działanie pierwszego dźwięku po śnie wymaga próby. [PowerManager](../main/power_manager.c) · [Czas RTC](rtc-time-sync.md) · [Audio](audio.md)

**Zakres.** PowerManager wybiera najbliższy termin i rozróżnia alarm od technicznego wybudzenia. Aplikacją pozostaje minutnik. Przy 25 minutach błąd 1000 ppm odpowiada 1,5 s, a 1% odpowiada 15 s. Są to scenariusze, rzeczywisty błąd trzeba zmierzyć. Jeśli dokładność 1.85B wymaga korekty, rozważyć wcześniejsze wybudzenie i sprawdzenie PCF wraz z kosztem energii. Odczyt po spóźnionym wybudzeniu pozwala wykryć błąd. Przywracanie kodeka dopisać, jeśli normalne otwarcie okaże się niewystarczające.

**Bramka.** Na obu płytkach sprawdzić 25-minutowy termin względem niezależnego zegara, osobno moment wake, pokazanie komunikatu i początek pierwszego słyszalnego sygnału. Proponowane cele to wake w granicach ±2 s, komunikat do 500 ms od wake i działające audio. Raport rozróżnia sen ciągły i techniczne wybudzenia. Prąd podczas snu, przy wybudzeniu i po sygnale porównać z E0.

**Zależności i nakład.** E4a, **L**. Ryzyka to dryft RC, odzyskanie GUI i audio oraz zapas energii.

## E4c — arbitraż audio

**Zakres.** Alarm systemowy ma pierwszeństwo przed strumieniem aplikacji, a strumień przed zwykłymi sygnałami UI. Audio publikuje przyczynę przerwania w swoim głównym kontrakcie. Przejęcie unieważnia strumień i nie zależy od wykonania callbacku ELF. Minutnik służy jako walidator razem z istniejącym przykładem PCM.

**Bramka.** Na obu płytkach alarm przejmuje wyjście podczas PCM. Proponowany cel to dźwięk do 250 ms od żądania przejęcia. Stary uchwyt jest odrzucany, a po zakończeniu wzmacniacz i prąd wracają do stanu spoczynkowego.

**Zależności i nakład.** E4a, E4b dla prób po śnie, **M**. Ryzyko dotyczy zamknięcia strumienia i startu alarmu w tej samej chwili.

Kontrakt ABI 4 ([device-services.md](device-services.md) §12.6–12.7) zmienia semantykę starego uchwytu: przejęty strumień pozostaje w stanie `REVOKED`, wywołania zwracają `REP_ERR_UNAVAILABLE`, a `close` zwraca `REP_OK`. Arbitrem jest domena zegarów I²S, a nie pojedyncze wyjście.

**Stan (2026-12-09).** Usługa `audio_out` 1.0 w ABI 4 jest zaimplementowana i sprawdzona na 1.85B (0.3.130, 3 z 3 przebiegów): aplikacja diagnostyczna `rep4_audio_out` używa wyłącznie publicznego SDK, a wynik pochodzi z jej pliku i odpowiedzi RA1, nie z logu. Sesja jest operacją, której zakończenie podaje powód (`DRAINED`, `SUSPENDED`, `STOPPED`, `PREEMPTED`, `FAILED`). Przejęcie działa na razie w jednym przypadku: diagnostyczny ton lub melodia kończą sesję ABI 4 z powodem `PREEMPTED` i grają od razu, bez okna dla innego klienta. Zastępują `SYSTEM_ALERT` do czasu alarmów (E4). Strumienie ABI 3 pozostają bez przejęcia ([device-services.md §12.6–12.7](device-services.md)). **PENDING:** alarm jako źródło przejęcia i bramka 250 ms (E4a/E4b), prąd wzmacniacza po zakończeniu, 1.75C **BLOCKED** (brak płytki).

## E4d — mikrofony (`audio_in`)

**Zakres.** Decyzja użytkownika z 2026-12-08: etap następuje po E4c. Sterownik ES7210 na obu płytkach i usługa `audio_in` jako klient wspólnego arbitra domeny I²S ([device-services.md](device-services.md) §12.7–12.8). Wymagane są: uprawnienie `MIC`, systemowy wskaźnik nagrywania rysowany przez GUI, globalny wyłącznik w Quick Settings i odebranie sesji przy wyłączeniu. Gwarancje obowiązują na ścieżce SDK i systemu (§7.1).

**Bramka.** Na obu płytkach:

- mapowanie kanałów ES7210 ustalone nagraniem z dotykiem przy każdym otworze;
- jednoczesne odtwarzanie i nagrywanie przy tej samej częstotliwości bez zakłóceń zegara;
- alarm przy innej częstotliwości odbiera sesję nagrywania z powodem `CLOCK`;
- wskaźnik widoczny przez cały czas aktywnej ścieżki przechwytywania;
- przy wyłączniku ES7210 i I²S RX pozostają wyłączone;
- dyktafon zapisuje 16 kHz mono do `/storage` bez utraty danych.

**Stan (2026-12-10).** Usługa `audio_in` 1.0 w ABI 4 jest zaimplementowana i sprawdzona na 1.85B (0.3.164, 3 z 3 przebiegów). Aplikacja `rep4_audio_in` używa wyłącznie publicznego SDK. Nagrywa 16 kHz stereo bez przepełnień, a ton 1 kHz z `audio_out` przy tej samej częstotliwości słyszy we własnym nagraniu (344–455 LSB wobec 2 LSB ciszy). Wynik pochodzi z jej pliku i odpowiedzi RA1, nie z logu. Ustalone fakty sprzętowe:

- błąd wzmocnienia w esp_codec_dev 1.6.2 (0 dB zamiast 30 dB) poprawiony w kodzie płytki;
- stan przejściowy po ponownym uruchomieniu ES7210 usuwany przez odrzucenie 320 ms;
- `open` przy innej częstotliwości niż drugi kierunek zwraca `BUSY`.

Otwarcie kodeka blokowało executor aplikacji na 39–56 ms. Zadanie przechwytywania otwiera teraz kodek z priorytetem niższym niż executor (callback 49 ms → 0,4 ms).

Bramka spełniona częściowo:

- duplex przy tej samej częstotliwości: spełniony na 1.85B.
- **PENDING:** mapowanie kanałów (test dotyku, wymaga użytkownika), wskaźnik nagrywania, globalny wyłącznik i `REVOKED`, zgoda przy instalacji, alarm `CLOCK` (E4), dyktafon.
- 1.75C: **BLOCKED** (brak płytki).

Szczegóły: [device-services.md §12.7–12.8](device-services.md).

**Zależności i nakład.** E4c, EABI, **M**. Ryzyka: brak pewności co do obsadzenia mikrofonów i wpływu wspólnego MCLK na jakość nagrania.

## E3 — konfiguracja z Managera i trwałe alarmy

**Decyzja użytkownika (2026-12-29): w E3 na razie zostają same budziki**, bez usługi `settings` i protokołu Managera.

**Stan (2026-12-29): wykonany tylko mały wycinek (EXPERIMENTAL).** Alarmy o godzinie jako `deadline` 1.1 (`arm_at`) z zapisem w NVS w wersji 1, budzik w Minutniku. Na 1.85B (0.3.239/240-e3, `trace-archive/e3/`): diagnostyka 24 PASS, 0 FAIL; alarm zapisany w NVS wczytany i odpalony po restarcie (OTA) bez uruchamiania aplikacji; alarm włącza wygaszony ekran. Nie zrobione: protokół Managera, usługa `settings`, pomodoro z Managera (decyzja o zakresie należy do użytkownika), prawdziwy dotyk, utrata zasilania, 1.75C.

**Zakres.** Wersjonowany protokół ustawień przez USB. Jedna ograniczona domena na operację, rewizja i potwierdzenie trwałego commitu przez system worker. `rep_settings` pozwala aplikacji odczytać właściwą domenę. Pomodoro używa długości faz z Managera. Budzik zapisuje termin UTC niezależnie od życia aplikacji i przywraca go po restarcie. Brak ważnego czasu wstrzymuje alarm, a obsługa przeterminowania jest jawna.

**Bramka.** Obie płytki używają zapisanych faz pomodoro. Budzik po restarcie programowym uruchamia się bez powtórnego startu aplikacji. Przerwany transfer i zła rewizja zachowują poprzedni zapis. Na 1.75C utrata zasilania wymaga odzyskania ważnego czasu. Na 1.85B ważność PCF jest sprawdzana. Scenariusz alarmu ze snu zawiera pomiar prądu.

**Zależności i nakład.** E4a–c, **L**. Ryzyka to trwałość, przestawienie zegara i zachowanie przy restarcie pomiędzy zapisem a potwierdzeniem.

## E5 — QMI8658 i poziomica

**Fakt.** Kod referencyjny nie obsługuje obecnie QMI8658. Schemat 1.85B wskazuje INT przez R51 na GPIO8. W audycie 1.75C tabela i etykieta linii różnią się między GPIO38 i GPIO21. Dokumentacja wariantu A opisuje tap, a dokumentacja wariantu C potwierdza Wake-on-Motion. Wariant układu oraz fizyczna linia INT wymagają sprawdzenia przed pracą nad pukaniem. [Audyt 1.85B](hardware-audit.md) · [Audyt 1.75C](hardware-audit-1.75c.md)

**Zakres.** Sterownik na wspólnej magistrali I²C, polling tylko przy aktywnej subskrypcji, normalizacja osi względem ekranu i próbka ze znacznikiem czasu w `rep_sensor`. Pojedynczy slot ostatniej próbki zamiast historii. Poziomica liczbowa pokazuje kąty i umożliwia zerowanie.

**Bramka.** Obie płytki pokazują poprawne znaki osi w sześciu orientacjach i reagują na przechył po zerowaniu. Porównać z odniesieniem, sprawdzić dotyk i audio podczas odczytów oraz brak starych próbek po unsubscribe. Pomiar obejmuje pracę IMU, stan po wyłączeniu subskrypcji i light sleep. Tap i WoM pozostają oddzielnym eksperymentem dla potwierdzonego układu i połączenia.

**Zależności i nakład.** EABI, E3 tylko dla konfiguracji kalibracji w Managerze, **M**. Ryzyka to różnice osi, obciążenie I²C i pobór przy wyłączaniu sensora.

**Stan (2026-12-09).** Usługa `motion` 1.0 w ABI 4 i sterownik QMI8658 (polling) są zaimplementowane i sprawdzone na 1.85B: aplikacja diagnostyczna `rep4_motion` używa wyłącznie publicznego SDK, a wynik pochodzi z jej pliku, nie z logu. Zamiast `rep_sensor` jest osobna usługa `motion` ([device-services.md §12.9](device-services.md)). Na płytce znaleziono i naprawiono stare próbki (brak flagi STATUS0) oraz błędną pierwszą próbkę po starcie. **PENDING:** sześć orientacji, pomiar prądu, dotyk i audio podczas odczytów, aplikacja poziomicy. 1.75C: **BLOCKED** (brak płytki).

**Stan (2026-12-09, 0.3.139).** Na 1.85B jest QMI8658**A** (REVISION_ID 0x7C), więc sterownik poprawiono według dokumentacji wariantu A: czasy rozruchu (system 15 ms, żyroskop 150 ms + 3/ODR), uścisk CTRL9 przez STATUSINT (CTRL8 bit 7), blokada próbki (`syncSmpl`, bramkowanie zegara AHB, odczyt od STATUSINT do GZ_H), power-down w spoczynku, świeżość próbki po liczniku wyjść. Pierwszy start po resecie układu zatrzymuje wyjścia; sampler raz uruchamia akcelerometr po starcie systemu, a zatrzymane wyjścia przywraca stopem i startem. Przyczyna nieznana. Baseline wydajności przed i po zmianie, analiza FIFO i odstępstwa od katalogu z oceną skutków są w [device-services.md §12.9](device-services.md). **PENDING:** I²C 400 kHz (pomiar czasu narastania oscyloskopem, limity pozostałych układów), `read_batch` z FIFO w 1.1, opóźnienie dotyku przy pracy samplera.

## E5a — audyt opóźnienia między rdzeniami

**Fakt.** Producent na rdzeniu 0 budzi Application Executor (rdzeń 1) średnio po 3,4 ms (maks. 6,2 ms), a producent na rdzeniu 1 po 0,15 ms. Zmierzono to tymczasowymi sondami na 1.85B. Przypięcie samplera IMU do rdzenia executora jest optymalizacją tego jednego producenta, nie wyjaśnieniem przyczyny.

**Zakres.** Śledzenie przez JTAG (OpenOCD, app_trace z SystemView) zdarzeń: post, oddanie semafora, przełączenie między rdzeniami, start executora. Dotyczy producentów na rdzeniu 0 i 1. Bez zmian w ABI.

**Bramka.** Przyczyna zidentyfikowana i opóźnienie poniżej 0,5 ms albo uzasadnione pomiarem.

**Zależności i nakład.** Komponent `espressif/esp_sysview` (pobranie wymaga zgody), **S–M**.

**Stan (2026-12-09, 0.3.149).** Audyt wykonany na 1.85B, metodologia i wyniki w [performance-tracing.md](performance-tracing.md). SystemView jest opcjonalnym buildem diagnostycznym (`-DROUNDIE_TRACE=ON`); w buildzie produkcyjnym kod jest identyczny (objdump). **Przyczyna (fakt):** tylko rdzeń 0 liczy ticki, więc timeout executora (rdzeń 1) czyni go gotowym bez przerwania międzyrdzeniowego; rdzeń 1 uruchamia go dopiero przy swoim ticku, mediana 4991 µs. Post z rdzenia 0 w tym czasie także nie przerywa rdzenia 1. Naprawiono wywołania FreeRTOS pod spinlockiem w power, display, motion, launcherze i mostku UI (test hosta z licznikiem sekcji krytycznej, mutacje). Terminy aplikacji krótsze niż 10 ms kończy teraz esp_timer z dokładnością do µs. Wariant z timerem dla każdego oczekiwania odrzucono: dodawał 30 µs do każdego zdarzenia motion. Tick rate i taktowanie CPU bez zmian. Bramka: przyczyna zidentyfikowana; post z rdzenia 0 trafiający w okno timeoutu nadal może czekać do pół ticka, co uzasadniono pomiarem. **Obserwacje bez naprawy:** polling io_worker co 10 ms, fałszywe trafienia monitora stosu, przepełnienie odpowiedzi `HEALTH`.

## Plan po przeglądzie architektury (decyzja, 2026-12-10)

Użytkownik przyjął wnioski [przeglądu zgodności architektury](architecture-conformance.md) i kolejność: **E5b → EABI-F → E6 (`input` 1.0 i `draw` 1.0) → ABI 4 `ui` → kompleksowa walidacja wydajności i współbieżności usług → zamrożenie ABI 4**. ABI 4 zamraża się dopiero po spełnieniu wszystkich warunków z device-services §17 i przeglądu §16.

**Decyzje (użytkownik, 2026-12-10):**
- wspólne haki cyklu życia usług (D1);
- jednolite zdarzenia terminalne `COMPLETED` + status + powód (D3);
- opcjonalne callbacki z jednoznacznym zestawem wymaganych (D7);
- negocjacja zakresu wersji major w manifeście; zakres odpowiada wersjom faktycznie obsługiwanym przez aplikację, z jednoznaczną semantyką minor (D2);
- SUSPEND zostaje, a jego rzeczywiste zastosowanie w systemie jest do znalezienia (D4);
- HOLD zostaje bez rozbudowy (X2 zamknięte 2026-12-29, decyzja użytkownika; pierwszym użytkownikiem jest `draw`); FIFO strumieni usunięte 2026-12-29 (X1, decyzja użytkownika: MOVE jako bieżąca pozycja);
- kierunek grafiki z §14.4: powierzchnia zarządzana przez system, bufory w PSRAM, rasteryzacja w aplikacji, LVGL jako warstwa prezentacji; przed implementacją `draw` eksperymenty E6;
- zgoda użytkownika na mikrofon, wskaźnik nagrywania i skuteczne odbieranie dostępu są wymagane przed udostępnieniem `audio_in` użytkownikom.

## E5b — dyscyplina bezczynności

**Zakres.** P1–P4 z przeglądu: pętla GUI, `system_worker`, `io_worker` i bezczynny executor wykonują pracę tylko w odpowiedzi na zdarzenie albo rzeczywisty termin (powiadomienia zamiast pollingu, bez utraty wybudzeń). P6: zmierzyć koszt rejestracji executora w watchdogu przy każdym kroku i usunąć zbędne alokacje z zachowaniem gwarancji. Naprawić przepełnienie odpowiedzi `HEALTH`. P5 i P9 przeanalizować bez rozszerzania zakresu. Bez zmian ABI i bez włączania automatycznego light sleep.

**Bramka.** Przed i po: wybudzenia na zadanie, użycie CPU, długość okresów bezczynności, latencja usług, responsywność GUI, audio i IMU bez regresji. Przyczyny przez SystemView, wyniki końcowe na buildzie bez instrumentacji. Pobór prądu zmierzony albo PENDING (brak miernika).

**Zależności i nakład.** E5a, **S–M**.

**Stan (2026-12-10): wykonane, z otwartymi punktami.** Szczegóły i dane: [performance-tracing.md §9](performance-tracing.md).
- Fakt (1.85B, ślad SystemView w spoczynku, ekran włączony, bez aplikacji): uruchomienia zadań na rdzeniu 0 spadły z 243/s (0.3.166) do 50/s (0.3.173); `system_worker` 81,9 → 2,3/s, `io_worker` 79,9 → 0,9/s, GUI 80,4 → 46,1/s. Bezczynny executor nie budzi się już co tick (P4).
- Fakt: P6 zmierzone (dodanie 11,2 µs + usunięcie 7,0 µs na krok, reset 2,3 µs), naprawione utrzymaniem subskrypcji TWDT. Odpowiedź `HEALTH` mieści się w nowym buforze (test hosta z mutacją).
- Fakt: `rep4_bench` bez regresji (`latency_max_us` 127 → 120, `callback_max_us` 323 → 299); pełny runner REP4 64 PASS na 0.3.172; host 320 PASS; sześć wariantów firmware i desktop bez ostrzeżeń.
- Decyzja: zostają heartbeaty 1 s (`system_worker`, `io_worker`) i limit 33 ms w GUI (dotyk przez I²C, BOOT, polityka ekranu); tryb zdarzeniowy wejścia LVGL wymaga przerwań dotyku i BOOT — poza E5b. Zastąpione w E5b.1. Bez automatycznego light sleep; tick 100 Hz nadal kończy okresy bezczynności.
- P5 i P9 tylko przeanalizowane (rekomendacje w §9.6), bez zmian kodu.
- PENDING: pobór prądu (brak miernika); hipoteza zagłodzenia executora przez zadanie `motion` przy NACK QMI8658 (widziane tylko na buildzie instrumentowanym P6).

## E5b.1 — dokończenie dyscypliny bezczynności

**Zakres.** GUI bez cyklicznego pollingu w spoczynku (przerwania dotyku i BOOT, oczekiwanie na zdarzenia i najbliższy rzeczywisty termin), bez pollingu zakończenia przejścia UI co 10 ms, ocena heartbeatów `system_worker` i `io_worker`, kontrolowana iniekcja NACK QMI8658, kolejne OTA i rollback, powtórzenie pomiarów E5b oraz pełnej walidacji. Bez automatycznego light sleep, bez zmian taktowania CPU i tick rate, ABI 1–3 bez zmian, ABI 4 niezamrożone.

**Stan (2026-12-15): wykonane, z punktami PENDING.** Szczegóły: [performance-tracing.md §10](performance-tracing.md).
- Fakt (1.85B, ślad SystemView w spoczynku, bez aplikacji): uruchomienia zadań na rdzeniu 0 50,3/s (E5b) → 5,9/s przy włączonym ekranie i 4,1/s przy wyłączonym; GUI 46,1 → 2,4/s, przy wyłączonym ekranie 0; zajętość rdzenia 0 4,2 % → 0,62 %.
- Fakt: dotyk i BOOT budzą GUI przerwaniem; LVGL czyta dotyk co 33 ms tylko w trakcie dotyku. Przejście UI czeka na własnym semaforze zamiast pollingu (test hosta z mutacją). Semafor wybudzenia GUI i powiadomienie DMA LCD pozostają rozdzielone. Spinnery nie animują się w tle.
- Decyzja: heartbeat `system_worker` 5 s po STABLE (TWDT 10 s), `io_worker` 5 s, gdy nie może trwać żaden transfer ani cykl życia; zmiana dopuszczenia aplikacji budzi `io_worker`. Sprawdzanie tarczy co 1 s zostaje (tylko przy widocznej tarczy).
- Fakt: iniekcja NACK (`RS1 IMUNACK`, tylko build deweloperski) nie powoduje TWDT, resetu ani Safe Mode; nieudany odczyt trwa 234–482 µs. Znaleziony i naprawiony błąd: nieudany start czujnika w czasie NACK zostawiał usługę bez próbek dla kolejnych subskrypcji; teraz start i odczyt ponawiane z backoffem 100 ms → 1 s; czysty cykl po iniekcji PASS.
- Fakt: rollback — uzbrojony obraz `0.3.182-rollback-test` zresetował się przed potwierdzeniem, powrót do 0.3.181 VALID (drugi slot ABORTED); kolejne OTA 0.3.183 VALID.
- Fakt (0.3.183, produkcyjny): pełny runner REP4 64 PASS, 0 FAIL; `rep4_bench` bez regresji (`latency_max_us` 120 → 122, `callback_max_us` 299 → 311, 0 przekroczeń budżetu, 0 zgubionych); benchmark pełnych klatek GUI 25,0 fps (sufit 33 ms przy 100 Hz); host 319 PASS, 1 pominięty; sześć wariantów firmware i desktop bez ostrzeżeń.
- Fakt: zestawy usług (power, display, motion ×10, audio out/in) 104 PASS, 1 FAIL — jedna próbka bez flagi `GYRO_VALID` w fazie akcelerometr + żyroskop; powtórka 10 cykli motion 21 PASS, 0 FAIL. Przyczyna nieznana (flaga pochodzi z bitu GYRO_NEW czujnika, którego E5b.1 nie zmienia).
- PENDING: fizyczny test przytrzymania, przeciągania i zwolnienia dotyku oraz debouncingu BOOT; pobór prądu (brak miernika); hipoteza magistrali trzymanej w stanie zajętości (tylko oszacowanie ze źródła); panika w animacji spinnera po ~66 h przy rozładowanej baterii (hipoteza, test długotrwały na zasilaniu USB); częstość i przyczyna sporadycznego `gyro-valid`.

## E5b.2 — poprawność i stabilność architektury zdarzeniowej

**Zakres (zadanie użytkownika, 2026-12-15).** Audyt i weryfikacja ścieżek wybudzeń z E5b.1 (utracone wybudzenia, wyścigi, TOCTOU, zakleszczenia, ISR, przepełnienie ticków, ekran włączony/wyłączony); panika `LoadProhibited` w animacji spinnera (0.3.174, ~66 h); model recovery QMI8658 i sporadyczny `gyro-valid`; marginesy watchdogów i heartbeatów; latencja dotyku i BOOT; rozliczenie pozostałej aktywności CPU; powtarzalny soak test. Bez light sleep, tickless idle, zmian ticka, taktowania i DFS; bez zmian publicznego ABI; ABI 4 niezamrożone.

**Bramka.** Każda poprawka z testem regresyjnym (mutacje, gdzie praktyczne). Co najmniej 100 cykli motion z raportem częstości błędów; wszystkie testy hosta, sześć wariantów firmware i desktop bez nowych ostrzeżeń; pełny runner REP4 i wszystkie zestawy usług; dispatch benchmark (`latency_max_us` 122, `callback_max_us` 311, 0 przekroczeń, 0 zgubionych) i benchmark GUI (25 fps) przy równoważnych warunkach; test recovery QMI8658; testy cyklu życia; niezmienność publicznych nagłówków ABI. Soak 72 h PENDING do faktycznego zakończenia.

**Stan (2026-12-15): w toku, NO-GO.** Szczegóły i dowody: [progress.md, „Stage E5b.2”](progress.md). P0 rozwiązany: TWDT w `qmi8658_stop` był zakleszczeniem monitora stosu M9.1 w wyjątku alloca (c01b8d0, decyzja z 2026-12-15, opcja 1), potwierdzonym reproduktorem bez I²C i walidacją na płytce. Na 0.3.200: REP4 64 PASS, usługi 105 PASS, motion 201 PASS (100 cykli), `run_m8` PASS (light sleep BLOCKED), GUI 25,0 fps, nagłówki ABI bez zmian; dispatch 0 przekroczeń i 0 zgubionych, ale `callback_max_us` 312–331 wobec bazowego 311: bramka otwarta, przyczyna nieustalona (takie samo maksimum bez monitora; porównanie rozkładów z baseline d251cb2 zaplanowane po soaku). Otwarte: test recovery QMI8658 na płytce (krok `motion_recovery`, ca888b4, zakolejkowany), pozostałe punkty audytu (docs/performance-tracing.md §11). Soak: decyzja z 2026-12-16 skraca bieżący przebieg do 12 h (walidacja częściowa); soak 72 h pozostaje odroczoną, obowiązkową bramką E5b.2 (zob. „Strategia walidacji”).

## Kampania wydajności i współbieżności przed zamrożeniem ABI 4

**Decyzje użytkownika (2026-12-30).** Krótka kampania: jeden przebieg ok. 10 minut ze wszystkimi usługami na 1.85B, bez długich testów. **ABI 4 po niej nie jest zamrażane** (późniejsza odpowiedź użytkownika): najpierw przyczyny `gyro-rest` i błędów audio, krótką diagnostyką i poprawkami, bez długich przebiegów; 1.75C niesprawdzona. Osobny przełącznik mikrofonu per aplikacja i sprawdzanie wymagań w Managerze przed wysłaniem paczki są odłożone. Projekt sieci i HTTP robi osobny wątek.

**Kryteria przebiegu (zapisane przed pomiarem).** `rep4_allsvc10`: 0 FAIL w raporcie; 0 underrunów i overrunów audio; 0 zgubionych zdarzeń; 0 przekroczeń budżetu callbacka; największa przerwa zadania GUI (watchdog, RS1 `IOSTAT`, od gotowości aplikacji do końca przebiegu) ≤ 51 ms; minimum wolnej pamięci wewnętrznej ≥ 65536 B; po wyładowaniu pamięć wraca (±1 KB wewnętrznej; PSRAM do poziomu po pierwszym uruchomieniu aplikacji od startu płytki — brzmienie doprecyzowane przez użytkownika 2026-12-30, bo pierwsze uruchomienie na stałe przydziela stos executora ze strefą ochronną, 128 KiB; poprzednio „PSRAM bez ubytku”); brak resetu, `app_faults` 0.

**Wynik (2026-12-30, 1.85B, 0.3.254-campaign, `trace-archive/campaign/`).** 10 min: 1834 PASS, 0 FAIL; audio 19 MB w każdą stronę bez underrunów i overrunów; 0 zgubionych zdarzeń, 0 przekroczeń budżetu (callback maks. 16,3 ms, latencja maks. 25,4 ms); największa przerwa GUI 27,0 ms; minimum pamięci wewnętrznej 75 216 B; brak resetu. **Jedno kryterium niespełnione w zapisanym brzmieniu:** wolny PSRAM po wyładowaniu był o 131 KB niższy niż tuż po starcie. Dwa kolejne przebiegi po 30 s w tym samym starcie nie zmieniły go (6 977 944 B przed i po), więc to jednorazowa alokacja przy pierwszym uruchomieniu aplikacji, nie wyciek. Ustalone z kodu: to stos executora, 64 KiB strefy ochronnej i 64 KiB stosu (`components/roundie_elf/idf/executor_stack.c`), przydzielany przy pierwszym uruchomieniu i celowo nigdy niezwalniany (strefa ochronna zostaje wyłączona z mapowania MMU); ubytek 131 076 B to 131 072 B i nagłówek alokacji. W brzmieniu doprecyzowanym 2026-12-30 kryterium jest spełnione: dwa kolejne przebiegi w tym samym starcie zostawiły 6 977 944 B przed i po. W trakcie przebiegu wystąpił jeden błąd `i2c.master: I2C transaction timeout`, po którym nieudany był jeden odczyt IMU; aplikacja go nie odczuła.

**Krótka diagnoza blokad zamrożenia (2026-12-30, 1.85B, 0.3.254, `trace-archive/gyro/`).** Czujnik ruchu: 15 cykli (przebieg przerwał limit 900 s), 0 FAIL, 0 wstrzymanych startów, 0 słów 0x8000; `gyro-rest` **nie odtworzony**. Audio: po 10 cykli `audio_out` i `audio_in`, 42 PASS, 0 FAIL, bez błędów kodeka i I2C; `end-unexpected` **nie odtworzony** (wcześniej 1 na 193 rundy), `tone-heard` przechodzi po zmianie pomiaru. Obie pozycje pozostają otwarte jako nieodtworzone; przyczyn nie ustalono, więc nie ma poprawki poza już wykonanymi. Logi z przyczyną (`QMI8658 run`, `codec … failed`) są w firmware na stałe.

## EABI-F — uporządkowanie kontraktu przed zamrożeniem

**Zakres.** Przegląd §16, pozycje 1–8, oraz poprawki dokumentacji D12, zgodnie z decyzjami powyżej. Bramka: testy hosta, mutacje zmienionych sprawdzeń, sześć wariantów firmware i desktop, 1.85B. **M.**

**Stan (2026-12-17): implementation complete, validation open** (decyzja użytkownika 2026-12-17 12:33Z). Pozycje 1–8 i D12: `ec350fa` (D7), `5d7678a` (D2), `f538a12` (D3, D8, D9, X1, X2), `e32abf4` (D12), `5727105` (D1, X4); D4 i X1/X2 rozstrzygnięte decyzją z 2026-12-10 ([przegląd §16](architecture-conformance.md)). Testy hosta 335 PASS, 1 skip; mutacje zmienionych sprawdzeń zabite; sześć wariantów firmware i desktop bez ostrzeżeń. 1.85B, 0.3.206-eabif (`f8f6bc6`): pełny runner REP4 64 PASS / 0 FAIL, usługi ×10 104 PASS / 1 FAIL, bench 2 PASS. Błąd to `motion[0]` `gyro-rest`: wszystkie trzy osie żyroskopu −5120 ddps (pełna skala) w pierwszym cyklu motion przebiegu. Ta sama sygnatura wystąpiła na obrazie sprzed D1 (kontrola A/B 0.3.204), więc nie jest skutkiem EABI-F, ale przyczyna nie jest ustalona i bramki nie uznaję za zaliczoną. Dowody: `trace-archive/eabif/hw206/` (lokalne), [postęp](progress.md).

## Walidacja wydajności i współbieżności usług

Po E6 i ABI 4 `ui`: wszystkie usługi naraz (GUI, `draw`, `input`, audio out/in, IMU, storage) na 1.85B — latencje, przerwy GUI, underruny i overruny, utrata próbek, pamięć, oczekiwanie bezczynne. Warunek zamrożenia ABI 4.

## Decyzja po E5

Porównać wartość grafiki, sieci i radia z wynikami obu płytek. Użyć delty E0, największych wolnych bloków, zapasów stosów, dokładności alarmów i budżetu energetycznego. Można zakończyć na funkcjach offline, wykonać samą grafikę albo przejść do sieci. E7 nie potrzebuje E6. Zgoda na dalszy etap nie zastępuje jego bramki sprzętowej.

## E6 — rysowanie i zasoby aplikacji

**Zakres.** Pierwsza scena z tłem i sprite'em uzasadnia kolejny format pakietu z ograniczonym katalogiem sekcji. Zasoby I4/I8 z paletą są poza ELF. System worker czyta, haszuje i przygotowuje kopię w PSRAM. GUI używa zatwierdzonego uchwytu zasobu i ograniczonej kolejki klatek. `rep_draw` i `rep_resource` powstają tutaj, wraz z przypięciem artefaktu na czas korzystania z pliku. Używać LittleFS przez VFS. Na tym etapie wystarcza jedna scena.

**Bufory rysowania (fakt z E0 §10.1).** Bufory LVGL leżą w wewnętrznej SRAM z DMA. Na 1.85B to 2 × 14 400 B pasów; 1.75C ma osobną ścieżkę skalowania, także w SRAM. Kod GUI i LVGL wykonuje się z PSRAM (XIP). Odczyt LittleFS nie wyłącza cache, więc GUI z PSRAM nie staje przez sam dostęp do Flash, tylko przez brak CPU (model priorytetów I/O z EABI). Bufory klatek sceny i kopie zasobów w PSRAM trzeba zmierzyć osobno pod kątem przepustowości PSRAM wspólnej z XIP. Przeniesienie buforów rysowania z SRAM do PSRAM wymaga pomiaru czasu flush i stanu SRAM, a nie tylko decyzji pamięciowej.

**Bramka.** Obie płytki pokazują scenę z przycięciem i przezroczystością oraz zachowują responsywną nawigację. Sprawdzić odmowę wadliwego zasobu, przeciążenie klatek i zwolnienie pamięci po wyładowaniu. Mierzyć FPS, czasy GUI/DMA, skok PSRAM/SRAM i przestrzeń Flash. 1.75C wymaga osobnego pomiaru kosztu skalowania. Limity ustalić według E0 i pomiaru wspólnego szczytu z loaderem.

**Zależności i nakład.** Decyzja po E5, E2 dla nowego wejścia, E5 opcjonalnie dla przechyłu, **L**. Ryzyka to cykl życia buforów i czas klatki.

## E7a/b/c — Wi-Fi, czas, HTTPS

**Decyzja użytkownika (2026-12-30):** przyjęty projekt z [device-services.md §12.14](device-services.md), tylko HTTPS, i realizacja **przed zamrożeniem ABI 4** (zmienia kolejność z 2026-12-10). Kroki N0–N5; N0 (pomiar pamięci na 1.85B) rozstrzyga, czy idziemy dalej.

Wspólny zakres obejmuje worker sieciowy, konfigurację z Managera, ograniczone operacje i anulowanie z potwierdzeniem. Aktywne zadanie może czasowo blokować light sleep. Po zamknięciu usługi wracają do stanu spoczynkowego. Każda podbramka obejmuje na obu płytkach pamięć oraz prąd podczas pracy, po zwolnieniu zasobów i w light sleep.

| Etap | Zakres i aplikacja | Bramka | Zależności i ryzyko |
|---|---|---|---|
| **E7a** | `rep_network`, Wi-Fi i aplikacja Stan sieci | Połączenie, utrata AP, ponowne połączenie i zwolnienie zapotrzebowania | E3 i decyzja po E5. SRAM, zachowanie RF i ponawianie |
| **E7b** | Czas sieciowy przez `roundie_time` i aplikacja Zegar | Synchronizacja z nieważnego czasu, zmiana rewizji i brak skoku minutnika względnego | E7a. 1.75C po utracie zasilania musi odtworzyć czas. 1.85B może skorzystać z ważnego PCF |
| **E7c** | `rep_http` i aplikacja pobierająca krótki tekst | Uwierzytelniony HTTPS, odmowa dla złej nazwy lub certyfikatu, timeout i anulowanie | E7a/b. Ważny czas do TLS, pamięć i zwolnienie workera |

**Nakład.** Całość **L**. Budżety usług ustalić z E0 i rzeczywistych szczytów na urządzeniu.

## E8 — strumieniowanie audio

**Zakres.** `rep_media` do obsługi jednej stacji. Worker odbiera i dekoduje MP3, przekazuje PCM do istniejącego audio i korzysta z arbitrażu E4c. Obsługa wejścia 44,1/48 kHz uwzględnia resampling, jeśli potrzebny. Kolejne kodeki wchodzą wraz z próbkami walidacyjnymi.

**Bramka.** Jedna stacja gra na obu płytkach przy włączonym i zgaszonym ekranie. Sprawdzić przerwę transmisji, buforowanie, alarm w trakcie radia, anulowanie w każdej fazie i odzyskanie zasobów. Porównać prąd odtwarzania, stanu po zamknięciu i następującego po nim light sleep. Budżet SRAM i PSRAM musi zostawić rezerwę dla systemowego alarmu.

**Zależności i nakład.** E4c, E7, **L**. Ryzyka to dekoder, jego licencja, chwilowe zużycie SRAM i underruny.

## Zadania wypełniające i kolejność

- Tablica wyników korzysta z istniejących widgetów, dotyku i dialogu. Może posłużyć do prób runnera. EABI umożliwia zachowanie wyniku podczas reinstalacji, gdy aplikacja zapisze go przed wyładowaniem.
- Tarcze w stylu VFD i C64 korzystają z istniejącego RWF, jego typografii i kolorów. To osobna dostawa od REP i nie wymaga nowego API grafiki.
- i18n: wybór języka interfejsu i kontrola kompletności tłumaczeń w buildzie. Korzysta z istniejącego UI i ustawień, bez nowego enablera.

**Kolejność** E0 → EABI → E1 → E2 → E4a/b/c → E3 → E5 → E5a → **E5b → E5b.1 → E5b.2 → EABI-F → E6 (`input` 1.0 i `draw` 1.0) → ABI 4 `ui` → walidacja wydajności i współbieżności → zamrożenie ABI 4** → E7a/b/c → E8 (decyzja 2026-12-10). E4a może ruszyć przed ukończeniem E2 z widokiem tekstowym. Zadania wypełniające można realizować niezależnie. Przed 1.0 zaprojektować i zwalidować wymagane podpisy, po czym zamrozić sprawdzony format i ABI.
