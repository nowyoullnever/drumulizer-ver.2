# Drumulizer 개발 요구사항 · Codex 실행 명세

문서 개정 1.0 / 2026-12-19 / 대상 nowyoullnever/drumulizer / Windows x64 우선

## 0. 작업 계약

**첫 번째 합격 조건은 같은 원본 위치에서 네 가지 처리본을 즉시 바꿔 들을 수 있는 것이다.** 원본에서 검출한 위치와 음색을 고정한 채 시작점, 감쇠, 분해 효과를 분리해 평가한다. WAV 로딩부터 후보 미리듣기와 실험 로그까지 이어지는 작은 실행 경로를 먼저 완성한다. 이후 사용자 제품으로 확장한다.

이 문서는 기존 개발 대화를 대체할 수 있도록 작성했다. 설계와 구현의 근거는 함께 제공한 Lab 원본과 실행 검사다. 아래에서 `확정`은 사용자가 선택한 제품 방향, `기준`은 관찰한 코드 동작, `제안`은 조정 가능한 초기 설계와 수치, `미정`은 결정하지 않은 동작이다. 각 ID는 검증표의 행과 연결된다. 단계 승인 전까지 변경 가능한 수치를 사용자 확정으로 인용하지 않는다.

### 입력 자료 및 우선순위

1. 현재 사용자의 지시, 해당 저장소의 적용 지침, 이 명세를 확인한다. 기존 기능 유지에 한해서 사용자가 명시한 전면 재설계가 우선한다. 로컬 변경 사항이나 구버전 파일을 일괄 삭제하지 않는다.
2. 기준 소스의 SHA-256은 `6fd183bf8ba1b7940640e0ac33b1a489fc5241e3c736287bb119fd4cf2ad286c`, 파일은 `Drumulizer-DSP-Lab.zip`이다. 통합본의 `reference/`에 원본, `Drumulizer-DSP/`에 해제본이 있다. 별도로 받은 동일 ZIP은 다시 중첩해서 풀지 않는다. 해시가 다르면 버전 차이를 기록하고 같은 결과를 주장하지 않는다.
3. 읽는 순서. `Drumulizer-DSP/CODEX_HANDOFF.md` → `src/dsp.hpp` → `tests/probe.cpp` → `src/dsp.cpp` → `tests/verify.cpp` → `evidence/RESULTS.md` → `REFERENCES.md`. 위 경로의 뒷부분은 모두 Lab 디렉터리 기준이다. 새 계약은 루트 `examples/contracts.hpp`와 `examples/contract_tests.cpp`에 있다.
4. 기존 저장소를 확인한 시점의 main은 `047b524faba94f97d3abc6f800b321580ebe5550`이다. 실제 작업 시 현재 HEAD, AGENTS.md, README, package.json, 기존 스타일과 자산 라이선스를 다시 읽고 차이를 간단히 적는다. 해당 커밋으로 강제 리셋하지 않는다.
5. 기존 Lab의 '첫 결과물은 설계' 단계는 P0 산출물이다. 전체 개발 요청이면 P0 보고만으로 종료하지 말고 P1까지 연결하고 이후 가능한 단계를 진행한다. 청취자나 음원이 필요한 검사는 `미실시`로 남기고 자동 검증과 독립 작업을 계속한다.

### 실행 범위와 핵심 판정

| ID | 분류 | 요구사항과 실패 조건 |
|---|---|---|
| PR-01 | 확정 | 완전 오프라인. 앱 실행부터 가져오기, 분석, 재생, 저장까지 서버·외부 API·원격 폰트·텔레메트리·자동 업데이트 호출 0건. 기존 70년대 픽셀 모듈, 색과 폰트는 유지한다. 새 앱은 Windows 독립 실행형 우선이다. |
| PR-02 | 확정 | DRUMULIZE는 SOURCE 한 개를 사용한다. 전체 선택 범위를 분석하고 사용자에게 타격음 후보를 들려준다. 원곡의 타격 위치를 루프 리듬으로 자동 채택하지 않는다. |
| PR-03 | 확정 | RESYNTH는 SOURCE와 별도 TARGET을 받는다. TARGET은 외부 드럼 루프다. 타격 시점 외에도 강약과 시간에 따른 대역별 감쇠를 반영하는 것이 목표다. TARGET 파형을 출력에 더하거나 입력 한쪽을 그대로 내보내면 실패다. |
| PR-04 | 확정 | 원본에서만 소리를 얻는다. 내장 드럼, 새 노이즈, 사인파로 빈 재료를 보충하지 않는다. 무음은 계속 무음으로 유지한다. 계산용 윈도, 필터 계수, 검사용 신호는 출력용 소스와 구분한다. |
| PR-05 | 확정 | 동일 역할의 음색은 사용자가 교체할 때까지 안정적이어야 한다. 동일 입력·범위·버전·설정에서 후보와 순서가 같아야 한다. 잠금은 해당 소스 안에서 재선별로부터 후보 ID를 보호한다. |
| PR-06 | 확정 | KIT은 두 모드 모두에서 가능한 내보내기 옵션이다. 별도 모드로 만들지 않는다. 입력 후 분석 시작, 마커 적용, 역할 확정 버튼을 순차 강제하지 않는다. |
| PR-07 | 미정 | DRUMULIZE의 독립 루프 리듬 공급 방식은 정하지 않았다. 기본 모드의 최종 목표에 루프가 포함된다. 작업 중에는 개별 타격음과 KIT 검증까지 지원하고, 사용자가 제공한 타이밍이 있는 경로에서만 루프를 실험한다. 임의 패턴, 원곡 리듬 자동 복사, TARGET 필수화를 기본 결정으로 넣지 않는다. 이 항목을 확정하기 전 전체 제품 완료로 표시하지 않는다. |

**첫 구현에서 제외**  VST3/AU 호스트 상태, 네트워크, 대형 신경망 학습, 구 시퀀서 호환, 상용 VST 내부 DSP 추정 복제, 자동 장르 판정은 P1 합격에 필요하지 않다. 개발 도구의 인터넷 사용 여부와 런타임 무통신은 별개로 기록한다.

## 1. 소프트웨어 구성과 데이터 소유권

| ID | 담당 모듈 | 입력 → 출력 | 반드시 지킬 경계 |
|---|---|---|---|
| AR-01 | core / ReferenceAdapter | 읽기 전용 Lab → 제품용 함수 | 기준 C++20 double 코어를 먼저 호출한다. 프로덕션 구현과 참조 구현의 빌드 대상을 분리한다. 제품 효과나 의존성을 Lab에 추가하지 않는다. |
| AR-02 | io / SourceReader | 로컬 경로·구간 → 정규화 PCM 및 프레임 매핑 | 파일 접근, 리샘플링, 프레임 수 검증, 재탐색은 워커에서 한다. 가상 PCM 리더와 실파일 리더에 같은 인터페이스를 사용한다. |
| AR-03 | analysis / Index, Components | PCM 블록 → Probe, 후보, 성분 버퍼 | 오디오 파일 수명과 UI 수명을 분리한다. 완료되기 전 작업 데이터는 다른 스레드에 노출하지 않는다. |
| AR-04 | rendering / Preview, Batch | 불변 성분, 설정 스냅샷 → 불변 버퍼 | 타격음과 청취용 게인을 별도 소유한다. 사용자 저장은 렌더 설정의 한 시점만 사용한다. |
| AR-05 | session / Controller | 사용자 동작 → jobs, revision, state | 완료 수락, 취소, 선택, 잠금, Undo/Redo는 한 주체가 직렬 처리한다. 사용자 설정과 기기 상태를 분리한다. |
| AR-06 | device / Player | 검증된 PCM 버퍼 → 장치 | 장치 콜백에 파일, FFT, 할당·해제, 락, 예외, 로그, UI 호출 금지. 미준비 상태는 0으로 채운다. |
| AR-07 | ui / Export | 사용자 선택, 상태 → 화면·파일 | 실제 값만 표시한다. Export는 실패 시 원본과 마지막 성공 결과를 보존한다. |

