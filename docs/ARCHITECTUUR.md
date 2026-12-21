# EZM – Architectuur

EZM (Easy Mixer) is een softwaremixer voor Windows. Hij verbindt ASIO- en WASAPI-kanalen
en Windows-applicaties met elkaar via een routingmatrix. Op elk kanaal kunnen VST3-plugins
draaien. Je bedient EZM met de GUI of met een Mackie Control-surface (MCU Pro e.d.).
Ingebouwde loop prevention voorkomt rondzingen tussen monitors en microfoons.

**Prioriteiten:** ultra-lage latency, studiokwaliteit, gebruiksgemak.

## 1. Technologiekeuzes

| Onderdeel | Keuze | Waarom |
|---|---|---|
| Taal | C++20 | Deterministische realtime-prestaties, geen garbage collector |
| Framework (app) | JUCE 8 | ASIO, WASAPI (shared/exclusive/low-latency), VST3-hosting, MIDI en GUI in één pakket |
| Kern (`core/`) | Zonder afhankelijkheden | Test- en controleerbaar zonder audiohardware; draait op Linux en Windows |
| Audioformaat intern | 32-bit float, non-interleaved | Ruim 1500 dB headroom intern, geen clipping tussen nodes |
| ASIO | Steinberg ASIO SDK (`EZM_ASIO_SDK_DIR`), onder GPLv3 | Sinds oktober 2025 dual-licensed (proprietary / GPLv3) |
| VST3 | VST3 SDK (via JUCE) | Sinds VST 3.8 onder MIT |

### Licentie

EZM is **free software** onder de **GNU AGPL-3.0-or-later** (zie `LICENSE`). Waarom deze licentie:

- **JUCE 8** gebruiken we onder AGPLv3. Een gratis open-sourceproject heeft dan geen commerciële JUCE-licentie nodig.
- De **ASIO SDK** gebruiken we onder GPLv3. Artikel 13 van GPLv3 en AGPLv3 staat toe deze te combineren. Daardoor mogen we EZM-binaries mét ASIO-ondersteuning openbaar verspreiden, mits de broncode beschikbaar is.
- **VST3** valt onder MIT en is met beide compatibel.
- Het gebruik van de naam/het logo "ASIO" moet de trademark-regels van Steinberg volgen.

Bijdragen van derden vallen onder dezelfde licentie (inbound = outbound).

## 2. Overzicht

```
 ┌──────────────── app/ (JUCE, Windows) ────────────────┐
 │  MainComponent (GUI)    SurfaceLink (MCU via MIDI)    │
 │        │  atomics / commit()        │ lock-free FIFO  │
 │        ▼                            ▼                 │
 │  AudioHost ── AudioDeviceManager (ASIO | WASAPI)      │
 │        │ audio callback                               │
 └────────┼──────────────────────────────────────────────┘
          ▼
 ┌──────────────── core/ (pure C++20) ──────────────────┐
 │  RoutingGraph ──commit()──► MixEngine (render plan)   │
 │   nodes, routes,            realtime: geen alloc,     │
 │   akoestische koppelingen   geen locks, geen I/O      │
 │  mcu::McuProtocol / McuSurface                        │
 └───────────────────────────────────────────────────────┘
```

### Het routingmodel

Er zijn vier soorten nodes:

- **Input**: een groep device-ingangskanalen (bijv. "Mic 1", "Spotify (bridge)").
- **Strip**: een mixerkanaal (mono of stereo) met VST3-inserts, fader, pan, mute en solo. De uitgang is stereo.
- **Bus**: een sompunt, bijv. een monitormix of streammix.
- **Output**: een groep device-uitgangskanalen (bijv. "Monitors", "Koptelefoon").

Een **route** verbindt twee nodes en heeft een eigen gain. De graaf moet acyclisch zijn:
elke route die een digitale lus zou maken, wordt geweigerd.

## 3. Realtime-ontwerp (ultra-low latency)

1. **De audiothread wacht nergens op.** `MixEngine::process()` alloceert niet, neemt geen
   locks en doet geen I/O.
