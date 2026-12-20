# SOUND-P0 구현 및 검증 결과

**판정 · 부분 검증.** 앱과 CLI에서 Normal 루프·KIT 생성, Transfer 렌더, 세션 복원과 WAV 저장을 실행할 수 있다. 기존 CTest 7건과 SP0-01~12가 포함된 신규 CTest가 모두 통과했다. 실기기에서 두 모드의 노브 지연은 목표를 충족했고, 60초 시험에서 working set은 실험 목표인 300 MiB를 초과했다. 다음 판단에 필요한 근거는 실제 소재의 레벨 매칭 청취, FL Studio 드래그, 장시간 장치 계측이다.

| 항목 | 기준 |
|---|---|
| 설계 기준 | `64ced72f607984197fb48166a67fd08d762a1eac` |
| 변경 전 빌드 | `45b405232e8a4e876c43907ca647f3e2ad60d814`. 설계 기준과의 차이는 문서 3개 |
| 엔진·테스트 | `19f0e3da25f321af2d3fcdec834ec49d1a5c4dc6` |
| GUI 무음 세션 경계 보완 | `b6333151bd5e24c0593517213341047f373ca1a6` |
| 환경 | Windows x64 빌드 26300.10251, Core Ultra 7 256V 8 논리 CPU, RAM 16 GB, Visual Studio 2022 MSVC 19.44.35207, CMake 4.3.3, JUCE 8.0.4, Release |
| 실행 조건 | 앱에서 입력·렌더·보조 워커 사용. 준비 서비스의 직렬 처리 슬롯 1개. GUI 프로브에서 오디오 장치 48 kHz, 블록 480프레임, 모니터 출력 음소거 |

## 적용 사항

- **P0.1** · 앱과 CLI가 공통 준비 서비스를 사용한다. SOURCE 인덱스와 TARGET 분석은 최근 입력별 불변 결과를 재사용하고, STN 분해와 가공 샷은 합산 128 MiB LRU를 공유한다. 분해는 원본 지문·범위·레이트·채널·버전·후보 ID와 창 좌표를 보존한다. 렌더는 일곱 매크로의 정확한 값과 길이를 키에 포함한다. 프리뷰와 Export/드래그는 확정된 PCM을 공유한다.
- **P0.2** · 가공한 PCM과 TARGET의 타격을 onset 중심 Hann 512 창으로 같은 방식으로 측정한다. TARGET 관측은 다음 타격이나 파일 끝에서 종료한다. 대역, 초기 에너지, 관측된 T20, 외피 거리를 비교하고 측정 정보가 부족하면 유효한 항만 사용한다. Normal 후보 순위에는 기존 원본 특징을 사용한다.
- **P0.3** · SOURCE의 대역 파워 비율과 외피 차이를 dB로 보정한다. 초기 5 ms에서 시간 보정을 연결하고 보정량에 −12/+6 dB 제한을 적용한다. Fidelity 0에서는 보정을 우회한다. TARGET은 타격 위치·강약과 측정값만 제공한다.
- **P0.4** · CLI JSON의 기존 키를 보존하고 항목별 거리, 관측 시간, 보정 범위와 T20 관측 여부를 추가했다. 기존 스키마의 세션을 복원한다. Transfer는 같은 구형 세션 설정에서도 새 후보를 선택하거나 감쇠가 달라질 수 있다.

## 회귀 시험

변경 전 CTest 7/7 PASS, 총 11.91초. 변경판 기본 Release CTest 8/8 PASS, 총 19.57초. JUCE Release 빌드와 기존 CLI smoke PASS. 고정된 Python 오라클 blob `a458a12d2b6be7d5c1254b560ac5c938592e4d10`으로 14/14 PASS. NumPy 2.5.2, SciPy 1.18.1. `Drumulizer-DSP/`와 기존 테스트의 허용값을 유지했다.