**제안 디렉터리**  기존 Electron 버전 옆에 `native/{core,io,analysis,rendering,session,device,ui,tests}`를 만들고 CMake 타깃으로 분리한다. 다른 트리가 이미 있으면 실제 매핑을 기록한다. JUCE는 장치·UI 후보로 두고 core에 JUCE 헤더나 전역 AudioDeviceManager를 넣지 않는다. 기존 저장소의 Issue와 버전 기록 관례를 확인한다. 외부 게시나 릴리스는 산출물 빌드와 분리한다.

### 세션과 충돌 처리

- 상태의 기본 흐름은 Empty → Inspecting → 필요 시 RangeRequired → Scanning → PreviewReady → Ready다. PreviewReady에서 다른 후보 분석이 계속될 수 있다. 오류와 취소는 별도 결과이며 새로운 SOURCE가 확정되기 전까지 기존 세션을 유지한다.
- `SS-01` SOURCE 수락 시 sourceRevision을 올리고 새 인덱스를 만든다. TARGET 수정은 targetRevision만 올린다. 음색 설정은 controlRevision, 잠금 등 후보 선택은 selectionRevision으로 관리한다. revision은 세션에서 단조 증가하고 Undo로 되돌리지 않는다. 되돌아간 상태도 새 revision을 발급한다.
- `SS-02` 워커는 취소 토큰을 블록과 후보 경계마다 확인하고, 오래 걸리는 분해는 완료 결과를 폐기할 수 있어야 한다. 직렬 소유자가 현재 의존 revision과 대조한 다음에만 게시한다. 아래 예제는 렌더 결과용 세 축만 보인다. 제품에서는 선택과 모드도 포함한다. 인덱싱 작업에 노브 revision을 잘못 걸지 않는다.
- `SS-03` A 처리 중 B→C로 교체해 C가 먼저 완료되고 A가 마지막에 완료되는 인위적 테스트를 작성한다. C가 표시·재생되어야 한다. 이전 Export는 시작 시점 스냅샷을 끝까지 사용하거나 명시적으로 취소한다.
- `SS-04` 장치 전달은 고정 크기 SPSC 큐와 사전 예약 버퍼 풀을 우선 검토한다. 콜백은 새 버퍼 ID를 블록 경계에서 읽고 이전 ID는 반환 큐로 넘긴다. 회수와 마지막 소유권 해제는 워커에서 처리한다. 큐가 찼을 때 생산자가 최신 대기 요청만 유지하고 읽는 중인 슬롯을 덮어쓰지 않는다. 단순한 원자 포인터 교체만으로 메모리 수명을 해결했다고 판단하지 않는다.

### 무효화 표

| 변경 | 다시 해야 할 일 | 재사용해야 할 일 |
|---|---|---|
| SOURCE 내용, 구간, 디코더, 내부 레이트 | 인덱스, 후보, 성분, 프리뷰, 매칭 | TARGET 내용이 같으면 TARGET 독립 분석 |
| 민감도·선별 규칙 | 후보 순위, 새 후보의 성분 | 원본 인덱스, 같은 구간의 STN |
| TARGET·TARGET 구간 | TARGET 분석, 비교·결과 | SOURCE 인덱스, STN, 독립 KIT |
| IDENTITY/PUNCH/DECAY, MATERIAL, CHARACTER, DIRT | 선택된 프리뷰와 관련 결과 | 디코딩, 인덱스, STN |
| FIDELITY | TARGET 의존 결과 | 양쪽 입력 분석, 독립 KIT |
| 언어, 크기, 장치 볼륨 | UI 또는 모니터 게인 | 모든 분석 및 저장 PCM |

`SS-05` 캐시 키에 콘텐츠 지문, 입력 역할, 원본 범위, 레이트, 채널 구성, 리샘플러·분해·렌더 버전을 필요한 단계까지만 넣는다. 경로만으로 동일 파일로 판단하지 않는다. 해시를 읽기와 함께 계산하고 취소되면 미완료 항목을 게시하지 않는다. 기본은 RAM LRU이며 디스크 캐시는 선택 사항이다. 경로, 음원 내용, 파일명을 원격으로 보내지 않는다.

## 2. 입출력 규칙과 시간 좌표

| ID | 결정 | 수용 기준 |
|---|---|---|
| IN-01 | 파일은 역할당 한 개. 최소 버전은 WAV PCM16/24 및 IEEE float32. 제품은 로컬 MP3도 지원. 모노와 스테레오를 유지한다. | 우선 WAV 어댑터를 검증한다. MP3는 실제 디코더별 샘플 지연 및 패딩 검사를 통과해야 지원으로 표기한다. 미지원 포맷·3채널 이상·손상 파일은 명시적으로 거부한다. |
| IN-02 | 확정 상한은 SOURCE 600초, TARGET 30초. 최소 50ms/100ms는 제안값이다. | 반열린 구간 [first,end)과 원본 레이트 기준 정수 프레임으로 검사한다. 정확한 상한 수락. 한 프레임 초과는 구간 선택으로 분기. 공백 범위·음수·파일 밖은 거부. |
| IN-03 | 초과 시 전체 축소 파형, 시작·끝 이동, 선택 구간 미리듣기, 길이 표시, 취소를 제공한다. | 사용자가 승인한 구간만 정밀 분석한다. 첫 600초를 몰래 선택하지 않는다. 메타데이터와 실제 길이가 다르면 디코딩 프레임 수로 재검증한다. |
| IN-04 | 내부 레이트는 44.1/48kHz. 그 외 지원 레이트는 48kHz로 변환한다. | 원본 좌표는 signed 64비트다. 내부 프레임 = round((원본 위치−선택 시작)×내부 레이트/원본 레이트). 블록마다 누적 반올림하지 않고 같은 절대 경계를 공유한다. 리샘플링 필터 지연은 보정한다. |
| IN-05 | Lab 입력 범위는 유한한 [−1,1]. | NaN/Inf를 0으로 숨기지 않는다. 피크가 1을 넘는 유한 입력은 파일 선택 구간 공통 감쇠만 허용하며 계수를 기록한다. 채널·블록별 정규화 금지. 첫 구현은 초과를 명시적 오류로 반환해도 된다. |
| IN-06 | 좌표는 원본, 선택 범위 내 PCM, 후보 버퍼 내부, 출력의 네 종류다. | 샘플 인덱스와 스테레오 프레임을 혼동하지 않는다. 분석창 경계 패딩은 실제 파일 앞뒤를 선택 범위 밖에서 읽지 않는다. 선택 범위 안의 예기치 않은 짧은 읽기는 오류다. |