2. **Een render plan wordt op de control-thread gecompileerd.** `commit()` zet de graaf om
   in een vaste verwerkingsvolgorde met vooraf gealloceerde buffers. Een atomaire pointer-swap
   publiceert het plan. Oude plannen ruimt `collectGarbage()` op, pas nadat de audiothread
   aantoonbaar een nieuwer plan gebruikt (generatieteller). Ook plugins worden zo nooit op de
   audiothread vernietigd.
3. **Parameters zijn atomics.** Fader, pan, mute, solo en route-gain werken per blok zonder
   commit. Daardoor zijn fader- en MCU-bewegingen direct hoorbaar.
4. **Er is geen extra buffering.** De engine verwerkt precies het blok van de driver. Is dat
   groter dan `maxBlockSize`, dan wordt het in delen verwerkt zonder extra latency.
5. **Gain-ramps** (standaard 10 ms) voorkomen zipper-ruis en klikken bij mute en solo.
6. **Denormals worden uitgeschakeld** in de callback (`ScopedNoDenormals`, FTZ/DAZ).

### Latencybudget (doel)

| Stap | Doel |
|---|---|
| ASIO-buffer | 32–64 samples @ 48 kHz (0,7–1,3 ms) |
| EZM-verwerking | 0 extra samples (behalve latency van plugins) |
| WASAPI exclusive / low-latency | 3–10 ms (afhankelijk van de driver) |
| Virtuele brug (app ↔ EZM) | 1 periode van de Windows audio engine (~10 ms shared mode) |

De GUI toont live de round-trip latency: input- plus output-latency van de driver plus de
latency van de plugins.

### Klokdomeinen (fase 2)

Elk audioapparaat heeft een eigen kristal. Een ASIO-interface en een WASAPI-device lopen
daardoor nooit exact gelijk. Het ontwerp:

- Het **masterdomein** is het hoofdapparaat (meestal ASIO). Het stuurt de engine aan.
- Elk **ander device** krijgt een eigen thread met een lock-free ringbuffer en een
  **adaptieve resampler** (drift-compensatie, ASRC). Die regelt de vulgraad van de buffer
  rond een klein doel. Zo krijg je geen glitches en geen langzaam oplopende latency.
- In de engine verschijnen deze kanalen als extra kanalen in de vlakke device-kanaalarray.
  `MixEngine` blijft daardoor ongewijzigd.

## 4. Virtuele audiobruggen (Windows-apps ↔ EZM)

Gekozen is een hybride aanpak:

| Richting | Techniek | Driver nodig? |
|---|---|---|
| App → EZM (per app) | **Process Loopback API** (`AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK`, Windows 10 2004+). Vangt het geluid van één proces (incl. child-processen). | Nee |
| Systeemgeluid → EZM | WASAPI loopback-capture op een render-endpoint | Nee |
| EZM → App (als "microfoon") | Virtueel audio-endpoint. Fase 1: bestaande open-source virtuele driver. Fase 3: eigen ondertekende WaveRT-driver ("EZM Virtual In/Out 1..n"). | Ja |

Een eigen kernel-driver vraagt een EV-codesigningcertificaat en Microsoft attestation signing.
Dat is bewust uitgesteld.

## 5. Loop prevention (monitor ↔ microfoon)

Het probleem: een microfoon pikt het geluid van de monitorspeakers op. Gaat die microfoon
(via strips en bussen) naar dezelfde speakers, dan ontstaat rondzingen.

EZM legt die akoestische relatie expliciet vast als **akoestische koppeling**:
*"wat uit output X komt, kan input Y oppikken"*. Elke koppeling krijgt een beleid:

| Beleid | Gedrag |
|---|---|
| **Block** | Elke route die de lus zou sluiten, wordt geweigerd, met het volledige lus-pad als uitleg. Ook lussen via meerdere ruimtes worden gevonden (mic A → speakers B → mic B → speakers A). |
| **Dim** | De route mag, maar de output wordt automatisch gedimd (standaard −20 dB) zolang een strip op het lus-pad live is (niet gemute of weggesolood, fader niet op −∞). Dit is het klassieke "speakers dimmen als de mic open staat". Werkt per blok met een ramp, zonder klikken. |
| **Warn** | Alleen melden (`RoutingGraph::activeLoops()`). |