| ID | 상태 | 실행 근거 |
|---|---|---|
| SP0-01 | PASS | `repeat` · 여러 후보의 동일 요청 재실행에서 추가 read/STN/렌더/측정 0. 캐시 사용 여부에 따른 PCM 오차 0, 후보 ID·길이·시작점 일치 |
| SP0-02 | PASS | `invalidate` · 7개 매크로 개별 변경에서 재색인·SOURCE read·STN·TARGET 재분석 0. Fidelity 0/0.7/1에서 추가 샷 렌더·측정 0. TARGET 교체 후 잠긴 KIT 지문·PCM 참조 유지 |
| SP0-03 | PASS | `keys` · 메모리 리더로 지문·선택 범위·레이트·채널을 변경. 버전 키, 명시적 길이와 반올림 해시 충돌을 확인. 음수 base와 양끝 패딩 구간의 PCM·위치 일치. 타임스탬프를 보존한 외부 파일 변조는 미실시 |
| SP0-04 | PASS | `eviction`, `race` · 소예산 퇴출과 활성 참조, 중복 교체, 초과 항목, 강제 short read, 중간 취소를 실행 |
| SP0-05 | PASS | `race` · A를 대기시킨 뒤 B/C 제출, A를 늦게 완료시켜 C만 게시되는 정책 검사. JUCE에서 실제 세 연속 변경 후 마지막 설정·장치 티켓·드래그 파일 일치. 두 프로세스 모두 정상 종료 |
| SP0-06 | PASS | `selection` · 원본 특징을 뒤바꾼 상태에서 측정값이 맞는 샷 선택. 준비 경로와 parts 경로의 ID·점수·PCM 일치. 가공 조건이 다른 샷의 오사용 거절 |
| SP0-07 | PASS | `temporal`, `selection` · 동일 대역의 초기·외피 차이, 동률 순서, 1프레임 조기 종료, 에너지만 있는 호출, 비교 자료 부재 검사 |
| SP0-08 | PASS | `correction` · 동일 외피의 최대 보정 0 dB 이내 수치 오차, 더 길고 짧은 외피에서 부호와 제한 확인. 아래 T20 참조 |
| SP0-09 | PASS | `strength` · 강약 1/0.5의 2:1 및 Fidelity 0의 정규화 PCM 일치. 70/NaN/Inf 거부 |
| SP0-10 | PASS | `rates` · 44.1→48, 48→44.1, 동일 레이트, 모노·역상 스테레오. 길이·타격 프레임 일치, 임펄스 재검출 5 ms 이내. 첫 타격, 끝 프레임, 다음 어택에 의한 꼬리 오염 확인 |
| SP0-11 | PASS | `silence`와 CLI 재현 · SOURCE 무음/빈 풀, TARGET 무음과 무이벤트 상태 구분, 출력 피크 상한. 실패 CLI 두 사례에서 성공 WAV 0개. JUCE에서 SOURCE/TARGET 모니터 전환 후 확정 PCM 유지, 무음 Transfer 세션의 재생·드래그 차단 |
| SP0-12 | PASS | `normal`과 기준판 대조 · Normal 샷·루프·스템의 double PCM 최대 절대 오차 0, ID·프레임 일치. 첫 CLI 비교에서 루프·KIT·스템 WAV 28개 일치. 변경 전 CLI 세션의 복원 루프 WAV 일치. 두 JUCE 모드에서 세션 저장/재로드와 A/B·Undo·Redo 후 드래그 WAV 검증 |

## Transfer 선택과 감쇠

100 ms T20 설계값의 3 kHz 감쇠 신호를 고립 타격으로 사용했다. Hann 창과 5 ms 홉으로 입력 T20은 **105 ms**로 측정됐다. 같은 외피, 강약과 Fidelity 1에서 기준판 출력은 **55 ms**, 변경판 출력은 **105 ms**였다. 변경판의 시간 보정은 0 dB였다. 단위 시험에서 `(0.2, 0.1)`은 −6.0206 dB였다.

