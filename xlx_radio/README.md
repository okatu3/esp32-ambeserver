# xlx_radio：リフレクターを聞き続ける ESP32-S3 ラジオ

電源を入れると Wi-Fi につながり、D-STAR のリフレクターの 1 つのモジュール（既定は **XLX080 B**）に**受信専用**でリンクし、
届いた交信をスピーカーで鳴らし続けます。PC も AMBE チップもいりません。

```
 XLX080 (121.81.85.6) ──DExtra UDP 30001──→ ESP32-S3 ─ link   : dstar_pc/refl.c（リンク、3 秒ごとのキープアライブ、30 秒途切れたら再リンク）
                                                     ├ player : 揺れ吸収バッファー（300 ms）→ AMBE 復号（main/ambe_codec.c, mbelib-neo 2.6.8）→ I2S
                                                     ├ ui     : SSD1306（任意）、ロータリーエンコーダー（任意）
                                                     └ console: USB シリアルで設定（Wi-Fi・コールサイン・接続先・音量）
                                        I2S ──→ D/A ＋ アンプ（MAX98357A など）──→ スピーカー
```

* 送信はしません。リフレクターに送るのはリンク・キープアライブ・リンク解除のパケット（中身はコールサイン）だけです。
* 復号は ESP32 版の AMBE サーバーと同じコード（`main/ambe_codec.c`）、リフレクターのパケットは `dstar_pc` と同じコード（`dstar_pc/refl.c`、`vradio/dstar.c`）です。

## 部品
| 部品 | メモ |
|---|---|
| ESP32-S3 SuperMini（USB-C 1 つ）または ESP32-S3-DevKitC-1 | PSRAM は使いません（どの型でも同じファームウェア） |
| I2S の D/A ＋ アンプ（MAX98357A など） | BCLK・LRC（WS）・DIN の 3 本でつなぐ基板。ライン出力にするなら PCM5102A |
| スピーカー 4〜8 Ω、2〜3 W | |
| SSD1306 0.96 インチ I2C OLED（任意） | なくても動く |
| ロータリーエンコーダー EC11（押しボタン付き、任意） | 回す：音量、押す：ミュート、長押し：モジュールを選ぶ |

ESP32-S3 には D/A が内蔵されていないので、音は I2S の D/A 基板から出します。

## 配線

![配線図](docs/wiring.png)

（元の図は [docs/wiring.svg](docs/wiring.svg)）

### ピンの一覧（既定のピン。`idf.py menuconfig` →「XLX radio」→「Pins」で変えられる）
| つなぐ先 | ピン | ESP32-S3 |
|---|---|---|
| MAX98357A | VIN / GND | 5V / GND |
| | BCLK | GPIO 5 |
| | LRC | GPIO 6 |
| | DIN | GPIO 7 |
| | SD（任意） | GPIO 13：交信のないとき 3 秒でアンプを止め、「サー」という音を消す。つながなくても動く |
| | GAIN | つながない（9 dB） |
| PCM5102A のとき | BCK / LCK / DIN / XSMT | GPIO 5 / 6 / 7 / 13、SCK は GND、VIN 5V |
| SSD1306 | VCC / GND / SDA / SCL | 3V3 / GND / GPIO 8 / GPIO 9 |
| EC11 | A / B / 共通 C | GPIO 10 / GPIO 11 / GND（回す向きが逆なら A と B を入れ替える） |
| | 押しボタン | GPIO 12 と GND |

ESP32-S3 SuperMini の端子（GPIO 1〜13）だけで足ります。GPIO 0・3・45・46（起動の設定）、19・20（USB）は使っていません。

## ビルドと書き込み
ESP-IDF 5.1.6（このリポジトリのほかのファームウェアと同じ）で、このフォルダーから：
```
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```
`..\idf_env.bat` を使う場合は、このフォルダーで `..\idf_env.bat set-target esp32s3` などと同じように使えます。

## 最初の設定（USB シリアル、115200 bps でなくてもよい）
書き込んだ USB-C のポートを TeraTerm などで開き、`xlx>` に続けて入れます。入れたものはすぐにフラッシュに保存されます。
```
wifi "自宅のSSID" パスワード
reboot
call JG4VMJ
```
これで XLX080 B にリンクして鳴り始めます。接続先を変えるときは：
```
refl XLX080 B 121.81.85.6 dextra     ← リフレクター名、モジュール、アドレス、方式（dextra か dcs）
module C                              ← モジュールだけ変える
proto dcs                             ← DCS（UDP 30051）に変える
```
そのほか：`show`（設定）、`status`（Wi-Fi・リンク・受信中の局・落ちたフレームの数）、`vol 0..20`、`mute`、`beep`（1 kHz を 1 秒、配線の確認）、
`scan`（Wi-Fi の一覧）、`ip dhcp`／`ip 192.168.1.60 255.255.255.0 192.168.1.1`、`relink`、`factory`（設定を消す）。

## 画面
```
XLX080 B          ← 接続先（大きい字）
LINKED      DExtra
JA1ABC            ← 受信中の局（大きい字）
ID31  12s         ← サフィックスと経過秒
メッセージ／レベル
VOL 14      JG4VMJ
```
交信がないときは「LAST 最後に聞いた局 何分前」か IP アドレスを出します。

## 動きの細かいところ
* リンク：5 秒ごとにリンクを要求し、ACK でリンク。3 秒ごとにキープアライブ。30 秒何も来なければリンクし直す。NAK のときは 60 秒後にもう一度。
* 受信：DExtra はヘッダーで交信の始まりを知る。途中から聞いたとき（ヘッダーがない）は相手を「?」として鳴らす。
  フレームの番号（0〜20）が飛んだら、その数（10 まで）だけ無音のフレームで埋める。1 秒届かなければ交信の終わり。
* 再生：300 ms（`menuconfig` で 60〜1000 ms）たまってから鳴らし始める。途中で空になったら、またためてから続ける。
  送り手と ESP32 の時計のずれでたまりすぎたら、1 フレーム飛ばす。I2S は 16 kHz（8 kHz の復号を直線補間）。
* 音量：0〜20（14 が 0 dB、1 段 2 dB）。つまみで変えた音量は、回し終わって 3 秒後に保存。
