# SOUND-P1 구현 및 검증 결과

**판정 · 부분 검증 (기술·회귀·GUI 자동 검증 PASS, 실음원 청취·DAW 드롭·600초 실파일 앱 기동은 미실시).** SOUND-P1의 다중 경로 재료 탐색(`multi-v1`), 다중 해상도 특징 측정(5/10/40/80/160ms), 역할 적합도 및 중복 억제, 기초 스캔/정밀 특징/선별 결과 분리 캐시, 세션 버전 호환(`legacy-v0`/`multi-v1`), CLI 및 JUCE 8 GUI 통합을 구현하고 검증했다. 기존 CTest 8건과 신규 `v2_sound_p1`(SP1-01~14)을 포함한 **9/9 CTest PASS**, `cli_smoke.py` PASS, P0 기준 바이너리 대비 `legacy-v0` 3종 외부 일치 PASS, JUCE 8 실장치 GUI 프로브(Normal/Transfer) 모두 `DONE`을 기록했다. 실제 음악·보컬·환경음 청취 평가(`NOT_LISTENED`), FL Studio/Explorer 실드롭 및 600초 실파일 앱 기동(`NOT_RUN`)은 미실시로 남긴다.

| 항목 | 기준 |
|---|---|
| 설계 기준(변경 전 커밋) | `25e26e6b73047f138217dd242af7a6093fe1ca3b` (`origin/main`) |
| `Drumulizer-DSP/` 변경 | 없음 (`git diff --stat 25e26e6 -- Drumulizer-DSP` 0건) |
| 환경 | Windows x64 빌드 26300.10251, Intel Core Ultra 7 256V, RAM 16 GB, Visual Studio 2022 MSVC 19.44.35207, CMake 4.3.3, JUCE 8.0.9, Python 3.13, Release |
| 실행 조건 | 엔진 직렬 준비 서비스(`PreparationService`) 단일 lane, 128 MiB 합산 LRU(STN + 가공 샷), GUI 실장치 프로브 48 kHz / 블록 480프레임 / 모니터 출력 음소거 |

---

## 적용 사항 (P1.0 ~ P1.5)

- **P1.0 · 비교 기준선 보존**: 기존 `selectCandidatesLegacy`를 `SelectionVersion::LegacyV0` (`legacy-v0`)로 보존하고, 신규 제품 기본 경로를 `SelectionVersion::MultiV1` (`multi-v1`)로 분리했다. 변경 전 P0 기준 빌드를 별도 출력 폴더에서 빌드해 3종 픽스처 JSON 기준선을 확보했다.
- **P1.1 · 기초 스캔과 다섯 가지 재료 탐색**:
  - `scanBaseSource`에서 `drum::Scan`과 블록 크기 불변 인과 1차 LPF 6대역 차분 뱅크(`180 / 500 / 1500 / 3500 / 8000 Hz`, 채널별 제곱합 후 합산으로 역상 에너지 소실 0)를 1패스로 계산한다. `CoarseBin` 크기는 `<= 128 bytes`(`static_assert`)로 제한했다.
  - 5개 재료 경로(Attack, Sustain, Friction, Tail, Transition)를 병렬 점수화해 동일 위치에 병합한다. Transition은 20ms 평균 정규화 대역 분포의 양의 플럭스(`positiveFlux`)와 완만한 RMS 비율 조건으로 게인 전용 변화와 구분한다.
  - Stage 1a(구역당 최대 8개, 총 ≤ 96개)는 시점 이벤트(Attack/Transition)를 우선 배치한 뒤 잔여 슬롯에 O(N) 탐욕 음색 다양성을 적용해 긴 반복 음원에서도 특정 대역 반복이 다른 대역을 밀어내지 않도록 했다.
  - Stage 1b(최대 `min(24, 2 * effectiveRegions)`)는 효용 `0.55 * quality + 0.25 * minDistance + 0.10 * newKind + 0.10 * newRegion`으로 중복 그룹 후순위화를 적용하고, Stage 1c에서 누락된 잠금/보호 ID만 사후 복원해 세션 재로드 시 기존 후보 풀 순서를 교란하지 않는다.
