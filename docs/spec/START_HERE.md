# Drumulizer | Codex 시작 지시

루트의 DRUMULIZER_REQUIREMENTS.md가 최종 실행 명세다. Drumulizer-DSP/는 이전 기준 구현을 그대로 풀어 둔 폴더다. reference/Drumulizer-DSP-Lab.zip은 같은 자료의 원본이다. 둘을 동시에 링크하거나 원본 ZIP 내부 경로에 제품 코드를 작성하지 않는다.

## Codex에 전달할 문구

~~~text
이 통합 패키지와 nowyoullnever/drumulizer 저장소를 기준으로 Drumulizer 전면 재설계를 진행해. 먼저 START_HERE.md, DRUMULIZER_REQUIREMENTS.md, Drumulizer-DSP/CODEX_HANDOFF.md와 원본 코드를 읽어. 적용되는 AGENTS.md와 현재 변경 사항을 확인해. 실제 파일 상태와 요구사항 차이를 먼저 기록하고 구버전과 원본 Lab은 보존해.

처음에는 P0을 재현하고 P1의 WAV 가져오기부터 A/B/C/D 원샷 비교 및 로그까지 실제로 구현해. 화면부터 만들지 말고 CMake Release 빌드와 테스트를 실행해. 내가 설계만 요청한 경우에는 P0 설계 산출물까지만 작성해. 전체 개발 요청이면 단계별로 계속 진행하고 청취 자료가 없으면 그 검사만 미실시로 남겨. 사용자 결정이 없는 기본 모드 리듬 방식을 임의로 정하지 마. 각 단계마다 ACCEPTANCE.csv를 별도 실행 디렉터리에 복사해 상태와 증거를 남겨. 결과는 한국어로 보고하고 승인 없는 저장소 게시·설치·배포는 하지 마.
~~~

## 문서 지도

- DRUMULIZER_REQUIREMENTS.md에는 설계, 80개 ID, 단계, 실제 C++ 예제가 있다.
- ACCEPTANCE.csv는 구현 작업의 처음 상태다. 테스트를 실행한 이력과 앞으로 제품에서 재검증할 상태를 분리한다.
- examples/와 CMakeLists.txt는 독립 Lab을 변경하지 않고 컴파일되는 예제다.
- LISTENING.csv는 빈 청취 평가 양식이다. 숫자를 임의로 채우지 않는다.
- verification/에는 통합본 검사 로그가 있다. 원본 Lab의 과거 자료는 Drumulizer-DSP/evidence/ 안에 있다.
- SHA256SUMS.txt로 원본과 추가 파일을 확인할 수 있다. 빌드 산출물과 오라클 코드는 번들에서 제외했다.

통합본 한 개면 충분하다. 이미 원본 ZIP도 첨부했다면 해시 확인 후 한 사본만 사용한다.
