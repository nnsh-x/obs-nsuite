# 개발 문서

obs-nsuite를 빌드하고 고치거나 기능을 추가할 때 필요한 내용입니다. 사용법은 [README](../../README.ko.md)와 [docs/](..)의 기능별 문서에 있습니다.

기능별 개발 문서:
- [blur.md](blur.md): 검열 블러 / 블러
- [spout.md](spout.md): Spout 캡처

## 변경할 때 지킬 것

- **문서를 함께 고친다.** 동작을 바꾸면 같은 변경 안에서 관련 소스 주석을 고치고, 사용자에게 보이는 변화라면 사용법 문서도 고친다.
- **문서마다 담을 내용이 다르다.**
  - 사용법은 `README.md`와 `docs/<기능>.md`에 쓴다. 영어가 기본이고, 같은 폴더에 한국어 번역 `*.ko.md`를 둔다(예: `docs/blur.md`, `docs/blur.ko.md`). 둘은 같은 변경 안에서 함께 고치고, 맨 위에 언어 전환 링크를 둔다. 설정 이름은 `data/locale`의 해당 로캘 문자열과 똑같이 쓴다.
  - 개발 내용은 `docs/dev/`(공통은 이 파일, 기능별은 기능 이름 파일)에 한국어로 쓴다.
  - 알고리즘과 구현 설명은 소스 주석에 쓴다. 주석에 정의된 용어는 코드, 주석, 문서에서 그대로 쓴다.
