"""Generate Zorp's own demo samples (drum loop + pad). Original, no third-party material."""
import numpy as np, subprocess, sys
SR = 44100
rng = np.random.default_rng(7)
out = sys.argv[1]

def wav_to_mp3(x, name, br):
    x = x / (np.max(np.abs(x)) + 1e-9) * 0.85
    pcm = (x * 32767).astype(np.int16)
    ch = 1 if pcm.ndim == 1 else pcm.shape[1]
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "s16le", "-ar", str(SR), "-ac", str(ch),
                    "-i", "-", "-b:a", br, f"{out}/{name}.mp3"], input=pcm.tobytes(), check=True)

def onepole_lp(x, fc):
    a = np.exp(-2*np.pi*fc/SR); y = np.zeros_like(x); s = 0.0
    for i in range(len(x)):
        s = (1-a)*x[i] + a*s; y[i] = s
    return y

# ---------- drum loop: 2 bars @ 96 BPM, light swing ----------
bpm = 96; beat = 60/bpm; n16 = beat/4; bars = 2
L = int(SR*beat*4*bars) + SR//2
loop = np.zeros((L, 2))
def place(sig, t, pan=0.0, g=1.0):
    i = int(t*SR); n = min(len(sig), L-i)
    loop[i:i+n, 0] += sig[:n]*g*np.sqrt(0.5*(1-pan)); loop[i:i+n, 1] += sig[:n]*g*np.sqrt(0.5*(1+pan))
def kick():
    t = np.arange(int(0.45*SR))/SR
    f = 48 + 110*np.exp(-t*28); ph = 2*np.pi*np.cumsum(f)/SR
    return np.sin(ph)*np.exp(-t*7) + 0.4*rng.standard_normal(len(t))*np.exp(-t*300)
def snare():
    t = np.arange(int(0.3*SR))/SR
    tone = np.sin(2*np.pi*190*t)*np.exp(-t*30)*0.6
    nz = rng.standard_normal(len(t)); nz = nz - onepole_lp(nz, 1200)
    return tone + nz*np.exp(-t*16)*0.7
def hat(open_=False):
    t = np.arange(int((0.25 if open_ else 0.06)*SR))/SR
    nz = rng.standard_normal(len(t)); nz = nz - onepole_lp(nz, 7000)
    return nz*np.exp(-t*(12 if open_ else 70))*0.35
K, S = kick(), snare()
for b in range(bars):
    for s in range(16):
        t = (b*16+s)*n16 + (0.018 if s % 2 else 0)  # swing
        if s in (0, 7, 10) or (b == 1 and s == 13): place(K, t, 0, 1.0)
        if s in (4, 12): place(S, t, 0.05, 0.9)
        if s == 15 and b == 1: place(S, t, 0.05, 0.35)
        if s % 2 == 0: place(hat(s == 14), t, 0.3, 0.8 if s % 4 == 0 else 0.55)
        else: place(hat(), t, 0.3, 0.25)
# tiny room
d = int(0.023*SR); loop[d:, 0] += loop[:-d, 1]*0.12; loop[d:, 1] += loop[:-d, 0]*0.12
wav_to_mp3(loop[:int(SR*beat*4*bars)], "drums_loop96", "128k")

# ---------- pad: Dm9 chord, detuned saws, slowly opening filter ----------
dur = 10.0; N = int(SR*dur); t = np.arange(N)/SR
notes = [50, 57, 62, 65, 69, 76]  # D3 A3 D4 F4 A4 E5
pad = np.zeros((N, 2))
for k, m in enumerate(notes):
    f0 = 440*2**((m-69)/12)
    for v, det in enumerate((-0.11, 0.0, 0.13)):
        f = f0*2**(det/12)
        ph = (2*np.pi*f*t + rng.uniform(0, 6.28)) / (2*np.pi)
        saw = np.zeros(N)
        for h in range(1, int(9000/f)):  # band-limited
            saw += np.sin(2*np.pi*h*ph)/h * (1/(1+(h*f/2200)**2))
        pan = ((v-1)*0.6 + (k-2.5)*0.08)
        pad[:, 0] += saw*np.sqrt(0.5*(1-pan)); pad[:, 1] += saw*np.sqrt(0.5*(1+pan))
env = np.minimum(1, t/2.5) * np.minimum(1, (dur-t)/1.5)
bright = 0.5 + 0.5*np.sin(2*np.pi*t/dur - np.pi/2)
for c in range(2):
    lo = onepole_lp(pad[:, c], 700)
    pad[:, c] = (lo*(1-bright*0.6) + pad[:, c]*bright*0.6) * env
wav_to_mp3(pad, "pad_dm9", "128k")
print("ok")
