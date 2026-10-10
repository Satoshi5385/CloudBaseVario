## 対象環境

- 基板: Aohazuku Rev.0
- MCU: ESP32-S3-WROOM-1-N16R8
- SDK: ESP-IDF v6.0.2
- 言語: C

## ビルド

ESP-IDF v6.0.2をインストールし、ESP-IDFの環境を有効にしたシェルで実行します。

```console
idf.py set-target esp32s3
idf.py build
```

### GitHub Actionsのローカル検証

WindowsではDocker DesktopをLinux containersモードで起動し、リポジトリの
ルートから次を実行します。

```powershell
.\tools\run_ci.ps1
```

GitHub Actionsと同じ`espressif/idf:v6.0.2` image内で、Python回帰テスト、
Python compile check、SDK非依存Cテスト、ESP32-S3 firmware build、および
生成済みwatchdog/Bluetooth設定の確認を順番に実行します。初回はDocker image
の取得に時間がかかります。現在の作業ツリーをそのままmountするため、未コミット
変更も検証対象となります。ローカルの通常buildと干渉しないよう、firmwareの
生成物は`build-ci/`、生成済み設定は`sdkconfig.ci`へ分離します。特定の段階だけを
再実行する場合は、例として`.\tools\run_ci.ps1 -Stage host-c`を使用できます。

このローカル実行はbuild jobのコマンドを共有して検証するもので、GitHub側の
trigger、repository permission、`actions/checkout`およびrunner障害までは
再現しません。それらはpush後のGitHub Actionsで確認します。

ファームウェアのリリース版番号は `SRC/firmware_version.h` の
`CBV_FIRMWARE_VERSION`を手動で更新します。ビルド時にはこの版番号とHEADの
7桁Git hashを組み合わせてimageへ埋め込みます。未コミット変更の有無はhashへ
含めないため、実際のバイナリ内容を厳密に識別するときはSHA-256も併用します。

USB外部給電を接続し、SW2とSW3を同時に押したまま電源ONして2秒間保持すると、
PSRAM-backed MSCリカバリーモードへ入ります。このモードでは揮発性の4 MiB
`CBVUPDATE`だけを公開し、非公開の設定Flashや設定ファイルは公開・format
しません。署名済み`UPDATE.BIN`をコピーして安全な取り外しを実行した後も、
自動更新と再起動が完了するまではUSBを抜かないでください。
`UPDATE.BIN`なしで安全な取り外しを行うと、USBと復旧用PSRAM媒体を解除して
通常起動へ進みます。設定Flashが使えない場合やOTA確認待ちでも、ファイルなしの
取り外しでリカバリーを終了できます。リカバリー待機中はSW1を一度離してから
1秒長押しすると、受理済み書込みの完了後にUSBとPSRAM媒体を解除し、電源OFFします。
USB給電が残る間はSAFE_STOPで待機し、SW1を離して再度1秒長押しすると再起動します。
通常モードの`CBVARIO`もPSRAM上の4 MiB FATで、署名済み`UPDATE.BIN`を
安全な取り外し後に検証・適用します。起動時には更新ファイルを処理しません。
設定FlashはUSBへ公開せず、`setting.json`と`mc_data.json`だけを取り外し成功前に同期します。
失敗結果は`UPDATE_RESULT.TXT`へ記録し、設定Flashに新たな`UPDATE.BAD`は
作成しません。過去に作成済みの`UPDATE.BAD`は保持します。

製造・開発環境で有線書込みを行う場合は`idf.py flash`を使用します。通常起動、起動時のスイッチ操作またはFAT mount失敗時に設定FATの自動formatは行いません。FATをmountできない場合もバリオ、BLE、音声およびTinyUSB CDCは起動を継続し、MSCは「メディアなし」として安全に応答します。この状態は `DIAG STATUS` の `msc_driver=1 msc_media=0` と `storage_error` で確認できます。設定FATを再作成する場合は、開発環境から明示的に`idf.py -p <PORT> config-flash`を実行してください。SW3単独にも設定FATの初期化機能はありません。

FATが正常な場合、TinyUSB CDCのCOMポートは起動処理の早い段階から利用できます。初回IMU校正、OTA確認および起動時ファイル処理が完了するまでは、PSRAM FATをESP32側の`APP_OWNED`に維持し、MSC媒体はhostへ公開しません。全ゲート完了後、同じUSB接続のMSCドライブを有効化して`HOST_OWNED`へ切り替えます。MSCをhostが所有している間、`PARAM SAVE`は `ERR SAVE BUSY`を返します。安全な取り外しのほか、USB抜去後に電池で動作を続ける場合とUSB接続中のSW1電源OFFでも、受理済み書込みを排出してPSRAM FATを本体側へ戻し、読み取れる`setting.json`と`mc_data.json`を非公開Flashへ保存します。保存失敗は診断に残し、電池動作中の一時的な失敗は再試行します。PC側の未送信データまでは救済できず、USB抜去や電源OFFだけでは設定保存を保証できません。OTAは安全な取り外し後だけ開始します。