- **P1.2 · 다중 해상도 후보 특징 (`measureSourceCandidate`)**:
  - 기존 `gatherWindow` 500ms 창 1회 읽기에서 5개 시간 창(`5ms/256`, `10ms/512`, `40ms/2048`, `80ms/4096`, `160ms/8192`)을 계산한다. 요청 길이의 75% 미만 실관측이면 긴 창을 건너뛰어 0 패딩에 의한 실측 시간 과장을 차단한다.
  - 16 kHz 상한 및 경계 bin 비례 분할로 44.1/48 kHz 정합성을 확보하고, 장창 저역 세분(`40~90`, `90~180`, `180~500 Hz`), DC 제거 정규화 자기상관 주기성(`50~1000 Hz`, ≥ 2주기 겹침), 5ms 홉 4대역 T20 감쇠(다음 강한 어택/범위 끝 절단 시 `decayMeasured=false`와 사유 기록), 저역 안정성, 스테레오 상관도(모노/한쪽 무음 무효, 역상 `-1` 보존)를 기록한다.
- **P1.3 · 역할 적합도 및 중복 억제**:
  - Kick / Snare / Hat / Texture 4개 역할 적합도(`SourceFeatures::affinity`)와 유효 항 가중 평균 정밀 거리(`sourceFeatureDistance`, 근접 기준 `<= 0.08`)를 구현했다.
  - `buildActiveKit`은 잠금·명시 ID를 먼저 예약한 뒤 역할 적합도 0.15 대역 내에서 미사용 ID와 다른 음색 그룹을 우선한다. `replaceSingleKitSlot`은 동일 역할 상위 풀에서 현재 ID와 타 슬롯 잠금을 제외하고 교체하며 나머지 3개 슬롯의 ID와 PCM을 유지한다.
- **P1.4 · 분리 캐시, 세션, CLI, JUCE GUI 통합**:
  - `PreparationService`를 불변 `BaseSourceScan` 캐시, 활성 입력당 ≤ 96개 제한 `featureCache_`, `sourceIndex_` 선별 캐시로 분리하고 내부 `scanBaseLocked`로 단일 lane 재진입을 제거했다.
  - `SessionFileState::sourceSelectionVersion`을 추가해 신규 작업 `multi-v1`, 필드 누락 구버전 세션 `legacy-v0`, 미지원 버전 명시 거절(`InputInvalid`)을 CLI(`render-session`)와 JUCE GUI에 동일하게 적용했다.
  - CLI `inspect`·`compare`·`loop`·`bench`·`export-kit`·`resynth`에 `--selection legacy-v0|multi-v1`과 진단/메타데이터 필드를 추가했다(기존 JSON 키 및 `kind=attack|sustained` 보존, NaN/Inf 배제).
  - GUI 민감도 변경 경로를 `requestReselectSensitivity()`로 전환해 기존 `sourceReader_`와 캐시된 `BaseSourceScan`에서 재선별하도록 연결했다(파일 재열기·전곡 재스캔 0회, 잠금·선택 ID 보호).

---

## 회귀 시험 및 자동 검증 (SP1-01 ~ SP1-14)

- **전체 CTest**: **9/9 PASS** (`0 failed`, 총 `36.76s`). 기존 테스트 허용값 변경 없음.
  - `product_contracts` (0.36s), `v2_engine_tests` (1.63s), `v2_product_tests` (0.74s), `v2_ui_policy` (0.02s), `v2_stability_tests` (0.53s), `v2_sound_p0` (9.12s, SP0-01~12), `v2_sound_p1` (15.89s, SP1-01~14), `core` (1.22s), `ten_minute_chain` (6.89s).
