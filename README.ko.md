[English](README.md) | **한국어** | [简体中文](README.zh-CN.md) | [日本語](README.ja.md)

# CAIRNX

[![Galaxy A15 실기 테스트](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#테스트-환경)
[![저사양 Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#현재-동작-범위)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#현재-동작-범위)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#지원-언어)
[![Status: Phase 21](https://img.shields.io/badge/status-phase%2022-green)](#현재-동작-범위)

CAIRNX(네이티브 코어와 CLI 이름은 `cairn`)는 **초대 Xbox(2001)** 용 실험적 에뮬레이터로, RAM과 CPU가 넉넉하지 않은 **저사양 Android 스마트폰**을 위해 만들어졌습니다. PPSSPP를 닮은 어두운 UI, 가벼운 게임 라이브러리, 간단한 APK 설치, 4개 국어(English, 한국어, 简体中文, 日本語), 그리고 `org.cairn.xbox` 애플리케이션 ID를 사용합니다.

> **현재 상태:** 22단계 구현 완료. 21단계 기반 위에 AC'97 PCM Out 버스마스터 DMA(`pumpPcmOut` → `AudioBuffer`)와 자체 제작 `CAIRNX-AC97-Demo.xbe`를 올렸습니다. 14단계는 실제 외부 빌드 **nxdk** `samples/triangle` 3D 돌파로 Galaxy A15에서 확인했고, 15단계는 GPU IRQ/DPC 로그 억제·로그 상한·래스터라이저 핫패스 경량화·NV2A 레지스터 컴바이너 기초를 넣었습니다. 16단계는 15단계에서 폰이 느려진 원인(Android debug APK의 네이티브 라이브러리가 최적화 없이 빌드됨 → Android 타깃 **`-O2`** 강제)을 고치고 **진짜 Early-Z**, **컴바이너 판별 캐시**, 프리젠트/필터 fast path, **OpenGL ES 3.0 GPU 프리젠터**를 추가했습니다. 17단계는 **GLES 3.0 GPU 3D 드로우 콜 오프로드(1단계)**로 NV2A PGRAPH `CLEAR_SURFACE` 사각형과 디퓨즈/텍스처 0 삼각형을 프레임 드로리스트로 기록해 GPU 오프스크린 FBO에 렌더링하고 CPU 래스터라이저로 자동 폴백합니다. 18단계는 **17단계의 폰 프레임 저하(Galaxy A15에서 `FPS 3.5`)를 고칩니다**: nxdk 디버그 텍스트는 게스트가 프레임당 약 190~640개의 흰색 `CLEAR_SURFACE` 부분 사각형으로 그리는데 17단계는 사각형마다 스크리소드 `glClear`를 한 번씩 호출했습니다. 이제 GPU 3D 렌더러가 같은 상태의 인접 CLEAR를 **배치**해 한 번의 쿼드 드로우로 그리고(전체 화면 clear는 한 번의 빠른 `glClear` 유지), 같은 상태의 인접 삼각형도 한 번의 드로우로 묶으며, 스텝 스레드는 렌더 스레드에 세션 락을 양보합니다. 19단계는 18단계 Galaxy A15 스크린샷에서 보인 **GPU 3D FBO 화면의 상하 반전**을 고치고(게스트 행 0이 이제 FBO 행 0에 놓여 프리젠터의 v = 0 위쪽 샘플링과 일치), **30 / 60 FPS 상한** 설정(비디오/품질 설정)과 **1단계 텍스처 modulate/replace 레지스터 컴바이너** GPU 3D 오프로드를 추가합니다.

## 22단계 새 기능 (21단계 위에)

- **22단계 (`v0.11.0-dev`) — AC'97 PCM Out 버스마스터 DMA, `CAIRNX-AC97-Demo.xbe`**: `McpxApu`가 21단계 레지스터 기반 위에 AC'97 PCM Out 버스마스터 DMA 엔진(버스마스터 블록 1, NABM `0xFEC00110..0xFEC0011F`)을 구현했습니다. `pumpPcmOut(guestMem, audioBuf, maxFrames)`가 게스트의 32개 BDL(`BDBAR + index * 8`: `uint32 physAddr`(하위 2비트 무시) + `uint32 controlLen`(하위 16비트 = 16비트 샘플 수 — 스테레오 1프레임은 2샘플이라 바이트 = 길이 × 2 —, bit 31 `IOC` → `SR.BCIS`, bit 30 `BUP` 언더런 정책: 1 = 0 채움, 0 = 마지막 샘플 유지))를 순회하며 `GuestMemory`를 통해 실제 인터리브 16비트 스테레오 PCM을 읽고(직접 RAM, `0x80000000` 커널 별칭, `0xF0000000` Shadow RAM 별칭만 — MMIO 창은 절대 읽지 않음), NAM 마스터 볼륨 `0x02` × PCM Out 볼륨 `0x18` 이득에 두 뮤트 비트(bit 15)를 적용하고, NAM PCM Front DAC Rate `0x2C`(기본 48000 Hz, 0 → 48 kHz, 8000~96000 클램프)를 2프레임 룩어헤드 선형 보간으로 48 kHz로 리샘플해 기존 `AudioBuffer`에 씁니다. 레지스터 동작은 xemu `hw/audio/ac97.c`와 대조했습니다: `CIV`/`LVI`/`PIV` 32엔트리 링, `PICB`(남은 16비트 샘플 수), `SR`(`DCH`/`CELV` 읽기 전용, `LVBCI`/`BCIS`/`FIFOE` W1C), `CR`(`RPBM`/`RR`/`LVBIE`/`FEIE`/`IOCE`; RR 리셋은 인터럽트 활성 비트 유지), `GLOB_STA` `GS_POINT` bit 6 = `(BCIS && IOCE) || (LVBCI && LVBIE)`, `RPBM && DCH`일 때의 LVI 쓰기로 링 재개, 그리고 `AudioBuffer` 여유 공간 존중(링이 가득 차면 오버런·스핀 없이 엔진 정지). 런타임은 60 Hz 가상 블랭크마다 800프레임을 펌프하고(`RuntimeSession::step` → `pumpPcmOut`; 배치 `runFromReader` 경로는 호스트 버퍼 없이 같은 엔진을 진행), JNI `nativeReadAudio`가 `RuntimeSession::pumpAc97Audio(maxFrames)`를 호출해 실시간 Android `AudioTrack` 소비 속도가 기기에서 DMA를 페이싱합니다. `CairnAudioSubmit`(403) / `CairnAudioTone`(404)과 21단계 레지스터는 그대로입니다. 저장 상태에는 아직 `McpxApu`가 포함되지 않으며 PCM In / Mic In / SPDIF Out은 레지스터 전용입니다.
- **자체 제작 `CAIRNX-AC97-Demo.xbe` (오디오 치트 훅 0개)** (`tools/make_ac97_demo_xbe.py`, 24,576 B, 타이틀 ID `AC97`): 게스트 x86 코드(`DbgPrint` 8, `HalReturnToFirmware` 49만 임포트 — `CairnAudioSubmit`/`CairnAudioTone` 없음)가 게스트 RAM `0x00A00000`에 정수 고정소수점 삼각파 오실레이터로 실제 16비트 스테레오 48 kHz PCM 버퍼 8개(각 1024프레임, 32 KiB)를 합성합니다(왼쪽 = 8음 멜로디 C4 E4 G4 C5 E5 C5 G4 E4, 262/330/392/523/659/523/392/330 Hz; 오른쪽 = 같은 음 × 3/2, 완전5도 화음). 이어서 `0x00A08000`에 실제 32엔트리 BDL(길이 2048 샘플 | IOC | BUP)을 만들고, NAM 믹서를 리셋·언뮤트하고(0x00 리셋, 0x02 마스터 0x0000, 0x18 PCM Out 0x0000, 0x2C 0xBB80 = 48000 Hz), NABM PCM Out(`BDBAR = 0x00A08000`, `LVI = 1`, `CR = RPBM | LVBIE | IOCE = 0x15`)을 프로그래밍한 뒤 무한 루프를 돕니다: `CIV`(`0xFEC00114`)와 `PICB`(`0xFEC00118`)를 읽고, `LVI = (CIV + 1) & 31`을 유지하며, 636워드 NV2A 푸시버퍼(CGD1 27명령 = clear 1 + 삼각형 26: 그라디언트, 패널, 흐린 막대 8개, `CIV & 7`용 밝은 활성 막대 변형, `clamp((2048 − PICB) >> 8, 0, 7)`용 펄스 폭 막대 변형)를 패치해 CAIRNX NV2A 제출 레지스터로 kick하고 `PCRTC_START`(플립)를 씁니다 — 플립마다 20단계 완성 프레임 게이트용 완성 프레임 1개. 호스트 프로브(가상 블랭크 40회 × 800프레임 = 32,000프레임 캡처; 프로브 통계는 펌프 41회 = 32,800프레임 기준): 32,000프레임 전부 비무음, 피크 13107 / −13105, RMS 7569 / 7567, 1024프레임 창별 영교차 음높이 왼쪽 258/328/398/516/656/539/375/352 Hz·오른쪽 398/492/586/773/1008/773/586/492 Hz(멜로디 + ×3/2 화음, 48 kHz), `CIV` 1..31 → 0(32엔트리 링에서 32버퍼 완료, `sourceFramesRead = 32802` = 출력 + 룩어헤드 2, 언더런 0·잘못된 읽기 0), `SR = 0x0008`(`BCIS`), `GLOB_STA = 0x140`(`GS_POINT` + codec ready), 완성 GPU 프레임 40/40(유지 0·실패 0; 매 프레임 CGD1 활성 막대 x = `60 + (CIV & 7) × 68`, 펄스 x1 = `60 + (level + 1) × 65`), `audioSubmitCount == 0`, `audioToneCount == 0`, 로그 1줄(배너), 반복 실행 바이트 동일(오디오 FNV-1a `0x70132C4ADE38E5BC`, 32,000프레임).
- **테스트**: `cairn_tests` **9,011개 검사**(+2,250: BDL 파싱·시작·CIV·PIV·PICB·IOC→BCIS·W1C·BUP 0 채움 vs 마지막 샘플 유지·LVI 재개·CR 일시정지·CR.RR 유지 비트, 길이 0 디스크립터 건너뛰기, 32엔트리 링 랩 루프(40디스크립터), 24 kHz 선형 리샘플, NAM 뮤트 × 볼륨 게인(샘플 적용 포함), `AudioBuffer` 여유 공간 배압(오버런 0), 잘못된 BDL/버퍼 주소·MMIO 창 거부, 커널/Shadow RAM 별칭, 전체 리셋, 그리고 위 `CAIRNX-AC97-Demo.xbe` 종단 호스트 프로브); 비트 동일 `triangle.xbe` 80M FB FNV `0xCD72D7837A8E2902`, RAM FNV `0x5DB455078989F8B9`, 로그 82줄 `0xCD92A07162DC2D04`; `hello.xbe` 20M FB `0xB31F5AC0E63223DB`; `tools/verify_gpu_batch.py`, `tools/verify_pacing.py`(61/61), `tools/verify_ui_layout.py` 통과. 정직한 한계: 합성 60 Hz 가상 블랭크가 500,000게스트 스텝마다 800프레임을 펌프하므로, 게스트 스텝 속도가 48 kHz × 625 스텝/s가 아닌 기기에서는 실시간 `nativeReadAudio` 펌프가 피치를 지탱합니다; PCM Out 전용(PCM In/SPDIF 재생/VP 보이스/DSP 없음); `McpxApu`는 CRNS 저장 상태에 없음; Galaxy A15에서 `CAIRNX-AC97-Demo.xbe` 실기기 확인은 대기 중입니다.

### 21단계 (이전)

- **21단계 (`v0.10.0-dev`) — XID 로그 폭주 박멸, 60 FPS 미세 스터터 완화, MCPX APU / AC'97 MMIO 기반**: v0.9.0-dev Galaxy A15 로그(`CAIRNX-Input-Demo.xbe`)는 `[SESSION] showing latest 399 log lines (978218 older lines trimmed)`에 전부 `[XID] CairnXidRead(0x00015800) -> none`이었습니다 — `[GPU3D]` 진단을 전부 밀어내고 매 폴링마다 문자열 포맷과 `SessionLogBuffer` 앞줄 트리밍으로 CPU를 갉아먹었습니다. 이제 `KernelHle::throttleHotLog()`가 처음 3회만 상세 로그를 남기고 이후에는 정수 카운터만 올립니다(폴링마다 `std::string`/`snprintf` 할당 0). 4096회마다 `[XID] CairnXidRead summary: 4096 calls folded`, 세션 종료 시 꼬리 요약(`RuntimeSession::finalize` → `flushHotLogSummaries()`). 호스트 프로브(`CAIRNX-Input-Demo.xbe`, 5,000스텝 배치로 2,000,000스텝): **XID 줄 18,868 → 7(상세 3 + 요약 4)**, 로그 드레인 + SessionLogBuffer 추가 **7.6 ms → 0.0 ms**; `CairnXidRead` 10,000회는 flush 전 5줄(꼬리 포함 6줄, ≤10). `CairnAudioSubmit`/`CairnAudioTone`도 3회 뒤 접기(60회마다 요약), 게스트 대기 루프에서 불리는 타이밍/대기 훅(`KeQueryPerformanceCounter`, `KeQueryInterruptTime`, `KeStallExecutionProcessor`, `KeDelayExecutionThread`, `NtWaitForSingleObjectEx`, `NtWaitForMultipleObjectsEx`)도 3회 뒤 접기(256회마다 요약). `CairnFramePresent`/`CairnFramePattern`은 이미 #1/#2 뒤 60회마다 로그. GPU IRQ/DPC 요약과 `triangle.xbe` 82줄 로그 해시 `0xCD92A07162DC2D04`는 그대로입니다.
- **60 FPS 미세 스터터**: `PlayerActivity`가 **절대 마감 시각 격자**로 페이싱합니다(프레임마다 `Thread.sleep` 초과분이 누적되는 드리프트 제거). 프리젠트 자체가 디스플레이 파이프라인에서 막혔으면(`presentNs * 2 >= frameIntervalNs`, 예: `eglSwapBuffers`가 vsync 대기) 추가 수면 없이 격자를 다시 고정하고, 아니면 큰 몫만 `Thread.sleep`한 뒤 마지막 ≤1.2 ms를 스핀 대기합니다(`presenterPaced`, `spinGuardNs = 1_200_000`, 1프레임 넘게 밀리면 재고정). `tools/verify_pacing.py` 모델(600프레임, Android식 0.8~2.9 ms sleep 초과): 20단계 sleep-only → **더블 vsync 65프레임, 최대 표시 간격 33.33 ms**; 21단계 → **놓친 vsync 0, 16.667 ms 일정**. `GlesPresenter.holdLastGpuFrame()`은 같은 GPU 완성 프레임이 같은 필터/비율로 이미 화면에 있으면 `eglMakeCurrent`/GL 드로우/`eglSwapBuffers` 없이 즉시 반환해 스왑을 절반으로 줄입니다(유지 50%일 때 60 → 30회/s). `RuntimeSession::setStepYieldFlag()`로 렌더 스레드의 드로리스트 가져오기가 5,000스텝 `step()` 호출을 64 게스트 스텝마다 중단시킬 수 있습니다(`android_jni.cpp`가 `&g_renderFrameWaiting` 전달).
- **v1.0.0을 향한 21단계 기능 — MCPX APU / AC'97 (ACI) MMIO 기반(1단계)**: 새 `McpxApu` 장치(`include/cairn/mcpx_apu.hpp`, `src/mcpx_apu.cpp`)를 `GuestMemory`(`attachApu`)와 `RuntimeSession::apu()`에 연결하고 시작할 때마다 리셋합니다. 주소 창과 레지스터 오프셋은 xboxdevwiki *Memory*/*ACI*와 xemu 참고 구현(`hw/xbox/mcpx/apu/apu_regs.h`, `apu.c`, `aci.c`, `hw/audio/ac97.c`)에서 확인했습니다: APU **0xFE800000~0xFE87FFFF**(0x80000; 0x20000바이트 메인 레지스터 파일, VP 0x20000·GP 0x30000·EP 0x50000 서브영역은 접근을 받고 0을 읽음) — `NV_PAPU_ISTS` 0x1000(W1C), `IEN` 0x1004, `FECTL` 0x1100(TRAPPED면 `FETINTSTS`, ISTS & IEN으로 GINTSTS 계산), `FENADDR` 0x115C, `FEDECMETH` 0x1300·`FEDECPARAM` 0x1304, `FEMEMADDR` 0x1324·`FEMEMDATA` 0x1334(게스트 메모리로 notify 매직 쓰기), `SECTL` 0x2000, `XGSCNT` 0x200C(60 Hz 가상 블랭크마다 25 APU 프레임 = 800샘플 증가), 보이스 베이스 `VPVADDR` 0x202C, `VPSGEADDR` 0x2030, `VPSSLADDR` 0x2034, `GPSADDR` 0x2040, `GPFADDR` 0x2044, `EPSADDR` 0x2048, `EPFADDR` 0x204C, 보이스 리스트 0x2054~0x2074, `GPRST` 0xFFFC; ACI **0xFEC00000~0xFEC00FFF** — AC'97 믹서 NAM 0x000~0x0FF(16비트 워드 레지스터; Sigmatel STAC9700 ID 0x8384/0x7600, Extended Audio ID 0x0809, 48 kHz 0xBB80, powerdown ready 0x000F, VRA/VRM 레이트 게이트, 리셋 레지스터 0x00)와 버스 마스터 NABM 0x100~0x17F(PCM In 0x100, PCM Out 0x110, Mic In 0x120, SPDIF Out 0x170; BDBAR/CIV/LVI/SR(DCH)/PICB/PIV/CR(RPBM, RR), GLOB_CNT 0x2C, GLOB_STA 0x30 — codec-ready 비트 8 항상 설정, CAS 0x34). 오디오 합성·VP 보이스 처리·GP/EP DSP·DMA 엔진은 아직 없고 기존 `AudioBuffer`/`CairnAudioSubmit`/`CairnAudioTone` 훅은 그대로입니다.
- **테스트**: `cairn_tests` **6,761개 검사**(+204: CairnXidRead 10,000회 스로틀, 오디오/타이밍 접기, APU/AC'97 MMIO 읽기·쓰기·리셋·codec-ready·FEMEMDATA·IRQ, 세션 연결, 협력적 스텝 양보); 비트 동일 `triangle.xbe` 80M FB FNV `0xCD72D7837A8E2902`, RAM FNV `0x5DB455078989F8B9`, 로그 82줄 `0xCD92A07162DC2D04`; `hello.xbe` 20M `0xB31F5AC0E63223DB`; `tools/verify_pacing.py` 61/61, `tools/verify_ui_layout.py` 통과. 정직한 한계: CRNS 세이브 스테이트에 `McpxApu` 상태가 아직 포함되지 않고, 60 FPS 스터터 완화의 실기기 확인은 대기 중입니다.

## 20단계 새 기능 (19단계 위에)

- **20단계 (`v0.9.0-dev`) — 완성 프레임 동기화(60 FPS 깜빡임 박멸), 알파 블렌딩, 입력 데모**: v0.8.1-dev Galaxy A15 실행은 GPU 폴백 0건이었지만 60 FPS에서 화면이 깜빡이고 완전히 검게 나오기도 했습니다(`FPS 57.9 · 스텝 189550000` 스크린샷이 새까맘). 원인: `nativeRenderGpuDrawList()`가 게스트 프레임이 아니라 이전 가져오기 이후 스테핑 스레드가 기록한 PGRAPH 명령을 그대로 돌려줬습니다 — 30 FPS 가져오기는 nxdk 프레임 하나(약 403명령)를 통째로 담아 항상 완전했지만, 60 FPS 가져오기(≈게스트 프레임 주기)는 프레임 중간에 떨어져 전체 clear만 온 목록은 검은 화면, clear+삼각형 목록은 디버그 텍스트가 빠지고, 텍스트만 온 목록은 다른 교대 FBO 텍스처(두 번 전 화면) 위에 그려졌습니다. 이제 `Nv2aPgraph`는 스테이징 목록을 비공개로 두고 **프레임 경계**에서만 완성 프레임으로 승격합니다: `PCRTC_START` 스캔아웃 플립(`Nv2a2D`가 대기 중인 푸시버퍼를 먼저 실행한 뒤 `notifyFrameBoundary()` 호출 — nxdk pbkit / D3D 스왑), PGRAPH `FLIP_INCREMENT_WRITE`·`FLIP_STALL`, `CairnFramePresent`(`RuntimeSession::step`), 플립이 한 번도 없을 때의 `NV097_WAIT_FOR_IDLE`(싱글 버퍼 홈브루), 게스트 정지(한 번 그리고 끝나는 `CAIRNX-3D-Demo.xbe`류). `renderGpuDrawList()`는 준비된 프레임만 직렬화하고 새 프레임이 없으면 0(“유지”)을 돌려줍니다. 오버플로 시에는 다음 경계까지 스테이징 꼬리를 버립니다. `GlesPresenter.holdLastGpuFrame()`이 텍스처 회전 없이 마지막 완성 프레임을 다시 표시하므로, `PlayerActivity`는 `drawBytes == 0`(과 일시적 overflow/bufsize)에서 CPU 프레임버퍼로 떨어지지 않고 마지막 완성 화면을 유지합니다. 호스트 검증: `nxdk-sample-triangle.xbe` 3억 스텝을 115k 스텝/가져오기(≈60 Hz), 57.5k(≈120 Hz), 40k, 20k, 5k 스텝/가져오기와 지터 4종으로 돌려 **표시 1,475프레임 전부 완전, 부분 0·검정 0**; `CAIRNX-3D-Demo.xbe`도 856 B 그대로. v1.0.0을 향한 20단계 기능: NV097 알파 블렌딩 `SET_BLEND_ENABLE`(0x0304)·`SET_BLEND_FUNC_SFACTOR`(0x0344)·`DFACTOR`(0x0348)와 GL식 11개 팩터를 CPU 래스터라이저 2종과 GLES 3.0 드로리스트 렌더러에 구현(CGD1 플래그 bit 5 + 예약 u16의 팩터 니블, `glBlendFunc`, FBO 알파 불투명 유지, 상수-색 팩터나 정점 알파가 아닌 컴바이너 알파는 `blend` -8 폴백), 그리고 자체 제작 `CAIRNX-Input-Demo.xbe`(`tools/make_input_demo_xbe.py`): `CairnXidRead`(버튼·트리거·양 스틱)를 읽어 알파 블렌딩 버튼/트리거 표시등 8개와 좌/우 스틱 3×3 마커를 그라디언트 위에 GPU 경로로 그리고 매 프레임 `PCRTC_START` 플립으로 완성하는 무한 루프. `cairn_tests` **6,557개 검사**(+251) 통과.

### 19단계 (이전)

- **19단계 핫픽스 (`v0.8.1-dev`) — GPU 폴백 원인 제거**: v0.8.0-dev 실기기 로그의 `[GPU3D] GPU drawlist fallback; using CPU rasteriser`(이후 CPU 11.4 FPS) 원인을 호스트에서 재현했습니다. 렌더 스레드 한 번의 드로리스트 가져오기가 nxdk `triangle.xbe` 프레임 2개를 건너뛰면(프레임당 약 410~646명령) 2 × 646 = 1,292명령이 이전 `kNv2aGpuDrawMaxCommands = 1024` 상한을 넘어 `failGpuDrawList()`가 오프로드를 세션 내내 꺼버렸습니다. 이제 상한을 **4096**으로 올리고(2프레임 이상 수용), Java direct `ByteBuffer`는 256 KiB에서 필요한 만큼만 최대 3 MiB까지 늘리며(최악 2,605,108 B), `GlesPgraphRenderer` VBO는 221 KiB(6,144 정점 = 1,024 쿼드) 그대로 두고 긴 동일 상태 배치를 연속 드로우로 나눕니다. 폴백 사유를 한 줄 로그에 명시(`overflow` / `bufsize` / `readback` / `combiner` / `texture` / `prim` / `off`)하고, 일시적 `overflow`·`bufsize`는 그 프레임만 CPU로 표시한 뒤 GPU 오프로드를 유지합니다(치명적 GL/컴바이너 오류는 기존처럼 CPU 폴백). 호스트 재현: 이전 코드는 `bpr=200`(1M 스텝/가져오기)에서 프레임 61·스텝 61,000,000에 `cmds=1024 overflow`로 -1; 수정 후 같은 조건·지터 5종(150M 스텝, 5k~600k 스텝/가져오기)에서 0 폴백, GPU 프레임 290~318개, `CAIRNX-3D-Demo.xbe` 856 B(7명령+텍스처1) GPU 경로 확인. `cairn_tests` **6,557개 검사**(+114) 통과.
- **화면 상하 반전 수정 (원인 확인)**: 18단계 Galaxy A15 스크린샷에서 GPU 3D 프레임 전체가 거꾸로 보였습니다. `GlesPgraphRenderer` 버텍스 셰이더가 게스트 `y = 0`(위)을 NDC `+1`(= FBO 행 `HEIGHT-1`, 텍스처 `v = 1`)로 보냈는데, `GlesPresenter`는 CPU 업로드 프레임(행 0 = 게스트 위)처럼 화면 위에서 `v = 0`을 샘플링했습니다. 이제 셰이더가 게스트 y를 NDC `y / HEIGHT * 2 - 1`로 보내 게스트 행 `y`가 FBO 행 `y`(= 텍스처 `v = y / HEIGHT`)에 놓이고, 삼각형 스크리소도 게스트 클립 행을 그대로 씁니다(`HEIGHT - clipY1` 대신 `glScissor(clipX0, clipY0, w, h)`). 컬링은 꺼져 있어 와인딩 변화로 사라지는 삼각형이 없고, 텍스처 스냅샷은 행 0을 먼저 업로드하므로 게스트 `v = 0`은 여전히 텍스처 `v = 0`을 샘플링합니다. 이제 CPU 프레임과 GPU FBO 프레임이 같은 "왼쪽 위가 원점" 배치를 씁니다. 계약은 `nv2a_pgraph.hpp`의 `nv2aGpuVertexNdcY()` / `nv2aGpuScissorRect()`에 있고, `tools/verify_gpu_batch.py`가 FBO 행 순서 + 프리젠터 UV 샘플링을 모델링해 nxdk `triangle.xbe`풍 RGB 삼각형과 `CAIRNX-3D-Demo.xbe`풍 텍스처 쿼드에서 왼쪽 위가 왼쪽 위로 남는지(반전된 프리젠터라면 실패하는지) 확인하고, Java 셰이더 소스가 해당 공식을 유지하는지 정적 검사하며, 실제 캡처한 `triangle.xbe` / `CAIRNX-3D-Demo.xbe` CGD1 프레임도 재생합니다.
- **30 / 60 FPS 상한 (실제 해제)**: 18단계 A15 로그는 **30 FPS** 상한에서 **프레임당 8.31 ms**를 보였습니다. `비디오/품질 설정`에 `FPS 상한: 30 FPS (기본)` / `60 FPS (배터리·발열 증가)`가 추가됐고(SharedPreferences `video_fps_cap`, 게임별 프로필 `fps=`), 렌더 루프는 매 프레임 간격(`1e9 / 상한` ns)을 계산하며 Auto 프레임 스킵 기준도 같은 상한을 따릅니다. 기본은 30 FPS라 사용자가 켜기 전까지 동작은 그대로입니다.
- **GPU 3D 오프로드 2단계 — 1단계 텍스처 레지스터 컴바이너**: `PgraphCombinerFastPath`(16단계 컴바이너 캐시와 함께 캐시)가 컴바이너 체인을 `DiffusePassthrough`(기존), `TextureReplace`(최종 컴바이너 `D = T0`, `A = B = C = ZERO`, T0를 덮어쓰는 스테이지 없음), `TextureModulate`(최종 `A = T0, B = V0` 또는 일반 스테이지 1개 `ab = T0 * V0 -> R0` + 최종 `D = R0`)로 분류합니다. 이들은 텍스처 스냅샷을 기록하고 GPU에서 `uTexMode` 1(정점 색 × 텍셀) 또는 2(텍셀만)로 실행됩니다. CGD1 삼각형 **플래그 비트 4**가 replace를 나릅니다(v1 형식의 나머지는 그대로, 이전 프레임은 계속 modulate). 다단계 체인, C0/C1 팩터, 닷 프로덕트, mux, 출력 매핑, replace에서 T0를 덮어쓰는 스테이지, 텍스처 스테이지 0이 NONE/꺼진 컴바이너 텍스처 드로우는 모두 `None`으로 남아 이전처럼 기준 CPU 래스터라이저로 폴백합니다. `textureReplace`는 `planGpuDrawBatches()`의 삼각형 배치 상태에 포함되므로 modulate/replace 삼각형이 섞여 병합되지 않습니다.
- **테스트·비트 동일성**: `cairn_tests` **6,557개 검사** 통과(+109: 19단계 컴바이너 분류, modulate/replace CPU 기준 픽셀, CGD1 플래그 바이트, 폴백 사례, `textureReplace` 배치 분리, 방향 헬퍼). 캡처 OFF `triangle.xbe` 80M의 프레임버퍼 FNV `0xCD72D7837A8E2902`, RAM FNV `0x5DB455078989F8B9`, 로그 82줄 `0xCD92A07162DC2D04`(캐시 ON/OFF 동일), `hello.xbe` 20M `0xB31F5AC0E63223DB`, 오프로드 모드 프레임버퍼 FNV `0xC29A7452CEC88383` 모두 그대로입니다. `tools/verify_gpu_batch.py`는 합성 케이스, 방향 검사, 캡처한 `triangle.xbe`(646명령 → 13배치)와 `CAIRNX-3D-Demo.xbe`(7명령 → 3배치) 프레임 모두 통과합니다. `tools/verify_ui_layout.py` 통과(겹침 0), 4개 국어에 새 FPS 문자열 반영.

### 18단계 (이전)


- **Galaxy A15 `FPS 3.5`의 원인 (실제 드로리스트 트래픽으로 확인)**: `triangle.xbe` 호스트 캡처(80M 스텝, GPU 프레임 42개)에서 명령은 **25,684개 = CLEAR 25,291 + TRIANGLE 393**, 즉 **프레임당 193~646개(평균 611.5개)**이며 clear의 99.5%가 *부분 사각형*(`TRIANGLE DEMO / FRAMES: …` 글자 상자; 전체 화면 clear는 262개뿐)이었습니다. 17단계는 명령마다 GL 호출을 따로 했습니다 — CLEAR 하나에 약 7번(`glEnable(SCISSOR_TEST)` + `glScissor` + `glColorMask` + `glClearColor`/`glClearDepthf` + `glClear`) → **프레임당 약 4,800번의 GL 호출**, 그리고 타일 기반 GPU(Mali-G57 MC2)에서 스크리소드 `glClear`는 fast clear를 못 쓰고 타일 로드/스토어와 렌더 패스 분할을 강제합니다. 에뮬레이션은 병목이 아니었습니다: HUD의 스텝 속도는 16단계와 같은 ~6.4M/s였고, 3.5 FPS의 프레임 시간(~286 ms)은 프레임당 약 600번의 부분 clear와 맞아떨어집니다.
- **GPU 3D 실행 배치** (`src/nv2a_gpu_drawlist.cpp`의 `planGpuDrawBatches()`를 `GlesPgraphRenderer.java`가 그대로 구현):
  - **FullClear** — 640×480 전체를 덮고 색이 완전한 불투명 색(RGB 세 채널 모두)이거나 깊이 전용인 CLEAR는 **스크리소 없는 빠른 전체 화면 `glClear` 한 번**으로 유지.
  - **ClearQuads** — `(clearFlags, channelMask, 색, 깊이)` 상태가 같은 인접 CLEAR를 **정점 버퍼 드로우 하나**로 병합: 병합된 clear마다 정점 6개(삼각형 2개 → 정확히 픽셀 사각형 `x0..x1` / `y0..y1`), 컬러 마스크·깊이 마스크·깊이 값은 원래 clear와 동일(깊이 전용 clear는 `GL_ALWAYS` + `glDepthMask(true)` + `glColorMask(false,false,false,false)`로 깊이를 씁니다), 스크리소 테스트 없음·clear마다 상태 변경 없음.
  - **Triangles** — 렌더 상태(클립 사각형, 깊이 테스트/함수/마스크, 컬러 마스크, 텍스처 인덱스·필터)가 같은 인접 TRIANGLE을 삼각형당 정점 3개로 한 드로우에 병합.
  - 배치 계획은 명령 **순서를 바꾸지 않고** no-op clear/삼각형은 끊지 않고 건너뜁니다 → 결과는 명령을 스트림 순서대로 실행한 것과 동일합니다. 캡처된 `triangle.xbe` 실행에서 명령은 **42프레임 동안 548배치 = 프레임당 13.0 드로우 콜(최대 15)**로 줄었습니다(프레임당 ~611명령 대비). 646명령짜리 캡처 프레임 하나는 전체 clear 6 + 쿼드 배치 4(사각형 640개) + 삼각형 배치 3 = **13 드로우 콜**입니다. 계획 비용은 호스트에서 프레임당 ~1.3 µs.
- **렌더/에뮬레이션 분리**: `STEP_BATCH`를 20,000 → 5,000스텝(네이티브 락 점유 ~3 ms → ~0.8 ms)으로 줄이고, 렌더 스레드가 `nativeRenderGpuDrawList()`에서 기다리는 동안(`g_renderFrameWaiting`) `nativeStepSession()`이 한 번 양보하도록 해서 30 fps 드로리스트 가져오기가 에뮬레이션 배치 뒤에 줄 서지 않게 했습니다. `GlesPresenter.consumePgraphStatsSummary()`가 프레임당 드로우 콜 vs 명령 수·GPU측 ms/프레임을 보고하며, **10초마다 한 줄** `[GPU3D]` 로그를 logcat과 앱 안 실행 로그에 함께 남깁니다(새 JNI `nativeAppendLog`, 총 **JNI 심볼 26종**; 폴백 안내도 이 로그에 기록).
- **의미 검증**: `cairn_tests` **6,083개 검사** 통과(+503: 같은 상태 연속, 모든 상태 분할, 전체 화면 fast path, 부분 채널 마스크, 깊이 전용 clear, clear/삼각형 순서, no-op, 40글자 nxdk풍 텍스트 실행, 명령 목록과 계획을 대조하는 검증기). `tools/verify_gpu_batch.py`는 numpy로 배치 실행과 기준 실행(명령마다 스크리소드 clear)을 시뮬레이션해 7개 합성 경계 사례와 실제 캡처한 `triangle.xbe` CGD1 프레임(646명령 → 13배치)의 컬러·깊이 버퍼가 픽셀 단위로 동일함을 확인합니다.
- **비트 동일 CPU 경로 유지**: 캡처 OFF / 캡처 전용 `triangle.xbe` 80M 스텝의 프레임버퍼 FNV `0xCD72D7837A8E2902`, RAM FNV `0x5DB455078989F8B9`, 로그 82줄 `0xCD92A07162DC2D04`; `hello.xbe` 20M `0xB31F5AC0E63223DB`; 블록 캐시 ON/OFF 동일. 호스트 벽시계 17단계 vs 18단계(3회 중앙값, 교차 측정, x86-64): 캡처 OFF 2,176.8 vs 2,175.4 ms, 오프로드 ON 1,641.7 vs 1,577.4 ms(네이티브 런타임은 그대로이고 배치는 GPU 렌더러에 있어 데스크톱 호스트로는 측정할 수 없음).

### 17단계 (이전)

- **`Nv2aPgraph` GPU 3D 드로리스트 캡처** (`include/cairn/nv2a_pgraph.hpp`, `src/nv2a_gpu_drawlist.cpp`): GPU 오프로드 캡처가 켜지면 모든 `CLEAR_SURFACE`(전체 화면 또는 부분 사각형 — nxdk 디버그 텍스트는 게스트가 흰색 clear 사각형으로 그리므로 모든 clear를 기록하면 CPU 오버레이 없이도 `TRIANGLE DEMO / FRAMES: …` 글자가 보존됨)와 디퓨즈/레거시 텍스처 0 삼각형을 CPU 래스터라이저가 쓰는 상태(화면 좌표 정점 + RGBA + UV, 깊이 테스트/함수/마스크, RGB 컬러 마스크, 클립 사각형, 선택적 텍스처 0 스냅샷)와 함께 기록합니다. 캡처가 꺼져 있으면(기본값) 아무것도 기록하지 않고 모든 픽셀/해시가 그대로이며, 캡처 ON + 오프로드 OFF는 CPU 래스터라이저가 계속 실행되어 출력이 캡처 OFF와 비트 동일합니다.
- **`RuntimeSession::renderGpuDrawList()`**: 오프로드가 켜져 있는 동안 대기 중인 PGRAPH 푸시버퍼를 CPU 래스터화 없이 실행하고, 프레임 드로리스트를 리틀엔디언 `CGD1` 스트림(헤더, 텍스처 스냅샷, CLEAR/TRIANGLE 명령)으로 직렬화한 뒤 초기화합니다. 명령 상한(1,024개) 초과, 미지원 드로우(패스스루가 아닌 레지스터 컴바이너 체인, 선/점, 스냅샷 불가 텍스처), 또는 게스트가 컬러 표면을 읽는 경우(`GuestMemory` 읽기 감시)에는 `-1`을 반환하고 오프로드를 끄며 CPU 경로를 복원합니다.
- **Android GLES 3.0 GPU 3D 렌더러** (`GlesPgraphRenderer.java`, `GlesPresenter.drawGpuFrame()`, `PlayerActivity`, JNI `nativeSetGpuDrawOffload` / `nativeRenderGpuDrawList` — **JNI 심볼 25종**): 같은 `cairn-render` EGL/GLES 3.0 컨텍스트 안에서 GLSL ES 3.00 셰이더가 기록된 명령을 오프스크린 640×480 FBO(RGBA8 컬러 = 프리젠터의 현재 프레임 텍스처, DEPTH_COMPONENT24 렌더버퍼)에 그립니다. clear는 `glScissor` + `glClear`/`glClearColor`/`glClearDepthf`, 삼각형은 `glEnable(GL_DEPTH_TEST)`/`glDepthFunc`/`glDepthMask`/`glColorMask` + `glBufferSubData`/`glDrawArrays`(선택적 텍스처 0 샘플링)를 사용합니다. 결과는 기존 16단계 프리젠터 셰이더(Nearest/Bilinear/Sharpen, 4:3/16:9, 50:50 프레임 보간)로 흐릅니다. 셰이더/FBO/GL 오류나 드로리스트 실패는 3D 오프로드만 꺼지고(`try/catch`로 모든 GL 호출 감쌈) CPU 래스터라이저 + 16단계 소프트웨어 프레임 프리젠터로 폴백합니다 — 앱은 크래시하지 않습니다.
- **호스트 검증** (x86-64, `triangle.xbe` 80,000,000스텝, 500k 스텝마다 sync, 3회): 캡처 OFF 중앙값 1,723.1 ms, 캡처 ON(기록만) 1,737.5 ms(약 +0.8%), 오프로드 ON **1,177.7 ms**(CPU 래스터화 생략으로 호스트 전체 약 −32%); 캡처 OFF와 캡처 ON 전용의 프레임버퍼 FNV `0xCD72D7837A8E2902`, RAM FNV `0x5DB455078989F8B9` 동일. 드로리스트 재생은 42개 GPU 프레임에서 25,684개 명령(clear 25,291 + 삼각형 393)을 기록했고 폴백 0회; `hello.xbe` 20M 스텝은 변화 없음(2D 전용 → 드로리스트 비어 있음 → 소프트웨어 경로).
- **테스트**: `cairn_tests` **5,580개 검사** 통과(기존 5,391 + 드로리스트 기록/상태, 부분 사각형 clear, 오프로드 생략 + 읽기 감시, `CGD1` 직렬화, 텍스처 스냅샷, 미지원 폴백, 상한 초과, `RuntimeSession` API 신규 189).

### 16단계 (이전)

- **15단계가 폰에서 느려진 진짜 원인: Android debug APK의 네이티브 코드가 최적화 없이 빌드되고 있었음.** 15단계 APK의 `arm64-v8a` `libcairn_android.so`에서 최적화 없는 `-O0` 호출 패턴을 확인했습니다 — `rasterizeCombinedTriangle` 1,013명령 / `BL` 43회, `registerCombinerIsDiffusePassthrough` `BL` 11회(최적화된 ARM64 빌드는 약 610명령 / `BL` 7회, 71명령 / `BL` 0회)였는데, 호스트 벤치마크만 `-O2`로 컴파일되고 있었습니다. 이제 `CMakeLists.txt`가 Android `cairn_core` / `cairn_android` 타깃에 **`-O2`**를 강제합니다. 같은 `triangle.xbe` 80,000,000스텝 기준 호스트 프록시: 비최적화 빌드 **58,216 ms → 3,355 ms** 최적화(약 17배), 프레임버퍼/RAM 해시는 비트 동일.
- **진짜 Early-Z** (`src/nv2a_combiner.cpp`, `src/nv2a_pgraph.cpp`): 깊이 테스트(통과 시 깊이 기록 포함)를 디퓨즈 보간, 텍스처 샘플링, 레지스터 컴바이너 평가, `floatToByte` **이전**에 수행합니다. 가려진 픽셀은 셰이딩 계산을 전부 건너뛰고, Z는 깊이 테스트가 켜져 있을 때만 보간합니다. 출력은 비트 단위로 동일합니다.
- **컴바이너 판별 캐시**: `registerCombinerEnabled()` / `registerCombinerIsDiffusePassthrough()`를 트라이앵글마다 8단계 다시 훑는 대신 `processMethod()`/`reset()`에서 컴바이너 레지스터가 바뀔 때만(더티 플래그) 다시 계산합니다.
- **핫 루프 정리**: 행별 컬러/깊이/게스트 포인터 지역 변수화, 불변값 호이스팅, 알파 변환 제거(출력 알파는 항상 0xFF), 게스트 컬러 표면에 픽셀별 `std::memcpy` 대신 정렬된 32비트 저장(정렬되지 않은 행은 memcpy 폴백).
- **프리젠트 경로 정리**: `Nv2a2D::flushToFramebuffer()`는 스캔아웃이 640×480이면 XRGB8888→불투명 ARGB 변환을 디스플레이 프레임버퍼에 바로 씁니다(한 패스, scratch 복사 없음). `Framebuffer::presentGuestBuffer()` / `copyScaledTo()` / `copyScaledToFiltered()`는 1:1 복사를 fast path로 처리하고 픽셀마다 64비트 나눗셈 대신 열 매핑을 미리 계산합니다(출력 비트 동일).
- **OpenGL ES 3.0 GPU 프리젠터** (`GlesPresenter.java`, `PlayerActivity`, `NativeBridge.nativeRenderSourceFrame`): 렌더러 설정이 **OpenGL ES 3.0**이면 640×480 프레임을 direct `ByteBuffer`로 받아(JNI) `glTexSubImage2D`로 업로드하고, GLSL ES 3.00 셰이더로 **스케일링, 4:3 / 16:9 비율 맞춤, Nearest / Bilinear / Sharpen 필터, 50:50 프레임 보간을 GPU에서** 처리합니다. 기존 `SurfaceView`에 EGL + GLES 3.0 컨텍스트를 만들고, Vulkan / OpenGL ES 2.0 선택 또는 EGL/GLES 초기화·그리기 실패 시 기존 소프트웨어 `SurfaceView` / `Canvas` 프리젠터로 자동 폴백합니다(모든 GL/EGL 코드는 예외를 잡아 크래시하지 않음). 정직한 범위: **프리젠트만 가속** — x86 인터프리터와 NV2A PGRAPH 래스터라이저(드로우 콜, 버텍스 프로그램, 컴바이너)는 여전히 CPU에서 실행하며 게스트 3D 드로우 콜은 아직 GLES로 넘기지 않습니다.
- **호스트 벤치마크** (x86-64 데스크톱, `triangle.xbe` 80,000,000스텝, 블록 캐시 ON, 3회 중앙값 — 폰 측정값 아님):

  | 빌드 | 전체 시간 | 스텝 시간 | 속도 | 프레임버퍼 FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | 15단계 (`0d6cb82`) | 3,389.9 ms | 3,389.9 ms | 23.60 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | 16단계 | **3,365.5 ms** | **3,365.5 ms** | **23.77 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  `-O2`에서는 컴파일러가 픽셀별 호이스팅을 이미 대부분 해 둔 상태라 데스크톱 차이는 작습니다(다른 인터리브 측정: 3,459.1 → 3,355.4 ms, −3.0%). 블록 캐시 ON/OFF는 비트 동일(같은 해시, 같은 로그 82줄, 로그 해시 `0xCD92A07162DC2D04`). 16단계의 큰 이득은 위의 Android `-O2` 빌드와, 폰에서 매 프레임 스케일/필터/Bitmap/Canvas 작업을 덜어내는 GPU 프리젠터입니다.
- **테스트**: `cairn_tests` **5,391개 검사** 통과(기존 5,193 + Early-Z·컴바이너 캐시·정렬/비정렬 게스트 저장·프리젠트/필터 fast path·flush 보간 신규 198).

## 테스트 환경

| 항목 | 내용 |
|---|---|
| 기기 | 삼성 Galaxy A15 (SM-A155N) |
| SoC | MediaTek Helio G99 (2× Cortex-A76 + 6× Cortex-A55) |
| RAM | 6 GB |
| Android | Android 17 · One UI 9 |
| 실제 nxdk `samples/triangle` (`triangle.xbe`) | Galaxy A15에서 RGB Gouraud 삼각형 + 짙은 파란 배경 + `TRIANGLE DEMO / FRAMES: …` 글자 렌더링 확인(스크린샷 `downloads/CAIRNX-nxdk-triangle-first-boot.png`, 640×480; 픽셀 확인: 좌하단 `(244,5,6)` 빨강, 꼭대기 `(5,244,6)` 초록, 우하단 `(5,5,245)` 파랑, 배경 `(16,16,96)`) — 하드코딩 없음: 버텍스 프로그램·변환 상수·정점 배열·`DRAW_ARRAYS`는 모두 게스트 바이너리에서 나옴 |
| 실제 nxdk `samples/hello` (`hello.xbe`) | CRT + 게스트 스레드 + `XVideoSetMode` + `debugPrint`로 `Hello nxdk!` 23줄 렌더링(스크린샷 `downloads/CAIRNX-nxdk-hello-first-boot.png`) |
| 자체 제작 데모 | `CAIRNX-Hello-Test`, `CAIRNX-ColorBar-Test`, `CAIRNX-NV2A-Demo`, `CAIRNX-VFS-Demo.xiso`, `CAIRNX-3D-Demo`, `CAIRNX-Audio-Demo`, `CAIRNX-Bench-Demo`, `CAIRNX-CRT-Demo`, `CAIRNX-SEH-TEB-Demo`, `CAIRNX-C-Homebrew-Demo`, `CAIRNX-Input-Demo`, `CAIRNX-AC97-Demo` (릴리스에 올린 자체 제작 자산 12종, 전부 합성 테스트 이미지) |
| Phase 18 GPU 3D 오프로드 (Galaxy A15) | 실제 Mali-G57 MC2에서 배치 동작 확인: HUD `FPS 29.6 · 스텝 105990000 · 9.6M/s · 캐시 100%`; `[GPU3D] GLES3D 108 frames, 8.31 ms/frame, 9.0 drawCalls/frame, 416.5 cmds/frame (clear 44296 -> fullClear 454 + quadBatch 289 [43842 quads], tri 681 -> batch 227), 29.8 fps`. 스크린샷에서는 GPU 3D 프레임 전체가 **상하 반전**되어 보임(17단계 버그) → 19단계에서 수정(방향은 호스트에서 검증, 실기기 확인 대기) |
| CI | GitHub Actions `desktop-core`(9,011 검사) + `android-apk` 모두 `main`에서 성공 |
| APK 검사 | zip 무결성, `arm64-v8a` + `armeabi-v7a` 네이티브 라이브러리의 **JNI 심볼 26/26**, 4개 로케일(EN/KO/ZH/JA), 런처 아이콘 13종 |

> 외부에서 빌드된 nxdk 바이너리는 테스트 입력으로만 쓰며 이 저장소와 릴리스에 재배포하지 않습니다.

## 다운로드 및 설치

빌드된 debug APK는 [Releases 페이지](https://github.com/9070GRE/cairn-xbox/releases)에 있습니다.

**현재 Dev 릴리스(롤링):** [`dev` — CAIRNX Dev Builds (Rolling), 최신 빌드 v0.11.0-dev](https://github.com/9070GRE/cairn-xbox/releases/tag/dev) — `CAIRNX-v0.11.0-dev-debug.apk` (Phase 22 · AC'97 PCM Out 버스마스터 DMA → AudioBuffer, `CAIRNX-AC97-Demo.xbe`, MCPX APU/AC'97 레지스터 기반, XID 로그 폭주 박멸, 60 FPS 프레임 페이싱·유지 fast path·협력적 스텝 양보, 완성 프레임 동기화, 알파 블렌딩, CAIRNX-Input-Demo, 30/60 FPS 상한, `-O2`). 모든 개발 빌드(v0.1.0-dev → v0.8.1-dev → …)는 이 하나의 롤링 Dev 릴리스에 묶이며, 정식 빌드는 별도 Stable 채널로 묶을 예정입니다.

1. Android 폰에서 릴리스 페이지를 열고 **`CAIRNX-v0.11.0-dev-debug.apk`** 와 **`CAIRNX-AC97-Demo.xbe`** 를 내려받습니다.
2. 내려받은 파일을 알림창이나 파일 관리자에서 눌러 설치를 시작합니다.
3. Android가 설치를 막으면 사용한 브라우저/파일 관리자에 **알 수 없는 앱 설치**를 허용한 뒤 APK를 다시 누릅니다.
4. 예전 CAIRNX가 설치되어 있다면 덮어쓰기 설치를 먼저 시도하세요. 개발 빌드는 CI마다 바뀔 수 있는 임시 debug 키로 서명되므로, Android가 **"앱이 설치되지 않음"** 이라고 하면 기존 CAIRNX를 삭제하고 다시 설치합니다.
5. CAIRNX를 열고 **＋ Add game file** 로 함께 제공되는 테스트 `.xbe` / `.xiso` 파일(또는 사용 권한이 있는 본인 파일 — 직접 빌드한 nxdk 샘플 등)을 고른 뒤 **▶ Run** 을 누릅니다.

> [!NOTE]
> 릴리스 빌드는 Play Store용이 아닌 debug 서명 개발 APK입니다(`minSdk` 26, `targetSdk` 37). Xbox 펌웨어·BIOS·게임 파일은 들어 있지 않으며, 앱 안의 파일 선택기로 본인이 사용 권한이 있는 `.xbe` / `.xiso` 파일을 넣어야 합니다.

## 현재 동작 범위 (0~22단계)

- **라이브러리·검사** — PPSSPP풍 어두운 게임 카드, 지속 URI 권한을 쓰는 SAF 파일 선택기, `.xbe` / `.xiso` 메타데이터 검사, 최근 파일, 4개 국어 UI.
- **XBE 로더·32비트 x86 인터프리터** — 64 MiB 게스트 RAM, 커널 thunk 패치, ModR/M + SIB, ALU/플래그, 문자열 명령, x87 FPU 부분 집합, SSE(MOVSS/UPS/APS, ADD/SUB/MUL/DIV, SQRT/RSQ/RCP, MIN/MAX, UCOMISS, CVT*, SHUFPS, UNPCK*, LDMXCSR/STMXCSR, 펜스), x86 기본 블록 디코드 캐시(4,096 슬롯, 자기수정 코드 안전, ON/OFF 토글), `PerfStats`.
- **BIOS 없는 xboxkrnl HLE** — 메모리/풀/연속 할당(`0x80000000` 커널 VA 별칭 포함), 이벤트/뮤턴트/세마포어, 타이머, 협력적 게스트 스레드(`PsCreateSystemThreadEx`, `NtWaitForSingleObject`, `PsTerminateSystemThread`), 게스트 ISR/DPC 복귀 트램펄린을 쓰는 DPC/인터럽트 전달, 파일 I/O + `.xiso` `D:` / 메모리 `T:` / `U:` VFS와 호스트 저장(`HostSaveStore`), CRNS v2/v3 세이브 스테이트, 실제 xboxkrnl export 약 100종.
- **화면·입력** — **30 / 60 FPS 상한** 설정이 있는 렌더 루프; 640×480 프레임을 위한 **OpenGL ES 3.0 GPU 프리젠터**(텍스처 업로드·스케일링·4:3/16:9·Nearest/Bilinear/Sharpen·프레임 보간을 GLSL ES 3.00 셰이더로)와 **17/18/19단계 GPU 3D 드로리스트 렌더러**(배치된 clear — 전체 화면 `glClear` + 병합 쿼드 드로우 — 와 배치된 디퓨즈/텍스처 0 삼각형, 1단계 텍스처 modulate/replace 레지스터 컴바이너 포함을 왼쪽 위 원점 오프스크린 FBO에 렌더링), 자동 소프트웨어 `SurfaceView`/`Canvas` 폴백; 3층 컨트롤러 스택(가상 터치 패드, 물리 USB/블루투스 패드, 공통 네이티브 백엔드), 실행 로그가 있는 퀵 메뉴(10초마다 `[GPU3D]` 배치 요약 줄 포함), 비디오/오디오/품질 설정(0.5x 240p~2.25x 1080p, 16:9, 프레임 스킵/보간, FPS 상한 30/60, Nearest/Bilinear/Sharpen).
- **NV2A 그래픽** — 2D MMIO 프레임버퍼(`PCRTC_START`), PFIFO DMA 푸셔(PRAMIN/RAMHT/DMA 컨텍스트, jump/call/return), PGRAPH 레지스터 창 + `FIRE_INTERRUPT` 트랩, NV2A 버텍스 프로그램(VP) 인터프리터, NV097 변환/상수/배열 드로우 메서드, **레지스터 컴바이너 기초**, Z버퍼·텍스처 0·컬링·백페이스 컬링·게스트 표면 기록을 갖춘 640×480 소프트웨어 래스터라이저.
- **오디오** — 48 kHz 스테레오 16비트 링 버퍼, `CairnAudioSubmit`/`CairnAudioTone` HLE 훅, Android `AudioTrack` 스트림, 21단계 **MCPX APU / AC'97 (ACI) MMIO 레지스터 기반**과 22단계 **AC'97 PCM Out 버스마스터 DMA 엔진**(`McpxApu::pumpPcmOut`: 32엔트리 BDL 순회, 실제 게스트 RAM 16비트 스테레오 PCM, IOC/BUP, CIV/LVI/PIV/PICB/SR, NAM 뮤트 × 볼륨 게인, 48 kHz 리샘플 → `AudioBuffer`; 60 Hz 가상 블랭크마다 800프레임 펌프, 기기에서는 `nativeReadAudio` → `pumpAc97Audio`가 실시간 페이싱). PCM In/Mic In/SPDIF Out은 여전히 레지스터 전용이고 MCPX APU VP 보이스·GP-EP DSP는 아직 에뮬레이션하지 않습니다.
- **Android 앱** — `CAIRNX` 이름, 런처 아이콘, 4개 국어, JNI 심볼 26종, 지속 저장과 게임별 설정 프로필; Android 네이티브 라이브러리는 `-O2`로 빌드.

## 소스에서 빌드·테스트

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 9,011 검사
./build/cairn --inspect my.xbe
./build/cairn --run my.xbe --max-steps 20000000
```

Android debug APK는 GitHub Actions(`desktop-core` + `android-apk`)로 빌드되며, 워크플로 파일은 저장소 소유자가 관리합니다.

## 지원 언어

앱 UI는 기기 언어를 따릅니다: **English · 한국어 · 简体中文 · 日本語**. 이 README도 페이지 맨 위 링크로 같은 4개 국어를 지원합니다.

## 정직한 한계

- **상용 Xbox 게임은 부팅되지 않습니다.** 게임 호환성·속도·전체 부팅 지원을 주장하지 않습니다.
- VP 인터프리터는 분기/매크로 호출/컨텍스트 쓰기가 없고, 정점 배열은 `F`/`S32K`만 지원하며, 지오메트릭 클리핑이 없습니다.
- 레지스터 컴바이너는 픽셀별 CPU 평가기(셰이더 컴파일/캐시 없음)입니다: 텍스처 슬롯 0(`t0`)만 샘플링하고 `t1`~`t3`은 `PS_TEXTUREMODES_NONE` 유지, `v1`(스페큘러)은 0이며, 블렌딩/알파 테스트/스텐실/포그 단계는 구현되지 않았습니다.
- 깊이/스텐실은 호스트 표면에만 있고 게스트 zeta 메모리에 쓰지 않으며, GPU 상태와 게스트 스레드는 CRNS 세이브 스테이트에 포함되지 않습니다.
- ARM64 JIT는 없습니다 — `BasicBlockCache`는 인터프리터 위의 사전 디코드 블록 캐시입니다. GLES 3.0은 프리젠트와 (17~19단계) NV2A PGRAPH `CLEAR_SURFACE` 사각형 + 디퓨즈/레거시 텍스처 0 삼각형, 1단계 텍스처 modulate/replace 레지스터 컴바이너를 오프스크린 640×480 FBO에 실행하며, CPU 래스터라이저는 기준 경로이자 폴백입니다(그 밖의 레지스터 컴바이너 체인, 선/점, 512px 초과·미지원 텍스처, 게스트 프레임버퍼 읽기). GPU 오프로드가 프레임을 맡는 동안 RAM의 게스트 프레임버퍼는 갱신되지 않고, 게스트 zeta 메모리 쓰기·하드웨어 클리핑은 없으며 GPU 상태는 CRNS 세이브에 포함되지 않습니다.
- 오디오: AC'97 PCM Out 버스마스터 DMA 경로(BDL → 게스트 RAM PCM → `AudioBuffer`)는 이제 실제 동작하지만 PCM In·SPDIF 재생·MCPX APU VP 보이스/GP-EP DSP·DirectSound는 에뮬레이션하지 않으며, `McpxApu`는 아직 CRNS 저장 상태에 없고, 가상 블랭크 펌프는 게스트 스텝 기준입니다(Android 오디오 스레드의 `nativeReadAudio` 펌프가 기기에서 실시간으로 DMA를 페이싱). FATX 하드디스크 스택도 없습니다.
- 16~18단계 호스트 벤치마크 수치는 **x86-64 데스크톱에서 `triangle.xbe`로 잰 값**이며 폰 측정값이 아닙니다. 18단계 배치는 Galaxy A15에서 확인됐습니다: HUD `FPS 29.6`, `드로우 콜 9.0/프레임`, 30 FPS 상한에서 `8.31 ms/프레임`(GPU 프레임이 16.7 ms 아래로 유지되면 이제 60 FPS 상한 설정으로 두 배 자주 표시할 수 있음). 19단계 상하 반전 수정, 30/60 FPS 상한, 1단계 텍스처 컴바이너 GPU 경로는 호스트(`cairn_tests` 6,557 검사, 합성·캡처 프레임의 `verify_gpu_batch.py` 방향 검사)와 CI 컴파일까지만 검증했으므로 **Galaxy A15 실기기 확인은 아직 남아 있습니다**(`triangle.xbe`와 `CAIRNX-3D-Demo.xbe`가 바로 서서 나오는지, `[GPU3D]` 로그의 드로우 콜 수가 예상대로인지 확인).

## 법적 고지

CAIRNX에는 Xbox 펌웨어, BIOS, 게임 이미지, 에셋, 독점 SDK 파일이 없습니다. 검증에 사용한 nxdk 샘플 바이너리는 제3자 오픈소스 빌드이며 여기서 재배포하지 않습니다. 사용 권한이 있는 소프트웨어만 사용하세요. 이 독립 프로젝트는 Microsoft와 제휴가 없으며 Xbox는 Microsoft의 상표입니다.

프로젝트 소스·아키텍처 문서·로드맵: https://github.com/9070GRE/cairn-xbox
