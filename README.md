# photo-upload-server

iPhoneで撮った請求書の写真を、PCをネットワークに公開せずにOCRツールへ渡すための仕組み。

```
iPhone ──社内WiFi（QRのトークン + Cookie）──▶ M5Stack CoreS3 Lite ──USB（パスフレーズで相互認証）──▶ PC ──▶ OCRツール
```

要件定義: https://claude.ai/artifact/7NrB4rvWcjvr3n2MkzmKr9

## フォルダ構成

| フォルダ | 中身 |
| --- | --- |
| `firmware/` | M5Stack CoreS3 Lite のファームウェア（PlatformIO） |
| `firmware/sd-card/` | SDカードに置く設定ファイルの見本 |
| `pc-tool/` | PC側の取り込みツール（Python、Windowsではexe化して配布） |

## 設置場所やPCを変えるとき

ファームウェアは書き込み済みなら作り直さなくてよい。変えるのは設定ファイルだけ。

| 変えるもの | やること |
| --- | --- |
| WiFi | SDの `config.json` の `ssid`・`password` を書き換えて M5Stack を再起動 |
| パスフレーズ | `config.json` に `"passphrase": "..."` を書き足して再起動（本体に移され、SDからは消える）。PCの `config.ini` も同じ値にする |
| 取り込むPC | exeのフォルダと `config.ini` を持っていく。COMポートは自動で探す |

IPアドレスが変わっても、QRには起動時のIPが入るので問題ない。

### 使えるWiFiの条件

- **2.4GHz** であること。ESP32は5GHzにつながらない（Atermなら末尾 `-g` のSSIDが2.4GHz）
- **端末どうしが通信できる**こと。ゲストWiFiや「APアイソレーション（プライバシーセパレーター）」が有効だと、iPhoneからM5Stackに届かない
- **パスワード1つで入る方式**（WPA2/WPA3-Personal）であること。社員ごとにIDを入れる方式（WPA2-Enterprise / 802.1X）や、ブラウザでログインするWiFiは使えない
- インターネットに出られなくても動く。ただし時刻を合わせられないので、ファイル名が日時ではなく `notime-…` になる

## 1. ファームウェアをビルドして書き込む

ライブラリのバージョンは `platformio.ini` で固定済み（espressif32@6.9.0 ＝ Arduinoコア 2.0.17 で確認）。初回はツールチェーンとライブラリの取得に数分かかる。

### ターミナルから（Mac）

PlatformIO Core を専用の環境に入れておく（初回だけ）。

```bash
python3 -m venv ~/.platformio-venv && ~/.platformio-venv/bin/pip install platformio
```

ビルドだけ:

```bash
cd firmware && ~/.platformio-venv/bin/pio run
```

CoreS3 Lite をUSBでつないで書き込む:

```bash
cd firmware && ~/.platformio-venv/bin/pio run -t upload
```

ポートが見つからないときは末尾に `--upload-port /dev/cu.usbmodemXXXX` を付ける（`ls /dev/cu.usbmodem*` で確認）。M5Stackがエラー画面で30秒ごとに再起動していると、ポートが一時的に消えて失敗することがある。その場合はもう一度実行する。

書き込みで消えるのはプログラムだけ。本体に移したパスフレーズは残る。

### VS Code から

1. PlatformIO 拡張を入れる
2. `firmware/` フォルダを開く
3. CoreS3 Lite をUSBでつなぎ、下のバーの「→（Upload）」を押す

## 2. SDカードを用意する

1. microSDカードを **FAT32** でフォーマットする。64GB以上のカードは出荷時exFATのことが多く、そのままでは読めない。Macなら128GBでもFAT32にできる（ディスクユーティリティで「MS-DOS (FAT)」、方式は「マスターブートレコード」）
2. `firmware/sd-card/config.example.json` を `config.json` という名前でSDカードの一番上に置き、SSID・WiFiのパスワード・パスフレーズ（12文字以上）を書く
3. CoreS3 Lite に挿して起動する

起動時にパスフレーズは本体のフラッシュに移され、`config.json` からは消える。

SDが読めないときは、画面の2行目に理由が出る（「カードが見えない/FAT32でない」など）。

## 3. PC側の取り込みツール