별도 합성 WAV 교차 레이트 시험에서 두 빌드는 4개 이벤트를 검출했다. 44.1 kHz TARGET의 onset 0 / 11025 / 22050 / 33075를 48 kHz 출력 0 / 12000 / 24000 / 36000에 배치했다. 디코딩한 WAV는 48000프레임으로 JSON과 일치했다. 마지막 선택은 기준판 `sus-f9c1d5c81426`에서 변경판 `sus-53e9980e417f`로 바뀌었다. 변경판 점수 0.02424, 공통 관측 198 ms, 실제 보정 범위 −8.4~+4.2 dB(Fidelity 0.7)였다. 전체 피크는 0.52288에서 0.44747로 바뀌었다. 기준판과 변경판의 매칭 점수는 거리 정의가 서로 다르다.

## 성능

### 실파일 60초 콜드·웜

48 kHz 스테레오 PCM16, 고정 후보 24개, 합산 캐시 128 MiB. 한 실행마다 새 준비 서비스로 시작하고 같은 리더를 사용해 두 번째 실행을 측정했다. 표는 인덱스 및 전 후보 샷 준비 시간이다. WAV 리더 생성 시의 파일 검증과 지문 계산은 시간 밖이다. OS 파일 캐시는 유지했다.

| 조건 | 세 번의 실측 (ms) | 중앙값 (ms) | 최댓값 (ms) | 계측 |
|---|---|---:|---:|---|
| 콜드 | 4965.96 / 5085.77 / 4959.96 | 4965.96 | 5085.77 | 매회 인덱스 read 376, 후보 read 24(566880프레임), 분해/렌더/측정 각각 24 |
| 웜 | 0.0751 / 0.0706 / 0.0702 | 0.0706 | 0.0751 | 매회 샷 hit 24, 인덱스·read·STN·렌더·측정 증가 0 |

콜드 준비 후 합산 계상량 36101208바이트(34.43 MiB), 퇴출 0. 600초 앱 시작 시간은 미측정이다. 기존 Lab의 가상 입력 600초 CTest는 두 빌드 모두 PASS했다.

### 실제 JUCE 앱 노브 변경

같은 60초 SOURCE와 1초 TARGET을 입력했다. 순차 요청마다 Identity/Punch를 번갈아 변경하고, JUCE 메시지 쓰레드가 새 버퍼를 제출한 사실을 프로브 타이머가 처음 확인한 시각을 기록했다. 정상 완료한 100회씩 전체를 포함했다. 장치에서 최신 티켓 소비도 검사했으며 아래 지연은 장치 루프백 측정값이 아니다.

| 모드 | 건수 | p50 ms | p95 ms | 최대 ms | 순차 요청 추가 호출 | Peak working set / 최대 관측 private MiB |
|---|---:|---:|---:|---:|---|---:|
| Normal | 100 | 15.39 | 16.77 | 19.71 | read·재색인·STN·TARGET 분석 0, 렌더·측정 각 400 | 403.30 / 366.88 |
| Transfer | 100 | 20.69 | 22.12 | 23.27 | read·재색인·STN·TARGET 분석 0, 렌더·측정 각 2400 | 314.43 / 281.25 |

p95 100 ms 목표와 peak working set 500 MiB 제품 목표는 PASS. 300 MiB 실험 목표는 양쪽 working set에서 FAIL. 프로세스 메모리는 Windows의 peak working set과 50 ms 간격으로 수집한 private bytes 중 최대값이다. 활성 KIT가 별도로 소유한 공유 샷 참조는 각 모드 4개이고 해당 PCM 용량은 614400바이트다. 이 용량을 캐시 합계에 중복 가산하지 않았다. 캐시 밖 전체 소유 참조의 메모리는 미측정이다.

순차 변경 끝에 Normal 캐시는 분해 5386552바이트와 샷 63661916바이트, Transfer 캐시는 분해 32319312바이트와 샷 101796034바이트였다. Transfer의 샷 퇴출은 1778회, 분해 퇴출은 0회였다. 비교용 콜드/웜과 노브 연속 취소 시험은 별도로 실행했다.

## 미실시 및 남은 위험

