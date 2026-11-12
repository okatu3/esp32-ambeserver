# DV3000 プロトコル / Protocol

> **English summary** — Packet format `0x61 | length (16-bit BE, payload bytes) | type | payload`. Type 0x00 control,
> 0x01 AMBE channel data, 0x02 speech PCM (160 x int16 BE). Only D-STAR (RATEP `01 30 07 63 40 00 00 00 00 00 00 48`)
> is supported. VERSION 2 has no private commands (0xF0–0xF3 of VERSION 1 are gone; they are answered by nothing).

## パケットの形
```
0x61 | 長さ（2 バイト、ビッグエンディアン、type 以降のバイト数） | type | 中身
```
| type | 意味 | 中身 |
|---|---|---|
| `0x00` | 制御 | 命令 1 バイト ＋ 引数 |
| `0x01` | AMBE（チャネルデータ） | `01 48` ＋ 9 バイト（72 ビット） |
| `0x02` | 音声（PCM） | `00 A0` ＋ 160 サンプル × 16 ビット（ビッグエンディアン） |

## 実装している制御命令
| 命令 | 名前 | 動き |
|---|---|---|
| `0x33` | PKT_RESET | 状態を初期化し、`61 00 01 00 39`（READY）を返す |
| `0x34` | PKT_RESETSOFTCFG | 同上（AMBETools の `-r`） |
| `0x30` | PKT_PRODID | `AMBE3000R` を返す |
| `0x31` | PKT_VERSTRING | 版の文字列を返す |
| `0x0A` | PKT_RATEP | D-STAR（`01 30 07 63 40 00 00 00 00 00 00 48`）なら `61 00 02 00 0A 00`。ほかの方式には返事をしない |
| `0x4B` | PKT_GAIN | 入力と出力のゲイン（dB、符号付き）。BlueDV は `4B 05 05` を送る。`61 00 02 00 4B 00` を返す |
| `0x36` | PKT_GETCFG | BlueDV が 5 秒ごとに送る（つながっているかの確認）。`61 00 04 00 36 00 00 00` を返す |
| `0x37` | PKT_READCFG | BlueDV が送信の直後に 1 回送る。`61 00 04 00 37 00 00 00` を返す |

`0x36`・`0x37` の 3 バイトの値（本物のチップが起動時に読む設定）は、本物の DV3000 の値がわからないので 0 にしています。
本物の DV3000 の返事を記録できる方がいたら、教えてください。

## 調整用の独自命令
VERSION 2 にはありません（VERSION 1 の `0xF0`〜`0xF3` は削除。送っても返事はありません）。

## 接続ごとの注意
* **Wi-Fi（UDP）**：返事は、最後にパケットを送ってきた相手に返す。BlueDV は UDP を使う。
* **USB（無印のボードの USB シリアル）**：ボードの自動リセット回路のため、PC が **RTS だけ ON** でポートを開くと
  ESP32 がリセットされたまま止まる。リセットのあとは、チップの起動メッセージ（約 700 バイト）が届く。
* **USB（ESP32-S3 の内蔵 USB）**：PC が **DTR を OFF、RTS だけ ON** にすると、S3 が再起動する。
