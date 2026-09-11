# Web Flasher配布bundleの出所と復元

## 目的

`docs/esptool.js`を、同じversionの公式npm配布物から復元する。
現在のファイルは`esptool-js@0.6.0`の`package/bundle.js`と全bytes一致する。
2026-09-11に公式tarballのintegrity、bundle、upstream tagを再確認した。
version、取得URL、SHA-256、tag/commitは
[provenance.json](../tools/esptool-js/provenance.json)を唯一の照合設定とする。

これは配布bundleの一致確認であり、sourceからの再buildや実機flashの確認ではない。
別用途の`tools/remote-flasher/`が持つ依存versionとは分けて扱う。

## 準備

Python 3、HTTPSで取得できる環境、空の作業directoryを用意する。
Node/npm/BunのインストールやUSB接続は不要。repositoryのrootから実行する。
[第三者ライセンス](../THIRD_PARTY_NOTICES.md)も保持する。

## 操作

次の例は新規directoryへ公式配布物を取得し、検証済みbundleを新しいfileへ復元する。
既存のtracked fileは書き換えない。

```sh
work=$(mktemp -d)
python3 - "$work/package.tgz" <<'PY'
import json, pathlib, sys, urllib.request
manifest = json.loads(pathlib.Path('tools/esptool-js/provenance.json').read_text())
with urllib.request.urlopen(manifest['package_url'], timeout=60) as response:
    pathlib.Path(sys.argv[1]).write_bytes(response.read())
PY
python3 tools/esptool-js/verify.py "$work/package.tgz" --output "$work/esptool.js"
cmp docs/esptool.js "$work/esptool.js"
```

## 確認結果

検証scriptと`cmp`がともにexit 0なら、取得archive・抽出bundle・tracked fileの
一致を確認できた。2026-09-11の照合結果は217,616 bytesで一致。
[npm配布metadata](https://registry.npmjs.org/esptool-js/0.6.0)と
[upstream tag](https://github.com/espressif/esptool-js/tree/v0.6.0)が出所である。
`pako`のbannerだけからesptool-jsのversionを判断しない。

## 失敗時の行動

hash不一致、memberの欠落、既存出力fileがある場合は停止する。
`latest`や別versionに置換せず、URL・version・実hash・exit結果を記録してレビューする。
検証失敗を理由にtracked bundleや過去の照合記録を上書きしない。

## 終了と保存

取得archive、manifest、実行結果を作業記録へ保存する。
原本や巨大な配布archiveはGitへ追加しない。今回変更するのは出所文書と照合手段だけで、
library versionとtracked bundle bytesは保持する。
source再build、ブラウザでのflash、実機接続・検出・終了・再接続は未実施。