- **NOT_LISTENED** · 제공된 음악 자료 및 평가자가 없어 청취 평가를 채우지 않았다. 합성 입력의 수치만으로 타격감, 원본 질감, 클릭 여부 또는 소재별 우열을 판정하지 않았다.
- **NOT_RUN** · FL Studio 내부 드롭과 별도 Explorer 드롭, 네이티브 Export 파일 선택창 조작은 미실시. 동일 확정 버퍼의 드래그 WAV 디코딩과 CLI Export를 검증했다.
- **NOT_RUN** · 실기기 장시간 언더런·최악 콜백 지연·할당 계측, 디바이스별 호환성, 전체 지원 음원 포맷 및 600초 실파일 앱 성능. 오디오 콜백 코드에는 변경점이 없다.
- 실파일 변경 확인은 지문을 새로 계산하는 로드와 읽기 전후 수정 시각 검사에 의존한다. 외부 프로그램이 내용을 바꾸고 수정 시각을 복원하는 경우는 검증 범위에 들지 않는다.

## 재현

저장소 루트에서 실행한다. 빌드와 시험 WAV는 새 경로를 사용한다. SHA-256은 이 문서에서 생성한 합성 WAV의 전체 파일 기준이다.

| 파일 | 길이 / 포맷 | SHA-256 |
|---|---|---|
| `long.wav` | 60초, 48 kHz 스테레오 PCM16 | `d8f61308a29760f4d25069e304f9d0fdba53d3afb69d9f013925e22a209806e` |
| `short.wav` | 2초, 48 kHz 스테레오 PCM16 | `8008aed4fbbf618b3529a6832409f5c414b2a46e5cebf3e5d866167d2987898c` |
| `target.wav` | 1초, 44.1 kHz 스테레오 PCM16 | `2ce978330e6a23353982cfbdf7d6a6dfab7853e1baf2a57edd4296faf54d15fe` |

```powershell
cmake -S . -B build-sound-p0 -G "Visual Studio 17 2022" -A x64
cmake --build build-sound-p0 --config Release
ctest --test-dir build-sound-p0 -C Release -R "^v2_sound_p0$" --output-on-failure --no-tests=error -V
ctest --test-dir build-sound-p0 -C Release --output-on-failure --no-tests=error
python native/tests/cli_smoke.py build-sound-p0/Release/drumulizer-lab.exe
python native/tests/sound_p0_fixtures.py build-sound-p0/fixtures
./build-sound-p0/Release/sound_p0_tests.exe --bench build-sound-p0/fixtures/long.wav
./build-sound-p0/Release/drumulizer-lab.exe loop --source build-sound-p0/fixtures/short.wav --with-kit --with-stems --out build-sound-p0/loop
./build-sound-p0/Release/drumulizer-lab.exe export-kit --source build-sound-p0/fixtures/short.wav --out build-sound-p0/kit
./build-sound-p0/Release/drumulizer-lab.exe render-session --session build-sound-p0/loop/session.json --out build-sound-p0/restored
./build-sound-p0/Release/drumulizer-lab.exe resynth --source build-sound-p0/fixtures/short.wav --target build-sound-p0/fixtures/target.wav --out build-sound-p0/transfer --fidelity 0.7
python Drumulizer-DSP/tests/compare.py build-sound-p0/Drumulizer-DSP/Release/verify.exe <pinned-oracle-script> build-sound-p0/oracle.csv
```

GUI는 `-DDRUMULIZER_JUCE_DIR=<JUCE 소스 경로>`로 별도 Release 빌드에서 `Drumulizer` 타깃을 빌드한다. 계측 빌드에만 `-DDRUMULIZER_SOUND_P0_GUI_PROBE=ON`을 추가한다. 환경 변수 `D2_SOUND_P0_GUI_LOG`에 새 로그의 절대 경로를 지정한다. 앱에 위 fixture의 절대 경로를 `--source` 및 `--target`으로 전달하고 `--mode drumulize`와 `--mode resynth`를 각각 실행한다. 장치가 출력을 소비하면 로그에 `DONE`을 기록하고 종료한다. 이 옵션의 기본값은 OFF다.
