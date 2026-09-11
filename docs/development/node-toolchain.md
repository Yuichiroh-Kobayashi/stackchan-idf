# Node環境と生成物比較

## 目的

Related to #5。Nodeはavatar DSL、HTML injector、WASMの前処理に使う。
exact versionの設定元は [`tools/build-env/node-toolchain.json`](../../tools/build-env/node-toolchain.json)。
Linux x64で確認した用途だけを `qualified_uses` に記録する。

## 準備

Python 3.12、gpgv、公式配布先への接続を用意する。WASMはDockerとEmscriptenが別途必要。
新しい専用worktreeで以下を実行する。既存のruntimeを上書きせず、親shellのPATHも変更しない。

```bash
python3 tools/build-env/node.py install
python3 tools/build-env/node.py check
```

installerは公式release keyringの固定SHA、gpgvで検証した署名付きchecksum、archive SHAを照合する。
keyringが更新されて照合に失敗した場合は、新しい検証入力のレビューが必要。検証を省略しない。

## 操作

```bash
python3 tools/build-env/node.py exec -- node tools/avatar_dsl/test/smoke.mjs
python3 tools/build-env/node.py exec -- node tools/avatar_dsl/test/round_trip.mjs
python3 tools/build-env/node.py exec -- bash wasm/build.sh
```

FirmwareはESP-IDFを有効にした専用shellから `python3 tools/build-env/node.py exec -- make build BOARD=atoms3r`
で実行する。既存buildのCMake cacheには別Nodeの絶対pathが残り得るため、新しいbuild先を使う。
CMakeは選択したNode実行ファイルと設定JSONも生成依存に含める。
Pages用HTMLのローカル生成にも同じ `exec -- node tools/avatar_dsl/inject.mjs` を使う。
HOST CI、Pagesとrelease workflowのNode呼出しをこの設定に接続した。
今回実行したのはローカル生成とHOST試験であり、Pages/release workflowは起動していない。

## 確認結果

2026-09-11、source `e9a7a848a9b546b980b7009d2816485f1ad5133e` を両runtimeで各2回、
独立した新規出力先へ展開した。Ubuntu 24.04 / Linux x64、Python 3.12.3、ESP-IDF v5.5.4、
Xtensa 14.2.0_20260121、同じEmscripten 3.1.74 imageを使用した。

| 比較 | 基準 | 候補 | 結果 |
|---|---|---|---|
| Node / npm | 24.18.1 / 11.16.0 | 24.21.0 / 11.19.0 | 実行前採録 |
| DSL smoke / round-trip | 2回 exit 0 | 2回 exit 0 | PASS |
| 全3 preset、injector HTML | 2回 | 2回 | 全byte一致 |
| Firmware埋込み | IDF埋込みASM → Xtensa object | 同条件 | payload、終端、長さ一致 |
| WASM / Pages用asset | 2回 | 2回 | 全byte一致 |

[比較JSON](node-comparison-2026-09-11.json) に12出力の長さとSHAを記録した。
埋込みはIDFの `data_file_embed_asm.cmake`、Xtensa GCC、objcopyで `.rodata.embedded` を検査した。
Firmware全体を両Nodeで再linkした比較、ブラウザ実行、Windows-native、物理通信clientは未実施。
別OSのbinary一致や実機動作の保証には転用しない。
最初の比較scriptはinjector入力pathの誤りで停止した。製品sourceを変えず入力を訂正し、
新しい出力先で4試行を完了した。失敗試行をPASSへ書き換えていない。

## 失敗時の行動

version/署名/checksum不一致は採用しない。生成物差分はsource、Python、Emscripten、
圧縮設定、日時を揃えてから調べる。npm package追加やglobal環境更新は不要。
[Viewer #16](https://github.com/Yuichiroh-Kobayashi/Device-to-Browser-Viewer/issues/16)
では同じNode候補のbuilder用途が保留であり、この結果を転用しない。

## 終了と保存

source commit、runtime実測値、他toolchain、入力と出力SHA、commandとexitを保存する。
生成物とruntimeはGitに加えない。公開・配布・実機書込みはこの比較の実行範囲に含めない。
