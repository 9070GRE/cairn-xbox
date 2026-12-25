[English](README.md) | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | **日本語**

# CAIRNX

[![Galaxy A15 で実機検証済み](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#テスト環境)
[![低スペック Android 向け](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#現在できること)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#現在できること)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#対応言語)
[![Status: Phase 16](https://img.shields.io/badge/status-phase%2016-green)](#現在できること)

CAIRNX（ネイティブコアと CLI は `cairn` の名前を維持）は、**低スペックな Android スマートフォン**向けに作られた**初代 Xbox（2001）**エミュレーターの実験的プロジェクトです。RAM が少なく CPU も控えめで専用エミュレーション機器を持たない端末を想定しています。PPSSPP 風のダーク UI、軽量なゲームライブラリ、シンプルな APK インストール、4 言語（English・한국어・简体中文・日本語）対応、アプリケーション ID は `org.cairn.xbox` です。

> **現在の状態:** フェーズ 16 実装済み。フェーズ 14 は外部ビルドの **nxdk** `samples/triangle` 3D 突破（Galaxy A15 実機で確認）、フェーズ 15 は GPU IRQ/DPC の連続ログ抑制・ログ上限・ラスタライザーのホットパス高速化・NV2A レジスタコンバイナーの基礎を追加しました。フェーズ 16 はフェーズ 15 でスマホが遅くなった原因（Android debug APK のネイティブライブラリが最適化なしでビルドされていた → Android ターゲットに **`-O2`** を強制）を修正し、**本物の Early-Z**、**コンバイナー判定キャッシュ**、整列されたゲスト書き込み、整理したプレゼント／フィルターの高速パス、そして実在の **OpenGL ES 3.0 GPU プレゼンター**（テクスチャ転送・スケーリング・4:3/16:9 比率・Nearest/Bilinear/Sharpen フィルター・フレーム補間を GLSL ES 3.00 シェーダーで GPU 処理、失敗時は自動でソフトウェアへフォールバック）を追加します。

## フェーズ 16 の新機能

- **フェーズ 15 でスマホが遅くなった根本原因：Android debug APK のネイティブコードが最適化なしでビルドされていた。** フェーズ 15 APK の `arm64-v8a` `libcairn_android.so` には最適化なしの `-O0` 呼び出しパターンがありました——`rasterizeCombinedTriangle` 1,013 命令 / 43 回の `BL`、`registerCombinerIsDiffusePassthrough` 11 回の `BL`（最適化した ARM64 ビルドは約 610 命令 / 7 回の `BL`、71 命令 / 0 回の `BL`）——一方、ホストのベンチマークだけが `-O2` でコンパイルされていました。`CMakeLists.txt` は Android の `cairn_core` / `cairn_android` ターゲットに **`-O2`** を強制します。同じ `triangle.xbe` 80,000,000 ステップでのホスト代理計測：非最適化ビルド **58,216 ms → 3,355 ms**（約 17 倍）、フレームバッファ／RAM ハッシュはビット一致。
- **本物の Early-Z**（`src/nv2a_combiner.cpp`、`src/nv2a_pgraph.cpp`）：深度テスト（通過時の深度書き込みを含む）を、ディフューズ補間・テクスチャサンプリング・レジスタコンバイナー評価・`floatToByte` の**前**に実行します。遮蔽されたピクセルはシェーディング処理をすべて省略し、Z は深度テストが有効なときだけ補間します。出力はビット一致のままです。
- **コンバイナー判定キャッシュ**：`registerCombinerEnabled()` / `registerCombinerIsDiffusePassthrough()` は、三角形ごとに 8 ステージを再走査する代わりに、`processMethod()` や `reset()` でコンバイナーレジスタが書き換わったとき（ダーティフラグ）だけ再計算します。
- **ホットループの整理**：行ごとの色／深度／ゲストポインターのローカル化、不変値の外提、アルファ変換の削除（出力アルファは常に 0xFF）、ゲスト色サーフェスへはピクセルごとの `std::memcpy` ではなく整列された 32 ビット書き込み（未整列の行は memcpy フォールバック）。
- **プレゼント経路の整理**：スキャンアウトが 640×480 のとき `Nv2a2D::flushToFramebuffer()` は XRGB8888→不透明 ARGB 変換を表示フレームバッファへ直接書きます（1 パス、scratch コピーなし）。`Framebuffer::presentGuestBuffer()` / `copyScaledTo()` / `copyScaledToFiltered()` は 1:1 コピーを高速パスにし、ピクセルごとの 64 ビット除算の代わりに列マッピングを事前計算します（出力ビット一致）。
- **OpenGL ES 3.0 GPU プレゼンター**（`GlesPresenter.java`、`PlayerActivity`、`NativeBridge.nativeRenderSourceFrame`）：レンダラー設定が **OpenGL ES 3.0** のとき、640×480 フレームを JNI で direct `ByteBuffer` に取り込み、`glTexSubImage2D` でアップロードし、GLSL ES 3.00 シェーダーで **スケーリング、4:3 / 16:9 比率合わせ、Nearest / Bilinear / Sharpen フィルター、50:50 フレーム補間を GPU で**処理します。既存の `SurfaceView` に EGL + GLES 3.0 コンテキストを作成し、Vulkan / OpenGL ES 2.0 選択時や EGL/GLES の初期化・描画失敗時は既存のソフトウェア `SurfaceView` / `Canvas` プレゼンターへ自動フォールバックします（GL/EGL の処理はすべて例外を捕まえクラッシュしません）。正直な範囲：**プレゼントのみ加速**——x86 インタープリターと NV2A PGRAPH ラスタライザー（ドローコール、頂点プログラム、コンバイナー）は引き続き CPU 上で動き、ゲストの 3D ドローコールはまだ GLES に渡していません。
- **ホストベンチマーク**（x86-64 デスクトップ、`triangle.xbe` 80,000,000 ステップ、ブロックキャッシュ ON、3 回の中央値——スマホの測定値ではありません）：

  | ビルド | 全体時間 | ステップ時間 | 速度 | フレームバッファ FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | フェーズ 15（`0d6cb82`） | 3,389.9 ms | 3,389.9 ms | 23.60 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | フェーズ 16 | **3,365.5 ms** | **3,365.5 ms** | **23.77 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  `-O2` ではコンパイラーがピクセルごとの外提をすでにほとんど済ませているため、デスクトップの差は小さいです（別の交互計測：3,459.1 → 3,355.4 ms、−3.0%）。ブロックキャッシュ ON/OFF はビット一致のまま（同じハッシュ、同じ 82 行ログ、ログハッシュ `0xCD92A07162DC2D04`）。フェーズ 16 の大きな利得は上記の Android `-O2` ビルドと、スマホの CPU から毎フレームのスケール／フィルター／Bitmap／Canvas 処理を肩代わりする GPU プレゼンターです。
- **テスト**：`cairn_tests` の **5,391 チェック**合格（既存 5,193 + Early-Z・コンバイナーキャッシュ・整列／未整列ゲスト書き込み・プレゼント／フィルター高速パス・flush 補間の新規 198）。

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
| CI | GitHub Actions `desktop-core`（5,391 チェック）+ `android-apk` が `main` で成功 |
| APK 検証 | zip 整合性、`arm64-v8a` + `armeabi-v7a` ネイティブライブラリの **JNI シンボル 23/23**、4 ロケール（EN/KO/ZH/JA）、ランチャーアイコン 13 種 |

> 外部ビルドの nxdk バイナリはテスト入力としてのみ使い、本リポジトリやリリースには再配布しません。

## ダウンロードとインストール

ビルド済みの debug APK は [Releases ページ](https://github.com/9070GRE/cairn-xbox/releases) にあります。

**現在のプレリリース：** [`v0.5.0-dev` — CAIRNX-v0.5.0-dev-debug.apk](https://github.com/9070GRE/cairn-xbox/releases/tag/v0.5.0-dev)（Phase 14 · Real nxdk 3D Triangle Verified Build）。最新のフェーズ 16 debug APK は新しいリリースまで最新の `Build` GitHub Actions 実行（`android-apk` → `app-debug.apk`）に添付されています。

1. Android スマホでリリースページを開き **`CAIRNX-v0.5.0-dev-debug.apk`** をダウンロードします。
2. 通知シェードまたはファイルマネージャーからダウンロードしたファイルをタップしてインストールを開始します。
3. Android がインストールを拒否したら、使ったブラウザー／ファイルマネージャーに **不明なアプリのインストール** を許可し、APK をもう一度タップします。
4. 以前の CAIRNX が入っている場合は上書きインストールを先に試してください。開発ビルドは CI 間で変わり得る使い捨ての debug キーで署名されるため、Android が **「アプリがインストールされていません」** と表示したら旧 CAIRNX をアンインストールしてから入れ直します。
5. CAIRNX を開き **＋ Add game file** で同梱のテスト `.xbe` / `.xiso` ファイル（または権利のある自分のファイル——自分でビルドした nxdk サンプルなど）を選び、**▶ Run** を押します。

> [!NOTE]
> リリースビルドは Play Store 向けではない debug 署名の開発 APK です（`minSdk` 26、`targetSdk` 37）。Xbox ファームウェア・BIOS・ゲームファイルは含まれません——アプリ内のファイルピッカーで権利のある `.xbe` / `.xiso` ファイルを指定してください。

## 現在できること（フェーズ 0〜16）

- **ライブラリと検査** — PPSSPP 風のダークなゲームカード、永続 URI 権限を使う SAF ファイルピッカー、`.xbe` / `.xiso` メタデータ検査、最近のファイル、4 言語 UI。
- **XBE ローダーと 32 ビット x86 インタープリター** — 64 MiB ゲスト RAM、カーネルサンクのパッチ、ModR/M + SIB、ALU/フラグ、文字列命令、x87 FPU サブセット、SSE（MOVSS/UPS/APS、ADD/SUB/MUL/DIV、SQRT/RSQ/RCP、MIN/MAX、UCOMISS、CVT*、SHUFPS、UNPCK*、LDMXCSR/STMXCSR、フェンス）、x86 基本ブロックデコードキャッシュ（4,096 スロット、自己書き換えコード対応、ON/OFF トグル）、`PerfStats`。
- **BIOS なしの xboxkrnl HLE** — メモリ／プール／連続メモリ割り当て（`0x80000000` カーネル VA 別名を含む）、イベント／ミュータント／セマフォ、タイマー、協調的ゲストスレッド（`PsCreateSystemThreadEx`、`NtWaitForSingleObject`、`PsTerminateSystemThread`）、ゲスト ISR/DPC 戻りトランポリンを使う DPC／割り込み配送、ファイル I/O + `.xiso` `D:` / メモリ `T:` / `U:` VFS とホスト保存（`HostSaveStore`）、CRNS v2/v3 セーブステート、実 xboxkrnl エクスポート約 100 種。
- **表示と入力** — 30 fps レンダーループ；640×480 フレーム用の **OpenGL ES 3.0 GPU プレゼンター**（テクスチャ転送・スケーリング・4:3/16:9・Nearest/Bilinear/Sharpen・フレーム補間を GLSL ES 3.00 シェーダーで）と自動のソフトウェア `SurfaceView`/`Canvas` フォールバック；3 層コントローラースタック（仮想タッチパッド、物理 USB/Bluetooth パッド、共通ネイティブバックエンド）、実行ログ付きクイックメニュー、ビデオ／オーディオ／画質設定（0.5x 240p〜2.25x 1080p、16:9、フレームスキップ／補間、Nearest/Bilinear/Sharpen）。
- **NV2A グラフィックス** — 2D MMIO フレームバッファ（`PCRTC_START`）、PFIFO DMA プッシャー（PRAMIN/RAMHT/DMA コンテキスト、jump/call/return）、PGRAPH レジスタウィンドウ + `FIRE_INTERRUPT` トラップ、NV2A 頂点プログラム（VP）インタープリター、NV097 変換／定数／配列ドロー方法、**レジスタコンバイナーの基礎**、Z バッファ・テクスチャ 0・カリング・裏面カリング・ゲストサーフェス書き戻し付きの 640×480 ソフトウェアラスタライザー。
- **オーディオ** — 48 kHz ステレオ 16 ビットのリングバッファ、`CairnAudioSubmit`/`CairnAudioTone` HLE フック、Android `AudioTrack` ストリーム。
- **Android アプリ** — `CAIRNX` の名前、ランチャーアイコン、4 言語、23 個の JNI シンボル、永続セーブとゲーム別設定プロファイル；Android ネイティブライブラリは `-O2` でビルド。

## ソースからビルド・テスト

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 5,391 チェック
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
- NV2A のハードウェアドローコールや ARM64 JIT はありません——`BasicBlockCache` はインタープリター上の事前デコードブロックキャッシュで、NV2A PGRAPH ラスタライザーは引き続き 640×480 の CPU ソフトウェアラスタライザーであり、GLES 3.0 はプレゼント（テクスチャ転送・スケーリング・フィルター・フレーム補間）のみを加速します。
- オーディオは CAIRNX 独自のパイプラインだけで、実 MCPX APU DSP・AC'97・DirectSound はエミュレーションしていません。FATX ハードディスクスタックも未実装です。
- フェーズ 16 のホストベンチマーク数値は **x86-64 デスクトップで `triangle.xbe` を計測した値**で、スマホでの測定値ではありません。Android `-O2` ビルドと GLES 3.0 プレゼンターの Galaxy A15 実機 FPS は今回測定していないため、端末で確認が必要です。

## 法的表記

CAIRNX には Xbox ファームウェア、BIOS、ゲームイメージ、アセット、独自 SDK ファイルは含まれていません。検証に使った nxdk サンプルバイナリは第三者によるオープンソースビルドで、ここでは再配布しません。権利のあるソフトウェアだけを使ってください。本プロジェクトは Microsoft とは無関係で、Xbox は Microsoft の商標です。

プロジェクトのソース・アーキテクチャ資料・ロードマップ：https://github.com/9070GRE/cairn-xbox