예시. 48kHz에서 600초는 28,800,000프레임이며 스테레오라고 두 배가 되지 않는다. 44.1kHz의 2ms 프리롤은 Lab의 정수 나눗셈 결과 88프레임이다. 경계 판정과 표시용 초를 분리한다.

## 3. 분석과 타악기화 계약

### 3.1 전체 탐색과 선별

| ID | 기준 구현 | 제품 구현 시 지킬 점 |
|---|---|---|
| AN-01 | 파일마다 Scan을 새로 만들고 연속 블록에 push를 호출한다. 모노는 빈 right를 준다. 마지막 finish가 10ms 미만 꼬리를 배출한다. | 블록 경계와 관계없이 Probe가 같아야 한다. 44.1kHz에서는 441프레임, 48kHz에서는 480프레임이다. 채널 에너지 평균을 사용한다. 좌우의 산술 평균은 역상 소리를 놓친다. |
| AN-02 | Probe에는 start, bin, rms, novelty, crest가 있다. novelty는 RMS 양의 증가분이고 첫 이전 RMS는 0이다. | 음량이 일정한 음색 변화에 둔감하다. 2차 실험에서 다중 대역 positive flux와 비교한다. 기존 동작과 같은 테스트를 유지한다. |
| AN-03 | shortlist는 시간 순서로 최대 12구역을 균등히 나눈다. 구역당 상승 후보 1개와 지속음 후보 1개를 찾는다. | 최대 24개는 내부 정밀 분석 예산이다. 사용자에게 24개를 직접 확인시키지 않는다. 빈 구역을 가짜 소리로 채우지 않는다. |
| AN-04 | 구역 RMS 하한은 max(1e−5, 구역 최대 RMS×.01)이다. rise=novelty/rms. 상승 후보 rise≥.18, 첫 칸은 crest≥2가 추가로 필요하다. 지속 후보 rise≤.15, 다음 칸 RMS≥현재×.55다. | 이미 고른 후보에서 약 50ms 안의 중복을 피한다. 현재 로직은 시간 중복만 제어한다. 정지 배경·반복 후렴·짧은 파일에서 선별 누락을 기록한다. |
| AN-05 | 위치 b를 기준으로 [b−200ms,b+300ms)를 준비한다. refine은 해당 칸의 LR 절댓값 최대치 25% 최초 통과를 찾는다. | refine에는 파일 좌표가 아니라 칸 시작이 200ms에 오도록 변환된 복사본을 전달한다. 지속음은 해당 칸 시작을 쓴다. 출력 위치는 localHit + signedBase다. |
| AN-06 | 무음은 후보 0개다. 지속음은 타격이 없더라도 재료로 평가한다. | 낮은 레벨을 무조건 증폭하지 않는다. 무음, 유효 입력이나 선별 실패, 미지원 포맷은 서로 다른 결과다. 첫·마지막 프레임, 역상, 50ms 포함 검사를 작성한다. |

**후속 선별 실험**  24개 안에서는 우선 전수 비교한다. 고정 후보 ID는 SOURCE 지문과 선택 구간 내 위치, 후보 종류, 분석 버전으로 구성한다. 24차원 시간 특징은 음색 중복 판정에 불충분하다. 지속·잡음 성분의 대역별 정규화 에너지, spectral centroid, flatness와 별도로 비교한다. 같은 역할에서 1순위와 너무 비슷한 후보를 가리는 임계값은 듣고 정한다. 재생할 때마다 임의로 다른 위치를 고르는 로직을 두지 않는다. 한 종류만 유효한 원본은 하나만 남겨도 된다.

### 3.2 Fuzzy STN

- `ST-01` Lab의 split은 1~2채널과 최대 2초만 허용한다. 내부의 명시적 길이 검사를 제거해서 전체 곡에 적용하지 않는다. 제품 기본은 후보마다 0.5초다. 샘플 수는 다음 256 배수까지 0으로 채우고 두 번째 분해까지 끝난 뒤 원래 길이로 자른다.
- `ST-02` 1차 periodic Hann FFT 2048, hop 256. 2차는 1차 잔차에 FFT 512, hop 64. 중앙 정렬과 경계 0 패딩을 쓴다. 각 bin의 분석 크기는 채널별 복소 크기 제곱 평균의 제곱근을 N/2로 나눈 값이다. 모노 신호를 복제할 필요가 없다.
- `ST-03` 시간·주파수 중앙값 H와 V의 폭은 각각 floor(0.2×fs/hop)+1, floor(500×N/fs)+1이다. 창이 짝수면 정렬된 배열의 0 기반 width/2 항을 택한다. 구간 밖은 0이다. v=V/(H+V+double epsilon). 1차 score=1−v, 2차 score=v. 각각 lower=.70, .75로 u=clamp((score−lower)/.10,0,1), gain=(1−cos(πu))/2다.
- `ST-04` 같은 실수 마스크를 좌우의 원래 복소 스펙트럼에 적용한다. 창 제곱합으로 overlap-add를 정규화한다. S는 첫 번째 추출, T는 x−S의 두 번째 추출, N=x−S−T다. S는 보컬이나 악기의 지속음도 포함하고 T는 발음과 피아노 해머도 포함한다. N을 제거해야 할 불량 신호로 가정하지 않는다.
- `ST-05` 동일한 저자 버전과 비교할 때 모노 double 성분별 최대 절대 오차 ≤1e−7, 합산 복원 ≤1e−10을 지킨다. N을 차감으로 구하므로 복원만 맞는 것은 합격이 아니다. 제품 Float32는 별도 경로로 만들고 후보 순위, 편차와 청취 결과를 기록한다. 기존 임계값을 고쳐 통과시키지 않는다.

### 3.3 프리뷰와 음량 비교

`PV-01` 기본 비교 길이는 200ms다. 시작점은 검출점보다 floor(fs/500) 앞이며 출력 슬롯 안에서 검출점을 항상 같은 위치에 둔다. 원본 범위 밖은 0으로 둔다. 프리롤이 들어간 출력 시작을 실제 타격 위치로 다시 사용하면 타이밍이 이동하므로 절대 위치와 lead를 함께 기록한다.

`PV-02` 아래는 Lab의 기준 수식이다. t는 검출점부터 경과한 초이며 음수는 0으로 둔다. I, P, D는 0~1이다. f는 0.4ms 선형 시작, 2ms 선형 끝, 가운데 1이다.

~~~text
body  = exp(-t / (0.020 + 0.160 D))
noise = exp(-t / (0.010 + 0.120 D))
guard = exp(-max(0, t - 0.018) / (0.025 + 0.115 D))
C = f * [(1 + 0.75 P) guard T + (0.15 + 0.85 I) body S + (0.65 + 0.35 I) noise N]
~~~

두 채널을 통틀어 sample peak가 .95보다 크면 공통 게인 .95/peak를 적용한다. true peak나 통합 LUFS를 측정했다고 표시하지 않는다. 현재 I는 S/N 레벨만 바꾼다. 식 자체가 원본 정체성 보존의 정도를 증명하지 않는다.

`PV-03` 모든 후보는 동일한 분석창, 검출점, 길이로 비교한다.

