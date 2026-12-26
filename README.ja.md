[English](README.md) | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | **日本語**

# CAIRNX

[![Galaxy A15 で実機検証済み](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#テスト環境)
[![低スペック Android 向け](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#現在できること)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#現在できること)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#対応言語)
[![Status: Phase 21](https://img.shields.io/badge/status-phase%2022-green)](#現在できること)

CAIRNX（ネイティブコアと CLI は `cairn` の名前を維持）は、**低スペックな Android スマートフォン**向けに作られた**初代 Xbox（2001）**エミュレーターの実験的プロジェクトです。RAM が少なく CPU も控えめで専用エミュレーション機器を持たない端末を想定しています。PPSSPP 風のダーク UI、軽量なゲームライブラリ、シンプルな APK インストール、4 言語（English・한국어・简体中文・日本語）対応、アプリケーション ID は `org.cairn.xbox` です。

> **現在の状態:** フェーズ 22 実装済み。フェーズ 21 の基盤の上に AC'97 PCM Out バスマスター DMA（`pumpPcmOut` → `AudioBuffer`）と自作 `CAIRNX-AC97-Demo.xbe` を追加しました。フェーズ 14 は外部ビルドの **nxdk** `samples/triangle` 3D 突破（Galaxy A15 実機で確認）、フェーズ 15 は GPU IRQ/DPC の連続ログ抑制・ログ上限・ラスタライザーのホットパス高速化・NV2A レジスタコンバイナーの基礎を追加しました。フェーズ 16 はフェーズ 15 でスマホが遅くなった原因（Android debug APK のネイティブライブラリが最適化なしでビルドされていた → Android ターゲットに **`-O2`** を強制）を修正し、**本物の Early-Z**、**コンバイナー判定キャッシュ**、プレゼント／フィルターの高速パス、**OpenGL ES 3.0 GPU プレゼンター**を追加しました。フェーズ 17 は **GLES 3.0 GPU 3D ドローコールオフロード（第 1 段階）**で NV2A PGRAPH の `CLEAR_SURFACE` 矩形とディフューズ／テクスチャ 0 三角形をフレームのドローリストに記録し、GPU のオフスクリーン FBO へ描画、CPU ラスタライザーへ自動フォールバックします。フェーズ 18 は **フェーズ 17 のスマホでのフレームレート低下（Galaxy A15 で `FPS 3.5`）を修正します**：nxdk のデバッグ文字はゲストがフレームごとに約 190〜640 個の白い `CLEAR_SURFACE` 部分矩形で描くのですが、フェーズ 17 は矩形ごとに 1 回ずつシザー付き `glClear` を発行していました。今は GPU 3D レンダラーが同状態の隣接 CLEAR を**バッチ化**して 1 回のクワッド描画にし（全面 clear は 1 回の高速 `glClear` のまま）、同状態の隣接三角形も 1 回の描画にまとめ、ステップスレッドはレンダースレッドへセッションロックを譲ります。フェーズ 19 は、フェーズ 18 の Galaxy A15 スクリーンショットで見えた **GPU 3D FBO 画像の上下反転**を修正し（ゲスト行 0 が FBO 行 0 に載り、プレゼンターの v = 0 上端サンプリングと一致）、**30 / 60 FPS 上限**設定（ビデオ / 画質設定）と **1 ステージのテクスチャ modulate / replace レジスタコンバイナー**の GPU 3D オフロードを追加します。

## フェーズ 22 の新機能（フェーズ 21 の上に）

- **フェーズ 22（`v0.11.0-dev`）— AC'97 PCM Out バスマスター DMA、`CAIRNX-AC97-Demo.xbe`**：`McpxApu` がフェーズ 21 のレジスタ基盤の上に AC'97 PCM Out バスマスター DMA エンジン（バスマスター ブロック 1、NABM `0xFEC00110..0xFEC0011F`）を実装しました。`pumpPcmOut(guestMem, audioBuf, maxFrames)` はゲストの 32 エントリ BDL（`BDBAR + index * 8`：`uint32 physAddr`（下位 2 ビット無視）＋ `uint32 controlLen`（下位 16 ビット = 16 ビットサンプル数 — ステレオ 1 フレームは 2 サンプルなのでバイト数 = 長さ × 2 —、bit 31 `IOC` → `SR.BCIS`、bit 30 `BUP` アンダーラン方針：1 = 0 埋め、0 = 最後のサンプル保持））を辿り、`GuestMemory` 経由で実インターリーブ 16 ビットステレオ PCM を読み（直接 RAM・`0x80000000` カーネル別名・`0xF0000000` Shadow RAM 別名のみ — DMA は MMIO 窓を決して読まない）、NAM マスターボリューム `0x02` × PCM Out ボリューム `0x18` のゲインに両ミュートビット（bit 15）を適用し、NAM PCM Front DAC Rate `0x2C`（既定 48000 Hz、0 → 48 kHz、8000〜96000 にクランプ）を 2 フレーム先読みの線形補間で 48 kHz にリサンプルして既存の `AudioBuffer` に書きます。レジスタ意味論は xemu `hw/audio/ac97.c` と照合：`CIV`/`LVI`/`PIV` 32 エントリリング、`PICB`（残り 16 ビットサンプル数）、`SR`（`DCH`/`CELV` 読み取り専用、`LVBCI`/`BCIS`/`FIFOE` W1C）、`CR`（`RPBM`/`RR`/`LVBIE`/`FEIE`/`IOCE`、RR リセットは割り込み有効ビットを保持）、`GLOB_STA` `GS_POINT` bit 6 = `(BCIS && IOCE) || (LVBCI && LVBIE)`、`RPBM && DCH` 中の LVI 書き込みでリング再開、`AudioBuffer` の空き容量を尊重（満杯ならオーバーランもスピンもせず停止）。ランタイムは 60 Hz 仮想ブランクごとに 800 フレームをポンプし（`RuntimeSession::step` → `pumpPcmOut`、バッチ `runFromReader` もホストバッファなしで同じエンジンを進める）、JNI `nativeReadAudio` が `RuntimeSession::pumpAc97Audio(maxFrames)` を呼ぶので、実時間の Android `AudioTrack` 消費が実機で DMA をペーシングします。`CairnAudioSubmit`（403）/`CairnAudioTone`（404）とフェーズ 21 のレジスタは不変です。セーブステートに `McpxApu` はまだ含まれず、PCM In / Mic In / SPDIF Out はレジスタのみです。
- **自作 `CAIRNX-AC97-Demo.xbe`（オーディオチートフック 0 個）**（`tools/make_ac97_demo_xbe.py`、24,576 B、タイトル ID `AC97`）：ゲスト x86 コード（インポートは `DbgPrint` 8 と `HalReturnToFirmware` 49 のみ — `CairnAudioSubmit`/`CairnAudioTone` なし）がゲスト RAM `0x00A00000` に整数固定小数点三角波オシレーターで実 16 ビットステレオ 48 kHz PCM バッファ 8 本（各 1024 フレーム、32 KiB）を合成します（左 = 8 音メロディ C4 E4 G4 C5 E5 C5 G4 E4、262/330/392/523/659/523/392/330 Hz、右 = 同じ音 × 3/2 の完全五度）。続いて `0x00A08000` に実 32 エントリ BDL（長さ 2048 サンプル | IOC | BUP）を作り、NAM ミキサーをリセット・ミュート解除し（0x00 リセット、0x02 マスター 0x0000、0x18 PCM Out 0x0000、0x2C 0xBB80 = 48000 Hz）、NABM PCM Out（`BDBAR = 0x00A08000`、`LVI = 1`、`CR = RPBM | LVBIE | IOCE = 0x15`）を設定して無限ループします：`CIV`（`0xFEC00114`）と `PICB`（`0xFEC00118`）を読み、`LVI = (CIV + 1) & 31` を保ち、636 ワードの NV2A プッシュバッファ（CGD1 27 コマンド = clear 1 + 三角形 26：グラデーション、パネル、暗いバー 8 本、`CIV & 7` 用の明るいアクティブバー変種、`clamp((2048 − PICB) >> 8, 0, 7)` 用のパルス幅バー変種）をパッチし、CAIRNX NV2A 投入レジスタで kick して `PCRTC_START`（フリップ）を書きます — フリップごとにフェーズ 20 の完成フレームゲート用の完成フレーム 1 枚。ホストプローブ（仮想ブランク 40 回 × 800 フレーム = 32,000 フレームをキャプチャ、プローブ統計は 41 ポンプ = 32,800 フレーム）：全フレーム非無音、ピーク 13107 / −13105、RMS 7569 / 7567、1024 フレーム窓ごとのゼロ交差ピッチが左 258/328/398/516/656/539/375/352 Hz・右 398/492/586/773/1008/773/586/492 Hz（メロディ + ×3/2 ハーモニー、48 kHz）、`CIV` は 1..31 → 0 と 32 エントリリングを周回（32 バッファ完了、`sourceFramesRead = 32802` = 出力 + 先読み 2、アンダーラン 0・不正読み取り 0）、`SR = 0x0008`（`BCIS`）、`GLOB_STA = 0x140`（`GS_POINT` + codec ready）、完成 GPU フレーム 40/40（保持 0・失敗 0、毎フレーム CGD1 アクティブバー x = `60 + (CIV & 7) × 68`、パルス x1 = `60 + (level + 1) × 65`）、`audioSubmitCount == 0`、`audioToneCount == 0`、ログ 1 行（バナー）、反復実行でバイト一致（オーディオ FNV-1a `0x70132C4ADE38E5BC`、32,000 フレーム）。
- **テスト**：`cairn_tests` **9,011 チェック**（+2,250：BDL 解析・開始・CIV・PIV・PICB・IOC→BCIS・W1C・BUP 0 埋め vs 最後のサンプル保持・LVI 再開・CR 一時停止・CR.RR 保持ビット、長さ 0 ディスクリプタのスキップ、32 エントリリング周回ループ（40 ディスクリプタ）、24 kHz 線形リサンプル、NAM ミュート × ボリュームゲイン（サンプル適用含む）、`AudioBuffer` 空き容量バックプレッシャー（オーバーラン 0）、不正 BDL／バッファアドレスと MMIO 窓の拒否、カーネル／Shadow RAM 別名、完全リセット、上記 `CAIRNX-AC97-Demo.xbe` 終端ホストプローブ）；ビット一致 `triangle.xbe` 80M FB FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、ログ 82 行 `0xCD92A07162DC2D04`；`hello.xbe` 20M FB `0xB31F5AC0E63223DB`；`tools/verify_gpu_batch.py`、`tools/verify_pacing.py`（61/61）、`tools/verify_ui_layout.py` 合格。正直な制限：合成 60 Hz 仮想ブランクは 500,000 ゲストステップごとに 800 フレームをポンプするため、ゲストステップ速度が 48 kHz × 625 ステップ/s でない実機では実時間の `nativeReadAudio` ポンプがピッチを支えます；PCM Out のみ（PCM In／SPDIF 再生／VP ボイス／DSP なし）；`McpxApu` は CRNS セーブステートに未対応；Galaxy A15 での `CAIRNX-AC97-Demo.xbe` 実機確認は保留中です。

### フェーズ 21（以前）

- **フェーズ 21（`v0.10.0-dev`）— XID ログ洪水の解消、60 FPS の微小スタッター緩和、MCPX APU / AC'97 MMIO 基盤**: v0.9.0-dev の Galaxy A15 ログ（`CAIRNX-Input-Demo.xbe`）は `[SESSION] showing latest 399 log lines (978218 older lines trimmed)` で全行が `[XID] CairnXidRead(0x00015800) -> none` でした。`[GPU3D]` 診断を押し出し、ポーリングごとの文字列整形と `SessionLogBuffer` の先頭トリミングで CPU を叩いていました。`KernelHle::throttleHotLog()` は最初の 3 回だけ詳細ログを残し、以降は整数カウンタのみ（ポーリングごとの `std::string`/`snprintf` 割り当て 0）。4096 回ごとに `[XID] CairnXidRead summary: 4096 calls folded`、停止時に末尾要約（`RuntimeSession::finalize` → `flushHotLogSummaries()`）。ホストプローブ（`CAIRNX-Input-Demo.xbe`、5,000 ステップ毎に計 2,000,000 ステップ）: **XID 行 18,868 → 7（詳細 3 + 要約 4）**、ログドレイン + SessionLogBuffer 追記 **7.6 ms → 0.0 ms**。`CairnXidRead` 10,000 回は flush 前 5 行（末尾込み 6 行、≤10）。`CairnAudioSubmit`/`CairnAudioTone` も 3 回後に折り畳み（60 回ごとに要約）、ゲスト待機ループから呼ばれるタイミング／待機フック（`KeQueryPerformanceCounter`、`KeQueryInterruptTime`、`KeStallExecutionProcessor`、`KeDelayExecutionThread`、`NtWaitForSingleObjectEx`、`NtWaitForMultipleObjectsEx`）も 3 回後に折り畳み（256 回ごとに要約）。`CairnFramePresent`/`CairnFramePattern` は既に #1/#2 の後 60 回ごと。GPU IRQ/DPC 要約と `triangle.xbe` 82 行ログハッシュ `0xCD92A07162DC2D04` は不変です。
- **60 FPS 微小スタッター**: `PlayerActivity` は**絶対デッドラインのグリッド**でペーシングします（フレームごとの `Thread.sleep` 超過の累積ドリフトなし）。プレゼント自体がディスプレイ経路で待った場合（`presentNs * 2 >= frameIntervalNs`、例: `eglSwapBuffers` の vsync 待ち）は追加スリープせずグリッドを再基準化し、そうでなければ大きい分だけ `Thread.sleep` して最後の ≤1.2 ms をスピン待機（`presenterPaced`、`spinGuardNs = 1_200_000`、1 フレームを超える遅延は再基準化）。`tools/verify_pacing.py` モデル（600 フレーム、Android 風 0.8〜2.9 ms sleep 超過）: フェーズ 20 の sleep のみ → **ダブル vsync 65 フレーム、最大表示間隔 33.33 ms**; フェーズ 21 → **取りこぼし vsync 0、16.667 ms 一定**。`GlesPresenter.holdLastGpuFrame()` は同じ GPU 完成フレームが同じフィルター／比率で既に画面にあるとき `eglMakeCurrent`/GL 描画/`eglSwapBuffers` なしで即返し、スワップを半分にします（保持 50% で 60 → 30 回/s）。`RuntimeSession::setStepYieldFlag()` により、レンダースレッドのドローリスト取得が 5,000 ステップの `step()` を 64 ゲストステップごとに中断できます（`android_jni.cpp` が `&g_renderFrameWaiting` を渡す）。
- **v1.0.0 へ向けたフェーズ 21 機能 — MCPX APU / AC'97（ACI）MMIO 基盤（第 1 段階）**: 新 `McpxApu` デバイス（`include/cairn/mcpx_apu.hpp`、`src/mcpx_apu.cpp`）を `GuestMemory`（`attachApu`）と `RuntimeSession::apu()` に接続し、開始ごとにリセット。アドレス窓とレジスタオフセットは xboxdevwiki *Memory*/*ACI* と xemu 参照実装（`hw/xbox/mcpx/apu/apu_regs.h`、`apu.c`、`aci.c`、`hw/audio/ac97.c`）で確認しました: APU **0xFE800000〜0xFE87FFFF**（0x80000; 0x20000 バイトのメインレジスタファイル、VP 0x20000・GP 0x30000・EP 0x50000 サブ領域はアクセスを受け 0 を返す）— `NV_PAPU_ISTS` 0x1000（W1C）、`IEN` 0x1004、`FECTL` 0x1100（TRAPPED で `FETINTSTS`、ISTS & IEN で GINTSTS を算出）、`FENADDR` 0x115C、`FEDECMETH` 0x1300・`FEDECPARAM` 0x1304、`FEMEMADDR` 0x1324・`FEMEMDATA` 0x1334（ゲストメモリへの notify マジック書き込み）、`SECTL` 0x2000、`XGSCNT` 0x200C（60 Hz 仮想ブランクごとに 25 APU フレーム = 800 サンプル増加）、ボイスベース `VPVADDR` 0x202C、`VPSGEADDR` 0x2030、`VPSSLADDR` 0x2034、`GPSADDR` 0x2040、`GPFADDR` 0x2044、`EPSADDR` 0x2048、`EPFADDR` 0x204C、ボイスリスト 0x2054〜0x2074、`GPRST` 0xFFFC; ACI **0xFEC00000〜0xFEC00FFF** — AC'97 ミキサー NAM 0x000〜0x0FF（16 ビットワードレジスタ; Sigmatel STAC9700 ID 0x8384/0x7600、Extended Audio ID 0x0809、48 kHz 0xBB80、powerdown ready 0x000F、VRA/VRM レートゲート、リセットレジスタ 0x00）とバスマスター NABM 0x100〜0x17F（PCM In 0x100、PCM Out 0x110、Mic In 0x120、SPDIF Out 0x170; BDBAR/CIV/LVI/SR(DCH)/PICB/PIV/CR(RPBM, RR)、GLOB_CNT 0x2C、GLOB_STA 0x30 — codec-ready ビット 8 常時セット、CAS 0x34）。オーディオ合成・VP ボイス処理・GP/EP DSP・DMA エンジンはまだなく、既存の `AudioBuffer`/`CairnAudioSubmit`/`CairnAudioTone` フックは不変です。
- **テスト**: `cairn_tests` **6,761 チェック**（+204: CairnXidRead 10,000 回スロットル、オーディオ／タイミング折り畳み、APU/AC'97 MMIO 読み書き・リセット・codec-ready・FEMEMDATA・IRQ、セッション接続、協調ステップ譲渡）; ビット一致 `triangle.xbe` 80M FB FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、ログ 82 行 `0xCD92A07162DC2D04`; `hello.xbe` 20M `0xB31F5AC0E63223DB`; `tools/verify_pacing.py` 61/61、`tools/verify_ui_layout.py` 合格。正直な限界: CRNS セーブステートに `McpxApu` 状態は未収録、60 FPS スタッター緩和の実機確認は保留中です。

## フェーズ 20 の新機能（フェーズ 19 の上に）

- **フェーズ 20（`v0.9.0-dev`）— 完成フレーム同期（60 FPS のちらつき解消）、アルファブレンド、入力デモ**：v0.8.1-dev の Galaxy A15 実行は GPU フォールバック 0 件でしたが、60 FPS で画面がちらつき時に真っ黒になりました（`FPS 57.9 · 스텝 189550000` のスクリーンショットが真っ黒）。原因：`nativeRenderGpuDrawList()` がゲストフレームではなく前回の取得以降にステッピングスレッドが記録した PGRAPH コマンドをそのまま返していました — 30 FPS の取得は nxdk フレーム 1 つ（約 403 コマンド）を丸ごと含むため常に完全でしたが、60 FPS の取得（≈ゲストフレーム周期）はフレーム途中に着地し、clear だけのリストは黒画面、clear+三角形のリストはデバッグ文字が欠け、文字だけのリストはもう一方の交互 FBO テクスチャ（2 回前の画面）の上に描かれていました。`Nv2aPgraph` はステージングリストを非公開にし、**フレーム境界**でのみ完成フレームへ昇格します：`PCRTC_START` スキャンアウトフリップ（`Nv2a2D` が待機中のプッシュバッファを先に実行してから `notifyFrameBoundary()` を呼ぶ — nxdk pbkit / D3D スワップ）、PGRAPH `FLIP_INCREMENT_WRITE`・`FLIP_STALL`、`CairnFramePresent`（`RuntimeSession::step`）、フリップが一度も見られない間の `NV097_WAIT_FOR_IDLE`（シングルバッファのホームブルー）、ゲスト停止（`CAIRNX-3D-Demo.xbe` のような一度だけ描いて終わるデモ）。`renderGpuDrawList()` は準備済みフレームだけをシリアライズし、新しいフレームがなければ 0（「保持」）を返します。オーバーフロー時は次の境界までステージングの末尾を捨てます。`GlesPresenter.holdLastGpuFrame()` がテクスチャを回転せずに最後の完成フレームを再表示するため、`PlayerActivity` は `drawBytes == 0`（および一時的な overflow/bufsize）で CPU フレームバッファに落ちず最後の完成画面を保ちます。ホスト検証：`nxdk-sample-triangle.xbe` 3 億ステップを 115k ステップ/取得（≈60 Hz）、57.5k（≈120 Hz）、40k、20k、5k ステップ/取得とジッター 4 種で実行 → 表示 1,475 フレームすべて完全、部分 0・黒 0；`CAIRNX-3D-Demo.xbe` も 856 B のまま。v1.0.0 へ向けたフェーズ 20 機能：NV097 アルファブレンド `SET_BLEND_ENABLE`（0x0304）・`SET_BLEND_FUNC_SFACTOR`（0x0344）・`DFACTOR`（0x0348）と GL 風 11 ファクターを CPU ラスタライザー 2 種と GLES 3.0 ドローリストレンダラーに実装（CGD1 フラグ bit 5 + 予約 u16 のファクターニブル、`glBlendFunc`、FBO アルファは不透明のまま、定数カラーファクターや頂点アルファでないコンバイナーアルファは `blend` -8 フォールバック）、そして自作の `CAIRNX-Input-Demo.xbe`（`tools/make_input_demo_xbe.py`）：`CairnXidRead`（ボタン・トリガー・両スティック）を読んで、アルファブレンドのボタン/トリガー表示灯 8 個と左右スティックの 3×3 マーカーをグラデーション上に GPU 経路で描き、毎フレーム `PCRTC_START` フリップで完成させる無限ループ。`cairn_tests` **6,557 チェック**（+251）合格。

### フェーズ 19（以前）

- **フェーズ 19 ホットフィックス（`v0.8.1-dev`）— GPU フォールバックの原因を除去**：v0.8.0-dev 実機ログの `[GPU3D] GPU drawlist fallback; using CPU rasteriser`（その後 CPU 11.4 FPS）をホストで再現しました。1 回の描画リスト取得が nxdk `triangle.xbe` の 2 フレーム（1 フレーム約 410〜646 コマンド）にまたがると 2 × 646 = 1,292 コマンドが旧 `kNv2aGpuDrawMaxCommands = 1024` 上限を超え、`failGpuDrawList()` がセッション中ずっと GPU オフロードを無効にしていました。上限を **4096** に引き上げ（2 フレーム以上を収容）、Java の direct `ByteBuffer` は 256 KiB から必要な分だけ最大 3 MiB まで拡張（最悪 2,605,108 B）、`GlesPgraphRenderer` の VBO は 221 KiB（6,144 頂点 = 1,024 クワッド）のまま長い同一状態のバッチを連続ドローに分割します。単一のフォールバックログに理由（`overflow` / `bufsize` / `readback` / `combiner` / `texture` / `prim` / `off`）を明記し、一時的な `overflow`/`bufsize` はその 1 フレームだけ CPU で表示して GPU オフロードを維持します（致命的な GL/コンバイナーエラーは従来どおり CPU へフォールバック）。ホスト再現：旧コードは `bpr=200`（1 回 1M ステップ）でフレーム 61・61,000,000 ステップ時に `cmds=1024 overflow` で -1、修正後は同じ間隔と 5 種のジッター間隔（150M ステップ、1 回 5k〜600k ステップ）でフォールバック 0、GPU フレーム 290〜318、`CAIRNX-3D-Demo.xbe` は 856 B（7 コマンド + テクスチャ 1）で GPU 経路を確認。`cairn_tests` **6,557 チェック**（+114）合格。
- **上下反転を修正（原因確認済み）**：フェーズ 18 の Galaxy A15 スクリーンショットでは GPU 3D フレーム全体が上下逆でした。`GlesPgraphRenderer` の頂点シェーダーはゲストの `y = 0`（上）を NDC `+1`（= FBO 行 `HEIGHT-1`、テクスチャ `v = 1`）に写像していましたが、`GlesPresenter` は CPU アップロードフレーム（行 0 = ゲストの上）と同じく画面の上で `v = 0` をサンプリングします。シェーダーはゲスト y を NDC `y / HEIGHT * 2 - 1` に写像するように変わり、ゲスト行 `y` が FBO 行 `y`（= テクスチャ `v = y / HEIGHT`）に載ります。三角形のシザーもゲストのクリップ行をそのまま使います（`HEIGHT - clipY1` ではなく `glScissor(clipX0, clipY0, w, h)`）。カリングは無効のままなので巻き順の変化で消失する三角形はなく、テクスチャスナップショットは行 0 を先にアップロードするためゲスト `v = 0` は引き続きテクスチャ `v = 0` をサンプリングします。これで CPU フレームと GPU FBO フレームが同じ「左上原点」の配置を持ちます。契約は `nv2a_pgraph.hpp` の `nv2aGpuVertexNdcY()` / `nv2aGpuScissorRect()` にあり、`tools/verify_gpu_batch.py` が FBO 行順 + プレゼンターの UV サンプリングをモデル化して、nxdk `triangle.xbe` 風の RGB 三角形と `CAIRNX-3D-Demo.xbe` 風のテクスチャクワッドで左上が左上のまま残ること（反転プレゼンターなら失敗すること）を確認し、Java シェーダーソースが式を保っているかの静的検査と、実際にキャプチャした `triangle.xbe` / `CAIRNX-3D-Demo.xbe` の CGD1 フレーム再生も行います。
- **30 / 60 FPS 上限（実質の解放）**：フェーズ 18 の A15 ログは **30 FPS** 上限で **8.31 ms/フレーム**でした。`ビデオ / 画質設定` に `FPS 上限: 30 FPS (既定)` / `60 FPS (バッテリー・発熱増)` が加わり（SharedPreferences `video_fps_cap`、ゲーム別プロファイル `fps=`）、レンダーループはフレームごとに間隔（`1e9 / 上限` ns）を計算し、Auto フレームスキップの基準も同じ上限に従います。既定は 30 FPS のままなので、ユーザーが切り替えるまで動作は変わりません。
- **GPU 3D オフロード 第 2 段階 — 1 ステージのテクスチャレジスタコンバイナー**：`PgraphCombinerFastPath`（フェーズ 16 のコンバイナーキャッシュと一緒にキャッシュ）がコンバイナーチェーンを `DiffusePassthrough`（既存）、`TextureReplace`（最終コンバイナー `D = T0`、`A = B = C = ZERO`、T0 を上書きするステージなし）、`TextureModulate`（最終 `A = T0, B = V0`、または一般ステージ 1 個 `ab = T0 * V0 -> R0` + 最終 `D = R0`）に分類します。これらはテクスチャスナップショットを記録し、GPU では `uTexMode` 1（頂点色 × テクセル）または 2（テクセルのみ）で実行されます。CGD1 三角形の**フラグビット 4** が replace を表します（v1 形式の他は不変、古いフレームは modulate のまま）。多段チェーン、C0/C1 ファクター、ドット積、mux、出力マッピング、replace で T0 を上書きするステージ、テクスチャステージ 0 が NONE／無効なコンバイナーテクスチャ描画はすべて `None` のままで、従来どおり基準の CPU ラスタライザーへフォールバックします。`textureReplace` は `planGpuDrawBatches()` の三角形バッチ状態に含まれるため、modulate と replace の三角形が混ざって統合されることはありません。
- **テスト・ビット一致**：`cairn_tests` は **6,557 チェック**合格（+109：フェーズ 19 のコンバイナー分類、modulate/replace の CPU 基準ピクセル、CGD1 フラグバイト、フォールバック事例、`textureReplace` によるバッチ分割、方向ヘルパー）。キャプチャ OFF の `triangle.xbe` 80M はフレームバッファー FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、ログ 82 行 `0xCD92A07162DC2D04`（キャッシュ ON/OFF 同一）、`hello.xbe` 20M `0xB31F5AC0E63223DB`、オフロードモードのフレームバッファー FNV `0xC29A7452CEC88383` すべて不変です。`tools/verify_gpu_batch.py` は合成ケース、方向検査、キャプチャした `triangle.xbe`（646 コマンド → 13 バッチ）と `CAIRNX-3D-Demo.xbe`（7 コマンド → 3 バッチ）のフレームをすべて通ります。`tools/verify_ui_layout.py` 合格（重なり 0）、4 言語に新しい FPS 文字列を反映。

### フェーズ 18（前回）


- **Galaxy A15 の `FPS 3.5` の原因（実際のドローリストのトラフィックから確認）**：`triangle.xbe` のホストキャプチャ（80M ステップ、GPU フレーム 42）ではコマンドは **25,684 個 = CLEAR 25,291 + TRIANGLE 393**、つまり **フレームごとに 193〜646 個（平均 611.5）**で、clear の 99.5% が*部分矩形*（`TRIANGLE DEMO / FRAMES: …` の文字ボックスで、全面 clear は 262 個だけ）でした。フェーズ 17 はコマンドごとに GL 呼び出しを分けていました — CLEAR 1 個に約 7 回（`glEnable(SCISSOR_TEST)` + `glScissor` + `glColorMask` + `glClearColor`/`glClearDepthf` + `glClear`）→ **フレームごとに約 4,800 回の GL 呼び出し**、そしてタイルベース GPU（Mali-G57 MC2）ではシザー付き `glClear` は fast clear が使えずタイルのロード／ストアとレンダーパスの分割を強制します。エミュレーションはボトルネックではありませんでした：HUD のステップ速度はフェーズ 16 と同じ約 6.4 M/sで、3.5 FPS のフレーム時間（約 286 ms）はフレームごとの約 600 回の部分 clear と一致します。
- **GPU 3D 実行のバッチ化**（`src/nv2a_gpu_drawlist.cpp` の `planGpuDrawBatches()` を `GlesPgraphRenderer.java` がそのまま実装）：
  - **FullClear** — 640×480 全面を覆い、色が完全な不透明色（RGB 3 チャンネルすべて）または深度のみの CLEAR は**シザーなしの高速な全面 `glClear` 1 回**のまま。
  - **ClearQuads** — `(clearFlags, channelMask, 色, 深度)` が同じ隣接 CLEAR を**頂点バッファ描画 1 回**に統合：統合された clear ごとに頂点 6 個（三角形 2 個 → 正確にピクセル矩形 `x0..x1` / `y0..y1`）、カラーマスク・深度マスク・深度値は元の clear と同一（深度のみの clear は `GL_ALWAYS` + `glDepthMask(true)` + `glColorMask(false,false,false,false)` で深度を書き込み）、シザーテストなし・clear ごとの状態変更なし。
  - **Triangles** — 描画状態（クリップ矩形、深度テスト／関数／マスク、カラーマスク、テクスチャインデックス・フィルター）が同じ隣接 TRIANGLE を三角形あたり頂点 3 個で 1 回の描画に統合。
  - バッチ計画はコマンドの**順序を変えず**、no-op の clear／三角形は途切れさせず飛ばします → 結果はコマンドをストリーム順に実行したものと同一です。キャプチャした `triangle.xbe` の実行でコマンドは **42 フレームで 548 バッチ = フレームあたり 13.0 ドローコール（最大 15）**となりました（フレームあたり約 611 コマンド）。646 コマンドのキャプチャフレーム 1 枚は全面 clear 6 + クワッドバッチ 4（矩形 640 個）+ 三角形バッチ 3 = **13 ドローコール**です。計画コストはホストでフレームあたり約 1.3 µs。
- **レンダー／エミュレーションの分離**：`STEP_BATCH` を 20,000 → 5,000 ステップ（ネイティブロック保持 約 3 ms → 約 0.8 ms）に減らし、レンダースレッドが `nativeRenderGpuDrawList()` で待っている間（`g_renderFrameWaiting`）は `nativeStepSession()` が 1 回譲るようにして、30 fps のドローリスト取得がエミュレーションバッチの後ろに並ばないようにしました。`GlesPresenter.consumePgraphStatsSummary()` がフレームあたりのドローコール数 vs コマンド数・GPU 側 ms/フレームを報告し、**10 秒おきに 1 行**の `[GPU3D]` ログを logcat とアプリ内実行ログに残します（新 JNI `nativeAppendLog`、合計 **JNI シンボル 26 個**、フォールバック通知もこのログに記録）。
- **セマンティクス検証**：`cairn_tests` は **6,083 チェック**合格（+503：同状態連続、すべての状態分割、全面高速パス、部分チャンネルマスク、深度のみ clear、clear／三角形の順序、no-op、40 文字の nxdk 風テキスト実行、コマンド一覧と計画を照合する検証器）。`tools/verify_gpu_batch.py` は numpy でバッチ実行と基準実行（コマンドごとのシザー付き clear）をシミュレーションし、7 個の合成境界ケースと実際にキャプチャした `triangle.xbe` CGD1 フレーム（646 コマンド → 13 バッチ）の色・深度バッファーがピクセル単位で一致することを確認します。
- **ビット一致の CPU パス維持**：キャプチャ OFF／キャプチャ専用の `triangle.xbe` 80M ステップはフレームバッファー FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、ログ 82 行 `0xCD92A07162DC2D04`；`hello.xbe` 20M `0xB31F5AC0E63223DB`；ブロックキャッシュ ON/OFF 同一。ホストの実時間 フェーズ 17 vs 18（3 回の中央値、交互測定、x86-64）：キャプチャ OFF 2,176.8 vs 2,175.4 ms、オフロード ON 1,641.7 vs 1,577.4 ms（ネイティブランタイムは不変で、バッチ化は GPU レンダラー側のためデスクトップホストでは計測不可）。

### フェーズ 17（前回）

- **`Nv2aPgraph` の GPU 3D ドローリスト記録**（`include/cairn/nv2a_pgraph.hpp`、`src/nv2a_gpu_drawlist.cpp`）：GPU オフロードキャプチャが有効なとき、すべての `CLEAR_SURFACE`（画面全体または部分矩形——nxdk のデバッグ文字はゲストが白い clear 矩形で描くため、すべての clear を記録すれば CPU オーバーレイなしで `TRIANGLE DEMO / FRAMES: …` の文字が保たれます）とディフューズ／旧来のテクスチャ 0 三角形を、CPU ラスタライザーが使う状態（スクリーン空間頂点 + RGBA + UV、深度テスト／関数／マスク、RGB カラーマスク、クリップ矩形、任意のテクスチャ 0 スナップショット）付きで記録します。キャプチャ無効（既定）では何も記録せず、すべてのピクセル／ハッシュは不変です。キャプチャ ON + オフロード OFF では CPU ラスタライザーが引き続き動作し、出力はキャプチャ OFF とビット一致します。
- **`RuntimeSession::renderGpuDrawList()`**：オフロード有効中は待機中の PGRAPH プッシュバッファーを CPU ラスタライズなしで実行し、フレームのドローリストをリトルエンディアンの `CGD1` ストリーム（ヘッダー、テクスチャスナップショット、CLEAR/TRIANGLE 命令）にシリアライズしてリセットします。命令上限（1,024 命令）超過、未対応のドロー（パススルーでないレジスタコンバイナーチェーン、線／点、スナップショット不能なテクスチャ）、またはゲストによるカラーサーフェスの読み出し（`GuestMemory` 読み出し監視）では `-1` を返し、オフロードを無効化して CPU パスへ戻します。
- **Android GLES 3.0 GPU 3D レンダラー**（`GlesPgraphRenderer.java`、`GlesPresenter.drawGpuFrame()`、`PlayerActivity`、JNI `nativeSetGpuDrawOffload` / `nativeRenderGpuDrawList` — **JNI シンボル 25 個**）：同じ `cairn-render` EGL/GLES 3.0 コンテキスト内で、GLSL ES 3.00 シェーダーが記録された命令をオフスクリーンの 640×480 FBO（RGBA8 カラー = プレゼンターの現在フレームテクスチャ、DEPTH_COMPONENT24 レンダーバッファー）へ描画します。clear は `glScissor` + `glClear`/`glClearColor`/`glClearDepthf`、三角形は `glEnable(GL_DEPTH_TEST)`/`glDepthFunc`/`glDepthMask`/`glColorMask` + `glBufferSubData`/`glDrawArrays`（任意のテクスチャ 0 サンプリング）を使用します。結果は既存のフェーズ 16 プレゼンターシェーダー（Nearest/Bilinear/Sharpen、4:3/16:9、50:50 フレーム補間）を通ります。シェーダー／FBO／GL エラーやドローリストの失敗は 3D オフロードだけを無効化し（すべての GL 呼び出しを `try/catch`）、CPU ラスタライザー + フェーズ 16 ソフトウェアフレームプレゼンターへフォールバックします——アプリはクラッシュしません。
- **ホスト検証**（x86-64、`triangle.xbe` 80,000,000 ステップ、500k ステップごとに sync、3 回）：キャプチャ OFF 中央値 1,723.1 ms、キャプチャ ON（記録のみ）1,737.5 ms（約 +0.8 %）、オフロード ON **1,177.7 ms**（CPU ラスタライズ省略でホスト全体が約 −32 %）。キャプチャ OFF とキャプチャのみのフレームバッファー FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9` は同一。ドローリスト再生は 42 個の GPU フレームで 25,684 命令（clear 25,291 + 三角形 393）、フォールバック 0 回。`hello.xbe` 20M ステップは変化なし（2D のみ → ドローリスト空 → ソフトウェアパス）。
- **テスト**：`cairn_tests` **5,580 チェック**通過（既存 5,391 + ドローリスト記録/状態、部分矩形 clear、オフロード省略 + 読み出し監視、`CGD1` シリアライズ、テクスチャスナップショット、未対応フォールバック、上限超過、`RuntimeSession` API の新規 189）。

### フェーズ 16（以前）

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
| 自作デモ | `CAIRNX-Hello-Test`、`CAIRNX-ColorBar-Test`、`CAIRNX-NV2A-Demo`、`CAIRNX-VFS-Demo.xiso`、`CAIRNX-3D-Demo`、`CAIRNX-Audio-Demo`、`CAIRNX-Bench-Demo`、`CAIRNX-CRT-Demo`、`CAIRNX-SEH-TEB-Demo`、`CAIRNX-C-Homebrew-Demo`、`CAIRNX-Input-Demo`、`CAIRNX-AC97-Demo`（リリースに載せた自作アセット 12 種、すべて合成テストイメージ） |
| フェーズ 18 GPU 3D オフロード（Galaxy A15） | 実機 Mali-G57 MC2 でバッチ化を確認：HUD `FPS 29.6 · 스텝 105990000 · 9.6M/s · 캐시 100%`；`[GPU3D] GLES3D 108 frames, 8.31 ms/frame, 9.0 drawCalls/frame, 416.5 cmds/frame (clear 44296 -> fullClear 454 + quadBatch 289 [43842 quads], tri 681 -> batch 227), 29.8 fps`。スクリーンショットでは GPU 3D フレーム全体が**上下反転**（フェーズ 17 のバグ）→ フェーズ 19 で修正（方向はホストで検証済み、実機確認待ち） |
| CI | GitHub Actions `desktop-core`（9,011 チェック）+ `android-apk` が `main` で成功 |
| APK 検証 | zip 整合性、`arm64-v8a` + `armeabi-v7a` ネイティブライブラリの **JNI シンボル 26/26**、4 ロケール（EN/KO/ZH/JA）、ランチャーアイコン 13 種 |

> 外部ビルドの nxdk バイナリはテスト入力としてのみ使い、本リポジトリやリリースには再配布しません。

## ダウンロードとインストール

ビルド済みの debug APK は [Releases ページ](https://github.com/9070GRE/cairn-xbox/releases) にあります。

**現在の Dev リリース（ローリング）：** [`dev` — CAIRNX Dev Builds (Rolling)、最新ビルド v0.11.0-dev](https://github.com/9070GRE/cairn-xbox/releases/tag/dev) — `CAIRNX-v0.11.0-dev-debug.apk`（Phase 22 · AC'97 PCM Out バスマスター DMA → AudioBuffer、`CAIRNX-AC97-Demo.xbe`、MCPX APU/AC'97 レジスタ基盤、XID ログ洪水の解消、60 FPS フレームペーシング・保持 fast path・協調ステップ譲渡、完成フレーム同期、アルファブレンド、CAIRNX-Input-Demo、30/60 FPS 上限、`-O2`）。すべての開発ビルド（v0.1.0-dev → v0.8.1-dev → …）はこの 1 つのローリング Dev リリースにまとめられ、安定版は別の Stable チャンネルにまとめる予定です。

1. Android スマホでリリースページを開き **`CAIRNX-v0.11.0-dev-debug.apk`** と **`CAIRNX-AC97-Demo.xbe`** をダウンロードします。
2. 通知シェードまたはファイルマネージャーからダウンロードしたファイルをタップしてインストールを開始します。
3. Android がインストールを拒否したら、使ったブラウザー／ファイルマネージャーに **不明なアプリのインストール** を許可し、APK をもう一度タップします。
4. 以前の CAIRNX が入っている場合は上書きインストールを先に試してください。開発ビルドは CI 間で変わり得る使い捨ての debug キーで署名されるため、Android が **「アプリがインストールされていません」** と表示したら旧 CAIRNX をアンインストールしてから入れ直します。
5. CAIRNX を開き **＋ Add game file** で同梱のテスト `.xbe` / `.xiso` ファイル（または権利のある自分のファイル——自分でビルドした nxdk サンプルなど）を選び、**▶ Run** を押します。

> [!NOTE]
> リリースビルドは Play Store 向けではない debug 署名の開発 APK です（`minSdk` 26、`targetSdk` 37）。Xbox ファームウェア・BIOS・ゲームファイルは含まれません——アプリ内のファイルピッカーで権利のある `.xbe` / `.xiso` ファイルを指定してください。

## 現在できること（フェーズ 0〜22）

- **ライブラリと検査** — PPSSPP 風のダークなゲームカード、永続 URI 権限を使う SAF ファイルピッカー、`.xbe` / `.xiso` メタデータ検査、最近のファイル、4 言語 UI。
- **XBE ローダーと 32 ビット x86 インタープリター** — 64 MiB ゲスト RAM、カーネルサンクのパッチ、ModR/M + SIB、ALU/フラグ、文字列命令、x87 FPU サブセット、SSE（MOVSS/UPS/APS、ADD/SUB/MUL/DIV、SQRT/RSQ/RCP、MIN/MAX、UCOMISS、CVT*、SHUFPS、UNPCK*、LDMXCSR/STMXCSR、フェンス）、x86 基本ブロックデコードキャッシュ（4,096 スロット、自己書き換えコード対応、ON/OFF トグル）、`PerfStats`。
- **BIOS なしの xboxkrnl HLE** — メモリ／プール／連続メモリ割り当て（`0x80000000` カーネル VA 別名を含む）、イベント／ミュータント／セマフォ、タイマー、協調的ゲストスレッド（`PsCreateSystemThreadEx`、`NtWaitForSingleObject`、`PsTerminateSystemThread`）、ゲスト ISR/DPC 戻りトランポリンを使う DPC／割り込み配送、ファイル I/O + `.xiso` `D:` / メモリ `T:` / `U:` VFS とホスト保存（`HostSaveStore`）、CRNS v2/v3 セーブステート、実 xboxkrnl エクスポート約 100 種。
- **表示と入力** — **30 / 60 FPS 上限**設定付きのレンダーループ；640×480 フレーム用の **OpenGL ES 3.0 GPU プレゼンター**（テクスチャ転送・スケーリング・4:3/16:9・Nearest/Bilinear/Sharpen・フレーム補間を GLSL ES 3.00 シェーダーで）と **フェーズ 17/18/19 の GPU 3D ドローリストレンダラー**（バッチ化された clear — 全面 `glClear` + 統合クワッド描画 — とバッチ化されたディフューズ／テクスチャ 0 三角形、1 ステージのテクスチャ modulate/replace レジスタコンバイナーを含み左上原点のオフスクリーン FBO へ）、自動のソフトウェア `SurfaceView`/`Canvas` フォールバック；3 層コントローラースタック（仮想タッチパッド、物理 USB/Bluetooth パッド、共通ネイティブバックエンド）、実行ログ付きクイックメニュー（10 秒おきの `[GPU3D]` バッチ要約行を含む）、ビデオ／オーディオ／画質設定（0.5x 240p〜2.25x 1080p、16:9、フレームスキップ／補間、FPS 上限 30/60、Nearest/Bilinear/Sharpen）。
- **NV2A グラフィックス** — 2D MMIO フレームバッファ（`PCRTC_START`）、PFIFO DMA プッシャー（PRAMIN/RAMHT/DMA コンテキスト、jump/call/return）、PGRAPH レジスタウィンドウ + `FIRE_INTERRUPT` トラップ、NV2A 頂点プログラム（VP）インタープリター、NV097 変換／定数／配列ドロー方法、**レジスタコンバイナーの基礎**、Z バッファ・テクスチャ 0・カリング・裏面カリング・ゲストサーフェス書き戻し付きの 640×480 ソフトウェアラスタライザー。
- **オーディオ** — 48 kHz ステレオ 16 ビットのリングバッファ、`CairnAudioSubmit`/`CairnAudioTone` HLE フック、Android `AudioTrack` ストリーム、フェーズ 21 の **MCPX APU / AC'97（ACI）MMIO レジスタ基盤**とフェーズ 22 の **AC'97 PCM Out バスマスター DMA エンジン**（`McpxApu::pumpPcmOut`: 32 エントリ BDL 走査、実ゲスト RAM の 16 ビットステレオ PCM、IOC/BUP、CIV/LVI/PIV/PICB/SR、NAM ミュート × ボリュームゲイン、48 kHz リサンプル → `AudioBuffer`; 60 Hz 仮想ブランクごとに 800 フレームをポンプ、実機では `nativeReadAudio` → `pumpAc97Audio` が実時間ペーシング）。PCM In / Mic In / SPDIF Out はレジスタのみで、MCPX APU の VP ボイス／GP-EP DSP はまだ未エミュレーションです。
- **Android アプリ** — `CAIRNX` の名前、ランチャーアイコン、4 言語、26 個の JNI シンボル、永続セーブとゲーム別設定プロファイル；Android ネイティブライブラリは `-O2` でビルド。

## ソースからビルド・テスト

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 9,011 チェック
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
- ARM64 JIT はありません——`BasicBlockCache` はインタープリター上の事前デコードブロックキャッシュです。GLES 3.0 はプレゼントと（フェーズ 17〜19）NV2A PGRAPH の `CLEAR_SURFACE` 矩形 + ディフューズ／旧来のテクスチャ 0 三角形 + 1 ステージのテクスチャ modulate/replace レジスタコンバイナーをオフスクリーン 640×480 FBO で実行し、CPU ラスタライザーは基準パス兼フォールバックのままです（それ以外のレジスタコンバイナーチェーン、線／点、512px 超・未対応テクスチャ、ゲストフレームバッファーの読み出し）。GPU オフロードがフレームを担当する間、RAM のゲストフレームバッファーは更新されず、ゲスト zeta メモリへの書き込み・ハードウェアクリッピングはなく、GPU 状態は CRNS セーブステートに含まれません。
- オーディオ：AC'97 PCM Out バスマスター DMA 経路（BDL → ゲスト RAM PCM → `AudioBuffer`）は実動作しますが、PCM In・SPDIF 再生・MCPX APU VP ボイス／GP-EP DSP・DirectSound は未エミュレーションで、`McpxApu` はまだ CRNS セーブステートに含まれず、仮想ブランクのポンプはゲストステップ基準です（Android オーディオスレッドの `nativeReadAudio` ポンプが実機で DMA を実時間ペーシング）。FATX ハードディスクスタックも未実装です。
- フェーズ 16〜18 のホストベンチマーク数値は **x86-64 デスクトップで `triangle.xbe` を計測した値**で、スマホでの測定値ではありません。フェーズ 18 のバッチ化は Galaxy A15 で確認されました：HUD `FPS 29.6`、`9.0 drawCalls/フレーム`、30 FPS 上限で `8.31 ms/フレーム`（GPU フレームが 16.7 ms 未満に保たれれば、60 FPS 上限設定で 2 倍の頻度で表示できます）。フェーズ 19 の上下反転修正、30/60 FPS 上限、1 ステージのテクスチャコンバイナー GPU 経路はホスト（`cairn_tests` 6,557 チェック、合成・キャプチャフレームの `verify_gpu_batch.py` 方向検査）と CI コンパイルまでの検証なので、**Galaxy A15 実機での確認はまだ残っています**（`triangle.xbe` と `CAIRNX-3D-Demo.xbe` が正しい向きで表示されるか、`[GPU3D]` ログのドローコール数が想定どおりかを確認）。

## 法的表記

CAIRNX には Xbox ファームウェア、BIOS、ゲームイメージ、アセット、独自 SDK ファイルは含まれていません。検証に使った nxdk サンプルバイナリは第三者によるオープンソースビルドで、ここでは再配布しません。権利のあるソフトウェアだけを使ってください。本プロジェクトは Microsoft とは無関係で、Xbox は Microsoft の商標です。

プロジェクトのソース・アーキテクチャ資料・ロードマップ：https://github.com/9070GRE/cairn-xbox
