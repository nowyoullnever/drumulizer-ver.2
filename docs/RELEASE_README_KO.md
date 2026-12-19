# Drumulizer v2 — Windows x64 Standalone

완전 오프라인 네이티브 C++20 / JUCE 8 드럼·퍼커션 음색 변환 및 루프 생성 애플리케이션입니다.

- **네트워크 / 클라우드 / 브라우저 / Electron 의존성 없음**
- **실행 파일**: `Drumulizer.exe` (Windows x64)
- **CLI 도구**: `drumulizer-lab.exe` (동일 DSP 코어 공유)
- **리듬 자료**: `resources/rhythm_bank.json` (타이밍 전용 퍼블릭 도메인 리듬 뱅크, 오디오 샘플 없음)

## 두 가지 작동 모드

| 모드 | 입력 | 설명 |
|---|---|---|
| **DRUMULIZE** | `SOURCE` 1개 (필수) | 음원 분석 → 활성 4슬롯 KIT 구성 → 독립 리듬 선택 → 즉시 반복 재생 가능한 루프 생성 |
| **RESYNTH** | `SOURCE` + `TARGET` (외부 드럼 루프) | TARGET의 시간/대역/감쇠(T20) 특성만 분석해 SOURCE 음색으로 재합성 (TARGET 원음 혼합 없음) |

## 지원 형식 및 제한

- **입력 형식**: WAV (PCM16 / PCM24 / Float32), MP3, FLAC, Mono / Stereo (44.1kHz, 48kHz 및 기타 샘플레이트 내부 변환)
- **길이 제한**: `SOURCE` 50ms ~ 600초, `TARGET` 100ms ~ 30초 (초과 시 구간 선택)
- **출력 형식**: WAV Float32 / WAV PCM24, `LOOP`, `KIT`, `STEMS` (4버스, 공통 게인), `MIDI` (SMF Format 0), `ALL`

## 단축키

- `Space`: 재생 / 일시정지
- `Ctrl+Z`: 실행취소 (Undo)
- `Ctrl+Shift+Z`: 다시실행 (Redo)

## 주요 컨트롤

- **리듬/키트 교체**: `Generate`, `New Rhythm`, `New Kit`, `New Both`, 슬롯별 `교체` / `듣기` / `잠금` / `DAW 드래그`
- **잠금**: `Rhythm Lock`, `Kit Lock`, 개별 슬롯 `잠금`
- **시간**: `BPM` (60.0 ~ 240.0), `마디` (1, 2, 4, 8), `Seed` (64비트 정수, 동일 결과 재현)
- **사운드 디자인**: `IDENTITY` (55), `CHARACTER` (50), `PUNCH` (60), `DECAY` (40), `DIRT` (0 = 바이패스), `SENSITIVITY` (50), `FIDELITY` (70, RESYNTH 전용), `MATERIAL X/Y` (중앙 AUTO / 좌상 Mechanical / 우상 Digital / 좌하 Degraded / 우하 Alien)

## CLI 사용 예시

```powershell
# 일반 모드 루프 생성 (TARGET 불필요)
drumulizer-lab.exe loop --source "input.wav" --bpm 120 --bars 2 --seed 42 --with-kit --with-stems --with-midi --out "out/first"

# 세션 재현 렌더링
drumulizer-lab.exe render-session --session "out/first/session.json" --out "out/restored"

# RESYNTH (FIDELITY는 0..1 단위, 0.70 사용 — 70 입력은 오류)
drumulizer-lab.exe resynth --source "input.wav" --target "drums.wav" --fidelity 0.70 --out "out/resynth"

# 다중 대역 Flux vs RMS 비교 진단
drumulizer-lab.exe flux-compare --source "input.wav" --out "out/flux.json"
```

## 알려진 제한 사항

- `resources/rhythm_bank.json`의 퍼블릭 도메인 패턴은 타이밍 전용 4역할 적응본이며, 1865년판 원본 스캔 쪽수 대조 검수는 추후 보완 항목입니다 (`unverified-scan`).
- `FL Studio` 실제 드롭 수신 검증은 미설치 환경에서 `SKIP` 처리됩니다 (Explorer용 WAV 파일 생성 및 외부 드래그 API는 연결 완료).
- 주관적 청취 평가(`QA-06`)는 사용자 직접 청취 전까지 `NOT_LISTENED`로 유지됩니다.
- JUCE 8 기반 배포 시 라이선스 조건(AGPLv3 또는 JUCE 상용 라이선스)을 확인하십시오 (`licenses/THIRD_PARTY_LICENSES.md`).