### 試す（Mac）

```bash
cd pc-tool && python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
```

```bash
cp config.example.ini config.ini
```

`config.ini` の `passphrase` に、M5Stackと同じパスフレーズを書いてから実行する。

```bash
.venv/bin/python fetch.py
```

取り込んだ画像は `pc-tool/inbox/`、ログは `pc-tool/logs/fetch.log` に出る。端末がつながっていなければ何もせずに終わる。

保存先（`inbox/`）には画像だけを置く。取り込み済みの台帳 `imported.jsonl` はログと同じ `logs/` に置く（二重保存を防ぐための記録。消しても、まれに同じ写真がもう1枚保存されるだけ）。以前の版で保存先に作った `.imported.jsonl` は、次に取り込んだときに `logs/` へ移す。

### Windows用のexeを入手する

GitHub に push するたびに、GitHub Actions が Windows 上で exe を作る（`.github/workflows/build.yml`）。

1. リポジトリの「Actions」→ 最新の「build」を開く
2. 下の「Artifacts」から `photo-fetch-windows` をダウンロードして展開する
3. 中の `config.example.ini` を `config.ini` にコピーし、`passphrase` を書く

`config.ini` はメモ帳でそのまま編集してよい。UTF-8（BOM付きも）とShift-JISのどちらで保存しても読め、日本語のフォルダ名も使える。パスは `C:¥OCR¥inbox` のように `¥` を1つで書く（全角の `￥` で書いても直して読む）。

同じ実行で、ファームウェアの `firmware.bin`（`firmware-cores3`）もビルドされる。成果物は30日で消える。

### Windows用のexeを手元で作る

Windows上で実行する（exeは作ったOS用にしかできない）。

```
py -m pip install -r requirements.txt pyinstaller
py -m PyInstaller --onedir --noconsole --name photo-fetch fetch.py
copy config.ini dist\photo-fetch\config.ini
```

`dist\photo-fetch\` フォルダごと配布する。`--onefile` はウイルス対策ソフトに誤検知されやすいので使わない。

### 1時間ごとに動かす（Windows）

```
schtasks /create /sc hourly /tn "PhotoFetch" /tr "C:\path\to\photo-fetch\photo-fetch.exe"
```

## 使い方

1. iPhoneの標準カメラで、M5Stackの画面のQRコードを読む
2. 開いたページで「写真を撮影・選択」→「送信」
3. PCは1時間ごとに取り込み、取り込んだ画像はM5Stackから消える

QRのトークンは5分で切り替わり、一度使うとすぐ新しくなる。ページを開いたあとは1時間、続けて送れる。

送れるのは1枚15MBまで、1回ページを開くごとに合計200MBまで。残り容量はページに表示され、超える写真を選ぶと送信前に止まる（写真をタップすると選択から外せる）。ほかの人が送信中なら最大3分、順番を待つ。

## USBでの認証について

PCは取り込みのたびにパスフレーズで相互認証し、最後に `BYE` を送って認証を切る。USBのCDCは、PCがポートを閉じたことをM5Stack側から検知できないため、次の場合にも認証を切る。

- 最後のコマンドから60秒経ったとき
- USBの抜き差し・つなぎ替えがあったとき

`fetch.py` が `BYE` を送る前に強制終了されたときだけ、最大60秒は認証が残る。

## 実機での確認状況（2026-11-30）

- [x] SDカードのピン（SCK 36 / MISO 35 / MOSI 37 / CS 4）で CoreS3 Lite のSDが読める（FAT32、128GB）
- [x] M5Unified が CoreS3 Lite を認識し、画面とQRコードが出る
- [x] iPhone から送った写真がJPEGで届く（4032×3024、約3MB）
- [x] PING・相互認証・LIST・GET・DEL。CRC一致、2回目の実行で重複しない
- [x] パスフレーズ違いを検知する／認証前のLISTは `ERR NOAUTH`／`BYE` 後と60秒後に認証が切れる
- [ ] 写真20枚（約60MB）を2分以内に送れる
- [ ] HEICで届いた場合にPC側でJPEGへ変換される
- [ ] Windowsのexeで取り込める
- [ ] 要件定義の「非機能要件と受け入れ基準」の残りの項目
