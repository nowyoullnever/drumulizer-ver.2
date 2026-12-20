# SOUND-P2 · 한 타격을 여러 SOURCE 구간으로 조립하기

[로드맵](SOUND_ROADMAP.md) · [P1 코드 기준 67126d4](https://github.com/nowyoullnever/drumulizer-ver.2/commit/67126d45b25cbe4b156746e24279d7a341d7347d) · 구현 대기

**작업 지시** — 기존 앱과 CLI에 아래 기능을 구현한다. P1의 분석 결과를 그대로 사용한다. 이 문서와 수정할 함수 주변만 읽고 시작한다. 단계 간 벤치마크, 전체 회귀 실행, 별도 결과 보고서는 생략한다.

## 1. 사용 동작

- 새 작업에서는 SOURCE를 넣으면 자동으로 조립한다. 기존 Normal과 Transfer를 유지한다. 새 모드·메인 노브·확인 단계를 추가하지 않는다.
- 한 타격에서 **Body**가 악기의 중심을 정한다. 필요한 경우에만 다른 원본 구간의 **Attack**(첫 타격), **Texture**(마찰·입자), **Tail**(잔향)을 붙인다. 예를 들어 피아노 저음의 울림을 고정하고 자음의 첫 순간과 활의 마찰만 교체할 수 있다.
- 이미 완성된 단일 타격은 그대로 쓴다. 원본이 부족하면 비어 있는 층은 생략한다. 추가 재료가 전혀 없으면 기존 `PreparedShot`을 그대로 반환한다. 무음에 독립 발진기·노이즈·내장 샘플을 더하지 않는다.
- 한 번 정한 조합은 재생·루프 반복·Export 시 그대로 유지한다. 리듬, 시점, velocity, 이벤트 수를 바꾸지 않는다. 타격마다 다른 조합을 쓰는 기능은 P4에 둔다.

## 2. P2.1 · 조립 정보와 재료 선택

[analysis.hpp](../../native/analysis/analysis.hpp)의 `SourceIndex::candidates` 안에서만 찾는다. [app_service.cpp](../../native/application/app_service.cpp)의 `buildActiveKit`과 `replaceSingleKitSlot`이 선정한 후보를 첫 Body로 사용한다. Body는 킥의 저역뿐 아니라 하이햇의 중심 마찰처럼 해당 역할을 대표하는 소리다. 기존 `KitSlot::candidateId`는 Body ID로 유지한다.

### 필요한 데이터

아래는 C++20 구조 예시다. 계획에는 ID와 좌표를 값으로 저장하고 원본 PCM이나 인덱스 내부 포인터를 복사하지 않는다.

~~~cpp
enum class Layer { Body, Attack, Texture, Tail };

struct LayerPick {
    Layer layer{};
    std::string candidateId;
    std::int64_t first{}, end{};  // engine frames, range-relative [first,end)
    int offset{};                 // destination relative to impact, in frames
    double gainDb{};
    int fadeIn{}, fadeOut{};      // frames
};

struct ShotPlan {
    std::string bodyId;
    std::array<std::optional<LayerPick>, 4> layers;
    std::uint64_t surfaceRevision{};
    bool bodyLocked{};
};
~~~

- Body는 필수이며 나머지는 각 0~1개다. `planId`를 계산할 때 SOURCE 지문·선택 범위·엔진 레이트·역할·조립 버전과 순서가 고정된 실제 기여분을 사용한다. 같은 Body라도 표면이 다르면 구분한다. 잠금 상태만 바뀌면 PCM 키는 유지한다.
- [SourceFeatures](../../native/analysis/analysis.hpp)의 `evidence` 순서는 attack, sustain, friction, tail, transition이다. `affinity` 순서는 kick, snare, hat, texture다. `hasDetailedFeatures`가 없으면 단일 샷으로 유지한다. 관측하지 못한 감쇠·주기성은 점수에서 제외한다.
- 다른 파일·선택 범위, 무음, 실제 사용 구간이 겹치는 동일 사건, 같은 기여분의 중복을 제외한다. `baseScan->strongAttackBins`, `observedMs`, 실제 파일 끝을 이용해 다음 강한 어택이나 패딩이 들어오기 전에 자른다. 같은 ID를 여러 층으로 복제하지 않는다.

### 자동 조립 규칙

각 층의 후보를 독립적으로 순위화한다. 아래 수치는 조정 가능한 시작값으로 한 설정 구조에 모은다. 점수는 0~1이며 무효 항은 분모에서 뺀다.

| 층 | 후보 적합도 시작식 | 채택할 때 |
|---|---|---|
| Attack | 0.60 × attack + 0.25 × earlyRatio + 0.15 × 역할 적합도 | Body의 시작이 무디고 더 선명한 단일 충격이 있을 때 |
| Texture | 0.50 × friction + 0.25 × flatness + 0.25 × transition | Body에 부족한 중고역의 마찰이 있고 두 번째 강한 충격이 없을 때 |
| Tail | 0.60 × tail + 0.25 × sustain + 0.15 × 역할 적합도 | 실제 감쇠부가 관측되며 원하는 길이 안에 자연스럽게 연결할 공간이 있을 때 |

1. Body도 같은 식으로 평가한다. 자동 선택에서는 해당 층 점수가 0.55 이상이고 Body보다 0.15 이상 높은 후보부터 고려한다. Body의 해당 특성이 이미 충분하면 생략한다. Tail은 실제 감소 추세, Texture는 실제 마찰 대역, Attack은 실제 피크가 있어야 한다.
2. Kick은 저역 중심을 보존하고 추가 저역을 억제한다. Snare는 어택과 마찰의 연결, Hat은 짧은 고역과 열린 꼬리의 구분, Texture 슬롯은 전환·잔향의 특징을 우선한다. 모든 역할에 같은 네 조각을 붙이지 않는다.
3. 동점은 ID로 정렬한다. 첫 자동 결과는 최상위 유효 조합이다. 표면 교체는 현재 조합을 제외하고 상위 유효 대안 안에서 기존 kitSeed, 슬롯, surfaceRevision으로 결정한다. 의도적인 교체는 Body보다 0.15 높아야 한다는 조건만 완화할 수 있다. 대안이 없으면 현 상태와 revision을 유지한다.
4. **실제로 들리는 차이**를 기준으로 채택한다. 가공 후 보조층이 무음이거나 페이드로 사라지거나 결합할 때 기존 타격을 심하게 약화시키면 다음 후보 한 개까지만 시도한다. 실패한 층은 생략하고 단일 경로를 보존한다. 파일 읽기 실패·취소는 후보 부족으로 숨기지 않는다.

## 3. P2.2 · 한 번의 타격으로 들리게 만들기

[preparation.cpp](../../native/application/preparation.cpp)의 기존 분해 캐시와 [rendering.cpp](../../native/rendering/rendering.cpp)의 정렬·매크로 처리를 재사용한다. Body에는 기존 단일 샷을 쓴다. 보조층은 해당 후보의 분해 성분 또는 준비된 샷에서 필요한 구간만 취한다. 타격 성분은 T, 마찰은 N, 잔향은 감쇠하는 S/N을 우선한다. 분리 성분이 빈약하면 같은 후보의 유효 실제 파형을 사용하거나 생략한다.

| 층 | 타격점 기준 배치 시작값 | 결합 방식 |
|---|---|---|
| Body | 0ms부터 기존 Decay 길이 | 시간과 저역 위상을 고정한다. 새 Attack이 있을 때만 기존 앞부분의 겹치는 대역을 살짝 낮춘다. |
| Attack | 0~18ms | 보조 후보의 실제 시작을 0에 맞춘다. 약 4~10ms 동안 Body로 교차 페이드한다. 원래 공격음과 두 번 울리면 보조층을 제외한다. |
| Texture | 약 4~90ms | 약 2~5ms에 걸쳐 열고 부드럽게 닫는다. Kick은 대략 180Hz 아래 보조 성분을 감쇠한다. |
| Tail | 약 25~100ms 사이 Body가 줄어드는 시점부터 | 다른 조각의 어택 이후 부분만 취해 약 10~30ms 겹친다. 유효 감쇠 구간과 Decay 상한 중 먼저 끝나는 지점에서 닫는다. |

- 프레임 변환은 실제 fs와 절대 시간 기준으로 한다. `dst = shot.leadFrames + pick.offset + i`다. 원본 `impactFrame`과 로컬 PCM의 `leadFrames`를 구분한다. 이미 정렬한 샷에 프리롤을 두 번 더하지 않는다. 영향받는 층만 잘라내며 Body와 이벤트 기준점은 이동하지 않는다.
- Attack 교체 시 겹치는 대역에 `w = 0.5 − 0.5 cos(πu)`, `u∈[0,1]`을 써서 `(1−w) × attack + w × body`로 넘긴다. 보조층 양끝과 중간 절단에는 짧은 페이드를 적용한다. 원래 어택의 첫 피크를 강제로 0으로 만들지 않는다. 채널별로 시점을 따로 정렬하지 않는다.
- 보조층의 활성 RMS를 Body의 관련 구간과 맞추되 조용한 잡음을 과도하게 올리지 않는다. 초기 상대 레벨은 Attack −3dB, Texture −12dB, Tail −15dB로 시작하고 보조층 자체 증폭은 +6dB 이내로 제한한다. Body가 무음이면 임의로 보조층만 출력하지 않는다.
- 결합 전후 첫 80ms의 저역 에너지를 같은 구간에서 비교한다. 유효한 Body 저역이 3dB 이상 감소하면 겹치는 보조층의 저역을 추가 감쇠하고 계속 상쇄되면 해당 층을 뺀다. 최종 피크는 기존 0.95 상한을 공통 게인으로 지킨다. 좌우 독립 정규화와 레이어별 리미터는 사용하지 않는다.
- 조립 후 `activeRms`, `peak`, `lengthFrames`, `renderedFeatures`를 합성된 PCM에서 다시 산출한다. `analysis::measureEvent`에는 최종 유효 길이를 준다. Body의 분석값을 그대로 복사하거나 완성 샷에 Material·Dirt·Decay를 재적용하지 않는다.

## 4. P2.3 · 고정, 교체, 듣기

[MainComponent.cpp](../../native/ui/MainComponent.cpp)의 슬롯에 우클릭 메뉴를 연결하고 키보드의 메뉴 키 또는 Shift+F10으로도 연다. 기존 메뉴가 있으면 확장한다. 메인 화면 배치와 기존 클릭 동작은 유지한다. 새 문구는 기존 한영 리소스에 등록한다.

| 조작 | 동작 |
|---|---|
| 몸통 고정 / Lock Body | 현재 Body ID와 원본 구간을 보호한다. 매크로를 조절하면 같은 재료로 다시 렌더한다. |
| 표면 교체 / Replace Surface | Body를 유지한 채 보조층 중 하나 이상을 실제로 바꾼다. 다른 세 슬롯과 리듬은 유지한다. 대안이 없으면 짧게 알린다. |
| 구성 듣기 / Audition Layers | 전체, 몸통, 어택, 질감, 잔향 중 존재하는 항목만 한 번씩 미리듣는다. 해당 층의 실제 위치·페이드·게인을 유지한다. 미리듣기 선택은 결과·Undo·Export를 바꾸지 않는다. |

- KIT 전체 잠금과 슬롯 전체 잠금이 몸통 고정보다 우선한다. 전체 잠금은 조합 교체를 막는다. 몸통만 고정한 슬롯의 기존 교체는 표면 교체로 동작한다. 잠금이 없는 일반 교체는 새 Body와 보조층을 함께 고른다.
- 전체 KIT 갱신, 민감도 재선별, 모드 전환, Undo/Redo, A/B에서 보호된 ID를 잃지 않는다. 전체 잠금은 모든 기여분을, 몸통 고정은 Body를 예약한다. 요청 성공 시 한 번만 이력에 추가한다. 취소·실패·대안 없음은 기존 소리를 보존한다.
- Identity·Punch·Decay·Character·Dirt·Material XY 변경은 선택한 재료를 다시 추첨하지 않는다. 짧은 Decay로 Tail이 가려져도 계획을 보존해 길이를 되돌리면 같은 꼬리가 돌아오게 한다.

## 5. P2.4 · 두 모드, 캐시, 저장

**공통 경로** — `planShot → prepare contributors → assemble → measure → immutable PreparedShot`. 기존 `prepare`는 단일 재료와 이전 세션용으로 보존한다. `prepareAssembled` 같은 별도 진입점을 두고 다음 경로를 연결한다.

- **Normal**. 강제 ID·잠금 복원, 초기 선택, 기존 슬롯 교체가 모두 같은 조립 함수를 사용한다. `KitSlot::shot`에는 완성 샷을 두어 기존 루프·스템·슬롯 미리듣기·드래그·KIT 저장이 같은 PCM을 읽게 한다. `computeKitFingerprint`와 드래그 키에 planId를 포함해 표면만 바꾼 뒤 옛 WAV가 나오지 않게 한다.
- **Transfer**. `PreparationService::material`에서 각 기존 SOURCE 후보를 Body로 삼아 최대 한 조합만 준비한다. 역할은 가장 높은 유효 affinity로 정한다. 풀 크기를 늘리거나 TARGET 이벤트마다 조립하지 않는다. `SourceMaterial::prepared`에 완성 샷을 전달하고 기존 P0 매칭·감쇠·강약·배치를 그대로 사용한다. 후보 ID와 planId를 함께 기록한다. TARGET은 재료 선택·캐시 키에 넣지 않는다. Normal의 잠금과 독립 KIT를 수정하지 않는다.
- **캐시**. 한 요청에서 같은 후보의 분해와 단일 샷을 공유한다. `PreparationService::lane_`은 재진입할 수 없으므로 락을 잡은 채 `prepare`를 다시 호출하지 않는다. 공통 내부 함수를 분리하거나 독립 호출로 참조를 모은다. 완성 샷 키는 기존 입력 키 + planId + 정확한 매크로 + 길이 + 처리 버전이다. 기존 128 MiB LRU 안에서 관리한다. 층별 PCM은 듣기 요청 시에만 임시로 준비한다.
- **재생**. 워커에서만 계획·조립한다. 후보 준비 사이와 게시 전에 취소·요청 세대를 확인한다. 완성 전에는 기존 소리가 계속 재생된다. 최신 결과만 기존 즉시 교체 경로로 전달한다. 오디오 콜백에서 검색·분해·할당하지 않는다.
- **세션**. [SessionFileState](../../native/application/app_service.hpp)에 `assemblyVersion`과 슬롯별 계획·몸통 잠금·표면 revision을 저장한다. 새 작업은 `layers-v1`, 필드가 없는 기존 세션은 `single-v0`로 열어 기존 소리를 유지한다. P1 `sourceSelectionVersion`과 독립적으로 처리한다. Transfer는 같은 후보 풀과 정책으로 복원할 수 있게 후보별 계획 또는 재현에 필요한 입력을 저장한다. 지문·범위·채널·좌표·ID가 맞지 않으면 조용히 다른 재료로 대체하지 않는다.
- **출처**. 기존 세션·내보내기 manifest에 Body ID, planId, 층별 원본 ID, 원본 파일 기준 프레임 범위, 출력 오프셋·게인·페이드·처리 버전을 기록한다. `sourceFrame`은 원본 절대 좌표, `impactFrame`은 선택 범위 내 엔진 좌표다. 두 좌표의 차이를 레이트 변환할 때 `decodedOrigin`을 중복 적용하지 않는다.
- **CLI**. [main.cpp](../../native/cli/main.cpp)의 `loop`, `render-session`, `resynth`와 앱에서 동일한 정책을 사용한다. 기존 `export-kit`은 SOURCE 후보별 항목 수와 ID를 유지하면서 각 후보의 완성 샷을 내보낸다. `loop --with-kit`은 현재 네 슬롯 결과를 쓴다. `inspect`와 `compare`의 단일 원본 분석 기능은 보존한다.

## 6. 완료와 확인 범위

1. 실제 제품 경로에 구현하고 변경한 타깃을 한 번 빌드한다. GUI 코드도 수정했다면 기존 JUCE 빌드 환경이 있는 경우 해당 앱 타깃을 포함한다.
2. 짧은 확인 한 건만 수행한다. 서로 다른 어택과 몸통을 가진 비음악적 시험 입력에서 한 샷에 서로 다른 두 SOURCE 구간이 실제로 기여하고, 몸통 고정 후 표면 교체 시 Body ID가 유지되면서 PCM이 변하는지 본다. 대안이 있는 입력을 쓴다.
3. 이 단계에서는 로드맵의 공통 검증 절차를 위 두 항목으로 대체한다. 버전 간 비교, 성능 벤치마크, 전체 CTest, 대량의 신규 테스트, 청취표, 별도 결과 문서와 로그 커밋은 요구하지 않는다. 실패하면 해당 기능과 관련된 부분만 수정·재확인한다.
4. 변경 파일과 구현 결과, 빌드·확인 여부, 남은 문제만 짧게 보고한다. P3 이후의 작업은 진행하지 않는다.