| 변형 | 처리 | 답할 질문 |
|---|---|---|
| A | 원본 절단과 동일한 경계 페이드 | 좋은 드럼에서 불필요한 가공이 생겼나 |
| B | A에 body 공통 감쇠 | 단순한 길이 정리만으로 충분한가 |
| C | 원본 Lab preview | S/T/N별 감쇠가 보컬과 화음을 줄이면서 충격을 살렸나 |
| D | C의 T에 guard 대신 body 적용 | 초반 T 우회가 실제로 의미가 있나 |

`PV-04` 별도 복사본에서 검출점 이후 100ms의 전 채널 RMS를 사용한다. 제일 작은 RMS로 낮춘 다음 세트 공통 피크를 .95로 제한한다. 1e−8 미만은 비교 불가로 표시한다. 매칭 계수와 수동 보정치를 기록한다. 비교 패널의 게인과 모니터 볼륨은 저장본에 넣지 않는다. RMS 동일은 체감상 동일을 보장하지 않는다.

`PV-05` 버튼 전환은 같은 위치에서 짧은 크로스페이드로 바꾼다. 독립적인 처음부터 재생 기능도 둔다. 후보를 바꾸면 기존 재생 요청을 취소하고 새 후보가 준비되기 전 잘못된 이름으로 이전 소리를 재생하지 않는다. 화면에는 공통 처리와 청취용 보정을 구별해 표시한다.

### 3.4 MATERIAL과 매크로

| ID | 기본값과 허용 범위 | 동작 계약 |
|---|---|---|
| MX-01 | IDENTITY 55, 0~100 | 높을수록 SOURCE 흔적을 남긴다. 우선 Lab의 I에 대응한다. 다음 실험에서 원본 포락선 보존량과 분리해 검증한다. |
| MX-02 | CHARACTER 50, 0~100 | 0은 명확한 타악기 형태, 50은 타격이 분명한 낯선 재질, 100은 추상적인 형태다. 같은 후보와 검출 위치를 유지한다. IDENTITY, DIRT와 분리한다. |
| MX-03 | PUNCH 60, DECAY 40 | Lab의 P와 D에 대응한다. 피크 제한 전후와 18ms 이후 감쇠를 따로 검사한다. 높은 DECAY에서 200ms 끝이 들리면 더 긴 버퍼를 사용하고 기준 비교 길이는 유지한다. |
| MX-04 | DIRT 0 | 손상 정도만 제어한다. 0이면 추가 열화 단계를 우회한다. Digital과 Alien은 0에서도 선명한 특성을 가져야 한다. |
| MX-05 | MATERIAL (0,0) | 기본은 원본 의존 AUTO다. 좌상 Mechanical, 우상 Digital, 좌하 Degraded, 우하 Alien. 중앙은 네 효과 각 25%가 아니다. |
| MX-06 | FIDELITY 제안 70 | RESYNTH에서만 보인다. TARGET의 시간·대역 특성을 얼마나 따를지 조절한다. 음원 간 볼륨 크로스페이드로 구현하지 않는다. |
| MX-07 | 검출 민감도 제안 50 | 고급 설정으로 숨긴다. 수치가 후보 판정에 반영될 때만 제공한다. 선택 후 확정을 강제하지 않는다. |

`MX-08` XY는 코너와 중앙의 제어 가중치를 만들고, 공통 원본을 포함한 5개 신호를 무조건 더하지 않는다. 제품에서는 Auto가 분석 결과로 정한 처리량에 방향별 보정을 적용한다. 경로별 지연 정렬, 변경 시 보간, 바이패스와 효과 간 공통 레벨 제어를 검증한다. 첫 P1은 전체 소재 처리를 꺼서 C를 보존한다.

| 방향 | 첫 검토 방식 | 실패 신호 |
|---|---|---|
| Mechanical | S의 국소 피크에 연동한 감쇠 공명. 공명 이득과 길이를 제한한다. | 원본과 무관하게 같은 금속음, 발진, 저역 과대 |
| Digital | 원본 N의 짧은 창 처리와 스펙트럼 세부 해상도 변화. T 초반은 별도 유지한다. | 타격 중복, 클릭, DIRT=0에서도 심한 비트 손상 |
| Degraded | 대역 감쇠와 완만한 비선형 처리를 양별로 분리한다. 색 변화와 손상량을 나눈다. | 원래 열화된 소스에 추가 손실, 무음 잡음 |
| Alien | S/N의 포락선 또는 주파수축을 완만하게 변형한다. 실수 신호 복원 조건과 경계를 검사한다. | 위상 번짐, 좌우 불안정, 과도한 피크 |

각 방향은 독립 바이패스와 단독 청취를 지원하는 실험 대상으로 둔다. 효과 구현 전에는 조작 가능한 가짜 컨트롤을 보여주지 않는다. 파티클 필터, 동적 컨볼루션, 임베딩, DDSP는 실측 개선이 있을 때에만 채택하며 첫 빌드의 의존성으로 고정하지 않는다.

## 4. RESYNTH의 입력과 검증 경계

| ID | 요구사항 |
|---|---|
| RS-01 | SOURCE가 준비되어도 TARGET이 없으면 TARGET 입력을 안내한다. 사용자가 지정한 두 파일과 구간을 구분한다. TARGET을 바꿔도 SOURCE 재색인 횟수와 기존 KIT의 내용은 변하지 않는다. |
| RS-02 | TARGET은 분석용 입력이다. 원본 파형과 특성 데이터의 형식을 구분한다. 렌더러가 전달받는 TargetAnalysis에는 타임스탬프, 대역별 에너지·감쇠, 유효성, 길이 등이 있으며 TARGET PCM 버퍼나 원본 경로를 노출하지 않는다. 비교용 원음 모니터는 별도 경로로만 전달한다. |
| RS-03 | 기준 describe는 단일 채널의 [0,2,5,10,16,25,40,65,100]ms 경계 8구간에 S/T/N 제곱합을 구한다. 벡터 원소는 sqrt(구간 성분 에너지/총합)다. 24차원에서 closest는 제곱거리 최소, 동률은 첫 항목이다. 총합 ≤1e−14, 빈 목록, 100ms 미만 버퍼는 호출 전에 걸러낸다. |
| RS-04 | 제품 분석은 좌우 에너지를 합산한 뒤 정규화한다. 채널을 합쳐 위상이 상쇄되지 않게 한다. 후속 대역 특징은 킥·하이햇이 겹친 입력과 지속적인 심벌 꼬리에서도 같은 시점에 복수 대역 정보가 남아야 한다. 미확정 이벤트를 하나의 악기 라벨로 강제하지 않는다. |
| RS-05 | 입력 음원 두 개가 주어졌을 때 TARGET의 실제 타격 기준점, 강약, 감쇠 및 대역 변화가 출력에서 어떻게 보존됐는지 검증한다. 동일한 시점과 강약, 서로 다른 감쇠·대역 이동을 가진 시험 쌍을 구별해야 한다. 시간 배열만 같고 소리가 동일하면 재합성 합격으로 간주하지 않는다. |
| RS-06 | TARGET이 무음일 때 또는 SOURCE가 무음일 때 출력 지정 구간에서 최대 절댓값 ≤1e−8. 수동 TARGET 원음 모니터 상태가 렌더에 들어가지 않는다. TARGET의 길이와 출력 프레임 수는 보정된 내부 레이트 기준으로 같다. 시작과 끝 이벤트를 이중 재생하지 않는다. |
| RS-07 | 기준 비교는 단일 이벤트 검색과 대역·시간 추적을 분리한다. 입력이 동일할 때 재실행 결과를 고정하고 타격 시점 편차, 활성 구간 대역 포락선 차이, 음색의 일관성, 원본 식별도를 별도로 보고한다. 측정 예산이 부족하면 실시간 재생 중 탐색을 강제하지 않고 준비된 버퍼를 사용한다. |
| RS-08 | TARGET 전체 재합성은 별도 구현·청취 검증이 필요하다. 신호가 없거나 적합한 SOURCE 재료가 부족하면 낮은 적합도나 실패를 사용자에게 알린다. 새 악기나 TARGET 원음을 대신 넣지 않는다. |

