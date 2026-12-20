# BLE搭載バリオメーター インターフェース仕様書 (XCTrack連携用)

本書は、自作バリオメーター（以下、デバイス）からAndroid用フライトアプリケーション「XCTrack」へ、Bluetooth Low Energy (BLE) を用いてデータを送信するためのインターフェース仕様を定義します。

---

## 1. 通信レイヤー（BLE仕様）

通信には、シリアル通信をエミュレートする **Nordic UART Service (NUS)** を使用し、デバイスからXCTrackに対してデータをプッシュ（Notify）します。

### 1.1. BLEプロファイル構成

* **デバイスロール (Role):** BLEペリフェラル (Peripheral)
* **ATT MTU:** 23～247バイト。Preferred MTUは247としますが、実際の値はXCTrackとの交渉結果に従います。MTU negotiationの成功を前提とせず、1センテンスが `ATT_MTU - 3` を超える場合はNUSのbyte streamとして複数Notifyへ分割します。

### 1.2. サービス・キャラクタリスティック定義

| 項目 | 識別名 | UUID | プロパティ | 備考 |
| --- | --- | --- | --- | --- |
| **サービス** | Nordic UART Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | - | 基盤となるシリアル通信サービス |
| **特性 (Char)** | TX Characteristic | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` | **Notify** | デバイスからXCTrackへデータを送信 |
| **特性 (Char)** | RX Characteristic | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` | Write / Write Without Response | NUS互換のため公開。受信byte列は解釈せず破棄する |
| **サービス** | Battery Service | `0000180f-0000-1000-8000-00805f9b34fb` | - | デバイスのバッテリー残量と電源状態 |
| **特性 (Char)** | Battery Level | `00002a19-0000-1000-8000-00805f9b34fb` | Read / Notify | 3.10 V＝0 %、3.20 V＝3 %、3.35 V＝10 %、3.70 V＝50 %、4.10 V＝100 %の区分線形換算による残量 |
| **特性 (Char)** | Battery Level Status | `00002bed-0000-1000-8000-00805f9b34fb` | Read / Notify | USB外部電源と充電状態をGSS形式で公開 |

### 1.3. Battery Service

Battery Levelは、100 ms周期で得る5点中央値のうち有効な値だけを30秒間収集し、その区間の最低電圧で表示値を30秒ごとに更新します。最初の有効値は即時に表示し、ADC値が一時的に無効な場合は前回表示値を保持します。起動後に有効値を一度も取得していない場合は0 %とします。表示電圧の3.0 Vを0 %、4.1 Vを100 %として線形換算し、最も近い整数へ丸めて0～100 %に制限するため、4.1 V以上は100 %です。Readは常に最新の表示値を返し、有効な換算値が変化した場合だけNotifyします。

Battery Level StatusはFlags 1 byteとPower State 2 byteをlittle-endianで送信し、Identifier、Battery LevelおよびAdditional Statusの各optional fieldは含めません。内蔵バッテリーは常にPresent、Wireless External Power SourceはNo、Battery Charge LevelとCharging TypeはUnknown、Charging Fault Reasonはなしとします。

| `PIN_PWR_EXT` | 解釈 | Power State | Battery Level Status値 |
| ---: | --- | --- | --- |
| Low | USB外部電源なし、放電中 | Battery Present + Discharging: Active | `00 41 00` |
| High | USB外部電源あり、充電中 | Battery Present + Wired External Power Source Connected + Charging | `00 23 00` |

Battery Level StatusはReadに常に最新値を返し、Power Stateが変化した場合だけNotifyします。満充電や充電電流は検出せず、`PIN_PWR_EXT`がHighである間はChargingとして公開します。Battery Serviceの更新はNUS TXの購読状態およびLK8EX1の送信可否に依存しません。

### 1.4. ペアリングによる接続先の固定

未登録時は、ペアリングしなくてもBLEで接続できます。スマホからペアリングを開始し、ボンディングに成功すると、その端末を1台登録します。登録後は、再起動しても保存済みの鍵で暗号化できた登録端末だけがNUSとBattery Serviceを使えます。鍵は本体のNVSに保存します。

登録済みの場合、USBドライブのルートに `ble_pairing.json` を表示します。ファイルには登録端末の識別用MACアドレス、アドレス種別、取得できた場合はGAP Device Nameを記録します。USB接続中に初めて登録した場合は、OSの「安全な取り外し」の後にUSBを接続し直すと表示されます。

機種変更などで解除するときは、USBドライブ上の `ble_pairing.json` を削除し、OSの「安全な取り外し」を実行してから本体を再起動します。解除後は次にボンディングが成功した端末を登録し、その時点でファイルを再び表示します。同じスマホを再登録する場合は、スマホ側に残っているCloudBaseVarioのペアリングも解除してからやり直してください。

---

## 2. アプリケーションレイヤー（データプロトコル）

データフォーマットには、XCSoarやLK8000等のフライト互換フォーマットである **`$LK8EX1`** センテンスを採用します。

### 2.1. センテンス基本フォーマット

データはASCIIテキストとして生成し、末尾は `\r\n` (CRLF) で区切ります。

```text
$LK8EX1,raw_pressure,altitude,vario,temperature,battery,*checksum\r\n

```

### 2.2. フィールド詳細仕様

| 項番 | フィールド名 | データ型 | 単位 | 必須値 / 無効値 | 説明 |
| --- | --- | --- | --- | --- | --- |
| 1 | `raw_pressure` | 整数 | Pa | `999999` | センサーから取得した気圧をPa単位で送信する。例：1013.25 hPaは `101325`。気圧が無効な場合は `999999`。 |
| 2 | `altitude` | 整数 | m | `99999` | 気圧高度。XCTrack側で気圧から高度を自動計算させる場合は、無効値 `99999` で固定。 |
| 3 | `vario` | 整数 | **cm/s** | `9999` | **昇降速度。** XCTrackの昇降率表示に使用する。<br>

