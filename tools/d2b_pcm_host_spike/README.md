# d2b_pcm_host_spike — D2B `pcm-audio` v0.1 ワイヤ契約スパイク (ホスト専用)

ESP-IDF / 実機なしで動く、D2B (`Device-to-Browser-Data-Streaming`)
`pcm-audio` v0.1 プロファイルのワイヤ契約を固定するための **ホスト専用**
Python ライブラリ + テストスイート。将来ファームウェア側でマイク音声を
D2B 経由でブラウザへストリーミングする実装が満たすべき契約を、実行可能な
形で先に固定しておくのが目的。**実機オーディオ キャプチャの実装ではない**
し、ESP-IDF タイマ API の選定でもない。`anchor_timestamp_us` を含む
すべてのタイムスタンプは呼び出し側が渡す値 (将来のファームウェア層が
供給する想定) であり、このパッケージ自身はどんな実クロックも読まない。

## 言語選択

Python 3 標準ライブラリのみ (`struct` / `json` / `fractions` / `re` /
`dataclasses`)。追加依存なし。理由:

- オラクル (`Device-to-Browser-Data-Streaming` リポジトリ) 自体の検証
  ツール (`tools/generate_test_vectors.py` / `validate_test_vectors.py`)
  と `schemas/*.schema.json` / `test-vectors/*.json` が Python 製かつ
  標準ライブラリのみで書かれているため、同じ言語で書くとオラクルの
  スキーマ・テストベクタ・検証ツールをそのままクロスチェックに使える。
- `jsonschema` パッケージはこの環境に未インストールで、ホスト専用スパイク
  1 本のために新しい pin 付き依存ファイルをリポジトリに追加したくない
  ため、`d2b_pcm/schema_check.py` に Draft 2020-12 の必要最小限のサブ
  セット (`$ref` / `oneOf` / `type` / `const` / `enum` / `required` /
  `properties` / `additionalProperties` / `pattern` / `min*`/`max*`) だけ
  を実装している。

## 構成

```
d2b_pcm/
  frame.py           # 11.1: 32B envelope + PCM payload の pack/parse (構造チェックのみ)
  timing.py           # 11.2: anchor + 有理数タイミング式、STREAM_END の別ルール
  gap_policy.py        # 11.3: cause flag / DISCONTINUITY / gap ポリシー
  pcm_session.py       # 11.3/11.4: stream_id 単位のフレーム連続性
  control_session.py   # 11.4: hello〜stream_stopped の状態機械
  schema_check.py       # JSON Schema 2020-12 サブセット (jsonschema 代替)
tests/
  oracle.py                        # $D2B_ORACLE 読み込みヘルパ (read-only)
  test_frame_roundtrip.py          # 11.1: 往復ロスレス性
  test_timing.py                    # 11.2: anchor 式 + ドリフト検出
  test_gap_policy.py                # 11.3: gap ポリシー + 「推測 gap API」不在の確認
  test_pcm_session.py               # セッション横断の連続性ネガティブテスト
  test_control_session.py           # 11.4 状態機械 + Close メッセージ不在の確認
  test_required_negative_checklist.py  # タスク指定ネガティブテストの直接対応
  test_oracle_vectors.py            # オラクルの公式ベクタ/スキーマ/検証ツールとの突合
  test_public_status_r1.py          # (SHOULD, 任意) Public Status R1
```

## 実行

```sh
export D2B_ORACLE=/path/to/Device-to-Browser-Data-Streaming
cd tools/d2b_pcm_host_spike
python3 -m unittest discover -s tests -t . -v
```

`D2B_ORACLE` を export しない場合、`tests/oracle.py` はこのスパイクの
開発・検証時に使ったパス
(`/home/user/yuichiroh-kobayashi/device-to-browser-data-streaming`) に
フォールバックする。オラクル リポジトリは読み取り専用の参照であり、
このリポジトリには一切コピーしない (ドキュメント・スキーマ・テスト
ベクタ・ツール、いずれも)。

## 境界

- `main/`、`components/` 以下の実行時ソース、`sdkconfig*`、
  `partitions*.csv`、`Kconfig*`、`patches/`、`.gitmodules`、submodule は
  一切変更しない。
- `idf.py` は実行しない。ESP-IDF ビルドはトリガしない。
- D2B のソース・スキーマ・テストベクタはこのリポジトリにコピーしない。
  参照は常に `$D2B_ORACLE` 経由。
- 実クロック API 決定はしない。`anchor_timestamp_us` を含むすべての
  タイムスタンプは呼び出し側供給。
