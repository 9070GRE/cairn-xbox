[English](README.md) | **한국어** | [简体中文](README.zh-CN.md) | [日本語](README.ja.md)

# CAIRNX

[![Galaxy A15 실기 테스트](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#테스트-환경)
[![저사양 Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#현재-동작-범위)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#현재-동작-범위)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#지원-언어)
[![Status: Phase 16](https://img.shields.io/badge/status-phase%2017-green)](#현재-동작-범위)

CAIRNX(네이티브 코어와 CLI 이름은 `cairn`)는 **초대 Xbox(2001)** 용 실험적 에뮬레이터로, RAM과 CPU가 넉넉하지 않은 **저사양 Android 스마트폰**을 위해 만들어졌습니다. PPSSPP를 닮은 어두운 UI, 가벼운 게임 라이브러리, 간단한 APK 설치, 4개 국어(English, 한국어, 简体中文, 日本語), 그리고 `org.cairn.xbox` 애플리케이션 ID를 사용합니다.

> **현재 상태:** 16단계 구현 완료. 14단계는 실제 외부 빌드 **nxdk** `samples/triangle` 3D 돌파로 Galaxy A15에서 확인했고, 15단계는 GPU IRQ/DPC 로그 억제·로그 상한·래스터라이저 핫패스 경량화·NV2A 레지스터 컴바이너 기초를 넣었습니다. 16단계는 15단계에서 폰이 느려진 원인(Android debug APK의 네이티브 라이브러리가 최적화 없이 빌드됨 → Android 타깃 **`-O2`** 강제)을 고치고, **진짜 Early-Z**, **컴바이너 판별 캐시**, 정렬된 게스트 저장, 프리젠트/필터 fast path, 그리고 실제 **OpenGL ES 3.0 GPU 프리젠터**(텍스처 업로드·스케일링·4:3/16:9 비율·Nearest/Bilinear/Sharpen 필터·프레임 보간을 GLSL ES 3.00 셰이더로 GPU에서 처리, 실패 시 자동 소프트웨어 폴백)를 추가합니다. 17단계는 **GLES 3.0 GPU 3D 드로우 콜 오프로드(1단계)**를 더합니다: NV2A PGRAPH `CLEAR_SURFACE` 사각형과 디퓨즈/텍스처 0 삼각형을 프레임 드로리스트로 기록해 GPU의 오프스크린 FBO에 렌더링하고, 패스스루가 아닌 레지스터 컴바이너 체인·선/점·명령 상한 초과·게스트 프레임버퍼 읽기에서는 기준 CPU 래스터라이저로 자동 폴백합니다.

## 17단계 새 기능 (16단계 위에)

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
| 자체 제작 데모 | `CAIRNX-Hello-Test`, `CAIRNX-ColorBar-Test`, `CAIRNX-NV2A-Demo`, `CAIRNX-VFS-Demo.xiso`, `CAIRNX-3D-Demo`, `CAIRNX-Audio-Demo`, `CAIRNX-Bench-Demo`, `CAIRNX-CRT-Demo`, `CAIRNX-SEH-TEB-Demo`, `CAIRNX-C-Homebrew-Demo` (릴리스에 올린 자체 제작 자산 10종, 전부 합성 테스트 이미지) |
| CI | GitHub Actions `desktop-core`(5,580 검사) + `android-apk` 모두 `main`에서 성공 |
| APK 검사 | zip 무결성, `arm64-v8a` + `armeabi-v7a` 네이티브 라이브러리의 **JNI 심볼 25/25**, 4개 로케일(EN/KO/ZH/JA), 런처 아이콘 13종 |

> 외부에서 빌드된 nxdk 바이너리는 테스트 입력으로만 쓰며 이 저장소와 릴리스에 재배포하지 않습니다.

## 다운로드 및 설치

빌드된 debug APK는 [Releases 페이지](https://github.com/9070GRE/cairn-xbox/releases)에 있습니다.

**현재 Dev 릴리스(롤링):** [`dev` — CAIRNX Dev Builds (Rolling), 최신 빌드 v0.6.0-dev](https://github.com/9070GRE/cairn-xbox/releases/tag/dev) — `CAIRNX-v0.6.0-dev-debug.apk` (Phase 16 · `-O2`, Early-Z & GLES 3.0 프리젠터). 모든 개발 빌드(v0.1.0-dev → v0.6.0-dev → …)는 이 하나의 롤링 Dev 릴리스에 묶이며, 정식 빌드는 별도 Stable 채널로 묶을 예정입니다.

1. Android 폰에서 릴리스 페이지를 열고 **`CAIRNX-v0.6.0-dev-debug.apk`** 를 내려받습니다.
2. 내려받은 파일을 알림창이나 파일 관리자에서 눌러 설치를 시작합니다.
3. Android가 설치를 막으면 사용한 브라우저/파일 관리자에 **알 수 없는 앱 설치**를 허용한 뒤 APK를 다시 누릅니다.
4. 예전 CAIRNX가 설치되어 있다면 덮어쓰기 설치를 먼저 시도하세요. 개발 빌드는 CI마다 바뀔 수 있는 임시 debug 키로 서명되므로, Android가 **"앱이 설치되지 않음"** 이라고 하면 기존 CAIRNX를 삭제하고 다시 설치합니다.
5. CAIRNX를 열고 **＋ Add game file** 로 함께 제공되는 테스트 `.xbe` / `.xiso` 파일(또는 사용 권한이 있는 본인 파일 — 직접 빌드한 nxdk 샘플 등)을 고른 뒤 **▶ Run** 을 누릅니다.

> [!NOTE]
> 릴리스 빌드는 Play Store용이 아닌 debug 서명 개발 APK입니다(`minSdk` 26, `targetSdk` 37). Xbox 펌웨어·BIOS·게임 파일은 들어 있지 않으며, 앱 안의 파일 선택기로 본인이 사용 권한이 있는 `.xbe` / `.xiso` 파일을 넣어야 합니다.

## 현재 동작 범위 (0~17단계)

- **라이브러리·검사** — PPSSPP풍 어두운 게임 카드, 지속 URI 권한을 쓰는 SAF 파일 선택기, `.xbe` / `.xiso` 메타데이터 검사, 최근 파일, 4개 국어 UI.
- **XBE 로더·32비트 x86 인터프리터** — 64 MiB 게스트 RAM, 커널 thunk 패치, ModR/M + SIB, ALU/플래그, 문자열 명령, x87 FPU 부분 집합, SSE(MOVSS/UPS/APS, ADD/SUB/MUL/DIV, SQRT/RSQ/RCP, MIN/MAX, UCOMISS, CVT*, SHUFPS, UNPCK*, LDMXCSR/STMXCSR, 펜스), x86 기본 블록 디코드 캐시(4,096 슬롯, 자기수정 코드 안전, ON/OFF 토글), `PerfStats`.
- **BIOS 없는 xboxkrnl HLE** — 메모리/풀/연속 할당(`0x80000000` 커널 VA 별칭 포함), 이벤트/뮤턴트/세마포어, 타이머, 협력적 게스트 스레드(`PsCreateSystemThreadEx`, `NtWaitForSingleObject`, `PsTerminateSystemThread`), 게스트 ISR/DPC 복귀 트램펄린을 쓰는 DPC/인터럽트 전달, 파일 I/O + `.xiso` `D:` / 메모리 `T:` / `U:` VFS와 호스트 저장(`HostSaveStore`), CRNS v2/v3 세이브 스테이트, 실제 xboxkrnl export 약 100종.
- **화면·입력** — 30 fps 렌더 루프; 640×480 프레임을 위한 **OpenGL ES 3.0 GPU 프리젠터**(텍스처 업로드·스케일링·4:3/16:9·Nearest/Bilinear/Sharpen·프레임 보간을 GLSL ES 3.00 셰이더로)와 **17단계 GPU 3D 드로리스트 렌더러**(clear + 디퓨즈/텍스처 0 삼각형을 오프스크린 FBO에 렌더링), 자동 소프트웨어 `SurfaceView`/`Canvas` 폴백; 3층 컨트롤러 스택(가상 터치 패드, 물리 USB/블루투스 패드, 공통 네이티브 백엔드), 실행 로그가 있는 퀵 메뉴, 비디오/오디오/품질 설정(0.5x 240p~2.25x 1080p, 16:9, 프레임 스킵/보간, Nearest/Bilinear/Sharpen).
- **NV2A 그래픽** — 2D MMIO 프레임버퍼(`PCRTC_START`), PFIFO DMA 푸셔(PRAMIN/RAMHT/DMA 컨텍스트, jump/call/return), PGRAPH 레지스터 창 + `FIRE_INTERRUPT` 트랩, NV2A 버텍스 프로그램(VP) 인터프리터, NV097 변환/상수/배열 드로우 메서드, **레지스터 컴바이너 기초**, Z버퍼·텍스처 0·컬링·백페이스 컬링·게스트 표면 기록을 갖춘 640×480 소프트웨어 래스터라이저.
- **오디오** — 48 kHz 스테레오 16비트 링 버퍼, `CairnAudioSubmit`/`CairnAudioTone` HLE 훅, Android `AudioTrack` 스트림.
- **Android 앱** — `CAIRNX` 이름, 런처 아이콘, 4개 국어, JNI 심볼 25종, 지속 저장과 게임별 설정 프로필; Android 네이티브 라이브러리는 `-O2`로 빌드.

## 소스에서 빌드·테스트

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 5,580 검사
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
- ARM64 JIT는 없습니다 — `BasicBlockCache`는 인터프리터 위의 사전 디코드 블록 캐시입니다. GLES 3.0은 프리젠트와 (17단계 1차) NV2A PGRAPH `CLEAR_SURFACE` 사각형 + 디퓨즈/레거시 텍스처 0 삼각형을 오프스크린 640×480 FBO에 실행하며, CPU 래스터라이저는 기준 경로이자 폴백입니다(패스스루가 아닌 레지스터 컴바이너 체인, 선/점, 512px 초과·미지원 텍스처, 게스트 프레임버퍼 읽기). GPU 오프로드가 프레임을 맡는 동안 RAM의 게스트 프레임버퍼는 갱신되지 않고, 게스트 zeta 메모리 쓰기·하드웨어 클리핑은 없으며 GPU 상태는 CRNS 세이브에 포함되지 않습니다.
- 오디오는 CAIRNX 자체 파이프라인만 있고 실제 MCPX APU DSP·AC'97·DirectSound는 에뮬레이션하지 않습니다. FATX 하드디스크 스택도 없습니다.
- 16/17단계 호스트 벤치마크 수치는 **x86-64 데스크톱에서 `triangle.xbe`로 잰 값**이며 폰 측정값이 아닙니다. 17단계 GPU 3D 드로리스트 경로는 호스트에서 검증(드로리스트 상태/직렬화 테스트, 캡처된 `triangle.xbe` 프레임을 파이썬으로 재생해 `TRIANGLE DEMO / FRAMES:` 글자와 그라데이션이 GPU clear/삼각형 순서에서도 보존됨을 확인)하고 CI에서 컴파일했으며, Galaxy A15 실기기 FPS/드라이버 동작은 기기에서 확인이 필요합니다.

## 법적 고지

CAIRNX에는 Xbox 펌웨어, BIOS, 게임 이미지, 에셋, 독점 SDK 파일이 없습니다. 검증에 사용한 nxdk 샘플 바이너리는 제3자 오픈소스 빌드이며 여기서 재배포하지 않습니다. 사용 권한이 있는 소프트웨어만 사용하세요. 이 독립 프로젝트는 Microsoft와 제휴가 없으며 Xbox는 Microsoft의 상표입니다.

프로젝트 소스·아키텍처 문서·로드맵: https://github.com/9070GRE/cairn-xbox