<br>・上昇 1.5m/s $\rightarrow$ `150`<br>

<br>・下降 0.8m/s $\rightarrow$ `-80`<br>

<br>・無効時は `9999` |
| 4 | `temperature` | 整数 | °C | `99` | 常に `99` で固定。BMP581の測定温度は送信しない。 |
| 5 | `battery` | 小数または整数 | Vまたは% | `999` | Battery Serviceと共通の30秒最低表示値を使用する。`bluetooth_battery_mode`が`VOLTAGE`ならV単位・小数点以下2桁で送信する。`PERCENT`ならBattery Levelと同じ区分線形換算値へLK8EX1規定の1000を加え、0 %を`1000`、100 %を`1100`として送信する。最初の有効値を取得する前は `999`。 |
| 6 | `*checksum` | 16進数 | - | 必須 | `*`に続く2桁の16進数（大文字）。データの整合性検証用。 |

LK8EX1には充電状態を示す標準フィールドがないため、独自フィールドは設けません。充電状態はBattery Level Statusだけで公開し、LK8EX1のbatteryフィールドの表記だけを`bluetooth_battery_mode`で選択します。

### 2.3. チェックサム（Checksum）の計算規則

* 計算対象文字列：`$` と `*` の間にあるすべての文字（カンマを含む）。
* 計算方法：対象文字列の各文字のASCIIコードに対して、順次 **XOR（排他的論理和）** を行います。
* 出力形式：計算結果を2桁の16進数テキスト（大文字、必要に応じてゼロ埋め）に変換します。

---

## 3. 運用・パフォーマンス要件

* **データ送信頻度 (Update Rate):** `setting.json`の共有設定`bluetooth_notify_rate_hz`で1～50 Hzに設定します。既定値は10 Hzです。
※NUS TXは交渉済みの接続間隔ごとに最大4 fragmentを送信します。接続後は15～30 msのconnection intervalを要求しますが、実際の値はXCTrackとの交渉結果に従います。帯域が不足した場合はLK8EX1とGPSそれぞれの最新未送信データ1件だけを保持し、古い待機データを置換します。再送や過去周期への追いつき連送は行わないため、実際の成功Notify数は設定値を下回ることがあります。
* **送信電力:** `setting.json`の共有設定`bluetooth_tx_power`で`MIN`（-24 dBm）、`LOW`（-12 dBm、既定値）、`NORMAL`（0 dBm）、`HIGH`（+9 dBm）から選択します。起動時、接続成立時、および動作中の設定変更時に広告と接続へ反映します。`MAX`および+20 dBmは使用できません。
* **GPS:** GPS搭載モデルは、checksumが正常でUTC時刻が一致するRMCとGGAをこの順でNUS TXへ送信します。`GPRMC`／`GNRMC`および`GPGGA`／`GNGGA`を受理し、各センテンスはLK8EX1と同じく`ATT_MTU - 3`以下へ分割します。1組の途中にLK8EX1を挟みません。送信周期は`gps_send_interval_ms`（200～10000 ms、既定1000 ms）で設定します。GPS搭載有無は製造時に固定され、ユーザーは変更できません。
* **データ送信時の注意点:**
1つの `$LK8EX1` センテンスが `ATT_MTU - 3` を超える場合は、CRLFまでのbyte列を複数Notifyへ順序どおり分割します。別センテンスのfragmentを途中へ割り込ませてはなりません。
LK8EX1とGPSが同時に待機している場合は、センテンスまたはGPSペア単位で交互に選択します。GPSペアはRMC、GGAの送信が終わるまで1つのトランザクションとして扱います。
同一接続でセンテンス途中のfragmentがNimBLEに拒否された場合は残りを破棄し、CRLFだけを帯域枠内で送信して不完全行を閉じてから、最新データの送信へ戻ります。切断またはNotify無効化では再同期データも破棄し、再接続後は完全なセンテンスの先頭から送信します。Notify成功はNimBLEへの受理を表し、XCTrackによる受信ACKではありません。

XCTrackでは、`vario`フィールドを昇降率表示に使用し、`raw_pressure`フィールドをバリオ音の生成に使用します。このため、有効な両フィールドを同じセンテンスで送信します。一方だけが無効な場合はそのフィールド固有の無効値を送信し、気圧と昇降率の両方が無効な場合はセンテンスを送信しません。

---

## 4. データサンプル

### サンプル1：正常フライト中（上昇、気圧データあり、高度計・温度・バッテリーをパスする場合）

* 条件：気圧 1011.30hPa (101130Pa)、高度計不使用、上昇 2.3m/s (230cm/s)、温度不使用、バッテリー不使用

```text
$LK8EX1,101130,99999,230,99,999,*20\r\n

```

### サンプル2：バッテリー電圧あり

* 条件：気圧 1008.15hPa (100815Pa)、高度計不使用、下降 1.2m/s (-120cm/s)、温度フィールド固定、バッテリー電圧 3.95V

```text
$LK8EX1,100815,99999,-120,99,3.95,*28\r\n

```

### サンプル3：昇降率だけが無効

* 条件：気圧 1013.25hPa (101325Pa)、高度計不使用、昇降率無効、温度フィールド固定、バッテリー不使用

```text
$LK8EX1,101325,99999,9999,99,999,*17\r\n

```
