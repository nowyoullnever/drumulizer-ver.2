"""End-to-end CLI verification for drumulizer-lab.exe (CL-01..03, EX-01, RS-01..08)."""
import csv
import json
import math
import pathlib
import struct
import subprocess
import sys
import tempfile
import wave


def write_wav_pcm16(path: pathlib.Path, fs: int, channels: int, frames: list[list[float]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(fs)
        raw = bytearray()
        n = len(frames[0])
        for i in range(n):
            for c in range(channels):
                s = max(-1.0, min(1.0, frames[c][i]))
                raw += struct.pack("<h", int(round(s * 32767.0)))
        wf.writeframes(raw)


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit("Usage: python cli_smoke.py <path-to-drumulizer-lab.exe>")
    exe = pathlib.Path(sys.argv[1]).resolve()
    fs = 48000

    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp) / "한글 경로 테스트"
        src = root / "테스트 소스 음원.wav"
        tgt = root / "타겟 드럼 루프.wav"

        # 1.2s stereo source with two distinct impacts (low kick + high hat, anti-phase tail)
        n_src = int(fs * 1.2)
        l = [0.0] * n_src
        r = [0.0] * n_src
        for i in range(int(fs * 0.25)):
            t = i / fs
            v = 0.8 * math.exp(-t / 0.09) * math.sin(2 * math.pi * 110 * t)
            l[i] += v
            r[i] += v
        off = int(fs * 0.6)
        for i in range(int(fs * 0.2)):
            t = i / fs
            v = 0.7 * math.exp(-t / 0.04) * math.sin(2 * math.pi * 3800 * t)
            l[off + i] += v
            r[off + i] -= v
        write_wav_pcm16(src, fs, 2, [l, r])

        # 0.8s mono target with 2 impacts
        n_tgt = int(fs * 0.8)
        tl = [0.0] * n_tgt
        for base, freq, tau in [(0, 140.0, 0.05), (int(fs * 0.4), 2600.0, 0.03)]:
            for i in range(int(fs * 0.2)):
                t = i / fs
                tl[base + i] += 0.85 * math.exp(-t / tau) * math.sin(2 * math.pi * freq * t)
        write_wav_pcm16(tgt, fs, 1, [tl])

        # CL-01: inspect
        idx_path = root / "run" / "index.json"
        subprocess.run([str(exe), "inspect", "--source", str(src), "--out", str(idx_path)], check=True)
        idx = json.loads(idx_path.read_text(encoding="utf-8"))
        assert idx["schemaVersion"] == 1
        assert idx["role"] == "SOURCE"
        assert idx["channels"] == 2
        assert idx["engineHz"] == fs
        assert len(idx["candidates"]) >= 2
        cand_id = idx["candidates"][0]["id"]
        print("PASS CLI inspect:", len(idx["candidates"]), "candidates, first=", cand_id)

        # CL-01 negative: missing candidate id must fail
        bad = subprocess.run(
            [str(exe), "compare", "--source", str(src), "--candidate-id", "missing-id", "--out", str(root / "bad")]
        )
        assert bad.returncode != 0
        print("PASS CLI compare rejects unknown candidate-id")

        # CL-02: compare
        cmp_dir = root / "run" / "compare"
        subprocess.run(
            [str(exe), "compare", "--source", str(src), "--candidate-id", cand_id, "--out", str(cmp_dir)],
            check=True,
        )
        for v in ["A", "B", "C", "D"]:
            wp = cmp_dir / f"variant_{v}.wav"
            assert wp.exists() and wp.stat().st_size > 44
        metrics = json.loads((cmp_dir / "metrics.json").read_text(encoding="utf-8"))
        assert metrics["candidateId"] == cand_id
        assert metrics["auditionMatched"] is True
        with (cmp_dir / "blind_key.csv").open(encoding="utf-8") as f:
            rows = list(csv.DictReader(f))
            assert len(rows) == 4
            assert {row["variant"] for row in rows} == {"A", "B", "C", "D"}
        print("PASS CLI compare: 4 WAVs + metrics.json + blind_key.csv")

        # CL-03: bench
        bench_path = root / "run" / "bench.json"
        subprocess.run(
            [str(exe), "bench", "--source", str(src), "--repeat", "3", "--out", str(bench_path)],
            check=True,
        )
        bench = json.loads(bench_path.read_text(encoding="utf-8"))
        assert bench["repeat"] == 3
        assert bench["medianTotalMs"] > 0
        assert bench["peakWorkingSetBytes"] > 0
        print(
            "PASS CLI bench:",
            f"load={bench['medianLoadMs']:.2f}ms",
            f"scan={bench['medianScanMs']:.2f}ms",
            f"stn={bench['medianStnMs']:.2f}ms",
            f"total={bench['medianTotalMs']:.2f}ms",
            f"peakWS={bench['peakWorkingSetBytes'] / (1024 * 1024):.2f}MiB",
        )

        # EX-01: export-kit (no absolute source path in sidecar)
        kit_dir = root / "run" / "kit"
        subprocess.run(
            [str(exe), "export-kit", "--source", str(src), "--out", str(kit_dir), "--format", "pcm24"],
            check=True,
        )
        kit_json_text = (kit_dir / "kit.json").read_text(encoding="utf-8")
        assert str(src) not in kit_json_text and "한글 경로" not in kit_json_text
        kit = json.loads(kit_json_text)
        assert len(kit["items"]) == len(idx["candidates"])
        print("PASS CLI export-kit:", len(kit["items"]), "pcm24 WAVs + clean kit.json")

        # RS-01..08: resynth
        rs_dir = root / "run" / "resynth"
        subprocess.run(
            [str(exe), "resynth", "--source", str(src), "--target", str(tgt), "--out", str(rs_dir), "--fidelity", "0.7"],
            check=True,
        )
        rs = json.loads((rs_dir / "resynth.json").read_text(encoding="utf-8"))
        assert rs["status"] == "OK"
        assert rs["endFrame"] == n_tgt
        assert rs["eventCount"] >= 2
        assert (rs_dir / "resynth.wav").exists()
        print("PASS CLI resynth:", rs["eventCount"], "events, peak=", rs["peak"])

        print("ALL CLI SMOKE TESTS PASSED")


if __name__ == "__main__":
    main()
