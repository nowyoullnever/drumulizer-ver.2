"""Cross-check with an externally supplied, pinned research script. No downloads."""
import csv
import hashlib
import importlib.util
import pathlib
import subprocess
import sys
import tempfile
import numpy as np
import scipy

PIN = 'a458a12d2b6be7d5c1254b560ac5c938592e4d10'
if len(sys.argv) != 4:
    raise SystemExit("python compare.py VERIFY_EXE decomposeSTN.py report.csv")
exe, oracle, report = [pathlib.Path(p).resolve() for p in sys.argv[1:]]
data = oracle.read_bytes().replace(b'\r\n', b'\n')
blob = hashlib.sha1(b'blob ' + str(len(data)).encode() + b'\0' + data).hexdigest()
if PIN != blob:
    raise SystemExit("Research file version mismatch. Check pinned source and newline format.")
spec = importlib.util.spec_from_file_location('reference', oracle)
ref = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ref)
print('oracle blob', blob, 'numpy', np.__version__, 'scipy', scipy.__version__)

def fixtures(fs):
    n = fs // 2 + 37
    t = np.arange(n) / fs
    tone = 0.34 * np.sin(2 * np.pi * 937.1 * t)
    impulse = np.zeros(n)
    impulse[n//2] = 0.57
    noise = np.random.default_rng(8713).uniform(-0.06, 0.06, n)
    edge = np.zeros(n)
    edge[[0, -1]] = [0.5, -0.35]
    return dict(silence=np.zeros(n), impulse=impulse, noise=noise, tone=tone,
                mixed=tone + noise + impulse, edge=edge, short=noise[:fs//20])

rows = []
with tempfile.TemporaryDirectory() as temp:
    inp, out = [pathlib.Path(temp) / p for p in ['in.bin', 'out.bin']]
    for fs in [44100, 48000]:
        for name, x in fixtures(fs).items():
            x.astype('<f8').tofile(inp)
            subprocess.run([str(exe), str(fs), str(inp), str(out)], check=True)
            actual = np.fromfile(out, dtype='<f8').reshape(3, len(x))
            expected = np.array(ref.decSTN(x, fs, 2048, 512))[:, :len(x)]
            errors = np.max(np.abs(actual-expected), axis=1)
            recon = np.max(np.abs(actual.sum(axis=0)-x))
            ok = bool(np.all(errors <= 1e-7) and recon <= 1e-10)
            rows.append([fs, name, len(x), *errors, recon, 'PASS' if ok else 'FAIL'])
report.parent.mkdir(parents=True,exist_ok=True)
with report.open('w', encoding='utf-8', newline='') as f:
    w = csv.writer(f)
    w.writerow(['Hz','fixture','samples','S_max_abs','T_max_abs','N_max_abs',
                'sum_max_abs','result'])
    w.writerows(rows)
for row in rows:
    print(*row)
if any(r[-1] != 'PASS' for r in rows):
    raise SystemExit('component parity check failed')
print('PASS', len(rows), 'comparisons')
