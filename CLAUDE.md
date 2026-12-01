# 에이전트 작업 지침

이 파일에는 에이전트의 행동 지침만 둔다. 프로젝트 사실, 규칙, 결정의 이유는 [README.md](README.md)와 [docs/](docs/)에 적는다.

- 작업 전에 README.md, [docs/dev/README.md](docs/dev/README.md), 고칠 기능의 개발 문서(예: `docs/dev/blur.md`)와 알고리즘 주석(예: `src/filters/blur/blur-core.hpp` 머리말)을 읽고, 거기 적힌 규칙을 지킨다.
- `main` 병합과 push는 사용자가 요청할 때만 한다.
- 테스트가 하나라도 실패하면 완료로 보고하지 않는다.
- OBS 프로세스를 종료하지 않는다. 설치가 거부되면 사용자에게 OBS를 닫아 달라고 한다.
- 편집은 Edit 도구를 사용한다. 스크립트를 이용한 치환은 금지한다.