- **CLI Smoke (`cli_smoke.py`)**: **PASS** (`inspect`, `compare` 미지 ID 거부, `compare` 4 WAV + metrics + blind_key, `bench`, `export-kit`, `resynth` 전체 통과).
- **P0 기준 바이너리 외부 대조 (`build-sound-p0-base` vs `build-sound-p1 --selection legacy-v0`)**: **3/3 PASS** (`long.wav` 24개, `short.wav` 19개, `target.wav` 15개 전 후보의 `id`, `kind`, `binStartFrame`, `impactFrame` 100% 일치).

| ID | 테스트 함수 | 판정 | 실행 근거 및 수치 |
|---|---|---|---|
| SP1-01 | `testSP1_01_LegacyParity` + 외부 바이너리 대조 | **PASS** | 내부 `legacy-v0` 대 `core::ref::shortlist` 완전 일치 + 변경 전 P0 빌드와 `long.wav`(24)·`short.wav`(19)·`target.wav`(15) ID/순서/attack/impactFrame 100% 일치. `v2_sound_p0` 및 기존 8개 CTest PASS |
| SP1-02 | `testSP1_02_BlockSizeInvariance` | **PASS** | 블록 크기 257 / 8192 / 16384 및 마지막 불완전 칸(123,457프레임)에서 Probe 수·후보 순서·시각 일치, 정규화 특징 최대 오차 `<= 1e-6`, 3회 반복 호출 완전 동일 |
| SP1-03 | `testSP1_03_EdgeBounds` | **PASS** | 무음 후보 0, `-86 dBFS` 도입부 오선택 0, 50ms(2400프레임) 유효 입력 후보 생성 및 경계 밖 읽기 0, 첫/마지막 프레임 임펄스 Probe 보존 및 끝 프레임 임펄스 `decayMeasured=false` 확인 |
| SP1-04 | `testSP1_04_TransitionsVsGainControl` | **PASS** | 동일 RMS 대역 전환 4개(0.5/1.0/1.5/2.0s) 중 `>= 3/4`을 `±20ms` 내 Transition 근거(`evidence[4] > 0.1`)로 검출, 동일 대역 게인 점프 대조군에서 Transition 오검출 0건 |
| SP1-05 | `testSP1_05_FourMaterialSegments` | **PASS** | 지속음(220Hz)·고역 마찰(3.5~12kHz)·긴 꼬리(160ms)·짧은 어택(15ms) 각 구간에서 해당 근거 상위 후보 검출. 35ms 뒤 후속 어택 절단 시 `truncationReason="next_attack"` 및 `decayMeasured=false` 확인 |
| SP1-06 | `testSP1_06_LowResolutionAndSampleRates` | **PASS** | 44.1 / 48 / 96→48 kHz 모두 60 Hz는 `low40to90 > low90to180`, 140 Hz는 `low90to180 > low40to90` 우세(`longWindowValid=true`). 동일 복합 신호 44.1 vs 48 kHz 6대역 분포 `L1/2 <= 0.10` |
| SP1-07 | `testSP1_07_StereoCorrelation` | **PASS** | 역상 스테레오 에너지 소실 0(후보 정상 추출), 동상 `+1 ± 1e-5`·역상 `-1 ± 1e-5`, 모노 및 한쪽 무음 `stereoValid=false` |
| SP1-08 | `testSP1_08_DiversityAndDuplicateRate` | **PASS** | 7개 강복제 + 5개 상이 재료(총 6개 독립 정답 그룹)에서 Top-12: `legacy-v0` 그룹 `2/6`(중복률 `0.8333`) → `multi-v1` 그룹 `6/6`(중복률 `0.5000`); Full: `legacy-v0` `6/6`(`0.7391`) → `multi-v1` `6/6`(`0.6250`) |
| SP1-09 | `testSP1_09_MultiPathAnd600sCaps` | **PASS** | 600초 가상 스트리밍 입력(`28,800,000`프레임)에서 중복 ID 0, `coarseCount <= 96`, `detailedCount <= 24`, 최종 `<= 24`, 색인 중 STN 호출 `0`, 50ms 시간 중복 위반 0, 추가 메모리 `< 8 MiB` |
| SP1-10 | `testSP1_10_RoleAffinityAndReplacement` | **PASS** | Kick/Snare/Hat/Texture 사전 지정 원본 구간이 각 역할 적합도 Top-3에 모두 포함. `replaceSingleKitSlot(Snare)` 교체 성공 및 나머지 3슬롯 ID·PCM 완전 불변 |
| SP1-11 | `testSP1_11_SensitivityCacheReuse` | **PASS** | 민감도 `10 -> 50 -> 95 -> 50` 전환 동안 기초 스캔 `baseScans == 1` (`baseScanHits >= 3`), 캐시된 특징 재사용(`featureHits > 0`), 50 복귀 시 ID/순서 완전 일치. 이후 매크로·TARGET 변경 시 SOURCE 재스캔/재선별 `0` |
| SP1-12 | `testSP1_12_SessionLocksAndVersioning` | **PASS** | 구버전(`sourceSelectionVersion` 누락) → `legacy-v0` 복원, 신규 저장/복원 `multi-v1` 동일, 미지원 버전 `future-v99` `InputInvalid` 거절, 잠금 후보가 민감도 하향 시에도 `protectedCandidateIds`로 복원·PCM 보존 |
| SP1-13 | `testSP1_13_FailureCancellationAndRace` | **PASS** | 강제 short read 시 미완성 인덱스 캐시 오염 0(후속 정상 읽기 성공), `A -> B -> C` 취소 경합 시 최신 요청만 완료, 스캔 중 즉시 취소 안전 확인 |
| SP1-14 | `testSP1_14_CliAppNormalTransferParity` | **PASS** | 동일 후보·매크로에 대한 `multi-v1` 대 `legacy-v0` 샷 PCM 최대 절대 오차 `<= 1e-12`, Transfer 타격 프레임/길이/외피 보정·무음 처리 회귀 통과 |

