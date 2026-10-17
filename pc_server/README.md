# PC 版 AMBE サーバー（ハードウェアなし）

ESP32 のファームウェアと**同じ符号化・復号のコード**（`main/ambe_codec.c`、`main/dv3000_protocol.c`、
`main/noise_reduce.c`、`components/mbelib_neo` の改良版 mbelib-neo）を、そのまま Windows の
プログラムにしたものです。BlueDV の「AMBE server」として使えるので、DV3000 も ESP32 もいりません。

```
 マイク → BlueDV ──(UDP 2460: DV3000 パケット)──→ ambe_pc_server.exe（同じ PC の中）
 スピーカー ← BlueDV ←──────────────────────────── ambe_pc_server.exe
```

* `main/` のファイルは**変更していません**。ESP32 の系統で音質を変えると、PC 版にもそのまま入ります。
* ESP-IDF の機能で使っているのはログと時計だけなので、`shim/` の小さなヘッダーで置き換えています。
* 調整用の独自コマンド（0xF0〜0xF3）も ESP32 と同じに動きます（[docs/PROTOCOL.md](../docs/PROTOCOL.md)）。

## ビルド
CMake と Ninja、それにコンパイラーとして次のどちらかが必要です。
* **w64devkit**（ポータブル版 MinGW、<https://github.com/skeeto/w64devkit>）：`%USERPROFILE%\tools\w64devkit`
  に展開しておく（別の場所なら環境変数 `W64DEVKIT`）。インストール不要なので、こちらがおすすめです。
* Visual Studio の MSVC（「C++ によるデスクトップ開発」と **Windows SDK**）。w64devkit が見つからないときに使います
  （場所が違うときは環境変数 `VCVARS` に `vcvars64.bat` の場所）。
```
pc_server\build.bat
```
`build_pc\ambe_pc_server.exe` ができます。ランタイムを静的リンクしているので、この .exe だけで動きます。

## 使い方
```
build_pc\ambe_pc_server.exe                 （この PC だけ: 127.0.0.1:2460）
build_pc\ambe_pc_server.exe -b 0.0.0.0      （LAN のほかの PC からも使う。Windows ファイアウォールの確認が出ます）
build_pc\ambe_pc_server.exe -p 2461         （ポートを変える。ESP32 と同じ PC で並べて比べるときなど）
```
BlueDV の設定：AMBE の接続を「AMBE server」にし、アドレス `127.0.0.1`、ポート `2460`。

10 秒ごとに、符号化にかかった時間を表示します（実時間で動くには 1 フレーム 20000 µs 未満が必要）。

## 試験の結果（2026-10-17、w64devkit 2.10.1 / GCC 16.2）
`tools/audio_test/` を UDP で使いました（[docs/TESTING.md](../docs/TESTING.md)）。
```
python tools/audio_test/score.py udp:127.0.0.1 t_clean.wav decoded.wav
python tools/audio_test/latency.py udp:127.0.0.1 t_clean.wav
```
| | 背景なし | 背景あり |
|---|---|---|
| onset_avg / glides | 3.83 / 12 | 3.75 / 10 |
| mid_err | 29 / 201 | 27 / 201 |
| gap_open | 2 | 0 |
| level / tone | +9.3 dB / -6.6 dB | +11.6 dB / -0.1 dB |
| 処理時間（1 フレーム） | 平均 0.2 ms、最大 6 ms | |
| 返事までの遅れ（BlueDV と同じ送り方） | 平均 0 ms、最大 4 ms、取りこぼし 0 / 678 | |

* 制御パケット（PRODID、VERSTRING、RESET、RATEP、GETCFG、GAIN）は ESP32 と同じ返事を返しました。
* 採点の値は `esp32` 系統の処理のものです。`usb-esp32` 系統とは処理が違うので、TESTING.md の基準値とは比べられません。
* 同じコードの ESP32 ボードとの、値の突き合わせはまだしていません。

## ライセンス
GPL-2.0-or-later（mbelib-neo を含むため）。AMBE 方式の特許については、トップの README を見てください。
