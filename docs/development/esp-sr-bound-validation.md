# esp-sr依存上限の取り込み

Related to #4。upstream
[`a5064c98dff73ce7eba1c0ee6d4f7377b54fa9cb`](https://github.com/ciniml/stackchan-idf/commit/a5064c98dff73ce7eba1c0ee6d4f7377b54fa9cb)
の `main/idf_component.yml` のpatchだけを取り込む。`^2.4.0` → `~2.4.0` と元の説明コメント。
baseは `888df9b44960277a92b076ea92bb09bafe4a90dc`、WebSocket修正と別branch。
upstream release全体のmerge/rebaseはしていない。

## 解決とbuild

2026-09-11、新規worktreeと新規build先で依存を解決した。
ESP-IDF v5.5.4、Xtensa 14.2.0_20260121、Node 24.18.1 / npm 11.16.0。
esp-srは **2.4.7** に解決した。[全lockの記録](esp-sr-resolution-2026-09-11.lock) は
このbuildの入力snapshotであり、ルートの依存管理方式を変更するlockではない。
SHA256: `74f07ca78243a496e6c2e0a26a45c15c279095e0e89d1cb3407489c16de6f3f5`。

```bash
idf.py -B "$BUILD_OUTPUT" -DSDKCONFIG="$BUILD_OUTPUT/sdkconfig" \
  -DSDKCONFIG_DEFAULTS='sdkconfig.defaults;sdkconfig.defaults.esp32s3;sdkconfig.defaults.atoms3r;sdkconfig.defaults.s3-synthetic' build
python3 -m esp_idf_size "$BUILD_OUTPUT/stackchan_idf.map" --format=json
```

AtomS3R synthetic profileはexit 0。application bin **3456784 bytes**、app partition
**3473408 bytes**、余裕 **16624 bytes**。CoreS3 buildはNOT RUN。
元の説明にあるCoreS3 4 MB超過はupstreamの報告であり、今回の実測ではない。
既存正常環境のlockは変更していない。

新規解決では既存比較lockからdl_fft 0.6.0→0.7.0、esp_audio_codec 2.6.0→2.6.2、
mdns 1.11.3→1.12.0、m5gfx 0.2.26→0.2.28も変わった。
このbuildの資源差をesp-sr上限修正だけの効果とは扱わない。
WebSocket比較は両側で元の同一lockを使って成功したため、本PRへのbuild依存はない。

## その他のv0.12.0差分の扱い

| upstream commit | 内容 | 今回の扱い |
|---|---|---|
| a5064c98 | esp-sr 2.4.x上限 | 採用 |
| 5db08fb7 | default_face描画順修正 | 採用候補、別レビュー |
| 38bfa531 | LT status API | 保留、対象外 |
| 70b9bebf | LT資料 | 保留、対象外 |
| f5f4e53b | dance engine | 保留、対象外 |
| 6397271b | mode UI / BLE CLI | 保留、対象外 |
| d1c91fba | ESP-NOW sender | 保留、対象外 |

実機、配布、release、Pagesは未実施。後続の解決で実versionが変わる場合もlockを再採録し、
新しい成果物としてレビューする。
