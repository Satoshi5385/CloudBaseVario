# ファームウェアのテスト

リポジトリ直下から実行する。ホストでは Python 3、Node.js（CI は 22）、C11 対応の cc、Bash が必要。

```sh
bash ci/run_ci.sh python-tests
bash ci/run_ci.sh python-compile
bash ci/run_ci.sh host-c
```

通常は CI の configure で取得する espressif/cjson 1.7.19~2 を使う。
ESP-IDF がないホストでは、依存ロックと同じ [espressif/cjson 1.7.19~2](https://components-file.espressif.com/components/espressif/cjson/1.7.19~2/espressif__cjson-v1.7.19_2.zip) の cJSON.c と cJSON.h を同じディレクトリに置き、
`CJSON_DIR=/path/to/cJSON bash ci/run_ci.sh host-c` とする。
依存がない場合も他の C テストは実行されるが、全体は失敗する。
製造用ツールが非公開の環境では config_flash_image の製造ツール照合が1件スキップされる。

製品ビルドは .github/workflows/build.yml の espressif/idf:v6.0.2 で
configure → host-c → firmware → configuration の順に確認する。
ホストでの成功だけでは実機の割り込みタイミング、タスク競合、消費電流は保証できない。

## Phase 7 時点のテスト構成

下表では test_ と拡張子を省略する。host-c が36本を直接ビルドする。
Python の unittest は40ファイルで、下記の別途ビルドする C テストも含む。

| 分野 | host-c の実行対象 | 保護する振る舞い |
|---|---|---|
| 電源・操作 | system_policy, motion_policy, auto_power_off, battery_level, switch_check, switch_check_service | デバウンス、長押し、給電・静止時間、低電圧、点検後の復元 |
| 終了処理 | shutdown_policy, shutdown_service, app_power | 要求保留、期限、終了音、ストレージ解放、電源保持と電源管理ロック |
| 計測 | vario_estimator, flight_state, imu_motion, imu_sample_buffer, imu_calibration_controller | 連続100件、時刻異常、気圧単独への復帰、飛行・静止判定、校正 |
| 音声・入力 | audio_controls, vario_audio, audio_simulation, console_line_reader | 発音遷移、シミュレーション期限、行長、切断と不正入力後の復帰 |
| 設定 | app_config, config_json | 値域・相互制約、失敗時の値保持、共有範囲、欠損・重複時の扱い |
| 通信 | gps_nmea, lk8ex1, ble_nus_tx, ble_battery, ble_tx_power, ble_pairing_storage | GPS文の組み合わせ・ACK、送信形式、分割送信、電池通知の値と送信電力の設定、ペアリング情報の保存・公開・解除予約 |
| 記録媒体 | usb_storage_policy, msc_file_sync, storage_psram_buffer | 所有権、未完了書き込み、ファイル同期、バッファ境界 |
| 起動・復旧 | firmware_files, firmware_update_policy, firmware_pending_record, firmware_metadata, board_identity, board_info, watchdog_recovery_policy | 更新ファイルの書込み・移動・一時ファイル作成失敗、更新可否、保留記録、機種識別、復旧判断 |

### Python から実行するテストの扱い

- firmware_update_psram_only、sd_card_storage、storage_spiflash_wl_boundary、usb_msc_write_runtime は同名の C テストをビルドする。host-c への二重登録は不要。
- ble_pairing_storage は host-c で製品モジュールをリンクし、模擬NVSと一時ディレクトリで検証する。端末名のUTF-8、JSON出力、別端末への切替、保存失敗と再試行、解除予約の消去順序を確認する。
- ble_nus_tx の送信枠、最新データの優先、交互送信、再同期はCテストで確認する。Python側はワーカーと通信処理の接続、診断とSDK設定を確認する。
- audio_sim_browser、monitor_gui_*、setting_json_robustness はツール側の動作を検証する。設定 JSON の C 版と Python 版は利用者が異なるため両方残す。
- coding_rules、config_flash_image、SDK設定・パーティション検査は成果物や構成に対する検証として維持する。
- vario_estimator_quality_policy の Python 再計算とヘッダの文字列検査は廃止。vario_estimator で仕様書の参照値、診断値、異常後の復帰を実装に対して確認する。

motion_policy は設定変更・欠測時のリセット、GPS受信間隔と鮮度の境界、外部給電・MSC利用中の自動停止抑止を検証する。
shutdown_policy はMSC使用中の要求を保持し、解放後に一度だけ受理する。app_power は通常起動と初期化前の早期停止を別プロセスで検証する。
audio_controls は音量の循環、消音時の通知音、設定とスイッチ操作の優先順位を検証する。

### ワーカー分割後に残る静的検査

Phase 3 で次の19ファイルの参照先を各機能の実装に合わせた。ファイル単位で消さず、右列の観点を代替テストで確認してから、変数名や関数配置だけを制約する検査を削除する。

| 対象 | Python テスト | 代替テストで観測する結果 |
|---|---|---|
| 電源と安全停止 | auto_power_off_policy, low_power_safe_stop_policy, low_voltage_policy, power_on_hold_policy, runtime_power_policy, startup_led_policy | 給電・電圧・ボタン入力に対する停止要求、LED出力、電源ロックの取得・解放順 |
| 通信・計測 | ble_battery_service_policy, ble_nus_tx_policy, flight_state_config, gps_policy, imu_calibration_skip_policy | 通知内容、GPS非搭載時のUART未使用、校正中の公開制限 |
| 音声と操作 | stationary_audio_config, switch_preferences_policy, system_sound_policy | 静止時の消音、設定復元、通知の割り込み・停止 |
| USB・復旧 | psram_recovery_msc, usb_startup_policy, crash_dump_policy, firmware_version_policy, watchdog_policy | マウント状態、診断出力、監視開始と解除、異常時の復旧先 |

### Phase 7 終了処理の確認

SW1は1秒到達後も押し続ける間は要求を返す。停止処理は1回だけ開始する。shutdown_service は製品モジュールをリンクし、模擬時計とFreeRTOSのスタブでACKなし、終了音の中断、USB・SD失敗、処理遅延、電源保持解除失敗を検証する。ホスト試験では実際の割り込み遅延やタスク競合を再現しない。

実機での確認項目

- SW1長押し、低電圧、自動停止の各経路で、MSC書き込み中は要求を保持し、完了後に一度だけ終了を開始する。
- 終了開始から電源保持端子のLowまでを計測する。通常時は終了音とUSB・SD解放を確認し、ACK欠落、USB制御ロック待ち、SD解放遅延時は15秒期限で解除されることとWatchdogリセットがないことを確認する。
- USB給電を継続し、失敗時のLight-sleep禁止、正常時の消費電流、SW1解放後の再長押しでの復帰を確認する。遅れて完了したI/Oが電源保持に干渉しないことも確認する。
- BLE接続・通知中の終了で新規通知が止まり、切断・再起動後に再接続できることを確認する。終了時のスタック余裕と通常動作中の空き内部RAMも測定する。