**제안 검증 규약**  사용자가 제공한 짧은 테스트 입력과 비음악적 시험 신호를 분리한다. 고립된 단일 충격은 프리롤·리샘플러 지연 보정 후 검출 오차 5ms 이내를 목표로 삼는다. 프리롤이나 전체 지연 이동으로 오차를 가리지 않는다. 대역 에너지는 동일한 창·홉·레이트에서 계산하고 무음 구간을 따로 집계한다. 실제 혼합 루프에서는 정확한 정답이 없을 때 탐지 정확도를 단정하지 않는다. 기술 검사만으로 재합성 완료나 청취 우수성을 주장하지 않는다.

## 5. 화면과 내보내기

### 화면

| ID | 사용자가 관찰할 동작 |
|---|---|
| UI-01 | 시작 화면에서 DRUMULIZE와 RESYNTH를 즉시 선택한다. SOURCE 영역은 공통이다. TARGET은 RESYNTH에서 보인다. 모드 전환으로 유효한 SOURCE, 잠금과 이미 조절한 음색을 잃지 않는다. |
| UI-02 | 한도 이내 파일을 놓으면 자동 분석하고 첫 유효 후보 준비 시 청취할 수 있다. 파일 선택 대화상자도 동등하게 동작한다. 지원하지 않는 다중 드롭은 임의의 파일을 고르지 말고 역할별 한 개를 요구한다. |
| UI-03 | 음색 패드의 기본 동작은 미리듣기다. 교체, 잠금, 원래대로, 내보내기는 맥락 메뉴 및 키보드로도 가능하게 한다. 잠긴 패드는 일괄 변경에서 제외한다. 후보가 하나면 교체 불가 이유를 표시한다. 드래그 중 클릭 재생이 중복되지 않게 한다. |
| UI-04 | Ctrl+Z 및 Ctrl+Shift+Z에 대응한다. 노브 드래그 한 번은 Undo 한 건이다. 되돌린 뒤 새 동작은 이후 Redo를 폐기한다. Undo는 후보 ID와 설정을 함께 복원한다. 세션 파일 저장은 별도 범위다. |
| UI-05 | 기존 src/renderer/styles/tokens.css와 index.css를 시각 기준으로 사용한다. 종이 #E5D5AA, 밝은 면 #F0E4C5, 잉크 #261E1A, 토마토 #D94A32, 주황 #DC702D, 머스터드 #D4A72C, 코발트 #2755A5, 청록 #27867B, 보라 #70416F. 외곽선 2/4 단위와 픽셀 기하학을 유지한다. |
| UI-06 | 기존 x10y12pxDenkiChipHangul.woff2의 서체와 문자 폭을 보존한다. 네이티브 렌더러의 지원 포맷과 번들 가능 여부를 확인한다. 한글·영어 내부 i18n에 오류·도움말·메뉴를 모두 포함한다. 기존 1120×700 논리 크기 및 100/125/150/200%에서 잘림과 키보드 포커스를 확인한다. 화면보다 크면 스크롤 또는 축소 배치를 제공한다. |
| UI-07 | 진행률은 읽은 프레임과 실제 완료한 후보 개수에서 구한다. 총량 미확정이면 불확정 상태로 표시한다. 가짜 CPU·캐시·오프라인 배지와 내부 분석 디버그 수치는 기본 화면에 넣지 않는다. 자동 재생은 기본 꺼짐을 제안한다. |

### Export

| ID | 파일 계약과 검사 |
|---|---|
| EX-01 | KIT은 선택한 원샷별 WAV다. 유효한 후보를 안정적인 ID 순서로 내보내고 같은 원본 위치, 프리롤 프레임 수, 샘플레이트, 설정을 선택적 sidecar에 기록한다. 원본 절대 경로는 빼고 표시 이름은 안전한 파일명으로 바꾼다. |
| EX-02 | 결과가 있는 모드에서 LOOP는 출력 길이와 채널 구성이 일치하는 WAV를 저장한다. 입력·리듬이 없으면 사용 불가 사유를 표시한다. STEMS는 실제 분리된 버스가 있을 때만 제공한다. 길이·시작점과 공통 게인을 맞춰 Float32 합산 검사를 수행한다. 비선형 마스터 후 결과와 차이가 나면 합산 기준점을 표시한다. |
| EX-03 | MIDI는 사용자 제공 타이밍이 검증된 경우에만 제공하는 후속 옵션이다. 불명확한 이벤트 종류나 기준 템포를 꾸며내지 않는다. ALL은 지금 만들 수 있는 항목만 포함하고 생략된 이유를 보여준다. |
| EX-04 | 초기 제안은 32-bit float WAV와 24-bit PCM WAV다. 내보내기 직전 유한성, 채널 수, 프레임 수, 피크를 확인한다. 양자화·디더 설정을 기록한다. 비교용 게인은 제외한다. 저장본을 다시 열어 헤더, 무음과 실제 PCM을 검증한다. |
| EX-05 | 같은 볼륨의 새 임시 위치에 기록하고 성공 후 최종 경로로 확정한다. 이름 충돌은 접미사로 회피한다. 취소·디스크 부족·권한 오류 때 기존 파일과 사용자 원본은 그대로 둔다. 임시물은 현재 작업이 생성한 항목만 추적해서 정리한다. |
| EX-06 | Windows Explorer 및 FL Studio Playlist·Channel Rack로 WAV 드래그를 실제 호스트에서 검사한다. 실제 파일이 준비된 후 드래그하고 대상의 지연 읽기를 고려한다. 드롭 반환 직후 파일을 지우지 않는다. 미설치 환경에서는 파일 저장만 검증하고 호스트 연동을 따로 미실시 처리한다. |

### 오류 복구

`ER-01` 코어는 안정적인 코드와 문맥만 반환하고 화면에서 번역한다. C++ 예외는 워커 최상단에서 잡는다. 개발 로그에 코드와 입력 길이를 남기고 사용자 음원이나 경로 전체를 남기지 않는다.

