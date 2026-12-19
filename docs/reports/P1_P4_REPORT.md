# P1~P4 구현 및 검증 보고서 (`drumulizer-ver.2`)

- 작성일: 2026-12-19
- 저장소: `https://github.com/nowyoullnever/drumulizer-ver.2`
- 툴체인: Windows x64, MSVC 19.44.35227.0 (`Visual Studio 17 2022`), CMake 4.3.3, Release (`/W4 /fp:precise /utf-8`), Python 3.13.15
- 원본 보존: `Drumulizer-DSP/`(기준 C++20 double 코어) 및 `docs/spec/ACCEPTANCE.csv` 무수정 유지

## 1. 단계별 구현 요구사항 ID

- **P0**: `AR-01`, `ST-01..04`, `QA-01`, `QA-02` (`ST-05` Python 오라클 비교는 외부 `decomposeSTN.py` 미번들로 `SKIP`)
- **P1**: `PR-02`, `PR-04`, `AR-02`, `AR-03`, `AR-04`, `IN-01`(WAV PCM16/24/float32; MP3 미구현), `IN-02`, `IN-04`, `IN-05`, `IN-06`, `AN-01`, `AN-03..06`, `PV-01..04`, `ER-01`, `CL-01..03`, `EX-01`, `EX-04`, `EX-05`
- **P2**: `PR-05`, `AR-05`, `SS-01..03`, `SS-05`, `AN-02`, `MX-01`, `MX-03`, `MX-07`, `UI-04`(코어 Undo/Redo 모델), `QA-03`, `QA-04`
- **P3**: `MX-02`, `MX-04`, `MX-05`, `MX-08`
- **P4**: `PR-03`, `RS-01..08`, `MX-06`
- **장치 경계(하네스)**: `AR-06`, `SS-04` (락프리 SPSC 큐 + 사전 예약 `PlaybackBridge` 오프라인 콜백 테스트)

## 2. 생성·변경 파일

- `CMakeLists.txt`, `.gitignore`, `README.md`
- `design/` — v1에서 승계한 디자인 자산만 보관 (`tokens.css`, `patterns.css`, `x10y12pxDenkiChipHangul.woff2`, `OFL.txt`, `THIRD_PARTY_LICENSES.md`)
- `Drumulizer-DSP/`, `examples/`, `docs/spec/` — 키트 원본 보존
- `native/core/` — `core.hpp`, `core.cpp`, `sha256.hpp`, `sha256.cpp`, `json.hpp`
- `native/io/` — `wav.hpp`, `wav.cpp`
- `native/analysis/` — `analysis.hpp`, `analysis.cpp`
- `native/rendering/` — `rendering.hpp`, `rendering.cpp`
- `native/session/` — `session.hpp`, `session.cpp`
- `native/device/` — `device.hpp`
- `native/cli/` — `main.cpp` (`drumulizer-lab.exe`)
- `native/tests/` — `v2_tests.cpp`, `cli_smoke.py`
- `docs/reports/` — `P0_BASELINE.md`, `P1_P4_REPORT.md`, `ACCEPTANCE_RUN.csv`

## 3. 실제 사용한 알고리즘

- **무결성 지문**: 자체 구현 FIPS 180-4 SHA-256 (`native/core/sha256.cpp`)
- **Fuzzy STN 분해**: `ReferenceAdapter`를 통해 `Drumulizer-DSP/`의 double 코어(`drum::split`, 1차 Hann 2048/hop 256, 2차 512/hop 64, 공통 스테레오 에너지 마스크)를 원본 무수정 호출
- **WAV 입출력 & 리샘플링**:
  - RIFF/WAVE 청크 파서 (`PCM16`, `PCM24`, `IEEE float32`, `WAVE_FORMAT_EXTENSIBLE` 1~2채널)
  - 44.1/48kHz 원본은 디스크 스트리밍 랜덤 액세스(600초 전체 PCM 메모리 상주 제거)
  - 그 외 샘플레이트는 중심 정렬(제로 페이즈) Kaiser 윈도 sinc 리샘플러(halfTaps=16, beta=6.0)로 48kHz 변환
  - 원자적 저장(동일 볼륨 임시 파일 기록 → `rename`, 충돌 시 접미사 부여, 재열기 검증)
- **후보 분석**:
  - 1차 탐색: `drum::Scan`(10ms RMS/novelty/crest) + `drum::shortlist` 및 민감도 보정 재선별
  - 고정 후보 ID: SHA-256(`fingerprint | first:end | binStart | kind | analysisVersion`) 앞 12자
  - 음색 특징: 스테레오 에너지 합산 512-FFT 4대역(<180 / 180-800 / 800-3500 / >3500 Hz), centroid, flatness
  - 다중 대역 positive spectral flux 비교기(`analyzeMultiBandFlux`)
- **A/B/C/D & 청취 음량 매칭**:
  - C는 `drum::preview` 원본 그대로 호출(바이트 동일성 검증), A/B/D는 동일 창·검출점·페이드 적용
  - `matchAuditionLoudness`는 별도 복사본에서 검출점 이후 100ms RMS를 최소치로 낮추고 0.95 피크 캡 적용
- **Material XY & 매크로**:
  - `AUTO` 중앙 `(0,0)` + `DIRT=0`일 때 `drum::preview`(C) 정확히 바이패스
  - **Mechanical**: S의 영교차 기반 주파수에 연동한 2-pole 감쇠 공명 필터 뱅크(Q ≤ 8.5)
  - **Digital**: 초기 18ms T 구간 보호, N 성분 마이크로 샘플홀드
  - **Degraded**: 톤 컬러(1-pole LP)와 `DIRT` 비선형(`tanh` 포화 + 양자화) 완전 분리
  - **Alien**: 저역 유지·켤레 대칭 보존 실수 스펙트럼 bin 시프트