- **효과 파일의 계약을 바꾸면 버전을 올린다.** `data/effects/*.effect`의 입력, technique, 좌표의 의미를 바꾸면 그 파일의 `effect_version`과 그 파일을 쓰는 코드의 기대값을 같은 변경 안에서 함께 올린다. 버전이 맞지 않는 파일은 로드할 때 거부된다.
- **테스트를 돌린다.** 필터, 셰이더, 필터의 핵심 구현(예: `blur-core`), 입력 소스(예: Spout 캡처)를 바꾸면 빌드한 뒤 CPU 테스트와 GPU 테스트를 모두 돌린다([테스트](#테스트)). 보안 테스트와 대조군 테스트는 반드시 통과해야 한다. 성능 수치는 `tests\run-bench.bat`로 잰 값만 쓴다.
- 그 밖의 규칙은 각 절에 있다: [모듈 구조](#모듈-구조)(필터 코드의 의존성, DLL 이름), [필터 ID](#필터-id를-없애거나-바꿀-때), [설정 키 호환](#설정-키-호환), [사용자 문자열](#사용자-문자열), [스크립트](#스크립트), [Git 작업 방식](#git-작업-방식).

## 빌드 (Windows)

필요: Visual Studio 2022 (C++를 사용한 데스크톱 개발 워크로드), CMake 3.28 이상, 처음 구성할 때 인터넷 연결.

```powershell
cmake --preset windows-x64          # 처음 한 번은 OBS 소스와 obs-deps를 .deps에 받고 libobs를 빌드한다
cmake --build build_x64 --config RelWithDebInfo
```

- [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate)을 바탕으로 한다. `CMakePresets.json`의 생성기는 템플릿과 OBS 본체처럼 `Visual Studio 17 2022`로 둔다.
- Windows SDK 10.0.20348 이상이 필요하다(`cmake/windows/compilerconfig.cmake`에서 확인). VS의 C++ 워크로드에 들어 있다.
- git은 빌드에 쓰지 않는다. 의존성은 CMake가 내려받는다. 빌드 기준 버전은 `buildspec.json`에 고정돼 있다(현재 OBS 31.1.1, obs-deps 2025-07-11, Qt 6.8.3).
- 그 밖의 서드파티 소스는 `CMakeLists.txt`의 `FetchContent`로 버전과 SHA256을 고정해 받는다(현재 Spout2 SDK 2.007.018, [spout.md](spout.md#sdk-의존성)). 배포 파일에 라이선스 고지가 필요하면 `tools/package/THIRD-PARTY-NOTICES.txt`에 넣는다.
- 낮은 버전으로 빌드한 플러그인은 더 새 OBS에서 로드되지만, 반대는 안 된다(OBS는 자기보다 새 libobs로 빌드된 플러그인을 거부한다). 그래서 기준을 낮게 두면 OBS 31 이상 어디서나 돌아간다(폴더 구조는 아래 "플러그인 위치" 참고). 새 API가 필요해지기 전까지는 올리지 않는다.

### Visual Studio 2026으로 빌드

CMake의 Visual Studio 생성기는 버전마다 따로 있어서, `Visual Studio 17 2022` 프리셋은 VS 2026만 설치된 PC에서 구성에 실패한다. 공용 프리셋은 바꾸지 않고, 저장소 루트에 개인 프리셋 파일 `CMakeUserPresets.json`(커밋하지 않는다)을 만들어 생성기만 덮어쓴다. `Visual Studio 18 2026` 생성기는 CMake 4.2부터 있다.

```json
{
  "version": 8,
  "configurePresets": [
    {
      "name": "windows-x64-vs2026",
      "inherits": "windows-x64",
      "displayName": "Windows x64 (Visual Studio 2026)",
      "generator": "Visual Studio 18 2026"
    }
  ]
}
```

```powershell
cmake --preset windows-x64-vs2026
cmake --build build_x64 --config RelWithDebInfo
```

빌드 디렉터리(`build_x64`)는 공용 프리셋과 같다. 이미 다른 생성기로 구성한 디렉터리라면 `--fresh`를 붙여 다시 구성한다.

## 플러그인 위치 (Windows)

OBS 33.0(2026-10)부터 플러그인 위치가 바뀌었다([Legacy Plugin Developer Info](https://obsproject.com/kb/legacy-plugin-developer-info)). 배포 파일과 로컬 설치는 새 구조만 쓴다. OBS 33.0.1에서 새 구조로 설치하면 플러그인 관리자에 Legacy 표시 없이 로드되는 것을 확인했다(2026-12-02).

| 구조 | 경로 | 상태 |
|---|---|---|
| 새 구조 (33+) | `C:\ProgramData\obs-studio\plugins\obs-nsuite\obs-nsuite.dll` + `...\obs-nsuite\data\` | 앞으로 유일하게 지원 |
| 새 구조, 포터블 (33+) | `<OBS 폴더>\plugins\obs-nsuite\obs-nsuite.dll` + `...\data\` | 포터블 OBS는 ProgramData를 읽지 않는다 |
| 예전 ProgramData | `...\plugins\obs-nsuite\bin\64bit\obs-nsuite.dll` + `...\data\` | 레거시. OBS 31, 32는 이 구조만 읽는다 |
| OBS 설치 폴더 | `<OBS 폴더>\obs-plugins\64bit\` + `<OBS 폴더>\data\obs-plugins\obs-nsuite\` | 레거시. 34.0(2027-08 예정)부터 로드하지 않는다 |

- 포터블 모드는 OBS 폴더에 `portable_mode`, `obs_portable_mode`, `portable_mode.txt`, `obs_portable_mode.txt` 중 하나가 있으면 켜진다(OBS의 `frontend/obs-main.cpp`).
- 빌드 기준이 OBS 31.1.1이라 DLL 자체는 OBS 31, 32에서도 로드된다. 그 버전 사용자는 배포 파일의 `INSTALL.txt`대로 예전 구조로 옮겨 쓴다.

## 로컬 OBS에 설치

```powershell
tools\install-local.bat                         # 기본 경로: %NSUITE_OBS_DIR%, 없으면 C:\Program Files\obs-studio
tools\install-local.bat --obs-dir "D:\OBS"       # 경로 직접 지정
tools\install-local.bat --uninstall
```

- `--obs-dir`의 OBS가 포터블이면 그 OBS의 `plugins\obs-nsuite\`에, 아니면 `C:\ProgramData\obs-studio\plugins\obs-nsuite\`에 새 구조로 설치한다(OBS 33 이상용). `.pdb`도 함께 넣는다.
- 설치하거나 제거할 때 레거시 위치(OBS 설치 폴더, 예전 `bin\64bit` 구조)에 남은 복사본도 지운다.
- OBS를 다른 곳에 설치했다면 환경 변수로 기본 경로를 정해 둔다: `setx NSUITE_OBS_DIR "D:\OBS"` (새 터미널부터 적용).
- OBS가 이 플러그인을 로드한 상태면 설치를 거부한다. 그 밖의 경우에는 다음 OBS 시작부터 적용된다.

## 배포 파일 만들기

```powershell
cmake --build build_x64 --config RelWithDebInfo
tools\package.bat                               # build_x64\package\obs-nsuite-<버전>-windows-x64.zip (+ -pdb.zip)
```

- 버전은 `buildspec.json`의 `version`에서 읽는다(`tools/package/print-version.cmake`).
- ZIP 안은 `obs-nsuite\` 폴더 하나다: `obs-nsuite.dll`, `data\`, `INSTALL.txt`, `LICENSE`, `THIRD-PARTY-NOTICES.txt`. 사용자가 `C:\ProgramData\obs-studio\plugins\`에 그대로 해제하면 새 구조가 된다.
- 설치 안내는 `tools/package/INSTALL.txt`(영어 + 한국어, CRLF)다. 설치 방법이 바뀌면 이 파일과 README(영어, 한국어)를 함께 고친다.
- 디버그 심볼(`.pdb`)은 별도 ZIP으로 만들어 릴리스에 함께 올린다. 사용자에게는 필요 없지만, 크래시 보고서의 `obs-nsuite.dll+0x...` 주소를 함수와 소스 줄로 바꾸려면 그 릴리스를 만든 바로 그 빌드의 PDB가 있어야 한다. 다시 빌드한 PDB는 맞지 않으므로, 따로 보관하지 않고 릴리스에 둔다.
- ZIP은 Windows 기본 `tar`(bsdtar)로 만든다.

### 릴리스

저장소는 GitHub의 릴리스 불변성(release immutability)을 켜 두었다(2026-12-02, v0.2.0 다음 릴리스부터 적용). 게시한 릴리스는 첨부 파일을 추가·교체·삭제할 수 없고 태그도 옮기거나 지울 수 없다. 릴리스를 지워도 같은 태그 이름은 다시 쓸 수 없다. 제목과 릴리스 노트는 게시한 뒤에도 고칠 수 있다. 그래서 게시하기 전에 모든 것을 확인하고, 게시한 뒤 문제를 찾으면 버전을 올려 새로 릴리스한다. 크래시 보고서에 맞는 PDB가 릴리스에 그대로 남는다는 보장도 여기서 나온다.

1. 기능 브랜치를 `main`에 스쿼시 병합하고 `buildspec.json`의 `version`을 올린다. 태그와 ZIP 이름이 이 값을 따른다.
2. `main`에서 구성·빌드하고 모든 테스트를 돌린다(CPU 테스트, `tests\run-gpu-test.bat`). 하나라도 실패하면 멈춘다.
3. `tools\package.bat`으로 ZIP 두 개를 만든다.
4. `main`을 push하고, 그 커밋에 태그 `v<버전>`(lightweight)을 붙여 push한다.
5. 초안(draft)으로 만들면서 ZIP 두 개를 올린다. 초안은 아직 잠기지 않는다.
   ```powershell
   gh release create v<버전> --verify-tag --draft --title v<버전> --notes-file <노트 파일> `
       build_x64\package\obs-nsuite-<버전>-windows-x64.zip build_x64\package\obs-nsuite-<버전>-windows-x64-pdb.zip
   ```
6. 초안의 노트와 첨부 파일을 확인한다. 이 단계까지는 무엇이든 고칠 수 있다.
7. 게시한다: `gh release edit v<버전> --draft=false`. 게시하면 GitHub가 릴리스 증명(attestation)을 만든다. `gh release verify v<버전>`으로 확인할 수 있다.

릴리스 노트는 바뀐 기능만 쓴다. 영어 절 다음에 `---`로 나누어 한국어 절을 둔다. 기능마다 한 줄 설명과 사용법 문서 링크를 달고, 설치는 "압축 파일 안의 `INSTALL.txt`를 참고" 한 줄로 끝낸다. OBS 사용자라면 아는 조작(소스 추가 등)이나 다른 제품 이름은 쓰지 않는다.

## 소스 구조

```
src/plugin-main.cpp          모듈 진입점. 기능 등록만 한다
src/filters/                 필터. libobs만 쓴다 (Qt, obs-frontend-api 금지)
  common/                    여러 필터가 공유하는 렌더링 헬퍼, 작업 버퍼 배정
  blur/                      검열 블러 + 블러
src/inputs/                  입력 소스. 필터와 같은 규칙(libobs만)
  spout/                     Spout 캡처, Spout2 SDK 래퍼
src/ui/                      (예정) 독, 창 등 Qt UI
data/effects/                셰이더
data/locale/                 en-US, ko-KR
tests/                       CPU 테스트, GPU 테스트(헤드리스 OBS), 벤치마크
tools/                       설치·배포 스크립트, 개발용 도구
  package/                   배포 ZIP에 넣는 INSTALL.txt, THIRD-PARTY-NOTICES.txt, 버전 읽기
docs/                        사용법 (기능별, 영어 + .ko.md 번역)
docs/dev/                    개발 문서 (공통 + 기능별)
```

## 모듈 구조

- 지금은 모든 기능을 DLL 하나(`obs-nsuite.dll`)가 `obs_module_load()`에서 등록한다. 아직 UI 코드는 없다.
- **필터와 입력 소스는 계속 `obs-nsuite.dll`에 둔다. 이 이름은 바꾸지 않는다.** UI(독, 편집 창, 메뉴)를 만들면 별도 모듈 `obs-nsuite-ui.dll`(가칭)로 추가한다.
  - 이유: 필터를 다른 이름의 DLL로 옮기면, 새 DLL을 빠뜨리고 설치했을 때 장면의 검열 블러가 "알 수 없는 필터"로 남아 아무것도 가리지 않는다. UI를 별도 모듈로 더하는 방식이면 UI 추가가 파일 하나를 더하는 일일 뿐이라 이런 사고가 없다. (`obs-nsuite-core` = 필터, `obs-nsuite` = UI로 나누는 안도 검토했으나 이 이유로 택하지 않았다.)
  - 두 모듈은 서로 링크하지 않는다. UI는 libobs API로 필터 설정을 읽고 쓴다. `obs-nsuite.dll`만 설치해도 필터는 완전히 동작해야 한다. UI 모듈은 필터가 등록돼 있지 않으면 로그에 남기고 사용자에게 알린다.
  - Qt와 obs-frontend-api는 OBS가 동봉한 것을 쓴다(따로 배포하지 않는다). `.deps`의 Qt(6.8.x)로 빌드하면 더 새 Qt를 쓰는 OBS(예: 33.x의 6.11)에서도 동작한다. OBS가 동봉하지 않는 Qt 모듈은 쓰지 않는다.
- 그 전까지 경계를 지킨다.
  - `src/filters/`와 `src/inputs/`는 libobs(와 서드파티 라이브러리)만 쓴다. Qt와 obs-frontend-api 헤더를 포함하지 않는다.
  - UI는 `src/ui/`에 두고 CMake 옵션 `ENABLE_QT` / `ENABLE_FRONTEND_API` 뒤에 둔다.
  - CMake 소스 목록을 `NSUITE_FILTER_SOURCES`, `NSUITE_INPUT_SOURCES`, `NSUITE_UI_SOURCES`로 나눠 둔다. UI 모듈은 `NSUITE_UI_SOURCES`를 새 타깃으로 옮기는 일이 된다.

## 필터 ID를 없애거나 바꿀 때

OBS는 저장된 장면에서 등록되지 않은 ID의 필터를 "알 수 없는 필터"로 남겨 두고 아무것도 그리지 않는다. 검열용 필터라면 가리던 내용이 **경고 없이 노출된다.** 그래서 ID를 바꾸면 예전 ID를 `OBS_SOURCE_DEPRECATED`(필터 추가 메뉴에서 숨김)로 계속 등록해 같은 동작을 유지하고, 사용자가 기존 필터를 새 필터로 옮긴 뒤에 지운다. 입력 소스 ID(`nsuite_spout_capture`)도 같은 방식으로 바꾼다. 등록되지 않은 ID의 소스는 장면에 남지만 아무것도 보여 주지 않는다.

현재 남아 있는 예전 ID는 없다.

## 설정 키 호환

저장된 설정 키나 값의 의미를 바꿀 때는, 기존 장면의 검열 영역이 다른 자리로 옮겨지지 않도록 필터 생성·갱신 때 예전 키를 읽어 새 키로 옮기는 코드를 둔다. 겉모습만 바뀌는 값(블러 반경 등)은 옮기지 않아도 된다.

## 테스트

- **CPU 테스트:** OBS에 의존하지 않는 참조 구현을 직접 검증한다. 빌드하면 `build_x64\RelWithDebInfo\*-test.exe`로 나온다.
- **GPU 테스트:** 빌드한 DLL을 헤드리스 libobs + D3D11에 올려 실제 셰이더 결과를 CPU 참조 구현과 비교한다.

```powershell
# 처음 한 번: D3D11 렌더러 빌드 (템플릿은 libobs만 빌드한다)
cmake --build .deps\obs-studio-31.1.1\build_x64 --target libobs-d3d11 --config Release
tests\run-gpu-test.bat
```

- 헤드리스 런타임은 `.deps`에서 빌드한 OBS(`buildspec.json`에 고정된 버전)를 쓴다. 헤더와 런타임의 버전을 맞추기 위해서다. 설치된 OBS(33.x)의 런타임과 섞으면 구조체 레이아웃이 어긋날 수 있다.
- 공용 하네스는 `tests/gpu/obs-harness.*`, 실행 환경(PATH, 작업 디렉터리)은 `tests/gpu-env.bat`이 만든다.
- 기능별로 무엇을 확인하는지는 기능별 개발 문서에 있다.

## libobs 셰이더 주의 사항

- `gs_technique_end()`(즉 `gs_effect_loop`가 끝날 때마다)는 그 effect의 **모든 파라미터 값을 지운다.** 한 effect로 여러 번 그릴 때는 그리기 직전마다 모든 uniform과 텍스처를 다시 설정한다. 빠뜨리면 D3D11이 `Not all shader parameters were set`을 내고 그리기를 건너뛴다.
- 셰이더가 참조하는 텍스처는 실행되지 않는 분기에서만 쓰더라도 설정해야 한다. 안 쓰는 슬롯에는 아무 텍스처(예: 프레임)나 넣는다.
- 셰이더 안에서 정수 좌표로 읽을 때는 `image.Load(int3(x, y, 0))`를 쓴다.
- 성능을 잴 때는 프레임(tick)마다 한 번씩 그린다. 일부 필터(예: Composite Blur)는 같은 tick 안에서 여러 번 그려지면 결과를 캐시하므로, tick 없이 반복해서 그리면 캐시된 텍스처를 그리는 비용만 잰다.

## Git 작업 방식

- `main`에는 직접 커밋하지 않는다. 작업마다 브랜치를 만든다(예: `feat/spout-capture`, `fix/blur-edge`, `chore/...`).
- 브랜치 안에서는 시행착오와 중간 저장을 자유롭게 커밋한다.
- `main`에는 기능 단위로 스쿼시 병합한다(`git merge --squash`, GitHub에서는 PR의 "Squash and merge"). 병합 커밋 메시지는 거쳐 온 과정이 아니라 최종 결과가 무엇을, 왜 하는지를 적는다. 병합한 브랜치는 지운다.
- 커밋 작성자는 저장소 로컬 설정(`git config user.name` / `user.email`)으로 정하고, 이메일은 GitHub noreply 주소를 쓴다.

## 스크립트

- 스크립트는 bat(cmd)로 작성한다. `.gitattributes`로 CRLF를 고정한다. LF만 있으면 cmd가 레이블과 `goto`를 잘못 읽을 수 있다.
- 리다이렉션이 실패해도 `ERRORLEVEL`은 바뀌지 않는다. `||`로 잡는다.
- `del`과 `rmdir`은 지우지 못해도 성공으로 끝난다. 실행 뒤 `if exist`로 확인한다.
- `shift`는 `%0`도 밀어내서, 그 뒤의 `%~dp0`는 스크립트 위치가 아니다. 스크립트 위치는 인자를 처리하기 전에 변수로 저장해 둔다.
- OBS 위치 기본값은 환경 변수 `NSUITE_OBS_DIR`, 없으면 `C:\Program Files\obs-studio`다. 개인 경로를 스크립트에 박아 넣지 않는다.
- `tools/install-local.bat`은 설치된 DLL(새 위치와 레거시 위치 모두)을 쓰기 모드로 열어 보고, 실패하면(OBS가 로드 중) 아무것도 바꾸지 않고 멈춘다.
- JSON 같은 구조화된 파일을 읽어야 하면 cmd로 파싱하지 않고 `cmake -P` 스크립트를 쓴다(예: `tools/package/print-version.cmake`). CMake는 빌드에 어차피 필요하다.

## 사용자 문자열

설정 화면 문자열은 `obs_module_text`로 가져오고, `data/locale/en-US.ini`와 `ko-KR.ini`에 모두 키를 넣는다.
