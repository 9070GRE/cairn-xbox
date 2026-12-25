[English](README.md) | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | **日本語**

# CAIRNX

[![Galaxy A15 で実機検証済み](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#テスト環境)
[![低スペック Android 向け](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#現在できること)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#現在できること)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#対応言語)
[![Status: Phase 15 · v0.5.0-dev](https://img.shields.io/badge/status-phase%2015%20%C2%B7%20v0.5.0--dev-yellow)](#現在できること)

CAIRNX（ネイティブコアと CLI は `cairn` の名前を維持）は、**低スペックな Android スマートフォン**向けに作られた**初代 Xbox（2001）**エミュレーターの実験的プロジェクトです。RAM が少なく CPU も控えめで専用エミュレーション機器を持たない端末を想定しています。PPSSPP 風のダーク UI、軽量なゲームライブラリ、シンプルな APK インストール、4 言語（English・한국어・简体中文・日本語）対応、アプリケーション ID は `org.cairn.xbox` です。

> **現在の状態:** フェーズ 15 実装済み（`v0.5.0-dev` プレリリース系列）。フェーズ 14 は実在する外部ビルドの **nxdk** `samples/triangle` 3D 突破です——RGB グラウデッド三角形が、ゲスト自身がアップロードした頂点プログラム・変換定数・頂点配列・`DRAW_ARRAYS` パケットだけで描画され、Galaxy A15 実機で確認しました。フェーズ 15 はその実機ログから見えた課題を解決します：**GPU IRQ/DPC の連続ログ抑制とログ上限**、**ラスタライザーのホットパス高速化**、**NV2A レジスタコンバイナーの基礎**（nxdk pbkit サンプルが実際に設定する状態）。

## フェーズ 15 の新機能

- **連続ログの抑制**（`KernelHle::throttleRepeatLog`）：実機ログを埋め尽くしていたイベント——`[HLE] GPU IRQ -> ISR`、`[HLE] GPU IRQ -> DPC`、`[HLE] KeInsertQueueDpc`、`[HLE] NtPulseEvent`、`[HLE] NtWaitForSingleObject ... blocked on event (idle)`——は、種類ごとに最初の **3 回**だけそのまま記録します。それ以降は回数だけを数え、**100 回**畳まれるごとに要約 1 行を追加します：
  `[HLE] GPU IRQ/DPC summary: isr=N dpc=N queued=N pulse=N waits=N`（セッション終了時にも残りを 1 回要約）。
  実際の `nxdk` `triangle.xbe` 80,000,000 ステップ：セッションログは **2,048 行以上 → 82 行**に減少（実機から貼られた 2,050 行のログも同じ仕組みで約 82 行、約 96% 減）、IRQ/DPC 回数（896 ISR / 896 DPC）は変わりません。
- **ログのリング上限**：`KernelHle` は最新 400 行だけを保持（最も古い行から破棄、`droppedLogs` が破棄数、シーケンス番号で `drainNewLogs()` が正確に動作）。Android JNI のセッションログは新しい `SessionLogBuffer`（`include/cairn/session_log.hpp`）を使い、400 行上限と `[SESSION] showing latest 399 log lines (N older lines trimmed)` のヘッダーを保ちます——長時間の実行でもログが無限に増えません。
- **ラスタライザーのホットパス**（`nv2a_pgraph.cpp`、`guest_memory.cpp`、`nv2a.cpp`）：`GuestMemory::ramWritePointer()/ramReadPointer()/notifyRamWrite()` を追加、`drawTriangle` は三角形ごとにゲストサーフェスへのポインターを 1 回だけ解決しピクセルごとの深度・カラーマスク・書き込みをインライン化、`CLEAR_SURFACE` は行単位の塗りつぶし、`clearGuestColor` は行バッファを 1 本再利用、`flushToFramebuffer` は通常 RAM なら `memcpy` 1 回でスキャンアウトをコピー。
- **ホストベンチマーク**（x86-64 デスクトップ、`triangle.xbe` 80,000,000 ステップ、ブロックキャッシュ ON、3 回の中央値——スマホでの測定値ではありません）：

  | ビルド | 総時間 | ステップ時間 | 速度 | フレームバッファ FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | フェーズ 14（`ac29d9b`） | 4,366.1 ms | 4,269.9 ms | 18.59 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | フェーズ 15 | **3,418.3 ms** | **3,313.3 ms** | **24.14 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  → フレームバッファ・RAM・EIP/レジスター・PGRAPH 統計がビット単位で同一のまま、**総時間 −21.7% / 秒間ステップ +29.8%**。ブロックキャッシュ ON/OFF もビット同一（同じハッシュ、ログ 82 行、ログハッシュ `0xCD92A07162DC2D04`）。
- **NV2A レジスタコンバイナーの基礎**（`src/nv2a_combiner.cpp`）：NV097 `SET_COMBINER_COLOR_ICW` / `ALPHA_ICW` / `COLOR_OCW` / `ALPHA_OCW`（各 8 ステージ）、`SET_COMBINER_FACTOR0`/`FACTOR1`、`SET_COMBINER_CONTROL`、`SET_COMBINER_SPECULAR_FOG_CW0`/`CW1`（最終コンバイナー）、`SET_SPECULAR_FOG_FACTOR`、`SET_SHADER_STAGE_PROGRAM`、`SET_SHADER_OTHER_STAGE_INPUT` を解釈・保存します。`runRegisterCombiner()` は NV_register_combiners モデル（xemu `psh.c` の意味論）を評価します：一般ステージの A×B（RGB はドット積も可）、C×D、加算または `r0.a` によるマックス、入出力マッピング、±1 クランプ、blue→alpha を含む AB/CD/SUM 出力先、最終コンバイナー `rgb = D + mix(C, B, A)`、`a = G`（`V1R0_SUM`、`EF_PROD` 対応）。実 nxdk `triangle.xbe` が設定する pbkit 既定状態（ゼロの破棄ステージ 1 つ + V0 をそのまま通す最終コンバイナー）はディフューズのパススルーとして判定し、高速パスで処理します。
- **テスト**：`cairn_tests` の **5,193 チェック**合格（既存 4,671 + ログ抑制・リング・`SessionLogBuffer`・レジスタコンバイナーの新規 522）。

## テスト環境

| 項目 | 内容 |
|---|---|
| 端末 | Samsung Galaxy A15（SM-A155N） |
| SoC | MediaTek Helio G99（2× Cortex-A76 + 6× Cortex-A55） |
| RAM | 6 GB |
| Android | Android 17 · One UI 9 |
| 実 nxdk `samples/triangle`（`triangle.xbe`） | Galaxy A15 で RGB グラウデッド三角形 + 濃紺の背景 + `TRIANGLE DEMO / FRAMES: …` の文字を描画（スクリーンショット `downloads/CAIRNX-nxdk-triangle-first-boot.png`、640×480、ピクセル確認：左下 `(244,5,6)` 赤・頂点 `(5,244,6)` 緑・右下 `(5,5,245)` 青・背景 `(16,16,96)`）——ハードコーディングなし：頂点プログラム・変換定数・頂点配列・`DRAW_ARRAYS` はすべてゲストバイナリ由来 |
| 実 nxdk `samples/hello`（`hello.xbe`） | CRT + ゲストスレッド + `XVideoSetMode` + `debugPrint` で `Hello nxdk!` を 23 行描画（スクリーンショット `downloads/CAIRNX-nxdk-hello-first-boot.png`） |
| 自作デモ | `CAIRNX-Hello-Test`、`CAIRNX-ColorBar-Test`、`CAIRNX-NV2A-Demo`、`CAIRNX-VFS-Demo.xiso`、`CAIRNX-3D-Demo`、`CAIRNX-Audio-Demo`、`CAIRNX-Bench-Demo`、`CAIRNX-CRT-Demo`、`CAIRNX-SEH-TEB-Demo`、`CAIRNX-C-Homebrew-Demo`（リリースに載せた自作アセット 10 種、すべて合成テストイメージ） |
| CI | GitHub Actions `desktop-core`（5,193 チェック）+ `android-apk` が `main` で成功 |
| APK 検証 | zip 整合性、`arm64-v8a` + `armeabi-v7a` ネイティブライブラリの **JNI シンボル 22/22**、4 ロケール（EN/KO/ZH/JA）、ランチャーアイコン 13 種 |

> 外部ビルドの nxdk バイナリはテスト入力としてのみ使い、本リポジトリやリリースには再配布しません。

## ダウンロードとインストール

ビルド済みの debug APK は [Releases ページ](https://github.com/9070GRE/cairn-xbox/releases) にあります。

**現在のプレリリース：** [`v0.5.0-dev` — CAIRNX-v0.5.0-dev-debug.apk](https://github.com/9070GRE/cairn-xbox/releases/tag/v0.5.0-dev)（Phase 14 · Real nxdk 3D Triangle Verified Build）。

1. Android スマホでリリースページを開き **`CAIRNX-v0.5.0-dev-debug.apk`** をダウンロードします。
2. 通知シェードまたはファイルマネージャーからダウンロードしたファイルをタップしてインストールを開始します。
3. Android がインストールを拒否したら、使ったブラウザー／ファイルマネージャーに **不明なアプリのインストール** を許可し、APK をもう一度タップします。
4. 以前の CAIRNX が入っている場合は上書きインストールを先に試してください。開発ビルドは CI 間で変わり得る使い捨ての debug キーで署名されるため、Android が **「アプリがインストールされていません」** と表示したら旧 CAIRNX をアンインストールしてから入れ直します。
5. CAIRNX を開き **＋ Add game file** で同梱のテスト `.xbe` / `.xiso` ファイル（または権利のある自分のファイル——自分でビルドした nxdk サンプルなど）を選び、**▶ Run** を押します。

> [!NOTE]
> リリースビルドは Play Store 向けではない debug 署名の開発 APK です（`minSdk` 26、`targetSdk` 37）。Xbox ファームウェア・BIOS・ゲームファイルは含まれません——アプリ内のファイルピッカーで権利のある `.xbe` / `.xiso` ファイルを指定してください。

## 現在できること（フェーズ 0〜15）

- **ライブラリと検査** — PPSSPP 風のダークなゲームカード、永続 URI 権限を使う SAF ファイルピッカー、`.xbe` / `.xiso` メタデータ検査、最近のファイル、4 言語 UI。
- **XBE ローダーと 32 ビット x86 インタープリター** — 64 MiB ゲスト RAM、カーネルサンクのパッチ、ModR/M + SIB、ALU/フラグ、文字列命令、x87 FPU サブセット、SSE（MOVSS/UPS/APS、ADD/SUB/MUL/DIV、SQRT/RSQ/RCP、MIN/MAX、UCOMISS、CVT*、SHUFPS、UNPCK*、LDMXCSR/STMXCSR、フェンス）、x86 基本ブロックデコードキャッシュ（4,096 スロット、自己書き換えコード対応、ON/OFF トグル）、`PerfStats`。
- **BIOS なしの xboxkrnl HLE** — メモリ／プール／連続メモリ割り当て（`0x80000000` カーネル VA 別名を含む）、イベント／ミュータント／セマフォ、タイマー、協調的ゲストスレッド（`PsCreateSystemThreadEx`、`NtWaitForSingleObject`、`PsTerminateSystemThread`）、ゲスト ISR/DPC 戻りトランポリンを使う DPC／割り込み配送、ファイル I/O + `.xiso` `D:` / メモリ `T:` / `U:` VFS とホスト保存（`HostSaveStore`）、CRNS v2/v3 セーブステート、実 xboxkrnl エクスポート約 100 種。
- **表示と入力** — 30 fps `SurfaceView` ループ、3 層コントローラースタック（仮想タッチパッド、物理 USB/Bluetooth パッド、共通ネイティブバックエンド）、実行ログ付きクイックメニュー、ビデオ／オーディオ／画質設定（0.5x 240p〜2.25x 1080p、16:9、フレームスキップ／補間、Nearest/Bilinear/Sharpen）。
- **NV2A グラフィックス** — 2D MMIO フレームバッファ（`PCRTC_START`）、PFIFO DMA プッシャー（PRAMIN/RAMHT/DMA コンテキスト、jump/call/return）、PGRAPH レジスタウィンドウ + `FIRE_INTERRUPT` トラップ、NV2A 頂点プログラム（VP）インタープリター、NV097 変換／定数／配列ドロー方法、**レジスタコンバイナーの基礎**、Z バッファ・テクスチャ 0・カリング・裏面カリング・ゲストサーフェス書き戻し付きの 640×480 ソフトウェアラスタライザー。
- **オーディオ** — 48 kHz ステレオ 16 ビットのリングバッファ、`CairnAudioSubmit`/`CairnAudioTone` HLE フック、Android `AudioTrack` ストリーム。
- **Android アプリ** — `CAIRNX` の名前、ランチャーアイコン、4 言語、22 個の JNI シンボル、永続セーブとゲーム別設定プロファイル。

## ソースからビルド・テスト

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 5,193 チェック
./build/cairn --inspect my.xbe
./build/cairn --run my.xbe --max-steps 20000000
```

Android debug APK は GitHub Actions（`desktop-core` + `android-apk`）でビルドされ、ワークフローファイルはリポジトリの所有者が管理します。

## 対応言語

アプリ UI は端末の言語に従います：**English · 한국어 · 简体中文 · 日本語**。この README もページ上部のリンクから同じ 4 言語で読めます。

## 正直な制限

- **市販の Xbox ゲームは起動しません。** ゲーム互換性・速度・完全起動は一切主張しません。
- VP インタープリターは分岐／マクロ呼び出し／コンテキスト書き込みなし、頂点配列は `F`/`S32K` のみ、ジオメトリッククリッピングなし。
- レジスタコンバイナーはピクセル単位の CPU 評価器（シェーダーコンパイル／キャッシュなし）：テクスチャスロット 0（`t0`）のみサンプリングし `t1`〜`t3` は `PS_TEXTUREMODES_NONE` のまま、`v1`（スペキュラー）は 0、ブレンド／アルファテスト／ステンシル／フォグのステージは未実装です。
- 深度／ステンシルはホストサーフェスのみでゲスト zeta メモリには書き込まず、GPU 状態とゲストスレッドは CRNS セーブステートに含まれません。
- ハードウェアドローコールや ARM64 JIT はありません——`BasicBlockCache` はインタープリター上の事前デコードブロックキャッシュで、出力は 32 ビットソフトウェアフレームバッファを通ります。
- オーディオは CAIRNX 独自のパイプラインだけで、実 MCPX APU DSP・AC'97・DirectSound はエミュレーションしていません。FATX ハードディスクスタックも未実装です。
- フェーズ 15 の高速化数値は **x86-64 デスクトップホストで `triangle.xbe` を計測した値**で、スマホでの測定値ではありません。

## 法的表記

CAIRNX には Xbox ファームウェア、BIOS、ゲームイメージ、アセット、独自 SDK ファイルは含まれていません。検証に使った nxdk サンプルバイナリは第三者によるオープンソースビルドで、ここでは再配布しません。権利のあるソフトウェアだけを使ってください。本プロジェクトは Microsoft とは無関係で、Xbox は Microsoft の商標です。

プロジェクトのソース・アーキテクチャ資料・ロードマップ：https://github.com/9070GRE/cairn-xbox
