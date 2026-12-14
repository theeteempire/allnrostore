#!/usr/bin/env python3
"""allnrostore-bridge: a local browser UI that moves files over USB.

The browser talks to 127.0.0.1:8099; the bridge talks to the console through
the already-tested Turbo client (USB, ~195 MiB/s), so no Wi-Fi is involved.

Usage:  python bridge.py [--port 8099] [--open]
"""
import argparse
import html
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs, quote

HERE = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable or "python"


def client_dir():
    for cand in (os.path.join(HERE, "..", "turbo-client"),
                 os.path.join(HERE, "turbo-client"),
                 os.path.join(HERE, "..", "..", "turbo-client")):
        p = os.path.abspath(cand)
        if os.path.isfile(os.path.join(p, "turbo_client.py")):
            return p
    return None


CLIENT = client_dir()
STATE = {"busy": False, "what": "", "started": 0.0, "done": 0, "total": 0,
         "speed": 0.0, "error": "", "last": ""}


def run_client(args, timeout=3600):
    """Runs turbo_client.py and returns (rc, stdout+stderr)."""
    if not CLIENT:
        return 1, "turbo client not found next to bridge.py"
    cmd = [PY, os.path.join(CLIENT, "turbo_client.py")] + args
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout,
                       cwd=CLIENT)
    return p.returncode, (p.stdout or "") + (p.stderr or "")


def esc(s):
    return html.escape(str(s))