---

## `legacy-v0` 대 `multi-v1` 다양성 및 품질 비교

알고리즘 내부 거리가 아니라 **제작 시점에 기록된 독립 시간 구간·주파수 정답 표**로 비교했다.

### 1. 반복 복제 + 다종 재료 혼합 시험 (SP1-08, 12초, 6개 독립 정답 그룹)

| 지표 | `legacy-v0` | `multi-v1` | 변화 |
|---|---:|---:|---|
| Top-12 고유 정답 그룹 수 | 2 / 6 | **6 / 6** | +4 그룹 (상위 독점 해소) |
| Top-12 중복률 (`1 - 고유/평가`) | 0.8333 | **0.5000** | −0.3333 (개선) |
| Full 고유 정답 그룹 수 | 6 / 6 | **6 / 6** | 유지 |
| Full 중복률 | 0.7391 | **0.6250** | −0.1141 (개선) |

### 2. 60초 반복 4대역 합성 픽스처 (`long.wav`: 150 / 430 / 2300 / 6100 Hz 매초 반복)

| 지표 | `legacy-v0` | `multi-v1` | 변화 |
|---|---:|---:|---|
| 최종 후보 수 | 24 | 16 | 중복 과밀 억제 |
| Top-4 주파수 대역 커버리지 | 2 / 4 (`150, 430 Hz`만) | **4 / 4 (`150, 430, 2300, 6100 Hz` 전체)** | +2 대역 (고역·중고역 누락 해소) |
| Top-12 주파수 대역 커버리지 | 2 / 4 | **4 / 4** | +2 대역 |
| Full 주파수 대역 커버리지 | 2 / 4 | **4 / 4** | +2 대역 |
| 4역할 최고 적합도 `[Kick, Snare, Hat, Tex]` | 미산출 | `[0.898, 0.677, 0.509, 0.254]` | 전 대역 역할 커버 |

---

## 성능 및 메모리 측정

