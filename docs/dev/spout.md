# Spout 캡처 개발 문서

동작과 용어(대상 송신자, 연결)는 [src/inputs/spout/spout-capture.cpp](../../src/inputs/spout/spout-capture.cpp) 머리말 주석이 기준이다. SDK에서 무엇을 쓰는지는 [spout-sdk.hpp](../../src/inputs/spout/spout-sdk.hpp)에 있다. 사용법은 [docs/spout.ko.md](../spout.ko.md)(영어: [docs/spout.md](../spout.md))에 있다. 공통 개발 내용은 [README.md](README.md)에 있다.

## 범위

Spout 송신자의 영상을 받는 입력 소스(`nsuite_spout_capture`) 하나다. 송신(소스나 필터 출력, Program 출력을 Spout로 내보내기)은 없다. Program 출력 송신은 도구 메뉴 UI가 필요하므로 만든다면 UI 모듈(`obs-nsuite-ui.dll`, [README.md](README.md#모듈-구조))에 둔다.

## 설계 결정

- **Spout2 SDK에서는 프로토콜 부분만 쓴다.** 송신자 목록(`spoutSenderNames`, 속성 창 전용)과 프레임 카운트(`spoutFrameCount`)다. 다른 Spout 앱과의 호환성을 SDK에 맡기기 위해서다. `spoutSenderNames`는 만들 때 메모리를 할당하고 레지스트리를 읽으므로, 소스마다 들고 있지 않고 목록을 만들 때만 만든다. tick에서 쓰는 조회(공유 핸들)는 상태 없는 함수다. 송신자 정보는 SDK의 `SharedTextureInfo` 배치대로 읽되, 쓰는 것은 공유 핸들뿐이다(크기와 형식은 연 텍스처에서 얻는다).
- **송신자 정보는 매 tick 공유 메모리를 열고 닫아 읽는다.** 열어 둔 채로 두면 송신자가 끝나도 맵이 남아, 맵이 사라지는 것으로 송신자 종료를 알아낼 수 없다. 비용은 작다. 경합이 없는 조회는 호출당 중앙값 4.28 µs, 없는 송신자는 0.47 µs였다(리뷰 측정, 2만 회 × 7번, `RelWithDebInfo`, 2026-12-02).
- **비디오 스레드에서는 아무것도 기다리지 않는다.** SDK는 잠금마다 최대 67 ms를 기다린다. 송신자 정보 공유 메모리(`SpoutSharedMemory::Lock`), 텍스처 접근(`CheckAccess`, `CheckKeyedAccess`) 모두 그렇다. 60 fps의 한 프레임(16.7 ms)보다 길어서, 송신자가 잠금을 쥐고 있으면 OBS 전체 영상이 밀린다(리뷰에서 1초 경합에 지연 프레임 42개를 재현). 그래서 이 부분은 SDK와 같은 객체 이름·배치를 쓰되 대기 0으로 `spout-sdk.cpp`에서 직접 한다(이름 목록은 `spout-sdk.hpp` 머리말).
  - 조회 결과는 `찾음 / 사용 중 / 없음`으로 나눈다. 사용 중이면 송신자가 실행 중일 수 있으므로 연결, 크기, 마지막 프레임을 그대로 두고 그 tick에는 복사하지 않는다. 송신자는 텍스처를 바꾸는 동안 정보를 잠글 수 있기 때문이다. 예전에는 SDK 조회 실패를 송신자 종료로 처리해 정보 잠금 경합만으로 크기가 0이 됐고, 그다음 수정에서는 사용 중에도 복사해서 정보가 잠긴 동안 화면이 바뀌었다.
  - 텍스처 잠금이 사용 중이면 그 프레임은 건너뛰고 마지막 프레임을 그린다.
  - 잠금 없이 읽지 않는다. keyed mutex가 없는 텍스처인데 이름 있는 mutex를 만들거나 열 수 없으면(같은 이름의 다른 객체가 있는 경우 등) 연결 실패로 처리하고 재시도한다. SDK는 이때 잠금 없이 읽는다.
  - `WAIT_ABANDONED`는 잠금 종류별로 다르게 처리한다. 이름 있는 mutex는 이 스레드가 소유권을 받으므로 프레임은 건너뛰되 잠금은 바로 푼다(SDK는 풀지 않는다). DXGI keyed mutex는 공유 표면이 일관성을 잃었다는 뜻이라 연결을 버리고 다시 연결한다. `AcquireSync` 성공은 `S_OK`로만 판정한다.
- **받기는 렌더가 아니라 `video_tick`에서 한다.** 장면 항목이 텍스처를 거쳐 그려지면(자르기, 크기 조정 필터, 기본이 아닌 블렌드, `obs-scene.c`의 `item_texture_enabled`), OBS는 크기가 0인 소스의 렌더를 건너뛴다. 렌더에서 연결하면 아직 연결 전인 소스는 영영 연결하지 못한다. 소스에 필터를 건 경우는, 필터가 크기 0에서 원본 렌더로 넘기는 공통 경로(`obs_source_skip_video_filter`)를 탈 때만 문제가 없다.
  - tick은 그래픽 컨텍스트 밖에서 불린다(`obs-video.c`의 `obs_graphics_thread_loop`는 `gs_leave_context()` 뒤에 `tick_sources()`를 부른다). 텍스처 열기·복사·파괴는 `obs_enter_graphics()` 안에서 한다. 렌더도 그래픽 컨텍스트 안이라, `shared`, `copy`, `have_frame`을 바꾸는 일은 모두 그 안에서 한다.
- **SDK의 `spoutDX` 수신 클래스는 쓰지 않는다.** `ReleaseReceiver()`가 `Sleep(67)`을 부르고, 이 함수는 송신자가 크기·형식을 바꾸거나 멈출 때마다 불린다. OBS 그래픽 스레드에서 부르면 그때마다 OBS 전체 영상이 약 4프레임 멈춘다. 공유 핸들은 libobs의 `gs_texture_open_shared`로 연다(게임 캡처와 같은 방식). 장치를 잃었다가 되살릴 때 공유 텍스처를 다시 여는 것도 libobs가 한다.
- **SDK 헤더는 `spout-sdk.cpp`에서만 포함한다.** SDK 헤더는 `<windows.h>`와 전역 `using namespace spoututils`를 끌어온다. GPU 테스트는 송신자 역할을 하려고 SDK를 직접 쓴다(테스트 코드라 예외).
- **받은 텍스처는 매 프레임 우리 텍스처(`copy`)로 복사한다.** 송신자는 언제든 자기 텍스처에 다시 쓸 수 있으므로, 잠금을 쥔 동안 복사해 두고 그것을 그린다. 복사본은 `gs_generalize_format` 형식(`*_UNORM` → typeless)으로 만들어 8비트 텍스처도 sRGB 뷰로 읽을 수 있게 한다. 송신자 텍스처는 보통 `B8G8R8A8_UNORM`이라 sRGB 뷰가 없다.
- **복사 뒤 잠금을 풀기 전에 `gs_flush()`한다.** SDK의 수신 코드와 같다. 복사 명령이 GPU에 제출되기 전에 송신자가 다시 쓰는 것을 줄인다.
- **연결에 실패한 핸들은 간격을 늘려 가며 다시 시도한다**([spout-retry.hpp](../../src/inputs/spout/spout-retry.hpp)). 같은 (이름, 핸들)이면 1, 2, 4, 8초 뒤, 그다음부터는 10초마다 시도한다. 일시적인 실패는 같은 핸들로도 저절로 복구되고, 계속되는 실패(다른 GPU의 송신자 등)라도 libobs가 실패마다 남기는 오류 로그가 늘지 않는다. 우리 경고 로그는 (이름, 핸들)당 한 번만 남긴다. 다른 (이름, 핸들)은 바로 시도한다. 속성의 새로 고침은 대기를 끝내고, 실제 시도는 다음 tick(소스가 보일 때)에 한다. 열기에 성공한 것만으로는 복구로 보지 않고, 그 연결로 첫 프레임을 복사했을 때 실패 기록을 지운다. 그래서 열자마자 keyed mutex를 잃는 일이 반복돼도 간격이 늘고 경고는 한 번만 남는다. 예전에는 실패한 (이름, 핸들)을 아예 다시 시도하지 않아, 일시적인 실패가 송신자를 다시 시작할 때까지 이어졌다. 상태 줄에는 SDK도 드는 원인(송신자의 그래픽 어댑터가 다름)을 알린다.
- **송신자는 이름으로만 고른다. Spout의 "활성 송신자"를 따르는 선택지는 두지 않는다.** SDK는 새로 시작된 송신자를 모두 활성 송신자로 만들고(`spoutSenderNames::RegisterSenderName`), 활성 송신자가 멈추면 남은 송신자 중 이름순 첫 번째로 넘긴다(`ReleaseSenderName`). 그래서 활성 송신자를 따르면, 다른 앱이 송신을 시작하거나 받던 송신자가 멈출 때 방송 화면이 다른 앱의 영상으로 바뀔 수 있다. 사용자에게 설명하기도 어렵다. 활성 송신자를 바꾸는 SpoutPanel은 Spout 배포판의 별도 프로그램이라 우리 사용자에게 없을 수도 있다. 첫 릴리스 전에 이 선택지(찾은 송신자가 멈출 때까지 유지)를 넣었다가 뺐다. 송신자를 고르지 않으면(기본값) 아무것도 받지 않는다.
- **송신자가 멈추면 아무것도 그리지 않고 크기를 0으로 한다.** 마지막 프레임을 남겨 두면 멈춘 송신자를 알아채기 어렵다.
- **보일 때만 받는다.** tick에서 `obs_source_showing()`이 참일 때만 받는다. 숨겨진 소스는 연결도 복사도 하지 않고 연결은 그대로 둔다. 그래서 한 번 보인 소스는 숨겨도 GPU 복사본(`copy`)을 계속 가진다(4K RGBA32F면 한 장에 약 127 MiB). 장면을 바꿀 때 다시 할당하지 않는 대신 치르는 비용이다. 고해상도 소스를 여러 장면에 두어 VRAM 부족이 실제로 보이면, 숨길 때 연결을 놓는 방식을 검토한다.
- **그래픽 컨텍스트는 실제 GPU 작업에만 들어간다.** 진입할 때마다 libobs의 그래픽 mutex를 잡기 때문이다. 재시도 대기 중인 tick은 들어가지 않는다(`try_connect`의 연결 콜백 안에서만 진입). 연결할 때는 텍스처를 열고, 형식을 확인하고, 접근 잠금을 얻은 뒤에야 복사본을 할당한다. 그래서 잠금을 얻을 수 없는 송신자에게는 재시도할 때마다 큰 텍스처를 만들었다 버리지 않는다.
- keyed mutex 인터페이스는 잠금에 성공한 tick 동안만 들고 있다가 `unlock()`에서 놓는다. tick을 넘겨 캐시하지 않으므로 장치를 잃었다가 텍스처가 다시 만들어져도 추적할 것이 없다.
- **색:** Spout 텍스처는 부동소수점 형식이라도 디스플레이 값(sRGB 인코딩)으로 본다. 8비트는 sRGB 뷰로, 나머지는 셰이더(`DrawSrgbDecompress`)로 디코드하고 sRGB 쓰기를 켠 채 그린다. HDR(scRGB) 캔버스에서는 `*Multiply` technique으로 SDR 흰색 수준을 맞춘다(게임 캡처와 같다). 알파는 기본이 일반 알파이고, 설정으로 미리 곱한 알파의 블렌드로 바꾼다.

## SDK 의존성

- 버전과 SHA256은 `CMakeLists.txt`의 `FetchContent_Declare(spout2 ...)`에 고정한다. 구성할 때 `build_x64/_deps`에 내려받는다. `buildspec.json`은 템플릿이 OBS 의존성에 쓰는 형식이라 여기에 넣지 않는다.
- SDK의 CMakeLists는 실행하지 않는다(`SOURCE_SUBDIR no-cmake`). 전체 빌드를 정적 CRT(`/MT`)로 바꾸고 OpenGL 코드까지 빌드하기 때문이다. 필요한 네 파일만 `nsuite-spout-sdk` 정적 라이브러리로 빌드한다.
- `SpoutUtils.cpp`는 comctl32 v6에만 있는 `TaskDialogIndirect`, `LoadIconMetric`을 import한다. 정적 import로 두면 comctl32 v6 매니페스트가 없는 프로세스(헤드리스 테스트 등)에서 DLL 로드가 실패하므로 `/DELAYLOAD:COMCTL32.dll`로 지연 로드한다. 우리가 쓰는 코드는 이 함수들을 부르지 않는다. SDK를 올린 뒤에는 `dumpbin /dependents obs-nsuite.dll`로 새로 생긴 정적 import가 없는지 확인한다.
- SDK의 로그(`SpoutLog*`)는 기본으로 꺼져 있다(콘솔, 파일 모두).
- 프레임 카운트는 Spout 설정(레지스트리 `HKCU\Software\Leading Edge\Spout\Framecount`)이 켜져 있을 때만 동작한다. 꺼져 있으면 매 tick 복사한다.
- 라이선스: BSD-2-Clause. 바이너리 배포에 저작권 고지를 넣어야 하므로 배포 ZIP에 `THIRD-PARTY-NOTICES.txt`(`tools/package/`)를 넣는다.

SDK 버전을 올릴 때:
1. `CMakeLists.txt`의 URL과 `URL_HASH`를 바꾼다.
2. `tools/package/THIRD-PARTY-NOTICES.txt`의 버전과 라이선스 문구(`SPOUTSDK/licence.txt`)를 맞춘다.
3. 이 문서와 `spout-capture.cpp`, `spout-sdk.hpp`에 적은 SDK 동작이 그대로인지 확인한다: `Sleep(67)`, 잠금 대기 67 ms, 공유 객체 이름과 배치(`<이름>` + `<이름>_mutex`, `<이름>_SpoutAccessMutex`, keyed mutex key 0, `SharedTextureInfo`), 프레임 카운트 조건.
4. 빌드하고 GPU 테스트를 돌린다. 위의 `dumpbin` 확인도 한다.

## 테스트

| 종류 | 위치 | 실행 |
|---|---|---|
| CPU | `tests/spout-retry-test.cpp` | `build_x64\RelWithDebInfo\spout-retry-test.exe` |
| GPU | `tests/gpu/spout-gpu-test.cpp` | `tests\run-gpu-test.bat` (블러 GPU 테스트와 함께) |

CPU 테스트는 재시도 정책을 가짜 시계로 확인한다. 첫 시도만 실패하는 연결 함수로 같은 (이름, 핸들)이 1초 뒤 다시 시도되어 연결되는지, 대기 간격(1, 2, 4, 8, 10초…)과 로그 한 번, 열기는 매번 성공하지만 곧바로 잠금을 잃는 경우에도 간격이 늘고 로그가 한 번인지, 다른 핸들은 즉시 시도하는지, 새로 고침이 대기를 끝내는지 본다. 실제 GPU 조건으로는 같은 핸들의 일시적 실패를 만들 수 없어서, 배포 DLL에 고장 주입을 넣지 않고 정책을 따로 검증한다.

GPU 테스트 프로그램은 SDK로 실제 송신자처럼 동작한다(libobs로 공유 텍스처를 만들고 `spoutSenderNames`로 등록, 접근 잠금 아래에서 쓰기). 같은 프로세스에 올린 플러그인의 소스가 받은 결과를 보낸 픽셀과 비교한다. 소스는 보일 때만 받으므로 테스트가 `obs_source_inc_showing`으로 보는 쪽 역할을 한다. 60 fps로 돌린다.

- 8비트 형식(`B8G8R8A8_UNORM`, `R8G8B8A8_UNORM`, typeless, keyed mutex 텍스처)이 그대로 나온다(차이 0).
- 16·32비트 부동소수점 형식이 sRGB 값으로 읽힌다(±1).
- 같은 텍스처에 쓴 새 프레임이 나온다.
- 크기·형식 변경(새 핸들)에 다시 연결하고, 송신자가 멈추면 출력이 없어진다.
- 나중에 실행된 송신자에 연결한다.
- 송신자를 고르지 않으면 송신자가 실행 중이어도 받지 않고, 고르면 연결하며, 선택을 지우면 연결을 끊는다.
- 받는 중에 다른 송신자가 시작돼도(SDK가 그 송신자를 활성으로 만든다) 고른 송신자를 계속 받는다.
- 핸들 0(CPU 공유), 열리지 않는 핸들은 출력이 없고, 그 뒤 올바른 핸들에 연결한다.
- 일반 알파와 미리 곱한 알파의 블렌드 결과(±1).
- 다른 프로세스의 송신자: `spout-test-sender.exe`를 자식 프로세스로 띄워(자기 D3D11 장치, `B8G8R8A8_UNORM`) 그림이 그대로 오는지(차이 0), 송신자를 멈추면 출력이 없어지는지 확인한다.
- 자르기를 건 장면 항목(출력 채널에 올린 장면): 송신자보다 장면이 먼저 있어도 연결하고, 송신자를 다시 시작해도 다시 연결한다. 장면을 렌더해 픽셀도 비교한다.
- 보이지 않는 소스는 연결하지 않고, 보이게 되면 연결한다.
- 텍스처 잠금(이름 있는 mutex, keyed mutex)과 송신자 정보 잠금을 각각 1초 쥐는 동안, 지연 프레임이 늘지 않고(1 이하) 비디오 루프가 계속 돌며(1초에 50회 이상, tick 콜백으로 센다; `obs_get_total_frames()`는 지연 프레임도 세므로 쓰지 않는다), 소스는 마지막 프레임과 크기를 유지한다. 이름 있는 mutex와 정보 잠금은 잠금을 쥔 동안 송신자가 새 그림을 써 두어, 텍스처가 바뀌어도 마지막 프레임을 유지하는지 확인한다(keyed mutex는 key 0을 두 번 잡을 수 없어 풀고 나서 쓴다). 잠금을 풀면 새 프레임이 온다.
- 이름 있는 mutex 자리에 같은 이름의 이벤트가 있으면 연결하지 않고, 이벤트를 닫으면 재시도로 연결한다.
- 계속 실패하는 핸들은 3.5초 동안 3번 시도한다(libobs의 열기 실패 로그를 센다). 새로 고침은 대기를 끝내 바로 한 번 시도하고, 새 핸들은 대기 없이 연결한다.

테스트는 세션의 Spout 송신자 목록에 `nsuite-test-<pid>-...` 송신자를 등록한다. 등록할 때마다 SDK가 그 송신자를 활성 송신자로 만들므로, 끝날 때 원래 활성 송신자로 되돌린다.

테스트가 실제 결함을 잡는지 일부러 코드를 망가뜨려 확인했다(2026-12-02). 다음 경우에 모두 실패했다.
- sRGB 쓰기를 끈 경우, 미리 곱한 알파 설정을 무시하는 경우.
- 리뷰에서 나온 옛 동작들: 렌더에서 수신, SDK처럼 67 ms 대기, 실패한 핸들을 재시도하지 않음. 정보 잠금이 사용 중이어도 복사함, mutex가 없을 때 잠금 성공으로 처리함, 열기 성공만으로 실패 기록을 지움.

### 테스트 송신자로 OBS에서 확인

`build_x64\RelWithDebInfo\spout-test-sender.exe`는 SDK로 만든 최소 송신자다(`tests/gpu/spout-test-sender.cpp`). 기본으로 `nsuite-test-sender`라는 이름으로 640×360 그림을 보내고, 흰 세로 막대가 초당 약 60프레임으로 움직인다. Ctrl+C로 멈춘다.

```powershell
build_x64\RelWithDebInfo\spout-test-sender.exe                       # 막대가 움직임
build_x64\RelWithDebInfo\spout-test-sender.exe --width 1920 --height 1080 --name demo
```

실제 송신자 앱과의 자동 테스트는 없다. 동작을 바꾸면 테스트 송신자와 실제 앱으로 OBS에서 직접 확인한다.
