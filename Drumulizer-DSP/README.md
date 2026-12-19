# Drumulizer DSP Lab · 0.1

2026-12-19 · Windows x64 Release · C++20 · 오프라인 기준 코드

**핵심 결정**  10분을 전부 짧은 간격으로 훑고, 선별한 구간만 두 번의 시간·주파수 분해를 거친다. 타격은 별도로 보호하고 지속음과 거친 질감에 서로 다른 감쇠를 적용한다. 원본의 정체성과 타격감이 어느 수준에서 함께 살아나는지가 청취 실험의 질문이다.

## 무엇을 먼저 볼까

| 파일 | 역할 |
|---|---|
| CODEX_HANDOFF.md | 다음 Codex 작업의 범위, 설계 결정, 완료 조건 |
| src/dsp.hpp, src/dsp.cpp | 분석, 후보 선택, 성분 분해, 감쇠, 단일 이벤트 비교 |
| tests/verify.cpp | 핵심 동작 및 오류 처리 검사. Release에서도 검사 실행 |
| tests/probe.cpp | 원본 스트리밍부터 후보 미리듣기 버퍼까지 연결한 예제 |
| tests/compare.py | 별도로 구한 저자 Python 구현과 C++ 결과의 수치 대조 |
| evidence/ | 이번 실행의 원시 측정치, 테스트 로그, 성분별 오차, 해석 |
| REFERENCES.md | 확인한 코드 버전, 방법론, 구현한 범위 |

## 빠른 재현

압축을 풀고 이 파일이 있는 디렉터리에서 실행한다. Visual Studio 2022 C++ 도구와 CMake 3.20 이상이 있으면 된다. 핵심 테스트는 Python, JUCE, 외부 음원, 네트워크에 의존하지 않는다.

~~~powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure -V
~~~

원 논문 저자 코드와 재대조하려면 REFERENCES.md의 고정 버전으로 decomposeSTN.py를 따로 준비한다. NumPy와 SciPy가 설치된 Python에서 다음 명령을 실행한다. 기존 측정 파일을 보존하려고 새 CSV에 기록한다.

~~~powershell
python tests/compare.py build/Release/verify.exe ../oracle/decomposeSTN.py build/recheck.csv
~~~

비교 프로그램이 연구 파일의 Git blob 값을 먼저 검증한다. 저장소 전체에 들어 있는 샘플이나 다른 파일은 필요 없다.

## 범위

이 패키지는 다음 설계를 위한 기준 구현이다. SOURCE 파일 선택, 디코딩, 오디오 출력, 실제 파일 내보내기, 루프 처리, 전체 RESYNTH, 네 가지 MATERIAL 효과, UI는 포함하지 않는다. 테스트 신호는 정현파, 잡음, 단일 임펄스 등 측정용 데이터이고 음원을 포함하지 않는다. 청취 품질은 미판정이다. 전체 곡에서 좋은 소리가 자동으로 나온다는 결론은 아직 낼 수 없다.
