# 구현 근거와 재현 범위

## 직접 대조한 공개 구현

- [Fierro와 Välimäki, Enhanced Fuzzy Decomposition of Sound into Sines, Transients and Noise](https://research.spa.aalto.fi/publications/papers/ieee-tasl-stn/)에서 세 성분의 퍼지 마스크와 재결합 개념을 확인했다.
- [himynameisfuego/decomposeSTN의 decomposeSTN.py](https://github.com/himynameisfuego/decomposeSTN/blob/73023afcb69195cf3ac8c7b2bcd1693cf25c859e/decomposeSTN.py)에서 decSTN을 실행했다. 저장소 표기는 GPL-3.0이다. 연구 비교용 Python은 이 패키지에 넣지 않았다. 비교 파일의 Git blob SHA-1은 a458a12d2b6be7d5c1254b560ac5c938592e4d10이다. C++ 기준판은 공개 알고리즘과 해당 구현의 수치 기준을 참고하여 작성했다. 배포 라이선스 적합성은 별도 검토 대상이다.
- C++에서 시간·주파수 방향 중앙값, 창, 겹침, 마스크 전이 구간, 가장자리 0 패딩을 맞췄다. 2048/512 창은 이번 실험 설정이다. 공통 스테레오 마스크와 프리뷰, 후보 선택, 거리 비교는 이 프로젝트의 가설이다.

## 설계 참고만 한 자료

- [2025 DAS/DAGA 저지연 STN 피치 변환](https://pub.dega-akustik.de/DAS-DAGA_2025/files/upload/paper/635.pdf). 분리 후 처리 경로를 나누는 근거다. 이 논문의 피치 변환기를 구현하지 않았다.
- [The Concatenator 연구 데모 및 논문](https://www.ctralie.com/TheConcatenator/supplementary/)과 [공개 코드](https://github.com/ctralie/TheConcatenator/tree/459ae7ec2fb6979253c8b9290f0be3f1e64699c2). TARGET과 SOURCE의 시간적 연속성 및 탐색 비용을 검토할 후속 후보이다. 여기서는 실행·이식·음질 비교를 하지 않았다.
- [Zynaptiq MORPH 3](https://www.zynaptiq.com/morph/what-s-new-in-morph-version-3/)의 공개된 트랜지언트 우회 개념을 참고했다. 상용 엔진을 복제하거나 동등성을 검증하지 않았다.
- [DAFx 2026 CDC](https://dafx.de/paper-archive/details/7ze-RNmWllBJEp8SxozdiQ)는 동적 컨볼루션 연구 후보다. 구현·성능이 검증된 기능 목록에는 넣지 않는다.