PAGE = """<!doctype html><meta charset=utf-8><title>All NRO Store - USB bridge</title>
<style>
body{font-family:system-ui,Segoe UI,sans-serif;background:#12151c;color:#e6e9ef;margin:0;padding:24px}
h1{font-size:20px;margin:0 0 4px} .sub{color:#8b93a7;font-size:13px;margin-bottom:18px}
.drop{border:2px dashed #3a4357;border-radius:14px;padding:34px;text-align:center;color:#9aa3b8;background:#171b24}
.drop.on{border-color:#4da3ff;color:#cfe3ff;background:#182233}
.row{display:flex;gap:10px;align-items:center;margin-top:14px;flex-wrap:wrap}
input[type=text]{flex:1;min-width:260px;background:#0e1116;border:1px solid #2b3344;color:#e6e9ef;border-radius:8px;padding:9px 11px}
button{background:#2d6cdf;border:0;color:#fff;border-radius:8px;padding:9px 14px;cursor:pointer}
button.ghost{background:#232a38}
.bar{height:10px;background:#1d2330;border-radius:6px;overflow:hidden;margin-top:12px}
.bar i{display:block;height:100%;background:#3ba55d;width:0%}
pre{background:#0e1116;border:1px solid #232a38;border-radius:8px;padding:12px;max-height:220px;overflow:auto;font-size:12px;white-space:pre-wrap}
.ok{color:#3ba55d}.err{color:#f06a6a}
</style>
<h1>All NRO Store — USB bridge</h1>
<div class=sub>Files go through the USB cable (Turbo, ~195&nbsp;MiB/s). No Wi-Fi.</div>

<div id=drop class=drop>Drop files here, or <b>click to choose</b><input id=file type=file multiple hidden></div>
<div class=row>
  <input id=dest type=text value="/roms/nups" placeholder="destination folder on the SD card">
  <button onclick="document.getElementById('file').click()">Upload</button>
</div>
<div class=bar><i id=bar></i></div>
<div id=stat class=sub style="margin-top:8px">idle</div>

<div class=row>
  <input id=src type=text value="/" placeholder="path on the SD card">
  <button class=ghost onclick="ls()">List</button>
  <button class=ghost onclick="download()">Download</button>
</div>
<pre id=out>ready</pre>

<script>
const $=id=>document.getElementById(id);
const drop=$('drop'), file=$('file');
drop.onclick=()=>file.click();
drop.ondragover=e=>{e.preventDefault();drop.classList.add('on')};
drop.ondragleave=()=>drop.classList.remove('on');
drop.ondrop=e=>{e.preventDefault();drop.classList.remove('on');upload(e.dataTransfer.files)};
file.onchange=()=>upload(file.files);

async function upload(files){
  if(!files.length) return;
  const dest=($('dest').value||'/').replace(/\\/+$/,'');
  for(const f of files){
    $('stat').textContent='uploading '+f.name+' ...'; $('bar').style.width='0%';
    const t0=Date.now();
    // uploads stream to the bridge, which writes through USB
    const r=await fetch('/api/upload?name='+encodeURIComponent(f.name)+'&dest='+encodeURIComponent(dest),
                        {method:'POST',body:f});
    const j=await r.json();
    $('bar').style.width='100%';
    $('stat').innerHTML = j.ok ? '<span class=ok>done</span> '+f.name+' in '+((Date.now()-t0)/1000).toFixed(1)+'s — '+j.detail
                               : '<span class=err>failed</span> '+(j.error||'');
    $('out').textContent += '\\n'+(j.detail||j.error||'');
  }
}

async function ls(){
  const p=$('src').value||'/';
  const r=await fetch('/api/ls?path='+encodeURIComponent(p));
  const j=await r.json();
  $('out').textContent = j.ok ? j.detail : ('error: '+j.error);
}
async function download(){
  const p=$('src').value;
  if(!p){return}
  $('stat').textContent='downloading '+p+' ...';
  const r=await fetch('/api/download?path='+encodeURIComponent(p));
  const j=await r.json();
  if(!j.ok){$('stat').innerHTML='<span class=err>failed</span> '+j.error;return}
  $('stat').textContent='ready — open the saved file';
  window.location='/api/file?token='+encodeURIComponent(j.token);
}
setInterval(async()=>{ try{
  const r=await fetch('/api/state'); const s=await r.json();
  if(s.busy && s.total>0){ $('bar').style.width=Math.min(100,100*s.done/s.total)+'%';
    $('stat').textContent=s.what+'  '+(s.done/1048576).toFixed(1)+' / '+(s.total/1048576).toFixed(1)+' MiB  '+s.speed.toFixed(1)+' MiB/s'; }
}catch(e){} },800);
</script>"""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _json(self, obj, code=200):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        u = urlparse(self.path)
        q = parse_qs(u.query)
        if u.path in ("/", "/index.html"):
            body = PAGE.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if u.path == "/api/state":
            self._json(dict(STATE))
            return
        if u.path == "/api/ls":
            p = q.get("path", ["/"])[0]
            rc, out = run_client(["ls", p])
            tail = out.strip().splitlines()[-1] if out.strip() else ""
            self._json({"ok": rc == 0, "detail": tail, "error": out.strip()[-400:]})
            return
        if u.path == "/api/download":
            p = q.get("path", [""])[0]
            if not p:
                self._json({"ok": False, "error": "no path"}, 400)
                return
            tmpdir = tempfile.mkdtemp(prefix="nsbridge-")
            STATE.update(busy=True, what="downloading", started=time.time(), done=0, total=0, speed=0.0, error="")
            try:
                rc, out = run_client(["pull", p, tmpdir])
                if rc != 0:
                    STATE.update(busy=False, error=out.strip()[-400:])
                    self._json({"ok": False, "error": STATE["error"]})
                    return
                name = os.path.basename(p)
                token = os.path.join(tmpdir, name)
                TRANSFERS[token] = tmpdir
                STATE.update(busy=False, last=token)
                self._json({"ok": True, "token": token})
            except Exception as e:
                STATE.update(busy=False, error=str(e))
                self._json({"ok": False, "error": str(e)})
            return
        if u.path == "/api/file":
            tok = q.get("token", [""])[0]
            if tok not in TRANSFERS:
                self._json({"ok": False, "error": "unknown token"}, 404)
                return
            path = tok
            if not os.path.isfile(path):
                self._json({"ok": False, "error": "gone"}, 404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(os.path.getsize(path)))
            self.send_header("Content-Disposition", 'attachment; filename="%s"' % os.path.basename(path))
            self.end_headers()
            with open(path, "rb") as f:
                shutil.copyfileobj(f, self.wfile, 1 << 20)
            return
        self._json({"ok": False, "error": "not found"}, 404)

    def do_POST(self):
        u = urlparse(self.path)
        q = parse_qs(u.query)
        if u.path != "/api/upload":
            self._json({"ok": False, "error": "not found"}, 404)
            return
        name = q.get("name", [""])[0] or "upload.bin"
        dest = q.get("dest", ["/"])[0].rstrip("/") or "/"
        ln = self.headers.get("Content-Length")
        if not ln:
            self._json({"ok": False, "error": "length required"}, 411)
            return
        total = int(ln)
        tmp = os.path.join(tempfile.mkdtemp(prefix="nsbridge-up-"), name)
        got = 0
        STATE.update(busy=True, what="receiving " + name, started=time.time(),
                     done=0, total=total, speed=0.0, error="")
        try:
            with open(tmp, "wb") as f:
                while got < total:
                    chunk = self.rfile.read(min(1 << 20, total - got))
                    if not chunk:
                        break
                    f.write(chunk)
                    got += len(chunk)
                    el = max(1e-6, time.time() - STATE["started"])
                    STATE.update(done=got, speed=(got / 1048576.0) / el)
            if got != total:
                STATE.update(busy=False, error="short read")
                self._json({"ok": False, "error": "short read"})
                return
            remote = dest + "/" + name
            STATE.update(what="writing " + name + " over USB")
            rc, out = run_client(["push", tmp, remote])
            STATE.update(busy=False)
            if rc == 0:
                self._json({"ok": True, "detail": "%d MiB -> %s" % (total // 1048576, remote)})
            else:
                self._json({"ok": False, "error": out.strip()[-500:]})
        except Exception as e:
            STATE.update(busy=False, error=str(e))
            self._json({"ok": False, "error": str(e)})
        finally:
            try:
                os.remove(tmp)
            except OSError:
                pass


TRANSFERS = {}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8099)
    ap.add_argument("--open", action="store_true")
    args = ap.parse_args()
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    url = "http://127.0.0.1:%d" % args.port
    print("bridge ready: " + url)
    if not CLIENT:
        print("warning: turbo_client.py not found; put it in ../turbo-client")
    if args.open:
        threading.Timer(0.6, lambda: webbrowser.open(url)).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
