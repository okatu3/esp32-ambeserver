# ysf_pc：ソフトウェアだけの C4FM（YSF）局

無線機も AMBE チップも使わずに、PC だけで **YSF リフレクター**（YSFReflector・pYSFReflector、UDP 42000）に接続して、
**DN モード（V/D モード 2）の受信と送信、VW（フルレート）の受信**をするアプリです。
WIRES-X のルームの多くは YSF リフレクターとつながっているので、YSF 側に入れば WIRES-X の局とも交信できます
（WIRES-X のノードそのものには、HRI-200 と八重洲の公式ソフトが要るので接続しません）。

```
 マイク → 前処理（dstar_pc と同じ：低域カット・ゲート・雑音抑圧・自動イコライザー・リミッター）→ AMBE+2 2450 符号化 ┐
                                                                                         ├ YSFD（UDP 42000）⇄ YSF リフレクター
 スピーカー ← 適応再生 ← AMBE+2 2450 復号 ←──────────────────────────────────────────────┘
```

| ファイル | 中身 |
|---|---|
| `build_ysf_pc\ysf_pc.exe` | 画面付きのアプリ |
| `build_ysf_pc\ysf_cli.exe` | 画面なし（試験・スクリプト用）。`--tx-wav` で WAV を「マイクの代わり」に送れる |
| `build_ysf_pc\ysf_test.exe` | YSF フレームと符号の検査（全部通れば終了コード 0） |
| `ysf.c` | YSF のパケット：FICH（Golay(24,12)・畳み込み符号・インターリーブ・CRC）、DCH、ヘッダーの CSD、VCH（AMBE 49 ビットの先頭 27 ビットを 3 回、ホワイトニング、26×4 のインターリーブ）。形式は G4KLX の MMDVMHost・YSFClients と MMDVM_CM に合わせた |
| `ysf_engine.c` | 局の中心：ポーリング（5 秒ごと）、受信の復号と再生、PTT 中の送信（ヘッダー → 100 ms ごとに 5 フレーム → ターミネーター） |
| `ysf_gui.c` | 画面 |
| `ysf_parrot.py` | 試験用の YSF リフレクター（自分の送信を 1 秒後に送り返す。他の局へは中継） |
| `docs\manual.html`・`docs\quick.html` | 配布用の取扱説明書（A4 5 ページ）と、かんたん説明（A4 1 枚）の元。Edge で PDF にする：`msedge --headless=new --no-pdf-header-footer --print-to-pdf=out.pdf file:///…/manual.html`。画面の絵は `docs\screen_rx.png` |
| `make_icon.py`・`ysf_pc.ico` | アイコン（Python だけで描く独自の図柄：青地にハンディ機、表示窓に 4 値 FSK の波形。メーカーの名前やロゴは使わない） |
| `hosts\YSFHosts.txt` | Pi-Star の YSF リフレクター一覧（2026-11-08 の版、1,668 件）。ビルドで `build_ysf_pc\hosts\` に写る |

符号化・復号は ESP32 版・pc_server・dstar_pc と同じコード（`main/dv3000_protocol.c`・`main/ambe_codec.c`・mbelib-neo）を、
**AMBE+2 3600x2450 のモード**で使います（`ambe_codec_set_2450(true)`）。音声の分析（ピッチ・有声/無声・スペクトル振幅）と
調整値は D-STAR と共通で、量子化の表とビットの並びだけが 2450 用です（`mbe_ambe_enc_2450`、
`components/mbelib_neo/vendor/mbelib-neo/src/ambe/ambe3600x2400_enc.c`）。D-STAR の出力は変わりません（前と同じビット列）。

## ビルド
```
ysf_pc\build.bat
```
dstar_pc と同じ（w64devkit または MSVC、CMake、Ninja）。

## 使い方（ysf_pc.exe）
1. 「反射器の絞り込み」に名前・説明・番号の一部（例 `JP-`、`XLX745`、`Japan`）を入れ、「反射器」から選ぶ。
   ホストとポートが入る（一覧にないものは自分で入れる）。
2. コールサインを入れる。DG-ID は送信に付ける番号（0 = 全員）。無線機 ID は 5 文字（空なら `*****`）。
3. 「接続」→「接続中（待受）」になったら、交信が来ると鳴り、相手・経由（ゲートウェイ）・方式・DG-ID・誤り率が出る。
4. **送信**：「送信 PTT (F2)」か **F2** で始め、もう一度押すと終わる。180 秒で自動的に止まる。
5. 「受信した通話を recordings\ に保存」を入にすると、`build_ysf_pc\recordings\` に通話ごとの WAV ができる。

設定は `ysf_pc.ini`（プログラムの横）に残ります。

## 試験（ysf_cli.exe）
```
python ysf_pc\ysf_parrot.py --port 42011
build_ysf_pc\ysf_cli.exe 127.0.0.1 JG4VMJ --port 42011 --tx-wav recordings\bluedv_input.wav --tx-at 1 --wav C:\tmp -n --time 17
```
自分の送信（6.0 秒）がパロットから戻り、受信として復号されて WAV になる（2026-11-08：6.0 秒、VCH の誤り 0 %）。

## できないこと（今の版）
* **V/D モード 1** の通話は、受信履歴に方式つきで出るが音声は再生しない。**送信は DN だけ**（VW の送信には IMBE のエンコーダーが要る）。
* WIRES-X のコマンド（ルームの切り替え・ニュース）は扱わない。リフレクターは画面で選ぶ。
* FCS リフレクターには未対応（YSF リフレクターのみ）。
* 符号化を ESP32（UDP 2460）に任せる設定はない（ESP32 側は 2400 だけ）。

## 確かめたこと（2026-11-08）
* `ysf_test`：Golay(24,12) の符号語が MMDVM の表と同じ、1〜3 ビットの誤りを直す、FICH・DCH・CSD・VCH が誤りを入れても戻る、
  MMDVM_CM の YSF 無音フレームが AMBE+2 の無音（b0 = 124）になり、こちらで作った VCH が MMDVM_CM のものとバイト単位で一致。
* 往復（WAV → 符号化 → 復号）の包絡の相関：D-STAR 2400 が 0.550、2450 が 0.526、パロット経由が 0.512（同じ入力）。
* VW の受信：`ysf_test` で、mbelib の Golay・Hamming で作った IMBE フレームがビット単位で元に戻り、MMDVM_CM の IMBE 無音フレームが rms 4.1（ほぼ無音）・訂正 0 ビットで復号される。インターリーブ表は MMDVMHost のものと一致。VW を送る試験サーバーからエンジンまで通して 152 フレーム（3.0 秒）受信。
* リフレクターへの接続は JP-OWARI で確認した。**本物の通話はまだ確かめていない**（DN・VW の通話を聞く、FT-70D などでこちらの DN を聞く、他局と交信）。
