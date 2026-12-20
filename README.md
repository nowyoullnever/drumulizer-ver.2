# Drumulizer v2

`drumulizer-ver.2`는 `Drumulizer-Codex-Kit`의 검증된 C++20 Fuzzy STN 기준 구현(`Drumulizer-DSP/`)을 보존한 채, 오프라인 타악기 음색 변환·재합성 엔진과 CLI 도구를 전면 재설계한 저장소입니다.

## 사운드 엔진 개발 계획

현재 개발 단계는 [SOUND-P5 · 원곡 안에서 음색 전이와 부족한 성분 보완](docs/spec/SOUND_P5.md)입니다. [전체 로드맵](docs/spec/SOUND_ROADMAP.md), [P4 변종과 강도별 음색](docs/spec/SOUND_P4.md), [P3 시간·주파수 변형](docs/spec/SOUND_P3.md), [P2 조립 명세](docs/spec/SOUND_P2.md), [P1 구현 결과](docs/reports/SOUND_P1_RESULTS.md), [P0 구현 결과](docs/reports/SOUND_P0_RESULTS.md)를 함께 확인할 수 있습니다.

## 원칙

- **완전 오프라인**: 런타임 네트워크 호출, 서버, 원격 폰트, 텔레메트리, 자동 업데이트 0건
- **원본 보존**: `Drumulizer-DSP/`(기준 C++20 double 코어)는 읽기 전용으로 보존하며 `drumulizer_core`의 `ReferenceAdapter`를 통해 비교 기준으로만 호출
- **v1 디자인 자산만 유지**: `design/`에 기존 Drumulizer의 색상 토큰(`tokens.css`), 패턴(`patterns.css`), 번들 폰트(`x10y12pxDenkiChipHangul.woff2` + `OFL.txt`)만 보존
- **음향 엔진 우선 검증**: UI보다 C++20 DSP 코어, WAV 입출력, A/B/C/D 비교 CLI, 캐시/세션 경합, Material XY, RESYNTH 검증을 먼저 수행

## 디렉터리 구조

- `Drumulizer-DSP/` — 보존된 기준 구현 (C++20 double Fuzzy STN, `verify`, `probe`)
- `examples/` — 보존된 제품 경계 계약 예제 (`contracts.hpp`, `contract_tests.cpp`)
- `design/` — v1에서 승계한 디자인 토큰, 패턴, 폰트 및 라이선스
- `docs/spec/` — 통합 명세 문서 사본 (`DRUMULIZER_REQUIREMENTS.md`, `ACCEPTANCE.csv`, `LISTENING.csv`)
- `docs/reports/` — 단계별(P0~P4) 검증 결과 및 실행 보고서
- `native/`
  - `core/` — 공통 타입, 오류 코드(`ER-01`), 프레임 좌표, SHA-256 지문, Material XY 가중치, `ReferenceAdapter`
  - `io/` — WAV 리더(PCM16/24/float32, 모노/스테레오, 리샘플러), 원자적 WAV 라이터(24-bit PCM / 32-bit float)
  - `analysis/` — 후보 ID/중복 특징, 다중 대역 positive spectral flux, `TargetAnalysis` 경계(TARGET PCM 비노출)
  - `rendering/` — A/B/C/D 변형, 청취용 RMS 음량 매칭, 매크로/Material XY DSP, `ResynthRenderer`, `KitExporter`
  - `session/` — 직렬화된 `SessionController`, 단조 증가 revision, 취소 토큰, RAM LRU 캐시, Undo/Redo
  - `device/` — 락프리 `SpscQueue` + 사전 예약 버퍼 풀 및 콜백 하네스
  - `cli/` — `drumulizer-lab` CLI (`inspect`, `compare`, `bench`, `export-kit`, `resynth`, `flux-compare`)
  - `tests/` — 단계별 CTest 통합 테스트

## 빌드 및 테스트 (Windows x64)

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## CLI 사용 예시

```powershell
.\build\Release\drumulizer-lab.exe inspect --source "input.wav" --out "runs/index.json"
.\build\Release\drumulizer-lab.exe compare --source "input.wav" --candidate-id "<ID>" --out "runs/compare"
.\build\Release\drumulizer-lab.exe bench --source "long.wav" --repeat 3 --out "runs/metrics.json"
.\build\Release\drumulizer-lab.exe export-kit --source "input.wav" --out "runs/kit" --format float32
.\build\Release\drumulizer-lab.exe resynth --source "source.wav" --target "target.wav" --out "runs/resynth" --fidelity 0.7
```

## 미정 / 미실시 사항

- `PR-07`: `DRUMULIZE` 기본 모드의 독립 루프 리듬 공급 방식은 아직 미정입니다.
- `QA-05`: 실제 음원과 평가자가 필요한 블라인드 청취 평가는 `NOT_LISTENED`로 유지합니다.
- `EX-06`: FL Studio 등 외부 DAW 드래그 연동은 미실시 상태입니다.