In de GUI is dit één knop per kanaal: **MIC**. Die maakt een Dim-koppeling tussen de
Main-monitors en de ingang van dat kanaal. De bovenbalk toont wanneer de loop guard actief is.

**Gepland (fase 2):** een **feedbackdetector** als vangnet. Die zoekt per output naar
smalbandige, groeiende pieken en reageert met een automatische notch of dim.

## 6. VST3 per kanaal

- Elke strip heeft een insert-keten (`NodeState::inserts`) van `InsertProcessor`'s. `PluginInsert` wrapt een `juce::AudioPluginInstance`.
- Een insert wordt voorbereid vóórdat hij in een plan komt (`ensurePrepared`). Toevoegen en verwijderen gaat via `commit()`, dus zonder dropouts.
- Een mono strip met een stereo-only plugin werkt via een vooraf gealloceerde scratchbuffer: fan-out en weer terugvouwen.
- Plugin-latency wordt per pad berekend en getoond. **Plugin delay compensation** tussen parallelle paden staat gepland voor fase 2.
- **Gepland:** plugins scannen in een apart proces (een crashende plugin haalt EZM niet onderuit) en optioneel plugins sandboxen.

## 7. Bediening via Mackie Control (MCU Pro)

`core/mcu` implementeert het MCU-protocol (pitchbend-faders, note-knoppen, relatieve V-Pots,
LCD-sysex, metering via channel pressure). `McuSurface` koppelt dat aan de mixer:

| Hardware | Functie |
|---|---|
| Fader 1–8 | Kanaalvolume (gemotoriseerd; volgt de GUI behalve tijdens aanraken) |
| Master-fader | Main-output |
| V-Pot | Pan (indrukken = centreren), LED-ring toont de positie |
| MUTE / SOLO | Toggle met LED-feedback |
| SELECT | Selecteert de strip (ook gemarkeerd in de GUI) |
| BANK ◄► / CHANNEL ◄► | Verschuift het 8-kanaals venster per 8 of per 1 |
| LCD | Bovenste rij kanaalnaam, onderste rij fader in dB |
| Meters | Peakmeter per kanaal |

MIDI-input komt binnen op een driverthread, gaat via een lock-free FIFO naar de message
thread (elke 5 ms geleegd) en de hardware wordt op ~33 Hz bijgewerkt (alleen wijzigingen).

## 8. Kwaliteit

- **Intern 32-bit float**, de gain wordt per sample geramped en er wordt niet onnodig geresampled.
- Pan law: −3 dB (constant power) voor mono, balance voor stereo.
- **Gepland:** 64-bit summing in bussen, dither alleen bij integer-uitgangen, true-peak-metering.
- **Watchdog** (`app/src/Watchdog.h`): een eigen thread controleert twee keer per seconde of de
  message-thread nog antwoordt; blijft die tien seconden stil, dan laat hij een tweede EZM-proces
  (`--ezm-write-dump`) een minidump schrijven naar `%LOCALAPPDATA%\Deep Media\EZM\dumps` (de
  nieuwste drie blijven), zodat een bevroren EZM achteraf te lezen is. Niets dat kan blokkeren (apparaten opsommen, Media Foundation,
  netwerk) hoort op de message-thread; dat draait op eigen threads met begrensde wachttijden.

## 9. Teststrategie

- `core/` heeft unit tests zonder audiohardware (`ezm_tests`). Ze draaien met
  AddressSanitizer/UBSan op Linux en als Windows-binary.
- De app wordt gecontroleerd door de bronnen tegen de JUCE-headers te compileren. Een
  volledige build en test gebeurt op Windows met MSVC.

## 10. Roadmap

| Fase | Inhoud |
|---|---|
| **1 (nu)** | Kern: routing, loop prevention (Block/Dim/Warn), engine, MCU; app-skelet: device, strips, VST3, MCU |
| 2 | Meerdere devices tegelijk met drift-compensatie; Process Loopback-bronnen; PDC; feedbackdetector; sessies opslaan/laden; routingmatrix-GUI; out-of-process plugin-scan |
| 3 | Eigen virtuele driver (EZM Virtual I/O); installer; presets/scenes; extra surfaces (HUI, OSC) |