- **RESYNTH**:
  - `TargetAnalysis` 경계(TARGET PCM·절대 경로 미포함), 에너지 합산 4대역/감쇠 시간(`bandDecayMs`) 추적
  - SOURCE 후보 중 4대역 거리 최소 슬라이스를 결정적으로 선택 후 4대역 1-pole 크로스오버 + 대역별 지수 감쇠 및 강약 적용
  - TARGET 무음 / SOURCE 무음 시 내장음·노이즈·사인파 보충 없이 정확한 무음 반환

## 4. 빌드 및 자동 테스트 결과

- Release 빌드 (`/W4 /fp:precise /utf-8`): **경고 0건, 오류 0건**
- `ctest --test-dir build -C Release --output-on-failure`: **4/4 타깃 100% PASS (9.77 s)**
  - `product_contracts`: **48/48 PASS** (0.45 s)
  - `v2_engine_tests`: **49/49 PASS** (1.13 s)
  - `core`: **52/52 PASS** (1.16 s)
  - `ten_minute_chain`: **PASS** (6.97 s, checksum `12.9431`, peak working set `13,160,448` B / `12.55 MiB`)
- `python native/tests/cli_smoke.py build/Release/drumulizer-lab.exe` (한글+공백 경로 `한글 경로 테스트\테스트 소스 음원.wav`): **전체 PASS**
  - `inspect`, 알 수 없는 후보 ID 거부, `compare`(4 WAV + `metrics.json` + `blind_key.csv`), `bench`, `export-kit`(PCM24 + 절대 경로 미포함 `kit.json`), `resynth`

## 5. 성능 측정 결과 (가상 vs 실파일 분리 기록)

| 구분 | 입력 | load | scan | shortlist | STN (24개) | preview | total | peak working set |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 가상 PCM (`ten_minute_chain`) | 48kHz 600s 2ch 메모리 | - | 666.4 ms* | - | 6,289.9 ms** | - | 6,956.4 ms | **12.55 MiB** |
| 실파일 최적화 전 (`repeat=1`) | 48kHz 600s 2ch PCM16 WAV | 895.7 ms | 637.6 ms | 20.1 ms | 2,229.4 ms | 12.9 ms | 3,807.2 ms | **663.48 MiB** (500 MiB 초과) |
| **실파일 최적화 후 (`repeat=3` 중앙값)** | 48kHz 600s 2ch PCM16 WAV | 726.8 ms | 1,164.6 ms | 25.7 ms | 2,230.3 ms | 10.0 ms | **4,188.8 ms** | **13.93 MiB** (47.6배 절감) |

\* 가상 신호 생성 포함. \*\* 후보별 gather+split+preview 합산.

- **실파일 벤치 주의**: 위 600초 실파일 WAV는 희소 임펄스를 포함한 합성 테스트 WAV이며 실제 복합 음악 곡의 디스크 캐시/디코딩 난이도와 다를 수 있습니다.

## 6. 미구현 및 미검증 항목

- **청취 평가 (`NOT_LISTENED`)**: `QA-05`, `QA-06` — 실제 사용자 음원(드럼, 보컬+피아노 혼합, 지속음, 현장음)과 평가자 필요
- **미정 (`OPEN_DECISION`)**: `PR-07` — `DRUMULIZE` 기본 모드의 독립 루프 리듬 공급 방식 미정
- **미구현 / 미실시 (`NOT_RUN`)**:
  - `IN-01` MP3 디코더 (샘플 지연·패딩 검증 포함)
  - `EX-02` LOOP/STEMS 버스 합산 내보내기, `EX-03` 검증된 타이밍 기반 MIDI 옵션
  - `EX-06` Windows Explorer / FL Studio 드래그 연동
  - `UI-01..07`, `IN-03` P5 네이티브 제품 UI(오디오 엔진 검증 우선 원칙에 따라 아직 착수 전)
  - 실제 오디오 장치(WASAPI) 10분 연속 재생 중 언더런/할당 0회 검증(`AR-06`, `SS-04`는 현재 오프라인 `PlaybackBridge` 하네스만 검증)
  - `PR-01` 실행 중 네트워크 차단 통합 검사
  - `ST-05` `compare.py` Python 오라클 재대조 (`SKIP` — 외부 `decomposeSTN.py` 미번들)

## 7. 발견한 문제와 개선 방향

1. **초기 600초 실파일 메모리 663.5 MiB 문제 해결**: `WavSourceReader`를 디스크 스트리밍 랜덤 액세스로 전환해 **13.93 MiB**로 절감 완료. 단, 현재 `load`와 `scan`이 파일을 2회 순차 읽기하므로 단일 패스 병합 시 약 600~700 ms 추가 단축 가능.
2. **짧은 클립의 후보 과다 선별**: 1.2초 스테레오 테스트 WAV에서 `regions=12` 고정 분할로 인해 지속 꼬리(`sus-*`)까지 총 6개 후보가 선택됨. 짧은 파일에서 구간 수 상한 조정 및 음색 중복 억제 임계값은 실제 음원 청취 평가(`QA-05`) 후 확정 필요.
3. **리샘플링 파일의 메모리 상주**: 44.1/48kHz가 아닌 파일은 현재 리샘플링 결과를 메모리에 보관함. 장시간 96kHz 파일 대응 시 블록 단위 스트리밍 리샘플러로 확장 필요.
4. **RESYNTH 정교화**: 현재 1-pole 크로스오버 기반 대역·감쇠 추종을 구현함. 실제 드럼 루프 쌍에서 대역 간 누설 감소 및 다중 히트 중첩 시 위상·피크 특성 청취 평가(`P4` 심화)가 필요.
