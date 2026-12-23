"""replay.py NAME VERSION EVERY: feed a recorded page (every EVERY-th picture) to ./play-VERSION and compare what comes out with the pictures.
Run it in a folder with keep/NAME.mkv, keep/NAME-pos.json and out/. A page row's truth is what the last picture showing it away from the
bars says, so a row with an animation counts as wrong in every version. It prints the 8x8 blocks that differ, in all and by 500 rows."""
import json, subprocess, sys, os
from pathlib import Path
import numpy as np
from PIL import Image
name, ver, every = sys.argv[1], sys.argv[2], int(sys.argv[3]); K = Path('keep'); pos = [round(v) for v in json.loads((K/f'{name}-pos.json').read_text())]; idx = list(range(0, len(pos), every))
CUT = 20
FW, FH = map(int, subprocess.run(['ffprobe','-v','error','-select_streams','v:0','-show_entries','stream=width,height','-of','csv=p=0',str(K/f'{name}.mkv')],capture_output=True,text=True).stdout.strip().split(',')[:2])
ff = subprocess.Popen(['ffmpeg','-v','error','-threads','1','-i',str(K/f'{name}.mkv'),'-f','rawvideo','-pix_fmt','rgb24','-'], stdout=subprocess.PIPE); at = [-1, None]
def load(i):
    while at[0] < i: at[1] = ff.stdout.read(FW*FH*3); at[0] += 1
    return np.frombuffer(at[1], np.uint8).reshape(FH, FW, 3)
a0 = load(0); H, W = a0.shape[0], a0.shape[1]-CUT; out = f'out/{name}-{ver}-{every}.ppm'; p = subprocess.Popen(['./play-'+ver, '-', str(W), str(H), out], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
HEAD, FOOT = 140, 120                          # rows of the window that may hold bars: no truth from there
truth = np.zeros((pos[idx[-1]]+H, W, 3), np.uint8); have = np.zeros(len(truth), bool)
for i in idx:
    a = load(i)[:, :W]; b = np.full((H, W, 4), 255, np.uint8); b[..., :3] = a[..., ::-1]; p.stdin.write(b.tobytes())
    lo = 0 if i == 0 else HEAD; hi = H if i == idx[-1] else H-FOOT; truth[pos[i]+lo:pos[i]+hi] = a[lo:hi]; have[pos[i]+lo:pos[i]+hi] = True
p.stdin.close(); said = p.stdout.read().decode().strip(); got = np.asarray(Image.open(out).convert('RGB')); n = min(len(got), len(truth))//8*8; w = W//8*8
bad = (np.abs(got[:n, :w].astype(np.int16)-truth[:n, :w]).max(2) > 40).reshape(n//8, 8, w//8, 8).mean((1, 3)) > .25
Image.fromarray(truth).save(f'out/{name}-truth.ppm') if not Path(f'out/{name}-truth.ppm').exists() else None
print(f'{name} {ver} every {every}: {said} | bad blocks {int(bad.sum())} |', ' '.join(str(int(bad[k:k+62].sum())) for k in range(0, len(bad), 62)))
