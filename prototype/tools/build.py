import base64, json, os, sys
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
meta = [
  ("sung_coventry", "Sung · Coventry Carol", "LibriVox Christmas Carol Collection 2006 — public domain"),
  ("sung_manger", "Sung · Away in a Manger", "LibriVox Christmas Carol Collection 2006 — public domain"),
  ("spoken_schiller", "Spoken · The Power of Song", "Schiller, read for LibriVox — public domain"),
  ("ambient_drone", "Ambient · shifting drone", "'+frame+' via Freesound #850524 — CC0"),
  ("ambient_birds", "Ambient · birds after rain", "Bird Radio, archive.org — CC0"),
  ("pad_dm9", "Pad · Dm9 (Zorp)", "generated for Zorp — no rights reserved"),
  ("track_1925", "Track · Let It Rain, Let It Pour (1925)", "Meyer Davis Orchestra, 1925 — public domain (US)"),
  ("drums_loop96", "Drums · loop 96 BPM (Zorp)", "generated for Zorp — no rights reserved"),
]
samples = []
for sid, name, credit in meta:
    b = open(os.path.join(root, "samples", sid + ".mp3"), "rb").read()
    samples.append({"id": sid, "name": name, "credit": credit, "b64": base64.b64encode(b).decode()})
html = open(os.path.join(root, "src", "ui.html")).read()
engine = open(os.path.join(root, "src", "engine.js")).read()
assert "</script" not in engine
html = html.replace("/*__ENGINE__*/", engine).replace("/*__SAMPLES__*/", json.dumps(samples))
os.makedirs(os.path.join(root, "dist"), exist_ok=True)
out = os.path.join(root, "dist", "index.html")
open(out, "w").write(html)
print(out, round(len(html) / 1e6, 2), "MB")

# plugin copy: pure ASCII (some web views ignore <meta charset> on pages served from memory)
import re
def _js(m):
    o = ord(m.group(0))
    if o > 0xFFFF:
        o -= 0x10000; return '\\u%04x\\u%04x' % (0xD800 + (o >> 10), 0xDC00 + (o & 0x3FF))
    return '\\u%04x' % o
def _css(m): return '\\%06x' % ord(m.group(0))
def _html(m): return '&#x%x;' % ord(m.group(0))
NA = re.compile(r'[^\x00-\x7f]')
parts = re.split(r'(<script[^>]*>.*?</script>|<style[^>]*>.*?</style>)', html, flags=re.S)
asc = ''.join(NA.sub(_js, p) if p.startswith('<script') else NA.sub(_css, p) if p.startswith('<style') else NA.sub(_html, p) for p in parts)
assert all(ord(c) < 128 for c in asc)
out2 = os.path.join(root, "dist", "zorp_plugin.html")
open(out2, "w").write(asc)
print(out2, round(len(asc) / 1e6, 2), "MB (ascii)")