MSCドライブ直下の`INFO.TXT`には、ボード情報、実行中ファームウェアの版番号および正規性を表示します。`Firmware authenticity: OFFICIAL`は正規の署名済みファームウェアです。このファイルは読み取り専用です。削除、編集または属性変更は次回起動時に正しい内容と読み取り専用属性へ戻されます。

SW1による明示的な電源OFFでは、USB給電が残っていてもMSC書込み完了とworker停止を確認した後にアプリケーション側TinyUSBを停止します。この時点でCDC COMポートとMSCドライブは切断され、SAFE_STOPのLight-sleep待機へ移ります。SW1を一度解放してから1秒長押しして再起動すると再び公開されます。

電池駆動で起動したとき、有効な電池電圧が3.2 V以下なら通常起動せず電源保持を解除します。動作中に3.1 V以下を検出した場合は安全終了を要求し、MSC書込み中なら書込み完了後にシャットダウンします。USB外部給電中はこれらの低電圧停止を適用しません。Battery ServiceとLK8EX1の残量%は、3.2 Vを0 %、4.1 Vを100 %とする簡単なリチウムイオン放電曲線近似で表示します。

`mc_data.json`がない初回水平校正中にSW3を3秒長押しすると、その起動に限って校正をスキップします。未保存の校正候補は破棄され、IMUを停止して気圧単独で動作し、正式ビルドではMSC媒体を公開します。`mc_data.json`や設定ファイルへスキップ状態を保存しないため、次回起動では初回水平校正を再び要求します。校正中の3秒未満のSW3操作は、ボタンを離した時点で次のパラメータセットへ切り替えます。

wear levelling Performance modeを使用していた旧ファームウェアから更新した実機では、Safety modeへの変更により既存FATをmountできない場合があります。その場合は必要な設定値を事前に控え、開発環境から`idf.py -p <PORT> config-flash`を実行してください。

TinyUSB CDCのCOMポートを指定してモニターを開始します。

```console
idf.py -p <PORT> monitor
```

接続中は `BARO` で始まる `key=value` 形式の1行が10 Hzで連続出力されます。BMP581の生値・変換値、LK8EX1へ渡す5フィールド、IMUのクォータニオン／roll／pitch／yaw、姿勢補正済み鉛直加速度、カルマンフィルタの加速度バイアス・innovation・実効観測分散、および各valid状態を同じ時点のsnapshotから確認できます。6DoF推定のyawは磁気方位ではなく、起動後の相対角でドリフトを含みます。

### Python GUI

Windows上でテレメトリー、グラフ、姿勢、BLE送信値を表示し、`PARAM LIST/SET/RESET/SAVE`を操作するTkinter GUIを同梱しています。

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r tools\monitor_gui\requirements-gui.txt
.\.venv\Scripts\python.exe tools\monitor_gui\cloudbasevario_gui.py
```

使用方法とパラメーター保存時の注意は [tools/README.md](tools/README.md) を参照してください。GUIとESP-IDF monitorは同じCOMポートを同時に開けないため、GUI接続前にmonitorを終了します。

プロジェクトの再現可能な既定値は `sdkconfig.defaults` と `partitions.csv` に保存しています。ローカルで生成される `sdkconfig` はバージョン管理しません。

VS CodeではESP-IDF拡張機能を使用してください。共有設定では、通常のCMake ToolsがESP-IDF環境外で自動構成を始めないようにしています。

## リポジトリ構成

- `SRC/app/`: 薄い入口、段階化した起動処理、task生成・起動状態、worker実行管理
- `SRC/domain/`: SDK非依存の推定・音・system・USB所有権・LK8EX1処理
- `SRC/platform/`: ESP-IDF、NimBLE、TinyUSBおよびハードウェアアクセス
- `tools/`: Monitor GUI、Sound Simulator
- `tests/`: Python回帰テスト、SDK非依存Cテスト、およびテスト支援モジュール
- `components/esp_tinyusb/`: MSC書込み完了保証の修正を含むローカル`esp_tinyusb` component
- `ci/run_ci.sh`: GitHub ActionsとローカルDockerで共有するCIコマンド
- `DOC/SW_spec.md`: ソフトウェア要件と簡易設計
- `DOC/HW_spec.md`: ESP32-S3 GPIO・周辺インターフェース仕様
- `DOC/BLE_IF.md`: XCTrack連携用BLEインターフェース仕様
- `DOC/setting_json.md`: version 1設定ファイル仕様
- `DOC/vario_sound_spec.md`: バリオ音仕様
- `DOC/CODING_RULES.md`: C言語コーディングルール