### 1. 실파일 60초 (`long.wav`, 48 kHz 스테레오 PCM16) 3회 콜드·웜 비교

동일 장비·동일 바이너리(`sound_p1_tests --compare build-sound-p1/fixtures/long.wav`)에서 매 회 새 `PreparationService`로 콜드 실행 후 동일 리더로 웜 재실행했다.

| 지표 (중앙값 / 3회 실측) | `legacy-v0` (24후보) | `multi-v1` (16후보) | 비고 |
|---|---:|---:|---|
| 파일 열기 (`openMs`) | 72.19 ms (72.40 / 71.98 / 72.19) | 72.01 ms (71.11 / 76.29 / 72.01) | 동일 |
| 기초 스캔 (`scanMs`) | 193.48 ms (198.46 / 193.48 / 192.39) | 189.70 ms (185.12 / 189.70 / 189.80) | 동등 (6대역 LPF 오버헤드 미미) |
| 경량 선별 (`selectMs`) | 34.60 ms (34.60 / 38.16 / 33.28) | 2.38 ms (2.32 / 2.61 / 2.38) | 경량 1차 선별 분리 |
| 다중 해상도 측정 (`measureMs`) | 0.00 ms | 102.63 ms (102.63 / 102.35 / 104.36) | 후보당 약 6.41 ms |
| 색인 합계 (`idxTotalMs`, 콜드) | 231.81 ms (233.29 / 231.81 / 225.84) | 295.17 ms (290.48 / 295.17 / 297.05) | +63.36 ms (목표 3s 대비 여유) |
| 첫 KIT 준비 (`kitMs`, 콜드) | 995.77 ms (995.77 / 1089.09 / 986.45) | 992.88 ms (996.77 / 992.88 / 991.43) | 동등 (첫 루프 목표 8s 대비 여유) |
| 전체 후보 준비 (`allPrepMs`, 콜드) | 6107.82 ms (6095.56 / 6384.13 / 6107.82) | 4245.60 ms (4245.60 / 4330.72 / 4219.87) | 후보당 254.5 ms vs 265.4 ms (+4.3%, 20% 목표 PASS) |
| 웜 색인 (`idxTotalMs`, 웜) | 0.0102 ms (0.0111 / 0.0102 / 0.0098) | 0.0101 ms (0.0100 / 0.0101 / 0.0179) | 재스캔·재측정 0회 |
| 웜 KIT (`kitMs`, 웜) | 0.0616 ms | 0.0514 ms | < 0.1 ms |
| 웜 전체 준비 (`allPrepMs`, 웜) | 0.1499 ms | 0.1110 ms | < 0.3 ms |
| 캐시 계상 메모리 (`bytes`) | 36,101,208 B (34.43 MiB) | 24,067,472 B (22.95 MiB) | 128 MiB LRU 이내 |
| P1 추가 인덱스 메모리 (`extraMem`) | 0 B | 413,444 B (0.39 MiB) | 600초 추정 약 3.9 MiB (≤ 8 MiB 목표 PASS) |

### 2. JUCE 8 Standalone 앱 실장치 검증 (`Drumulizer.exe`, Release)

- **화면 캡처 스모크 (`--no-audio-device --capture`)**: 한국어 일반 모드(`drumulize`)·영어 재합성 모드(`resynth`) 모두 `exit=0` 정상 렌더링 확인. 기존 디자인 토큰·폰트·레이아웃 보존, 비교용 임시 버튼 미추가.
- **실장치 자동 프로브 (`DRUMULIZER_SOUND_P0_GUI_PROBE=ON`, 48 kHz / 480프레임 / 음소거, 60초 `long.wav` + 1초 `target.wav`)**:

