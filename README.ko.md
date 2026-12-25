[English](README.md) | **한국어** | [简体中文](README.zh-CN.md) | [日本語](README.ja.md)

# CAIRNX

[![Galaxy A15 실기 테스트](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#테스트-환경)
[![저사양 Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#현재-동작-범위)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#현재-동작-범위)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#지원-언어)
[![Status: Phase 15 · v0.5.0-dev](https://img.shields.io/badge/status-phase%2015%20%C2%B7%20v0.5.0--dev-yellow)](#현재-동작-범위)

CAIRNX(네이티브 코어와 CLI 이름은 `cairn`)는 **초대 Xbox(2001)** 용 실험적 에뮬레이터로, RAM과 CPU가 넉넉하지 않은 **저사양 Android 스마트폰**을 위해 만들어졌습니다. PPSSPP를 닮은 어두운 UI, 가벼운 게임 라이브러리, 간단한 APK 설치, 4개 국어(English, 한국어, 简体中文, 日本語), 그리고 `org.cairn.xbox` 애플리케이션 ID를 사용합니다.

> **현재 상태:** 15단계 구현 완료(`v0.5.0-dev` 프리릴리스 계열). 14단계는 실제 외부 빌드 **nxdk** `samples/triangle` 3D 돌파입니다 — 게스트가 직접 올린 버텍스 프로그램·변환 상수·정점 배열·`DRAW_ARRAYS` 패킷만으로 RGB Gouraud 삼각형이 렌더링되며, Galaxy A15 실기기에서 확인했습니다. 15단계는 그 실기기 로그에서 드러난 문제를 해결합니다: **GPU IRQ/DPC 반복 로그 억제와 로그 상한**, **래스터라이저 핫패스 경량화**, **NV2A 레지스터 컴바이너 기초**(nxdk pbkit 샘플이 실제로 쓰는 상태).

## 15단계 새 기능

- **반복 로그 억제** (`KernelHle::throttleRepeatLog`): 실기기 로그를 가득 채우던 이벤트 — `[HLE] GPU IRQ -> ISR`, `[HLE] GPU IRQ -> DPC`, `[HLE] KeInsertQueueDpc`, `[HLE] NtPulseEvent`, `[HLE] NtWaitForSingleObject ... blocked on event (idle)` — 는 종류별로 처음 **3회**만 그대로 기록합니다. 이후에는 개수만 세고, **100회**가 접힐 때마다 요약 1줄을 남깁니다:
  `[HLE] GPU IRQ/DPC summary: isr=N dpc=N queued=N pulse=N waits=N` (세션 종료 시 남은 개수도 한 번 더 요약).
  실제 `nxdk` `triangle.xbe` 80,000,000스텝: 세션 로그가 **2,048줄 이상 → 82줄**로 줄었고(실기기에서 받은 2,050줄짜리 로그도 같은 방식으로 약 82줄, 약 96% 감소), IRQ/DPC 횟수(896 ISR / 896 DPC)는 그대로입니다.
- **로그 링 버퍼 상한**: `KernelHle`은 최신 400줄만 유지합니다(가장 오래된 줄부터 삭제, `droppedLogs`가 삭제 횟수, 시퀀스 번호로 `drainNewLogs()`가 정확히 동작). Android JNI 세션 로그는 새 `SessionLogBuffer`(`include/cairn/session_log.hpp`)를 쓰며 400줄 상한과 `[SESSION] showing latest 399 log lines (N older lines trimmed)` 머리글을 유지합니다 — 오래 실행해도 로그가 무한히 커지지 않습니다.
- **래스터라이저 핫패스** (`nv2a_pgraph.cpp`, `guest_memory.cpp`, `nv2a.cpp`): `GuestMemory::ramWritePointer()/ramReadPointer()/notifyRamWrite()` 추가, `drawTriangle`은 트라이앵글마다 게스트 표면 포인터를 한 번만 계산하고 픽셀별 깊이/컬러 마스크/기록을 인라인 처리, `CLEAR_SURFACE`는 행 단위 채우기 사용, `clearGuestColor`는 행 버퍼 하나를 재사용, `flushToFramebuffer`는 일반 RAM일 때 `memcpy` 한 번으로 스캔아웃 복사.
- **호스트 벤치마크** (x86-64 데스크톱, `triangle.xbe` 80,000,000스텝, 블록 캐시 ON, 3회 중앙값 — 폰 측정값이 아님):

  | 빌드 | 전체 시간 | 스텝 시간 | 속도 | 프레임버퍼 FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | 14단계 (`ac29d9b`) | 4,366.1 ms | 4,269.9 ms | 18.59 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | 15단계 | **3,418.3 ms** | **3,313.3 ms** | **24.14 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  → 프레임버퍼·RAM·EIP/레지스터·PGRAPH 통계가 비트 단위로 같은 상태에서 **전체 시간 −21.7% / 초당 스텝 +29.8%**. 블록 캐시 ON/OFF도 비트 동일(같은 해시, 로그 82줄, 로그 해시 `0xCD92A07162DC2D04`).
- **NV2A 레지스터 컴바이너 기초** (`src/nv2a_combiner.cpp`): NV097 `SET_COMBINER_COLOR_ICW` / `ALPHA_ICW` / `COLOR_OCW` / `ALPHA_OCW`(8단계), `SET_COMBINER_FACTOR0`/`FACTOR1`, `SET_COMBINER_CONTROL`, `SET_COMBINER_SPECULAR_FOG_CW0`/`CW1`(최종 컴바이너), `SET_SPECULAR_FOG_FACTOR`, `SET_SHADER_STAGE_PROGRAM`, `SET_SHADER_OTHER_STAGE_INPUT`를 해석·저장합니다. `runRegisterCombiner()`는 NV_register_combiners 모델(xemu `psh.c` 의미론)을 평가합니다: 일반 단계의 A×B(± 내적), C×D, 합 또는 `r0.a` 먹스, 입력/출력 매핑, ±1 클램프, blue→alpha를 포함한 AB/CD/SUM 목적지, 그리고 최종 컴바이너 `rgb = D + mix(C, B, A)`, `a = G`(`V1R0_SUM`, `EF_PROD` 포함). 실제 nxdk `triangle.xbe`가 설정하는 pbkit 기본 상태(0으로 채워진 폐기 단계 1개 + V0를 그대로 통과시키는 최종 컴바이너)는 디퓨즈 패스스루로 판별해 빠른 경로로 처리합니다.
- **테스트**: `cairn_tests` **5,193개 검사** 통과(기존 4,671 + 로그 억제·링 버퍼·`SessionLogBuffer`·레지스터 컴바이너 신규 522).

## 테스트 환경

| 항목 | 내용 |
|---|---|
| 기기 | 삼성 Galaxy A15 (SM-A155N) |
| SoC | MediaTek Helio G99 (2× Cortex-A76 + 6× Cortex-A55) |
| RAM | 6 GB |
| Android | Android 17 · One UI 9 |
| 실제 nxdk `samples/triangle` (`triangle.xbe`) | Galaxy A15에서 RGB Gouraud 삼각형 + 짙은 파란 배경 + `TRIANGLE DEMO / FRAMES: …` 글자 렌더링 확인(스크린샷 `downloads/CAIRNX-nxdk-triangle-first-boot.png`, 640×480; 픽셀 확인: 좌하단 `(244,5,6)` 빨강, 꼭대기 `(5,244,6)` 초록, 우하단 `(5,5,245)` 파랑, 배경 `(16,16,96)`) — 하드코딩 없음: 버텍스 프로그램·변환 상수·정점 배열·`DRAW_ARRAYS`는 모두 게스트 바이너리에서 나옴 |
| 실제 nxdk `samples/hello` (`hello.xbe`) | CRT + 게스트 스레드 + `XVideoSetMode` + `debugPrint`로 `Hello nxdk!` 23줄 렌더링(스크린샷 `downloads/CAIRNX-nxdk-hello-first-boot.png`) |
| 자체 제작 데모 | `CAIRNX-Hello-Test`, `CAIRNX-ColorBar-Test`, `CAIRNX-NV2A-Demo`, `CAIRNX-VFS-Demo.xiso`, `CAIRNX-3D-Demo`, `CAIRNX-Audio-Demo`, `CAIRNX-Bench-Demo`, `CAIRNX-CRT-Demo`, `CAIRNX-SEH-TEB-Demo`, `CAIRNX-C-Homebrew-Demo` (릴리스에 올린 자체 제작 자산 10종, 전부 합성 테스트 이미지) |
| CI | GitHub Actions `desktop-core`(5,193 검사) + `android-apk` 모두 `main`에서 성공 |
| APK 검사 | zip 무결성, `arm64-v8a` + `armeabi-v7a` 네이티브 라이브러리의 **JNI 심볼 22/22**, 4개 로케일(EN/KO/ZH/JA), 런처 아이콘 13종 |

> 외부에서 빌드된 nxdk 바이너리는 테스트 입력으로만 쓰며 이 저장소와 릴리스에 재배포하지 않습니다.

## 다운로드 및 설치

빌드된 debug APK는 [Releases 페이지](https://github.com/9070GRE/cairn-xbox/releases)에 있습니다.

**현재 프리릴리스:** [`v0.5.0-dev` — CAIRNX-v0.5.0-dev-debug.apk](https://github.com/9070GRE/cairn-xbox/releases/tag/v0.5.0-dev) (Phase 14 · Real nxdk 3D Triangle Verified Build).

1. Android 폰에서 릴리스 페이지를 열고 **`CAIRNX-v0.5.0-dev-debug.apk`** 를 내려받습니다.
2. 내려받은 파일을 알림창이나 파일 관리자에서 눌러 설치를 시작합니다.
3. Android가 설치를 막으면 사용한 브라우저/파일 관리자에 **알 수 없는 앱 설치**를 허용한 뒤 APK를 다시 누릅니다.
4. 예전 CAIRNX가 설치되어 있다면 덮어쓰기 설치를 먼저 시도하세요. 개발 빌드는 CI마다 바뀔 수 있는 임시 debug 키로 서명되므로, Android가 **"앱이 설치되지 않음"** 이라고 하면 기존 CAIRNX를 삭제하고 다시 설치합니다.
5. CAIRNX를 열고 **＋ Add game file** 로 함께 제공되는 테스트 `.xbe` / `.xiso` 파일(또는 사용 권한이 있는 본인 파일 — 직접 빌드한 nxdk 샘플 등)을 고른 뒤 **▶ Run** 을 누릅니다.

> [!NOTE]
> 릴리스 빌드는 Play Store용이 아닌 debug 서명 개발 APK입니다(`minSdk` 26, `targetSdk` 37). Xbox 펌웨어·BIOS·게임 파일은 들어 있지 않으며, 앱 안의 파일 선택기로 본인이 사용 권한이 있는 `.xbe` / `.xiso` 파일을 넣어야 합니다.

## 현재 동작 범위 (0~15단계)

- **라이브러리·검사** — PPSSPP풍 어두운 게임 카드, 지속 URI 권한을 쓰는 SAF 파일 선택기, `.xbe` / `.xiso` 메타데이터 검사, 최근 파일, 4개 국어 UI.
- **XBE 로더·32비트 x86 인터프리터** — 64 MiB 게스트 RAM, 커널 thunk 패치, ModR/M + SIB, ALU/플래그, 문자열 명령, x87 FPU 부분 집합, SSE(MOVSS/UPS/APS, ADD/SUB/MUL/DIV, SQRT/RSQ/RCP, MIN/MAX, UCOMISS, CVT*, SHUFPS, UNPCK*, LDMXCSR/STMXCSR, 펜스), x86 기본 블록 디코드 캐시(4,096 슬롯, 자기수정 코드 안전, ON/OFF 토글), `PerfStats`.
- **BIOS 없는 xboxkrnl HLE** — 메모리/풀/연속 할당(`0x80000000` 커널 VA 별칭 포함), 이벤트/뮤턴트/세마포어, 타이머, 협력적 게스트 스레드(`PsCreateSystemThreadEx`, `NtWaitForSingleObject`, `PsTerminateSystemThread`), 게스트 ISR/DPC 복귀 트램펄린을 쓰는 DPC/인터럽트 전달, 파일 I/O + `.xiso` `D:` / 메모리 `T:` / `U:` VFS와 호스트 저장(`HostSaveStore`), CRNS v2/v3 세이브 스테이트, 실제 xboxkrnl export 약 100종.
- **화면·입력** — 30 fps `SurfaceView` 루프, 3층 컨트롤러 스택(가상 터치 패드, 물리 USB/블루투스 패드, 공통 네이티브 백엔드), 실행 로그가 있는 퀵 메뉴, 비디오/오디오/품질 설정(0.5x 240p~2.25x 1080p, 16:9, 프레임 스킵/보간, Nearest/Bilinear/Sharpen).
- **NV2A 그래픽** — 2D MMIO 프레임버퍼(`PCRTC_START`), PFIFO DMA 푸셔(PRAMIN/RAMHT/DMA 컨텍스트, jump/call/return), PGRAPH 레지스터 창 + `FIRE_INTERRUPT` 트랩, NV2A 버텍스 프로그램(VP) 인터프리터, NV097 변환/상수/배열 드로우 메서드, **레지스터 컴바이너 기초**, Z버퍼·텍스처 0·컬링·백페이스 컬링·게스트 표면 기록을 갖춘 640×480 소프트웨어 래스터라이저.
- **오디오** — 48 kHz 스테레오 16비트 링 버퍼, `CairnAudioSubmit`/`CairnAudioTone` HLE 훅, Android `AudioTrack` 스트림.
- **Android 앱** — `CAIRNX` 이름, 런처 아이콘, 4개 국어, JNI 심볼 22종, 지속 저장과 게임별 설정 프로필.

## 소스에서 빌드·테스트

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 5,193 검사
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
- 하드웨어 드로우 콜이나 ARM64 JIT는 없습니다 — `BasicBlockCache`는 인터프리터 위의 사전 디코드 블록 캐시이고 출력은 32비트 소프트웨어 프레임버퍼를 거칩니다.
- 오디오는 CAIRNX 자체 파이프라인만 있고 실제 MCPX APU DSP·AC'97·DirectSound는 에뮬레이션하지 않습니다. FATX 하드디스크 스택도 없습니다.
- 15단계 속도 개선 수치는 **x86-64 데스크톱 호스트에서 `triangle.xbe`로 잰 값**이며 폰 측정값이 아닙니다.

## 법적 고지

CAIRNX에는 Xbox 펌웨어, BIOS, 게임 이미지, 에셋, 독점 SDK 파일이 없습니다. 검증에 사용한 nxdk 샘플 바이너리는 제3자 오픈소스 빌드이며 여기서 재배포하지 않습니다. 사용 권한이 있는 소프트웨어만 사용하세요. 이 독립 프로젝트는 Microsoft와 제휴가 없으며 Xbox는 Microsoft의 상표입니다.

프로젝트 소스·아키텍처 문서·로드맵: https://github.com/9070GRE/cairn-xbox
