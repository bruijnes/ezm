# EZM (Easy Mixer)

Project van Deep Media.

Softwaremixer voor Windows: ASIO- en WASAPI-kanalen en Windows-apps routeren naar elkaar,
VST3-plugins op elk kanaal, bediening via GUI of Mackie Control (MCU Pro) en ingebouwde
loop prevention tussen monitors en microfoons. Focus: ultra-lage latency, studiokwaliteit
en gebruiksgemak.

Zie [docs/ARCHITECTUUR.md](docs/ARCHITECTUUR.md) voor het ontwerp.

## Structuur

```
core/    Realtime mixerkern, zonder afhankelijkheden (routing, loop prevention, engine, MCU-protocol)
app/     Windows-applicatie op JUCE 8 (ASIO/WASAPI, VST3-hosting, MIDI, GUI)
tests/   Unit tests voor de kern
assets/  Icoon
docs/    Architectuur
```

## Bouwen

Kern en tests (elk platform):

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

Applicatie (Windows, Visual Studio 2022):

```sh
cmake -S . -B build -G "Visual Studio 17 2022" -DEZM_BUILD_APP=ON -DEZM_ASIO_SDK_DIR=C:/sdk/asiosdk
cmake --build build --config Release --target EZM
```

JUCE 8.0.9 wordt automatisch gedownload (of gebruik `-DEZM_JUCE_DIR=<pad>`). Zonder
`EZM_ASIO_SDK_DIR` wordt EZM gebouwd zonder ASIO, alleen met WASAPI. De ASIO SDK is te
downloaden bij Steinberg en wordt gebruikt onder de GPLv3-optie.

### GitHub Actions en code signing

`.github/workflows/build.yml` bouwt op GitHub (Windows-runner) EZM, de plugins en de tests,
draait de tests en maakt de installer `EZM-Setup-<versie>.exe` (zonder het optionele
driveronderdeel). Een tag `v0.2.<build>` levert een GitHub-release op. Ondertekenen loopt
via SignPath zodra dat is ingesteld; zie [docs/CODE_SIGNING.md](docs/CODE_SIGNING.md) voor
het code signing policy, de privacyverklaring en de instellingen.

Code signing policy: free code signing provided by [SignPath.io](https://about.signpath.io/),
certificate by [SignPath Foundation](https://signpath.org/).

## Licentie

EZM is free software: je mag het verspreiden en aanpassen onder de voorwaarden van de
[GNU Affero General Public License](LICENSE), versie 3 of (naar keuze) een latere versie.

Gebruikte componenten: JUCE (AGPLv3), Steinberg ASIO SDK (GPLv3), VST3 SDK (MIT).
ASIO is een handelsmerk van Steinberg Media Technologies GmbH.