| 코드 | 처리와 재시도 |
|---|---|
| INPUT_INVALID / UNSUPPORTED_FORMAT | 기존 세션 보존, 지원 형식과 새 선택 표시 |
| RANGE_REQUIRED / TOO_SHORT | 초과는 구간 선택, 미달은 최소 길이 안내. 취소 시 기존 입력 유지 |
| READ_SHORT / SOURCE_CHANGED | 파일 변경 여부 확인, 해당 파일의 불완전 캐시 폐기 후 다시 열기 |
| INVALID_PCM / PEAK_OVER_RANGE | 비정상 수치 또는 계약 위반을 표시. 임의 클립 금지 |
| SILENT / NO_CANDIDATE | 무음과 선별 실패를 분리. 다른 파일 또는 구간 선택 허용 |
| TARGET_MISSING / TARGET_SILENT | 독립 KIT 유지, TARGET 의존 결과만 비활성화 |
| DEVICE_LOST | 장치 재선택, 이미 분석한 데이터와 오프라인 저장 유지 |
| EXPORT_IO / DISK_FULL | 부분 성공 내역 표시, 다른 저장 위치로 재시도 |
| CANCELLED / STALE_RESULT | 오류 팝업 없이 현재 요청을 유지한다 |

## 6. 성능과 청취 판정

`QA-01` 동봉한 레퍼런스 결과는 모노 성분별 비교 14/14와 핵심 검사 52개다. 새 예제 48개는 제품 경계 계약 검사다. 검증된 검사의 의미를 합산해 '실제 곡 성공률'로 환산하지 않는다. 오라클 파일 부재 시 Python 비교를 명시적으로 SKIP 처리한다. 내장 CTest 합격으로 오라클 재실행을 대체하지 않는다.

`QA-02` Lab 10분 실험은 48kHz 스테레오, 가상 PCM, 8192프레임 블록, 60,000개 Probe, 후보 24개를 사용했다. 최초 기록 3회 총 6.744~7.154초, 최대 working set 약 12.57MiB였다. 시험 신호 생성·분석·버퍼 폐기까지의 수치다. UI·디코더·기기·결과 캐시가 포함된 제품과 직접 비교하지 않는다.

`QA-03` 아래 수치는 P1 계측을 위한 목표다. 실패 시 실측과 원인을 보고하고, 수치에 맞추기 위해 전체 탐색 범위를 임의로 줄이지 않는다.

| 항목 | 제안 목표와 측정 |
|---|---|
| 첫 미리듣기 가능 | 기준 PC의 로컬 600초 WAV, 콜드 캐시, 입력 승인부터 첫 정상 버퍼까지 중앙값 3초 이내 |
| 전 후보 준비 | 같은 조건의 24개 순차 처리 중앙값 15초 이내. 가상 PCM과 실파일 시간을 따로 기록 |
| 메모리 | 앱 프로세스 합산 peak working set 500MiB 이하를 초기 목표로 삼고 private bytes도 별도 기록 |
| 노브 응답 | 캐시된 후보 100회 변경, 마지막 값 입력부터 새 버퍼 게시까지 p95 100ms 이내. 파일 읽기·STN 호출 증가 0회 |
| 안정성 | 10분 장치 재생 중 100회 교체와 30회 취소, 지원 기기에서 미처리 예외·교착·관찰된 콜백 할당·언더런 0회 목표 |

`QA-04` CPU, RAM, OS, 툴체인, 빌드 형식, 스레드 수, 기기·블록 크기, 테스트 파일 레이트·길이·해시, 캐시 조건을 남긴다. 긴 파일은 콜드·웜 각 3회 이상, 중앙값·최댓값을 적는다. 콜드 정의는 앱 캐시 미사용이며 OS 파일 캐시를 비웠다고 가정하지 않는다. 장치 콜백은 오디오 시간 예산과 최악 지연을 기록한다.
`QA-05` 청취 세트는 사용자 제공 드럼, 보컬+피아노 혼합, 지속음, 마찰·현장음, 공간이 넓은 스테레오, 첫·마지막 타격을 포함한다. 소스별 고정 위치를 정하고 A/B/C/D를 익명 ID로 순서를 바꿔 비교한다. 점수는 1~5점으로, 타격 선명도와 재질 보존은 높을수록 좋고 멜로디 노출과 부자연스러운 잔향은 낮을수록 좋다. 평가자 선호와 실패 이유를 따로 적는다. 익명 순서표는 평가 전 화면에 노출하지 않는다. C가 항상 최선이라고 가정하지 않는다. 평가자가 없으면 점수를 채우지 않는다.

`QA-06` 실제 음원 청취 전에는 소재별 우열과 최종 기본값을 확정하지 않는다. 타격이 뭉개진 드럼은 A 우회, 긴 음정이 남는 혼합곡은 B/C 비교, T가 약한 지속음은 별도 실패군으로 본다. 어느 버전도 쓸 만하지 않으면 입력 위치와 실패 원인을 기록하고 후보 선별 문제와 가공 문제를 구분한다.

## 7. 실제 C++20 예제와 검증 절차

아래 코드는 통합 패키지의 `examples/contracts.hpp`에서 문서 작성 시 그대로 추출했다. 전체 헤더에는 `#include "dsp.hpp"`와 표준 헤더, `namespace lab`이 있다. 함수는 오프라인 워커 전용이다. 전체 테스트는 `examples/contract_tests.cpp`에 있다. 이 문서와 이전 Lab ZIP만 전달된 경우에는 아래 7.6의 단독 경로로 시작할 수 있다.

### 7.1 길이와 선택 범위

소수점 초 또는 압축 파일 크기로 자르지 않는다. 먼저 프레임 범위를 검사한다. 여기서 fs 상한 768000은 예제의 산술 방어 값이고 디코더 지원 목록이 아니다.

~~~cpp
using Frame = std::int64_t;
enum class Role { Source, Target };
enum class Decision { Ready, SelectRange, TooShort, Invalid };

inline Decision decide(Role role, Frame fs, Frame total, Frame first, Frame end) {
    if (fs < 1 || fs > 768000 || first < 0 || first >= end || end > total)
        return Decision::Invalid;
    const auto n = end - first;
    const int ms = role == Role::Source ? 50 : 100;
    if (n < (fs * ms + 999) / 1000) return Decision::TooShort;
    if (n > fs * (role == Role::Source ? 600 : 30)) return Decision::SelectRange;
    return Decision::Ready;
}
~~~

### 7.2 MATERIAL과 작업 세대

AUTO의 중앙 가중치 1을 보장한다. 모서리로 갈수록 해당 방향으로 바뀌며 축 위에서 양쪽이 균등해진다. 가중치를 실제 오디오에 무보정으로 곱해서 합치면 위상과 음량 문제가 생길 수 있다. accept는 호출 측의 직렬화가 전제인 순수 판정 함수다.

~~~cpp
// Nonnegative area coordinates: x right, y down. Order: auto, mech, digital, degraded, alien.
inline std::array<double,5> weights(double x, double y) {
    if (!std::isfinite(x) || !std::isfinite(y)) throw std::invalid_argument("xy");
    x = std::clamp(x,-1.,1.); y = std::clamp(y,-1.,1.);
    const double r = std::max(std::abs(x),std::abs(y));
    if (r == 0) return {1,0,0,0,0};
    const double u = (1 + x/r)*.5, v = (1 + y/r)*.5;
    return {1-r, r*(1-u)*(1-v), r*u*(1-v), r*(1-u)*v, r*u*v};
}

struct Stamp {
    std::uint64_t source, target, controls;
    bool operator==(const Stamp&) const = default;
};
// Must be checked by the sole owner of publication state, not by the worker.
inline bool accept(Stamp current, Stamp done, bool usesTarget) {
    return current.source == done.source && current.controls == done.controls
        && (!usesTarget || current.target == done.target);
}
~~~

