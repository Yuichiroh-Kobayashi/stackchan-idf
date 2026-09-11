# AP接続とシリアル観測

## 目的

StackchanのAP参加、HTTP、D2B WebSocketを順に切り分ける。
共通の時計・保存・人待ちの扱いは[D2Bの実務手順][common-observation]、
browser操作は[Viewerの接続手順][viewer-observation]を参照する。
参照先は[D2B PR #9](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/pull/9)と
[Viewer PR #19](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Viewer/pull/19)の未merge文書を
commit固定で示す。運用時は承認された文書revisionを実行設定へ指定する。
この文書は実機操作の許可を与えるものではなく、実機確認結果でもない。

- [ ] boardとFirmware、D2B有効設定、操作許可、停止条件を確認した。
- [ ] 一つのシリアル読み手と新しい保存先を用意した。
- [ ] APの開始・停止方法を画面状態とともに確認した。
- [ ] runtime、command、手順をローカルへ保存した。
- [ ] 接続待ち、通信期限、総収録時間・容量上限を確認した。

## 準備

boardに合ったFirmwareとELFを実行設定で指定する。D2Bは
`CONFIG_STACKCHAN_D2B_ENABLED`と対象sourceの設定に依存する。
今回のD2B開発実装では`CONFIG_STACKCHAN_D2B_SYNTHETIC_SOURCE`を使うため、
受信できたPCMを実マイクの確認と呼ばない。通常の設定ページが開くだけではD2B有効を証明しない。

port名だけで対象を決めず、製品と接続interfaceを一意に対応付ける。
WindowsがUSBを所有する場合は、Windows-native runtimeとNTFS保存先を準備する。
観測器・IDE monitor・自動再接続terminalを重ねて起動しない。
[Windows/WSLの観測guide](https://github.com/Yuichiroh-Kobayashi/VAMeter-Edu/blob/d38ca2de676539e5a387c2d4ed7f7869a60e6b6f/docs/development/wsl-windows-serial-observation.md)
の一読者・active file非追尾の注意を適用する。

開発時の単純なmonitorには、ESP-IDFと同じ環境にある`esp_idf_monitor`を使える。
以下は接続対象と今回のFirmwareに対応するELFを事前に設定してから、人が実行する例。

```sh
python -m esp_idf_monitor --no-reset --port "$SERIAL_PORT" --baud 115200 "$FIRMWARE_ELF"
```

Windows PowerShellでは同じ引数をWindows側のPython環境とpathで指定する。
monitorの`Ctrl+T`、`Ctrl+L`でログ保存を切り替え、`Ctrl+]`で終了する。
実行前にその環境のhelpと保存先を確認する。この開発用text logだけでは、正式な
観測器health・raw byte保存・最終summaryの要件をすべて満たしたことにはならない。

`--no-reset`はmonitor自身の起動resetを抑える指定であり、driverやUSB経由のreset不発生を
保証しない。`make monitor-log`／`tools/monitor_log.py`はDTR/RTSでresetする実装なので、
連続稼働を観測するための接続commandとして使わない。準備中に観測したbootは保存する。

## 操作

| board・画面状態 | APを開始する操作 | 確認結果・失敗時の行動 |
| --- | --- | --- |
| AtomS3R／AtomS3、通常の顔画面 | status overlayが閉じていることを確認し、前面BtnAを5秒押す | AP用QR画面を確認する。overlay表示中の1.5秒長押しはmode変更と再起動なので、画面が違えば押さずに戻る |
| CoreS3、通常画面 | 右上から操作画面を開き、「操作」の「AP モード（Wi-Fi 再設定）」を選ぶ | AP用QR画面を確認する。項目がない場合はboard・Firmware・画面を確認して保留 |
| StopWatch | 本体のUIを開き、同じAP操作項目を選ぶ | 円形画面の表示と実際のUIを確認する。Atomの長押し操作を転用しない |

AP起動とシリアル観測は準備に含め、試験開始前のboot/resetを試験中のresetと混ぜない。
QRまたは本体画面の接続情報を端末へ入力する。接続案内が自動表示されても、試験は通常の
browserで画面に示されたIPを開いて行う。AP切替後もローカルで開始・中止・保存する。
クラウドAIの返事や追加downloadは続行条件にしない。

| 操作 | 確認結果 | 失敗時の行動 |
| --- | --- | --- |
| 端末をAPへ参加させる | associationとIP取得を別々に確認 | 接続待ちとして扱い、まだ通信試験を開始しない |
| 本体IPのHTTPを開く | 設定ページの取得、HTTP status | AP参加済みでもHTTP失敗なら、server開始とHTTPを調べる |
| D2B有効buildの`/d2b/v0/`、`capabilities`、`status`を確認 | 対象protocol・profileと公開status | 404/503なら設定・resource初期化を確認する。成功扱いで先へ進まない |
| `/d2b/v0/stream`へ接続し、製品の試験手順で開始する | upgrade、hello/welcome、開始応答、data | 認証・状態errorとtransport切断を区別し、最初の失敗を保存 |
| 正常停止・接続終了を実行する | `STREAM_END`、`stream_stopped`、owner解放 | error受信前の切断やowner残留は別々に記録し、後続は手順の停止条件に従う |

D2Bは同時に一つのstream-session ownerを扱い、MCPのSSEと資源を共有する。
観測中に別のSSE clientを追加して状態を変えない。再接続の確認も、許可された試験順で行う。

## 確認結果

| 実装が出す情報 | 読み方 |
| --- | --- |
| `reset reason:`／boot出力 | 観測した起動の情報。ログのない未観測区間について無resetとはいえない |
| `AP up:` | AP設定開始の情報。HTTP serverの起動成功や端末参加は別に確認する。現行出力は接続秘密を含むので原本を公開しない |
| Wi-Fiのstation参加・離脱情報 | browser操作と対応付ける。ログlevel等で情報がない場合は未観測と記録する |
| `disconnected, retrying` | `wifi_sta.cpp`では上流Wi-FiへのSTA接続側の処理。APに参加した端末の離脱と読み替えない |
| HTTP起動失敗／D2B route・resource初期化失敗 | AP到達性と分けて扱う。ping成功だけではHTTP/WS正常といえない |

process生存とbyte進捗を別々に確認し、active fileの内容を別processから追尾しない。
保存後の検索範囲と結果を記録する。UTC、hostの経過時間、device uptimeは別の時計であり、
UTCとuptimeの差だけでは同一起動の継続を証明できない。
担当者のFirmware未変更確認も、無reset証明やbinary readbackとは区別する。

## 失敗時の行動

人待ちに通信の短いtimeoutを流用しない。一方、総収録上限が20分なら、接続を18分待った
時点で残りは2分である。人待ちを無期限に設定しても、この収録は無期限にはならない。
必要な時間・容量が残らない場合は開始せず、中止理由と未実行事項を保存する。

予期しないreset、port喪失、writer失敗、AP離脱、応答未達があればその時点を記録する。
resetや再openを繰り返して原因を探さず、原本を保存し、次の試行条件をレビューする。
送信成功とpeer受信を同一視せず、station reasonだけから切断原因を確定しない。

## 終了と保存

宣言した判定対象区間の終了と理由を記録し、正常停止・owner解放を期限・停止条件まで観測する。
同じ記録単位に含める、許可済みの後片付け・network設定復元とその記録を完了する。
AP停止を含む場合、AtomはAP画面で同じ5秒操作、touch機は「AP モード（停止）」を使う。
その後は[共通手順の「終了と保存」][common-finalization]に従い、新規取得の停止、
有効な書込みhandleでのfinalization、writer・最終summaryの終了確認、inventory/checksum・照合・封印を行う。
強制終了や保存失敗は不完全な記録として残す。封印後にAP停止や設定復元を行う設計では、
その結果を封印対象外の別記録へ保存すると事前に定める。

認証値、個体情報、個人path、学校情報を除いた短い報告だけを公開する。
HOST確認・build確認・実機未確認を分け、過去の失敗は変更しない。
sourceや環境を変えた後は新しいbuildと実行設定をレビューし、過去candidateの
書込みcommandや期待SHAを流用しない。

[common-observation]: https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/08751ca9b2201916c817096925286f1e675e0bf2/docs/qualification/practical-observation.md
[common-finalization]: https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming/blob/08751ca9b2201916c817096925286f1e675e0bf2/docs/qualification/practical-observation.md#終了と保存
[viewer-observation]: https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Viewer/blob/ed3d3206c1497db299b3430138bafce52b0b38ef/docs/development/ap-browser-observation.md
