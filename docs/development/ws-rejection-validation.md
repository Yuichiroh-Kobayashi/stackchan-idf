# WebSocket拒否経路のHOST・build確認

Related to #3。再現対象とPR baseはともに
`888df9b44960277a92b076ea92bb09bafe4a90dc`（`feat/d2b-pcm-synthetic-transport`）。
mainや別releaseへ置き換えていない。2026-09-11の確認記録。

## 変更と実証範囲

元adapterはframeの長さだけを取得してbinary/上限超過を拒否したため、payloadが残った。
修正は別の送信frameでerrorを送り、4096 bytes以下の残りpayloadを公開receive overrideと
1回の `httpd_ws_recv_frame` で消費し、Close（1008/1009）を送ってhandlerを失敗終了する。
受信全体の期限は250 ms。長さ比例の確保、chunk-read仮定、無期限drain、sleepはない。
固定4096-byte scratchはstackに置く（既存HTTP task stackは12288 bytes）。
通常frameのbuffer等も同じstackを使用するため、実機でのstack余裕は未確認。
plain HTTPのこのserviceに限るoverrideで、TLS transportへの一般化はしていない。

error送信失敗時はdrain/Close送信を省略してcleanupへ進む。Close送信の失敗も記録する。
ESP-IDF v5.5.4は失敗したWS handlerのsessionを閉じ、既存close callbackを呼ぶ。
callbackはsocketを閉じてからownerを解放する。診断はopcode、長さ、code、各戻り値だけ。
stream中の別の非同期abort設計全体は本修正で再設計していない。

| 観測 | 変更前 | 変更後 |
|---|---|---|
| binary 4-byte / text 2049-byte のpayload | 0 bytes消費 | 全量消費 |
| Linux loopbackのerror観測 | 観測できた | 観測できた |
| WebSocket Close frame | なし | errorの後に観測 |
| socket close / owner解放 | ownerが先 | closeが先 |
| 回帰期待による旧adapter | exit 1 | exit 0 |

HOSTは実adapterとSDKの本物のWS受送信実装を使用し、dispatch/RTOSをshimにしている。
[試験の再実行方法](../../components/wifi_config_service/test/host/README.md) を参照。
通常HOSTおよびASan/UBSan、関連d2b_stream HOSTはPASS。
途中切断、送信失敗、巨大長、slow drip、fragment、正常停止と再接続もPASS。

実機で観測された「error到着前の切断」はこのLinux試験では再現しなかった。
未読payloadは実証したが、実機での送信失敗やRST、配送前切断を確定原因としない。
4096 bytes超や期限切れは残りを消費せず閉じる。send成功もpeer受信の証明ではなく、
あらゆる入力でerror配送を保証する修正ではない。

## 同条件のAtomS3R build

ESP-IDF v5.5.4、Xtensa 14.2.0_20260121、Node 24.18.1 / npm 11.16.0、
同じsubmoduleとM5Unified patch、同じ既存dependency lockを両方の新規build先へ投入した。
lock SHA256: `89fe27f54816d69e50f248f17a9f67209be3609b127f3d021f4ced2c7efb94e3`。
esp-srは2.4.7。Node移行と依存再解決をこの差分に混ぜていない。

```bash
idf.py -B "$BUILD_OUTPUT" -DSDKCONFIG="$BUILD_OUTPUT/sdkconfig" \
  -DSDKCONFIG_DEFAULTS='sdkconfig.defaults;sdkconfig.defaults.esp32s3;sdkconfig.defaults.atoms3r;sdkconfig.defaults.s3-synthetic' build
python3 -m esp_idf_size "$BUILD_OUTPUT/stackchan_idf.map" --format=json
```

| 項目 / bytes | 変更前 | 変更後 | 差分 |
|---|---:|---:|---:|
| application bin | 3448096 | 3448704 | +608 |
| app partition余裕（容量3473408） | 25312 | 24704 | -608 |
| flash text | 1884364 | 1884900 | +536 |
| flash rodata | 1399624 | 1399704 | +80 |
| shared D/IRAM BSS | 52912 | 52928 | +16 |
| shared D/IRAM余裕 | 141529 | 141513 | -16 |
| dedicated IRAM使用 / 容量 | 16384 / 16384 | 16384 / 16384 | 0 |

両build exit 0、partition内。これはsource差分のbuild確認であり、レビュー後の最終commitを
封印した実機candidateではない。CoreS3 build、実AP、実ブラウザ、serial、flashはNOT RUN。
別途承認後の新規candidateで、error/Closeの到着、owner解放、正常停止/再接続を確認する。
