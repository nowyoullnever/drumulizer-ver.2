# Third-Party Licenses & Notices — Drumulizer v2

1. **JUCE 8.0.9** (`https://github.com/juce-framework/JUCE`)
   - License: Dual-licensed under **GNU AGPLv3** or **JUCE Commercial License**.
   - Used for native Windows GUI, WASAPI/DirectSound audio device I/O, local offline audio decoding (MP3/FLAC), and Explorer/DAW file drag-and-drop.
   - Note: Before public/commercial redistribution of `Drumulizer.exe`, ensure compliance with either AGPLv3 (source disclosure) or a valid JUCE commercial license.

2. **Preserved Reference DSP Lab (`Drumulizer-DSP/`)**
   - Included as the verified baseline Fuzzy STN decomposition implementation in this repository.

3. **Rhythm Bank (`resources/rhythm_bank.json`)**
   - Timing-only 4-role percussion patterns containing zero audio samples.
   - Based on public-domain standard 4/4 percussion/rudiment rhythmic skeletons. Exact page-by-page cross-check against Bruce & Emmett, *The Drummer's & Fifer's Guide* (1865, William A. Pond & Co., New York) is flagged as `unverified-scan` in pattern metadata.

4. **Design Font Asset (`design/fonts/x10y12pxDenkiChipHangul.woff2`)**
   - Preserved from v1 design assets under **SIL Open Font License 1.1** (`design/fonts/OFL.txt`).