| 모드 | 연속 편집 건수 | p50 (ms) | p95 (ms) | 최대 (ms) | 추가 스캔/읽기/분해 | 프로브 판정 |
|---|---:|---:|---:|---:|---|---|
| Normal (`drumulize`) | 100 | **16.81** | **18.51** | 23.21 | read 0 / split 0 / index 0 | **DONE** (race·A/B·Undo/Redo·세션·드래그 WAV 일치) |
| Transfer (`resynth`) | 100 | **15.29** | **16.16** | 17.36 | read 0 / split 0 / index 0 / target 0 | **DONE** (race·A/B·Undo/Redo·세션·무음 세션 차단 일치) |

- p95 ≤ 100 ms 목표: Normal 18.51 ms, Transfer 16.16 ms로 **PASS**.
- 캐시 상주량: Normal 65.85 MiB(퇴출 0), Transfer 128.00 MiB 상한 준수(`134,215,193 B`, 샷 퇴출 901회, 분해 퇴출 0회).

---

## 검증 중 발견·수정한 문제

1. **저주파 정상 사인파(60 Hz) 10ms 창 위상 리플 오검출**: 60 Hz 주기가 16.7ms여서 10ms Probe 창 간 RMS 리플이 `strongAttackBins`를 오발화시켜 80/160ms 장창을 조기 절단하는 문제를 발견했다. 직전 20ms 평균 RMS 대비 실상승·crest 조건을 추가해 해결했다(SP1-06 PASS).
2. **Transition 플럭스 조기 클램핑에 의한 피크 위치 이탈**: `rawTrans`를 로컬 피크 탐색 전에 `1.0`으로 클램핑해 평탄화된 전이 구간에서 1칸 이른 bin이 선택되고 Attack과 겹쳐 탈락하던 문제를 발견했다. 비클램핑 `positiveFlux`로 로컬 피크를 찾고 Stage 1a 우선순위를 `{Attack, Transition, Tail, Friction, Sustain}`으로 조정해 해결했다(SP1-04 PASS).
3. **긴 반복 음원(`long.wav`) Stage 1a 구역 독점**: 5초 구역당 상위 8개를 순수 품질순으로 자르면 반복되는 430 Hz 타격이 150 Hz·2300 Hz 대역을 Stage 1b 진입 전에 밀어내는 현상을 발견했다. Stage 1a 잔여 슬롯에 O(N) 탐욕 음색 다양성을 적용해 4대역 모두 Top-4에 진입하도록 개선했다.
4. **세션 복원 시 `protectedCandidateIds` 사전 시드 편향**: 보호 ID를 탐욕 선별 전에 먼저 넣으면 이미 기본 순위에 포함된 ID라도 나머지 후보 풀 순서를 미세하게 바꿔 Transfer 세션 재로드 PCM이 달라지는 문제를 실장치 GUI 프로브에서 발견했다. 기본 탐욕 선별을 먼저 수행하고 누락된 보호 ID만 사후 복원하도록 수정해 Normal/Transfer 세션 복원 PCM 100% 일치를 달성했다.
5. **워커-UI 메시지 스레드 간 `BusyToken` 조기 해제**: 렌더 워커가 `callAsync` 직후 종료될 때 `BusyToken`이 먼저 해제되어 짧은 간극 동안 `isBusy()`가 `false`로 보이는 경합을 발견했다. `BusyToken`을 `callAsync`로 이관해 게시 직후 해제하도록 수정했다.

---

## 미실시 항목 및 남은 위험

