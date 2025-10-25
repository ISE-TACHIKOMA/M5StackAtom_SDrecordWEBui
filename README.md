# 📌 ATOM ADC Logger with Web UI (M5Stack ATOM + I²C ADC)

M5Stack **ATOM** を Wi-Fi アクセスポイントとして動作させ、**ブラウザで I²C ADC の電圧をリアルタイム監視・CSV保存・ダウンロード可能**なロガーです。

PC・スマホから **http://192.168.4.1/** にアクセスするだけで利用でき、  
**観測開始 / 観測終了 / 過去データ取得 / CSVダウンロード / ログ表示 / グラフ描画** を Web UI 上で完結できます。

---

## 🖥️ Web UI

| 計測画面（リアルタイム電圧・CSV保存UI） |
|:---:|
| ![ui](./images/ui.png) |

- `Latest:` にリアルタイム電圧を表示（WebSocket）
- `観測スタート` / `観測終了` でロギング制御
- `CSVダウンロード` で任意ファイルを取得
- `未尾プレビュー` で最新データをブラウザ上でも確認可能

---

## 🔌 配線例（ATOM Lite + ADS1115）

| 配線写真 |
|:---:|
| ![wiring](./images/wiring.jpg) |

| ADC端子 | 説明 | ATOM |
|---|---|---|
| VCC | センサ電源 | 3.3V |
| GND | GND共通 | GND |
| SDA | I²C データ | SDA |
| SCL | I²C クロック | SCL |

※ ADS1115 の ADDR は未接続（0x48）でOK

---

## 📦 使用デバイス

- M5Stack **ATOM Lite / Matrix**
- ADS1115 または I²C ADC モジュール
- ブレッドボード、ジャンパ線

---

## 📌 使い方

1. ATOM に電源 ON → Wi-Fi AP が起動  
   SSID: `ATOM-AP` / PASS: なし / IP: `192.168.4.1`
2. PC / スマホを `ATOM-AP` に接続
3. ブラウザで `http://192.168.4.1/` を開く
4. `観測スタート` を押すとロギング開始
5. `観測終了` で停止
6. `CSVダウンロード` でデータ取得

---

## 📁 CSV 出力形式

保存ファイル例：`20251023_1155.csv`

