"""Write deterministic SOUND-P0 benchmark WAVs to the requested new directory."""
from array import array
import math
from pathlib import Path
import sys
import wave


def write_fixture(path, seconds, rate):
    block = array("h")
    quarter = rate // 4
    for i in range(rate):
        t = i % quarter
        freq = (150, 430, 2300, 6100)[i // quarter]
        value = int(19000 * math.exp(-t / (rate * 0.035)) *
                    math.cos(2 * math.pi * freq * t / rate))
        block.extend((value, -value))
    if sys.byteorder != "little":
        block.byteswap()
    with wave.open(str(path), "wb") as writer:
        writer.setparams((2, 2, rate, 0, "NONE", "not compressed"))
        for _ in range(seconds):
            writer.writeframesraw(block.tobytes())


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: sound_p0_fixtures.py NEW_DIRECTORY")
    output = Path(sys.argv[1])
    output.mkdir(parents=True, exist_ok=False)
    for name, seconds, rate in (("long", 60, 48000), ("short", 2, 48000), ("target", 1, 44100)):
        write_fixture(output / (name + ".wav"), seconds, rate)
    with wave.open(str(output / "silent.wav"), "wb") as writer:
        writer.setparams((1, 2, 48000, 0, "NONE", "not compressed"))
        writer.writeframes(bytes(2 * 48000))
