# ESP32 AMBE3000 (DV3000) compatible server over Wi-Fi — `esp32` line

ESP32 (classic DevKit) firmware that answers the DV3000 / AMBE-3000R protocol over **UDP and TCP port 2460**
(BlueDV "AMBE server"), with a serial setup console for the Wi-Fi settings. D-STAR only.
**VERSION 2**: the codec is an **unmodified mbelib-neo 2.6.8**, called as
[jcmerg/tcd-mbelib-neo-plugin](https://github.com/jcmerg/tcd-mbelib-neo-plugin) calls it. In front of the
encoder is VERSION 1's audio processing with fixed values (`main/audio_pre.c`: 150 Hz high-pass, noise gate,
noise reduction with automatic equaliser, tone, speech AGC with limiter); no tuning commands. VERSION 1 is branch `esp32`, tag `v1-final`.

ESP32（無印）を、Wi-Fi でつなぐ AMBE サーバーにする系統です。設定（SSID、パスワード、IP アドレス）は USB の
COM ポートの設定画面で行います。

* Overview of all lines and the open problems: [docs/OVERVIEW.md](docs/OVERVIEW.md),
  [docs/AUDIO_FINDINGS.md](docs/AUDIO_FINDINGS.md)
* Setup console, BlueDV settings, troubleshooting (Japanese): [README_WIFI.md](README_WIFI.md)
* Protocol: [docs/PROTOCOL.md](docs/PROTOCOL.md)
* Testing: [docs/TESTING.md](docs/TESTING.md), tools in `tools/audio_test/`
* Changes per flashed version: [CHANGELOG.md](CHANGELOG.md) (tags `esp32-YYYY.MM.DD`)

## Build (ESP-IDF 5.1.6, Windows)
```
.\idf_env.bat build
.\idf_env.bat -p COM12 flash
```
`idf_env.bat` uses `IDF_516` (ESP-IDF folder) and `IDF_PY_ENV` (its Python environment) if set; otherwise edit the
defaults in the file.

## BlueDV
Setup → AMBE: **AMBE server**, IP = the ESP32's address, port **2460**.

## M17 (Codec 2) — `m17_pc`, `m17_modem`, `taikou-test1-1`
The M17 work (formerly the separate `m17` branch, folder `Desktop\ambe_m17`) is included in this branch as its own
folders. It does not use any AMBE code (mbelib-neo, dstar_pc, ysf_pc) and builds on its own; see [M17.md](M17.md).

M17（Codec 2）の部品も、このブランチに入っています。AMBE の部品とは独立していて、使い方は [M17.md](M17.md) にあります。

## mbelib-neo
`components/mbelib_neo/vendor/mbelib-neo` is the release source archive of mbelib-neo 2.6.8, unchanged
(`mbelib-neo-2.6.8-source.tar.gz`, SHA-256 `08a86407c641122b50bbdf0d240e25238acd2bbd20dd37a8b9a69f34477d73f5`).
What the ESP32 needs differently is set in `components/mbelib_neo/CMakeLists.txt` with compiler options only:
no thread-local storage (ESP-IDF copies it into every task's stack) and a scalar FFT. The PC programs build it with
its own CMake project (`pc_server/mbelib_neo.cmake`). A newer release: unpack it over that folder.

## License / Patent notice
GPL-2.0-or-later ([LICENSE](LICENSE)); mbelib-neo GPL-2.0-or-later. AMBE is covered by DVSI patents in some
jurisdictions — for experimentation; check your local law before use or distribution.
