# P0 기준선 재현 및 설계 보고서

- 작성일: 2026-12-19
- 대상 저장소: `nowyoullnever/drumulizer-ver.2`
- 기준 저장소(보존): `nowyoullnever/drumulizer` (원본 `main` 커밋 `047b524faba94f97d3abc6f800b321580ebe5550`, 로컬 버그수정/UI 브랜치 `fix/core-bugs-and-workflow` `6cbcc87`)
- 툴체인: Windows x64, MSVC 19.44.35227.0 (`Visual Studio 17 2022` BuildTools 14.44.35207), CMake 4.3.3, Python 3.13.15, NumPy 2.5.2, SciPy 1.18.1

## 1. 원본 무결성 검증 (SHA-256)

`Drumulizer-Codex-Kit/SHA256SUMS.txt`의 23개 항목을 전수 대조했습니다.

- 불일치/누락: **0건**
- `reference/Drumulizer-DSP-Lab.zip`: `6fd183bf8ba1b7940640e0ac33b1a489fc5241e3c736287bb119fd4cf2ad286c` (일치)
- 원본 Lab(`Drumulizer-DSP/`)은 수정하지 않고 읽기 전용 비교 기준으로 보존합니다.

## 2. 기준 구현 빌드 및 CTest 재현 결과

명령: `cmake -S <kit> -B <temp-build> -G "Visual Studio 17 2022" -A x64` → `Release` 빌드 → `ctest --output-on-failure -V`

| 테스트 | 결과 | 실측 수치 | 키트 과거 기록(`evidence/`) | 비고 |
| --- | --- | --- | --- | --- |
| `product_contracts` | **PASS** (48/48) | 0.50 s | 48 checks passed | 경계·가중치·스탬프·A/B/C/D 계약 |
| `core` | **PASS** (52/52) | 44.1kHz `stereo_0.5s_ms` 50.62 ms / 48kHz 53.97 ms / `600s_scan_ms` 587.81 ms / `descriptor_bytes` 1,920,000 | 49.14 ms / 53.88 ms / 580.88 ms / 1,920,000 | 모노/스테레오 역상·무음·비정상 입력 검증 |
| `ten_minute_chain` | **PASS** | `source_frames` 28,800,000, `bins` 60,000, `candidates` 24, `attacks` 12, `checksum` 12.9431, `scan_incl_fixture_ms` 638.56 ms, `detailed_ms` 6415.62 ms, `total_ms` 7054.18 ms, `peak_working_set_bytes` 13,766,656 (13.13 MiB) | `total_ms` 6744.48–7153.56 ms, `checksum` 12.9431, `peak_working_set_bytes` 13,168,640–13,180,928 (12.56–12.57 MiB) | 메모리 합성 가상 PCM 기준(파일 I/O·디코더·캐시 제외) |
| `compare.py` (Python 오라클) | **SKIP** | 미실시 | 과거 14/14 PASS (`evidence/oracle.csv`) | 외부 `decomposeSTN.py`(GPL-3.0)가 번들에 포함되지 않음 |

## 3. 기존 저장소(v1)와 v2 요구사항 차이

| 항목 | 기존 v1 (`nowyoullnever/drumulizer`) | v2 목표 (`DRUMULIZER_REQUIREMENTS.md`) |
| --- | --- | --- |
| 실행 구조 | Electron + React + Web Audio (TS/JS) | 오프라인 C++20 코어 분리(`native/`) + 독립 실행형 우선 |
| 핵심 DSP | 온셋 후보 + 수동/균등 슬라이스 + 4레인 시퀀서 + IDM 이벤트 변형 | Fuzzy STN(S/T/N) + A/B/C/D 비교 + Material XY + TARGET 기반 RESYNTH |
| 입력 규칙 | WAV/MP3 최대 30분 | SOURCE 최대 600초, TARGET 최대 30초, 초과 시 구간 선택 분기 |
| 보존 자산 | `tokens.css`, `patterns.css`, `x10y12pxDenkiChipHangul.woff2`, `OFL.txt` | `design/` 폴더로 디자인 컨셉·색상·폰트만 승계 |
| 미정 항목 | - | `PR-07`: `DRUMULIZE` 기본 모드의 독립 루프 리듬 공급 방식 미정 |

## 4. P0 모듈 경계 및 데이터 흐름 설계

```text
[Source WAV / Memory] --> SourceReader (native/io, int64 frames, SHA-256, resampler)
                                |
                                v
                    Analysis Engine (native/analysis)
                    - Scan (10ms RMS/novelty/crest) & Multi-band Flux
                    - shortlist -> deterministic CandidateId -> gather (0-pad tracking)
                    - timbre features (band energies, centroid, flatness)
                    - TargetAnalysis (NO target PCM or path leaked!)
                                |
                                v
                    SessionController (native/session)
                    - monotonic revisions (source, target, control, selection)
                    - CancelToken + RAM LRU ComponentCache + Undo/Redo
                                |
                                v
                    Rendering Engine (native/rendering)
                    - ReferenceAdapter (read-only drum_lab Fuzzy STN)
                    - A/B/C/D variants + separate matchAudition
                    - Macro & Material XY (Auto/Mech/Digital/Degraded/Alien)
                    - ResynthRenderer (SOURCE components + TargetAnalysis only)
                    - Atomic KitExporter / WavWriter (24-bit PCM / 32-bit float)
                                |
                                v
                    Device Boundary (native/device)
                    - Lock-free SPSC queue + pre-allocated BufferPool
                    - Zero alloc / lock / IO / FFT / log / throw in callback
```

## 5. 미정 / 보류 항목

- `PR-07`: 기본 모드 루프 리듬 공급 방식 미정 (임의 패턴·원곡 자동 복사·TARGET 필수화를 기본값으로 채택하지 않음)
- `QA-05`: 실제 사용자 음원과 평가자가 필요한 블라인드 청취 평가(`NOT_LISTENED`)
- `EX-06`: Windows Explorer / FL Studio 드래그 연동(`NOT_RUN`)
