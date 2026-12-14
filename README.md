# Cardputer Adv GPS / L1S ビューア（M5Launcher用）

Cardputer Adv（ESP32-S3、240x135）で、GPS受信状況とみちびきL1S
災危通報を表示する小さなアプリ。MeshtasticとM5Launcher上で
同居できる容量に収めてある。

## 画面イメージ

ソースの描画レイアウト・配色に寄せて再現したモック画像
（240x135を4倍拡大、サンプルデータ）。

| 災危通報リスト | 詳細 |
|---|---|
| ![災危通報リスト](images/screen-l1s-list.png) | ![詳細](images/screen-l1s-detail.png) |

| スカイプロット | 信号強度 |
|---|---|
| ![スカイプロット](images/screen-skyplot.png) | ![信号強度](images/screen-signal.png) |

## ファイル

| ファイル | サイズ | 用途 |
|---|---|---|
| gps-l1s-viewer-v4-20261214.m5launcher.bin | 693,696 | **M5Launcherからインストールするmergedイメージ** |
| gps-l1s-viewer-v4-20261214.bin | 628,160 | アプリのみ（参考） |
| SHA256.txt | - | チェックサム |
| src/main.cpp | - | ソース |
| tools/gen_font.py | - | 日本語サブセットフォント生成 |

## 容量内訳

- アプリ実測 628,160バイト（約613KiB）。宣言パーティションは
  app0 768KiBのみで、データパーティションは持たない
  （nvs/otadataはLauncher共有領域）
- M5Launcher現構成（Launcher約1408KiB + Meshtastic約2752KiB +
  meshdata 1536KiB + その他64KiB、空き約2432KiB）に対して、
  このアプリは約0.7MiBなので余裕で同居できる見込み。
  インストール後にLauncherのPManで実測スロットサイズを確認してほしい

## 入れ方

1. `gps-l1s-viewer-v4-20261214.m5launcher.bin` をSDカード
   （FAT32/MBR）へコピー、またはLauncherのWUIからアップロード
2. LauncherのSDインストールでこのファイルを選ぶ
   （spiffsラベルのパーティションはないので、SPIFFS Yes/Noの
   質問は出ない想定）
3. Launcherメニューからこのアプリを選んで起動

単体で焼く場合はmergedイメージをesptoolで0x0へ書く
（LauncherとMeshtasticは消えるので注意）。

## GPS接続

両対応。両方のUARTを常時監視し、最初に有効なNMEAを出した側が
自動で有効になる。有効側が8秒無信号になると、もう一方へ切り替わる。

- Cap LoRa-1262内蔵AT6668: RX G15 / TX G13（EXTバス）
- Unit GPS U190（Grove）: RX G1 / TX G2

起動時に両方へAT6668のL1S有効化
（`$PCAS04,FF` + CFG-MSG `$QZQSM`周期ON + 版数照会）を送る。
追尾を落とす設定は送らない。`$QZQSM`ハートビートが60秒途絶えたら
再送する。AT6668はURANUS6 V6.3.8.0以上が必要
（状態画面に版数を表示）。

## 画面と操作

- 災危通報（起動直後の画面）: 左端のナビゲーションレール
  （画面番号ドット）と、カテゴリ色の左ストライプ付きカード型
  リスト。カテゴリ名はストライプと同色の文字、新着はアンバーの
  ドット＋NEW、訓練は枠線タグ、日時（JST）、本文要約
  （例「海上風警報 釧路沖 ほか7件」）。選択中カードは
  アンバーの枠線。履歴8件、同一フレームの重複は排除、
  CRC-24Q検証あり
- 詳細: Enterで開く。MT43全カテゴリ（緊急地震速報・震源・震度・
  南海トラフ・津波・北西太平洋津波・火山・降灰・気象・洪水・
  台風・海上）の本文を対象地域名まで展開表示。上下キーで
  スクロール、Esc/Bkspで戻る。MT44（DCX）は種別・衛星ID・原文
- スカイプロット: 仰角・方位で衛星を配置、系統別に色分け
  （GPS/GLO/GAL/BDS/QZSS）、測位状態・使用衛星数・HDOP・系統別機数
- 信号強度: 系統ごとにC/N0の高い順にバー表示
- 受信の状態: GPS接続モード、両ソースの信号有無と使用中表示、
  緯度・経度・高度、L1S件数、FW版数
- 配色はチャコール背景＋アンバーアクセント＋ティール補助色。
  上部・下部バーはなく、画面名＋短いアンダーライン、信号
  スクエア（最強衛星のC/N0）、時刻（JST）、下部に操作ヒントを
  通常テキストで表示

キー操作（TCA8418、M5Cardputerライブラリのremapに準拠）:

- 上下（Fn+; / Fn+. 、単押しの ; . も可）: リスト選択・詳細スクロール
- 左右（Fn+, / Fn+/ 、単押しの , / も可）/ Tab: 画面切替
- Enter（ok）: 詳細を開く
- Esc / Bksp: 戻る（リスト画面では災危通報画面へ）
- G: GPS接続 自動 → CAP → UNIT 切替
- H: キー説明の表示/非表示
- R: 画面上下反転（表示向きが逆だった場合用）
- その他のキーは何もしない（誤って画面が切り替わらない）

## ビルド

```
python3 tools/gen_dcr_tables.py  # src/dcr_tables.h を生成（azarashi、MIT）
python3 tools/gen_font.py        # src/font_subset.h を生成
pio run -e cardputer-adv
```

フォントはNoto Sans CJK JP（OFL 1.1）から使用文字だけを
14pxで切り出したサブセット（1208文字）。
mergedイメージはesptool merge-binで生成
（bootloader 0x0 / partitions 0x8000 / boot_app0 0xe000 /
firmware 0x10000）。

## 実機確認・更新履歴

- 2026-12-14: ユーザーが実機確認済み（M5Launcher上で起動・表示）。
- v3（2026-12-14）: 表示更新間隔を調整。GPS画面（スカイプロット・
  信号強度・状態）は1秒ごと、災危通報リスト・詳細は5秒ごと
  （新規受信時は即時、キー操作時も即時再描画）。
- v4（2026-12-14）: UIのみ独自デザインへ変更。チャコール背景＋
  アンバーアクセント、左ナビゲーションレール、カテゴリ色
  ストライプ付きカード型リスト、新着はドット＋NEW、訓練は
  枠線タグ。機能・キー操作・更新間隔はv3から変更なし。
  実機表示は未確認（v3で実機確認済み）。

## 未検証事項

- 電池表示の推定値の正確さ
- Cap内蔵AT6668でのL1S受信（MT43/MT44とも）、Unit GPS接続時の
  自動判定と切替
- M5LauncherへのインストールとMeshtasticとの同居（PManでの
  スロット実測）。宣言はapp0 768KiBで、空き約2432KiB以内
- MT44（DCX）の本文展開は未対応（種別・衛星ID・原文hexまで）
- 北西太平洋津波の地域名・高さは英語表記（日本語テーブルがない）
- GSVを出さない設定のモジュールでは衛星表示が空になる
  （AT6668既定出力では出る想定）

## ライセンス

災危通報コードテーブルはazarashi（MIT License）の定義から生成。
フォントはNoto Sans CJK JP（SIL OFL 1.1）のサブセット。