### 7.3 분석창 준비

read는 선택 영역 내부의 위치와 길이를 받고, 출력 벡터의 지정 offset부터 채운 뒤 실제 읽은 프레임 수를 반환한다. 범위 밖은 0으로 초기화된다. 예제의 호출부는 contract_tests.cpp의 50ms 입력 검사를 참고한다.

~~~cpp
struct Window {
    drum::Channels pcm;
    Frame base; // Signed, relative to selected SOURCE; may be negative.
    int hit;    // Local index. A preview places this at floor(fs/500).
};

// read(pos,n,dest,offset) must return exactly n valid frames in each channel.
template<class Read>
Window gather(int fs, int channels, Frame length, drum::Probe bin,
              bool attack, Read read) {
    if ((fs != 44100 && fs != 48000) || (channels != 1 && channels != 2)
        || length <= 0 || length > Frame(fs)*600 || bin.start < 0
        || bin.bin <= 0 || bin.bin > fs/100 || Frame(bin.start)+bin.bin > length)
        throw std::invalid_argument("window");
    const int pre=fs/5, count=fs/2;
    const Frame base=Frame(bin.start)-pre;
    const Frame lo=std::max<Frame>(base,0), hi=std::min(length,base+count);
    drum::Channels pcm(channels,drum::Signal(count,0.));
    if (read(lo, int(hi-lo), pcm, int(lo-base)) != hi-lo)
        throw std::runtime_error("short_read");
    if (int(pcm.size())!=channels) throw std::runtime_error("channels");
    for (const auto& ch:pcm) if (int(ch.size())!=count)
        throw std::runtime_error("frames");
    bin.start=pre;
    const int hit=attack ? drum::refine(pcm[0],
        channels==2 ? drum::View(pcm[1]) : drum::View{},bin) : pre;
    return {std::move(pcm),base,hit};
}
~~~

### 7.4 동일 위치에서 A/B/C/D 만들기

C는 제공한 Lab 함수를 그대로 호출한다. 새 경로는 출력의 선두 여유, fade, 분석 버퍼 위치가 같은지 검사한다. 별도의 매칭 함수를 호출하기 전에는 A/B/D의 피크 상한이 적용되지 않았으므로 이 배열을 바로 재생하지 않는다.

~~~cpp
using Set = std::array<drum::Channels,4>;
// A: cut, B: common envelope, C: reference, D: C with T on body envelope.
// C is obtained from the unmodified reference. A/B/D use its timing and fades.
inline Set variants(const Window& w,int fs,drum::Settings p) {
    auto parts=drum::split(w.pcm,fs);
    const int count=fs/5, lead=fs/500;
    auto c=drum::preview(parts,fs,w.hit,count,p);
    Set all{c,c,c,c};
    for (size_t ch=0;ch<parts.size();++ch) {
        const auto& q=parts[ch];
        for (int i=0;i<count;++i) {
            const int j=w.hit+i-lead;
            if (j<0) continue;
            const double t=double(std::max(0,i-lead))/fs;
            const double f=std::clamp(std::min(i/(.0004*fs),
                (count-1-i)/(.002*fs)),0.,1.);
            const double a=std::exp(-t/(.020+.160*p.decay));
            const double b=std::exp(-t/(.010+.120*p.decay));
            all[0][ch][i]=f*w.pcm[ch][j];
            all[1][ch][i]=a*all[0][ch][i];
            all[3][ch][i]=f*(a*((1+.75*p.punch)*q.t[j]
                +(.15+.85*p.identity)*q.s[j])+(.65+.35*p.identity)*b*q.n[j]);
        }
    }
    return all;
}
~~~

### 7.5 청취용 레벨 보정

~~~cpp
// Same time range for every variant, every channel. Attenuation only.
// Do not overwrite the production buffers with audition-only gain.
inline std::array<double,4> matchAudition(Set& all,int fs) {
    const int from=fs/500,to=from+fs/10;
    if ((fs!=44100 && fs!=48000) || all[0].empty())
        throw std::invalid_argument("format");
    std::array<double,4> rms{}, gains{};
    for (size_t k=0;k<4;++k) {
        if (all[k].size()!=all[0].size()) throw std::invalid_argument("channels");
        for (const auto& ch:all[k]) {
            if (int(ch.size())!=fs/5) throw std::invalid_argument("length");
            for (int i=from;i<to;++i) rms[k]+=ch[i]*ch[i];
            for (double v:ch) if (!std::isfinite(v)) throw std::invalid_argument("pcm");
        }
        rms[k]=std::sqrt(rms[k]/double(all[k].size())/(to-from));
        if (rms[k]<1e-8 || !std::isfinite(rms[k])) throw std::domain_error("silent");
    }
    const double base=*std::min_element(rms.begin(),rms.end());
    double peak=0;
    for (size_t k=0;k<4;++k) {
        gains[k]=base/rms[k];
        for (const auto& ch:all[k]) for (double v:ch)
            peak=std::max(peak,std::abs(v*gains[k]));
    }
    for (size_t k=0;k<4;++k) {
        gains[k]*=peak>.95 ? .95/peak : 1.;
        for (auto& ch:all[k]) for (auto& v:ch) v*=gains[k];
    }
    return gains;
}
~~~

### 7.6 재현

통합본 루트에서 Windows PowerShell을 연다. 출력 디렉터리가 다른 소스에 연결된 상태라면 새 이름을 쓴다.

~~~powershell
Get-FileHash -Algorithm SHA256 .\reference\Drumulizer-DSP-Lab.zip
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
if ($LASTEXITCODE) { throw "configure failed" }
cmake --build build --config Release
if ($LASTEXITCODE) { throw "build failed" }
ctest --test-dir build -C Release --output-on-failure -V
if ($LASTEXITCODE) { throw "tests failed" }
~~~

기대 테스트는 `core`, `ten_minute_chain`, `product_contracts` 세 개다. 출력에 0 tests가 보이면 성공으로 처리하지 않는다. 저자 구현 재대조는 아래의 별도 명령으로 실행한다. Python 파일은 Lab REFERENCES.md의 경로와 버전을 검증해서 사용한다. 배포 전 참조한 코드의 라이선스와 적용 범위를 기록한다.

~~~powershell
python .\Drumulizer-DSP\tests\compare.py .\build\Drumulizer-DSP\Release\verify.exe ..\oracle\decomposeSTN.py .\build\oracle-current.csv
~~~

#### 이전 Lab ZIP과 이 문서만 업로드된 경우

원본을 해제한 상위 폴더에서 아래 명령을 실행한다. 통합 패키지의 최상위 빌드와 구별한다.

~~~powershell
cmake -S Drumulizer-DSP -B lab-build -G "Visual Studio 17 2022" -A x64
cmake --build lab-build --config Release
ctest --test-dir lab-build -C Release --output-on-failure
~~~

이 경로에서는 core와 ten_minute_chain 두 건만 존재한다. 예제는 별도 헤더에서 다음 선언 다음에 7.1~7.5의 C++ 블록을 순서대로 붙이고 마지막에 닫는 중괄호 한 개를 추가한다. 이 파일을 사용하는 C++20 타깃이 drum_lab에 링크하도록 설정한다.

~~~cpp
#pragma once
#include "dsp.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