- **NOT_LISTENED**: 실제 보컬 중심 믹스, 피아노, 스트링, 환경음, 기존 드럼 녹음에 대한 사람 귀 청취 평가 및 레벨 매칭 A/B 청취는 수행하지 않았다. 합성 신호의 수치 지표만으로 음악적 타격감이나 원음 인식도를 판정하지 않는다.
- **NOT_RUN**: 600초 실제 디스크 WAV 파일의 JUCE 앱 최초 버퍼 준비 시간 및 peak working set 실측(가상 스트리밍 600초 테스트 SP1-09로 대체 판정하지 않음).
- **NOT_RUN**: FL Studio / Windows Explorer 외부 드래그 드롭 실기동 및 네이티브 Export 파일 대화상자 수동 조작(내부 확정 WAV 디코딩 일치와 CLI Export로 확인).
- **NOT_RUN**: JUCE GUI에서 민감도 슬라이더 10→50→95→50 드래그/키보드/직접입력/Undo·Redo의 자동 GUI 프로브 확장 계측(엔진 캐시 재사용은 SP1-11에서 검증, GUI 경로 `requestReselectSensitivity`는 코드 통합 및 빌드 확인).
- **NOT_RUN**: 장시간 실기기 오디오 콜백 언더런/지연/할당 프로파일링 및 고정 Python 오라클(`compare.py`) 외부 스크립트 재실행(`Drumulizer-DSP/` 코드 변경 없음).
- **남은 위험**:
  - `long.wav`처럼 4개 음색만 강하게 반복되는 소스에서는 `multi-v1`의 `dupFillCap` 정책에 의해 기본 민감도(50)에서 후보 수가 24→16으로 줄어든다. 다양성·속도에는 유리하나 매우 짧은 원샷 대안 수가 중요한 경우 민감도 상향(예: 95)으로 확장 가능하다.
  - 600초 실파일의 앱 전체 peak working set(P0 당시 60초 기준 314~403 MiB)은 300 MiB 실험 목표 대비 여전히 상회할 가능성이 있으며, 별도 실측이 필요하다.

---

## 재현 명령어

저장소 루트(Windows x64, Visual Studio 2022 Release)에서 실행한다.

| 합성 픽스처 | 포맷 | 크기 (bytes) | SHA-256 |
|---|---|---:|---|
| `long.wav` | 60초, 48 kHz 스테레오 PCM16 | 11,520,044 | `d8f61308a29760f4d25069e304f9d0fdbba53d3afb69d9f013925e22a209806e` |
| `short.wav` | 2초, 48 kHz 스테레오 PCM16 | 384,044 | `8008aed4fbbf618b3529a6832409f5c414b2a46e5cebf3e5d866167d2987898c` |
| `target.wav` | 1초, 44.1 kHz 스테레오 PCM16 | 176,444 | `2ce978330e6a23353982cfbdf7d6a6dfab7853e1baf2a57edd4296faf54d15fe` |
| `silent.wav` | 1초, 48 kHz 모노 PCM16 | 96,044 | `0a8f76d89c709043814cb74f331a4578d17ff61256303bd0019a263d053f86e8` |

```powershell
cmake -S . -B build-sound-p1 -G "Visual Studio 17 2022" -A x64
cmake --build build-sound-p1 --config Release --parallel 4
ctest --test-dir build-sound-p1 -C Release -R "^v2_sound_p1$" --output-on-failure --no-tests=error -V
ctest --test-dir build-sound-p1 -C Release --output-on-failure --no-tests=error
python native/tests/cli_smoke.py build-sound-p1/Release/drumulizer-lab.exe
python native/tests/sound_p0_fixtures.py build-sound-p1/fixtures
.\build-sound-p1\Release\drumulizer-lab.exe inspect --source build-sound-p1/fixtures/long.wav --selection legacy-v0 --out build-sound-p1/legacy_long.json
.\build-sound-p1\Release\drumulizer-lab.exe inspect --source build-sound-p1/fixtures/long.wav --selection multi-v1 --diagnostics --out build-sound-p1/multi_long.json
.\build-sound-p1\Release\sound_p1_tests.exe --compare build-sound-p1/fixtures/long.wav
.\build-sound-p1\Release\sound_p0_tests.exe --bench build-sound-p1/fixtures/long.wav

# JUCE 8 Standalone GUI Release 빌드
cmake -S . -B build-sound-p1-gui -G "Visual Studio 17 2022" -A x64 -DDRUMULIZER_JUCE_DIR="<JUCE8_PATH>" -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>"
cmake --build build-sound-p1-gui --config Release --target Drumulizer --parallel 4
```
