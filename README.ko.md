# obs-nsuite

[English](README.md) | **한국어**

OBS Studio용 플러그인 모음입니다.

## 기능

| 기능    | 설명                                       | 문서                     |
| ----- | ---------------------------------------- | ---------------------- |
| 검열 블러 | UID, 이름처럼 알아볼 수 없어야 하는 정보를 가립니다. | [사용법](docs/blur.ko.md) |
| 블러    | 화면의 영역을 흐림처리 하여 보여줍니다.             | [사용법](docs/blur.ko.md) |
| Spout 캡처 | 다른 앱(TouchDesigner, Resolume 등)이 Spout로 보내는 영상을 보여 줍니다. | [사용법](docs/spout.ko.md) |

## 요구 사항

- Windows 10 / 11 (64비트)
- OBS Studio 33 이상 (OBS 31, 32는 폴더 구조를 달리해서 쓸 수 있습니다. 압축 파일의 `INSTALL.txt` 참고)

## 설치

1. [Releases](https://github.com/nnshx/obs-nsuite/releases)에서 `obs-nsuite-<버전>-windows-x64.zip`을 받고 OBS를 닫습니다.
2. 압축 파일을 `C:\ProgramData\obs-studio\plugins\`에 해제합니다(폴더가 없으면 만듭니다). `C:\ProgramData\obs-studio\plugins\obs-nsuite\obs-nsuite.dll`이 생기면 맞게 설치된 것입니다.
   - 포터블 OBS(OBS 폴더에 `portable_mode.txt`가 있는 경우)는 `C:\ProgramData`를 읽지 않습니다. 대신 `<OBS 폴더>\plugins\`에 해제합니다.
3. OBS를 켭니다. 소스의 필터 목록에 필터가, 추가할 수 있는 소스 목록에 Spout 캡처가 나타납니다.

업데이트는 `obs-nsuite` 폴더를 지우고 새 압축 파일을 해제하면 됩니다. 제거는 그 폴더를 지우면 됩니다. OBS 31, 32를 포함한 자세한 내용은 압축 파일의 `INSTALL.txt`에 있습니다.

## 빌드

Visual Studio 2022(C++를 사용한 데스크톱 개발), CMake 3.28 이상이 필요합니다. Visual Studio 2026으로 빌드하려면 첫 명령 대신 [개발 문서의 안내](docs/dev/README.md#visual-studio-2026으로-빌드)를 따르세요.

```powershell
cmake --preset windows-x64
cmake --build build_x64 --config RelWithDebInfo
tools\install-local.bat --obs-dir "C:\Program Files\obs-studio"
```

`install-local.bat`은 `--obs-dir`의 OBS를 기준으로, 빌드 결과를 위의 플러그인 폴더(포터블이면 그 OBS의 `plugins` 폴더)에 복사합니다. 설치한 뒤 OBS를 다시 시작하세요. 빌드, 테스트, 배포 파일 만들기, 구조 등 자세한 내용은 [개발 문서](docs/dev/README.md)에 있습니다.

## 라이선스

[GPL-2.0-or-later](LICENSE)