// Offline examples. Run on a worker. No device I/O and no implicit codec.
namespace lab {
~~~

통합본에만 제공된 테스트·CSV 파일이 없으면 본문 ID와 검사 조건으로 추적표를 다시 작성한다. 직접 실행하지 않은 product_contracts의 결과는 미실시로 적는다. 오라클 비교를 수행할 때는 verify.exe 경로를 lab-build/Release/verify.exe로 변경한다.

### 7.7 실파일 도구의 목표 인터페이스

다음은 **P1에서 새로 구현할 명령 계약**이다. 현재 ZIP에서 실행되는 프로그램은 위의 CTest 세트다. 경로에 공백과 한글이 포함되어도 처리한다. 적합한 대안이 있으면 명령 이름을 바꿔도 같은 검증 경로와 사용법을 제출한다.

~~~powershell
drumulizer-lab inspect --source "test input.wav" --out "run/index.json"
drumulizer-lab compare --source "test input.wav" --candidate-id "ID_FROM_INDEX" --out "run/compare"
drumulizer-lab bench --source "long.wav" --repeat 3 --out "run/metrics.json"
~~~

- `CL-01` inspect는 SOURCE 길이와 내부 레이트, 선택 범위, 후보별 ID·종류·프레임·점수·알고리즘 버전을 JSON으로 남긴다. ID가 없는 후보를 요청하면 실패한다. 다른 입력의 같은 순번으로 대체하지 않는다.
- `CL-02` compare는 같은 후보 A/B/C/D 네 개의 동기화된 청취용 WAV와 variant 측정 JSON, 블라인드 평가용 별도 순서표를 만든다. 경계가 0으로 패딩된 부분의 프레임 수를 기록한다. 음원이 없으면 도구 빌드와 시험 신호 경계 검사를 계속한다.
- `CL-03` bench는 파일 열기, 디코딩, 스캔, 선별, 후보별 STN, 프리뷰, 총 지연과 프로세스 피크를 나눠 기록한다. 가상 파일의 보고서를 실제 파일 결과와 섞지 않는다. 예제 결과로 자리 표시자를 채우지 않는다.
- 공통 JSON에는 schemaVersion, engineRevision, inputFingerprint, role, firstFrame, endFrame, sourceHz, engineHz, channels, parameters, status 또는 errorCode가 필요하다. 0은 측정값이며 미측정은 null 및 사유를 기록한다. 설정 파일을 포함해 로컬 UTF-8로 저장한다.

## 8. 구현 순서와 제출물

| 단계 | 구현 또는 설계 산출물 | 완료 증거 |
|---|---|---|
| P0 기준 보존 | 현재 저장소 차이, reference 해시, 도구체인, 의존성, 데이터 흐름과 취소 설계, 미정 항목을 기록 | 기존 테스트와 예제 세트 실행 결과, 미실시 사유 |
| P1 실파일 최소 경로 | WAV 로더 → 전체 스캔 → 첫 후보 → A/B/C/D → 로컬 WAV·JSON. 기준 CLI를 우선 구현 | 처음/마지막 충격, 입력 초과, 손상 읽기, 무음 등 통합 검사와 재열기 결과 |
| P2 품질·성능 | 청취 비교, 캐시, 시간·음색 중복 제거, 새 분석법의 통제 비교 | 동일 위치 비교표와 실제 파일 시간·RAM. 음원 미제공 시 청취는 보류 |
| P3 재질 | AUTO 및 한 방향씩 독립 처리, 매크로 간 간섭 방지, 재질 우회 | 무음, 코너, 중앙, 급격한 변경, 레벨 차이 및 실패 사례 |
| P4 RESYNTH 검증 | TARGET 전용 분석과 시간·대역 추종 비교, 독립 KIT 보존 | 시점이 같고 감쇠가 다른 쌍의 차이, 무음, TARGET 직접 혼입 검사 |
| P5 제품 화면 | 모드 전환, 입력, 구간 선택, 후보 패드, 잠금, Undo, i18n, 장치 복구 | 실제 화면 캡처와 배율별 QA, 작업 경합 재현 |
| P6 내보내기·배포 | WAV KIT, 구현된 결과 종류, Explorer·FL Studio 전달 및 오프라인 패키지 | 저장본 재검증, 오류 복구, 호스트별 확인, 배포 의존성 기록 |

### 판정과 보고 형식

1. 작업마다 관련 ID와 수정 경로, 변경 이유, 실제 재현 명령을 명시한다. GitHub 쓰기, 릴리스, 외부 게시 여부는 해당 실행의 사용자 지시에 따른다. 기존 앱을 덮어쓰거나 설치하지 않는다.
2. 자동 검사는 PASS / FAIL / SKIP, 청취는 평가자·자료가 없으면 NOT_LISTENED로 남긴다. 실행 성공, 검출 정확도, 청취 선호, 전체 제품 완료를 별개로 보고한다. 버전별 원본 지표는 보존한다.
3. 기존 자료의 원본 해시와 evidence를 바꾸지 않는다. 측정 결과는 새 run 디렉터리에 저장한다. ZIP, 임시 빌드, 저자 코드, 테스트 음원은 기본 커밋 목록에서 제외한다. 제품에 필요한 소스와 문서만 검토한다.
4. 다음 세 가지는 결과 요약 첫 부분에 답한다. 사용자가 지금 실행할 수 있는 것은 무엇인가? 어떤 입력·동작이 아직 실패하는가? 다음 결정에 필요한 증거는 무엇인가?
5. 첫 번째 실파일 설계에서 노브를 조절할 때 재디코딩이 생기거나, 일반 곡이 여러 목소리 조각으로 들리는 원인을 비교할 수 없거나, TARGET을 바꾸면 SOURCE 키트가 사라지면 설계를 수정한다.

## 9. 근거와 파일 찾기

- [기존 Drumulizer 고정 커밋](https://github.com/nowyoullnever/drumulizer/tree/047b524faba94f97d3abc6f800b321580ebe5550)에서 AGENTS.md, 스타일 토큰, 렌더러의 기존 동작을 확인했다.
- [기준판 원본 ZIP](https://drive.google.com/file/d/10Ii1ph5GLINV_CC075K52zgry54ILQn7/view?usp=drivesdk)은 통합 패키지에도 있다. 통합본 사용 시 다시 받을 필요가 없다.
- [Fuzzy STN 연구](https://research.spa.aalto.fi/publications/papers/ieee-tasl-stn/)와 [비교용 Python 커밋](https://github.com/himynameisfuego/decomposeSTN/blob/73023afcb69195cf3ac8c7b2bcd1693cf25c859e/decomposeSTN.py)을 참조한다. 비교 파일 blob은 `a458a12d2b6be7d5c1254b560ac5c938592e4d10`이다. 외부 Python 파일은 배포물에 넣지 않았다.
- [The Concatenator](https://www.ctralie.com/TheConcatenator/supplementary/)와 [DAFx CDC](https://dafx.de/paper-archive/details/7ze-RNmWllBJEp8SxozdiQ)는 비교 연구 후보다. 실제 Lab에서 실행한 결과가 아니다.
- 루트 `ACCEPTANCE.csv`에는 ID별 검사와 현재 증거를, `LISTENING.csv`에는 평가용 빈 양식을 담았다. 저장소 메인 브랜치는 변경하지 않았다.
