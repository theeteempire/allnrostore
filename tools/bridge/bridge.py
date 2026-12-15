#!/usr/bin/env python3
"""All NRO Store V5 NEXUS Companion (PC bridge).

Modes:
- USB Turbo (preferred for large files, >4 GiB safe on Windows): uses local turbo_client.py over USB.
- Wi-Fi HTTP (7777): uses Switch transfer server API for browse/upload/download/hash verify.

Run:
  python bridge.py --open
  python bridge.py --mode wifi --switch http://192.168.x.x:7777 --open
"""
import argparse
import hashlib
import html
import json
import mimetypes
import os
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable or "python"
STATE = {"busy": False, "what": "", "started": 0.0, "done": 0, "total": 0,
         "speed": 0.0, "error": "", "last": "", "mode": "usb", "switch": ""}


def client_dir():
    for cand in (os.path.join(HERE, "..", "turbo-client"),
                 os.path.join(HERE, "turbo-client"),
                 os.path.join(HERE, "..", "..", "turbo-client")):
        p = os.path.abspath(cand)
        if os.path.isfile(os.path.join(p, "turbo_client.py")):
            return p
    return None

CLIENT = client_dir()

def run_client(args, timeout=7200):
    if not CLIENT:
        return 1, "turbo client not found next to bridge.py"
    cmd = [PY, os.path.join(CLIENT, "turbo_client.py")] + args
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, cwd=CLIENT)
    return p.returncode, (p.stdout or "") + (p.stderr or "")

def fmt_bytes(n):
    n=float(n)
    for u in ('B','KiB','MiB','GiB','TiB'):
        if n < 1024 or u=='TiB': return ('%.1f %s' % (n,u)) if u!='B' else ('%d B'%int(n))
        n/=1024
    return str(n)

def sha256_file(path):
    h=hashlib.sha256()
    with open(path,'rb') as f:
        for chunk in iter(lambda:f.read(1024*1024), b''):
            h.update(chunk)
    return h.hexdigest()

def http_json(url, method='GET', data=None, timeout=30):
    req = urllib.request.Request(url, data=data, method=method)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode('utf-8','replace'))

def http_download(url, dest, progress_cb=None, timeout=3600):
    req = urllib.request.Request(url)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        total = int(r.headers.get('Content-Length') or 0)
        done=0; t0=time.time(); last=t0
        with open(dest,'wb') as f:
            while True:
                b=r.read(1024*1024)
                if not b: break
                f.write(b); done+=len(b)
                now=time.time()
                if progress_cb and (now-last>0.2 or not b):
                    speed = done/max(0.001, now-t0)
                    progress_cb(done,total,speed)
                    last=now
    return done,total

def http_upload(url, src, progress_cb=None, timeout=3600):
    size=os.path.getsize(src)
    done=0; t0=time.time(); last=t0
    class _R:
        def __init__(self,f,total): self.f=f; self.total=total; self.len=total
        def read(self,n=-1):
            nonlocal done,last
            b=self.f.read(1024*256 if n<0 else n)
            if b:
                done+=len(b)
                now=time.time()
                if progress_cb and (now-last>0.2):
                    progress_cb(done,size,done/max(0.001,now-t0)); last=now
            return b
    with open(src,'rb') as f:
        req=urllib.request.Request(url, data=_R(f,size), method='PUT')
        req.add_header('Content-Length', str(size))
        req.add_header('Content-Type','application/octet-stream')
        with urllib.request.urlopen(req, timeout=timeout) as r:
            body=r.read().decode('utf-8','replace')
    if progress_cb: progress_cb(done,size,done/max(0.001,time.time()-t0))
    return body

PAGE = """<!doctype html><meta charset=utf-8>
<title>All NRO Store V5 NEXUS Companion</title>
<meta name="viewport" content="width=device-width,initial-scale=1">
<style>
:root{--bg:#0f131a;--panel:#171c26;--line:#2a3345;--text:#e8edf7;--muted:#95a2b8;--acc:#4da3ff;--ok:#3ecf8e;--warn:#ffbf47;--bad:#ff6b7a}
*{box-sizing:border-box} body{margin:0;font-family:system-ui,Segoe UI,Arial,sans-serif;background:linear-gradient(180deg,#0d1118,#121826);color:var(--text)}
.wrap{max-width:1100px;margin:0 auto;padding:24px}
h1{margin:0 0 6px;font-size:28px} .sub{color:var(--muted);margin-bottom:18px}
.grid{display:grid;grid-template-columns:1.2fr .8fr;gap:16px} @media(max-width:900px){.grid{grid-template-columns:1fr}}
.card{background:rgba(23,28,38,.92);border:1px solid var(--line);border-radius:16px;padding:16px;box-shadow:0 10px 30px rgba(0,0,0,.2)}
.row{display:flex;gap:10px;align-items:center;flex-wrap:wrap}
input,select{background:#0f141d;color:var(--text);border:1px solid #334055;border-radius:10px;padding:10px 12px}
input[type=text]{flex:1;min-width:220px}
button{background:var(--acc);color:white;border:0;border-radius:10px;padding:10px 14px;cursor:pointer;font-weight:600}
button.ghost{background:#243044;color:var(--text)} button.warn{background:#6b4b12}
.drop{margin-top:12px;border:2px dashed #41506a;border-radius:14px;padding:26px;text-align:center;color:var(--muted);background:#121824}
.drop.on{border-color:var(--acc);color:#dcebff;background:#152033}
.bar{height:12px;background:#0f141d;border:1px solid #2d3547;border-radius:999px;overflow:hidden;margin-top:12px}
.bar>i{display:block;height:100%;width:0;background:linear-gradient(90deg,#2f8cff,#46d3a2)}
.mono{font-family:Consolas,ui-monospace,monospace;font-size:12px;white-space:pre-wrap;word-break:break-word}
.small{font-size:12px;color:var(--muted)} .ok{color:var(--ok)} .bad{color:var(--bad)} .warnc{color:var(--warn)}
.list{max-height:320px;overflow:auto;border:1px solid #2b3447;border-radius:10px}
.item{padding:9px 10px;border-bottom:1px solid #232b3a;display:flex;justify-content:space-between;gap:10px}
.item:last-child{border-bottom:0} .name{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.pill{display:inline-block;padding:4px 9px;border-radius:999px;background:#1a2332;border:1px solid #334055;color:#c8d7ee;font-size:12px}
</style>
<div class="wrap">
  <h1>All NRO Store V5 <span style="color:#7fd0ff">NEXUS</span> Companion</h1>
  <div class="sub">???? ??? ????? ?????. ??????? &gt;4GiB ??? Windows ?????? <b>USB Turbo</b> (??? Explorer MTP). Wi?Fi 7777 ???? ????? ????? ??????.</div>
  <div class="grid">
    <div class="card">
      <div class="row">
        <label class="small">Mode</label>
        <select id="mode"><option value="usb">USB Turbo (recommended)</option><option value="wifi">Wi?Fi HTTP (7777)</option></select>
        <label class="small">Switch URL</label>
        <input id="switch" type="text" value="http://__SWITCH__" placeholder="http://192.168.x.x:7777">
        <button class="ghost" onclick="probe()">Probe</button>
      </div>
      <div class="row" style="margin-top:10px">
        <label class="small">Remote path</label>
        <input id="remote" type="text" value="/switch/">
        <button class="ghost" onclick="listDir()">List</button>
      </div>
      <div id="drop" class="drop"><b>???? ????? ???</b> ?? ???? ????? ??????? ??? ?????? ??????.<div class="small" style="margin-top:8px">USB Turbo = ?????? ??????? ??????? ????. Wi?Fi = ?????? /api/create + /ul?offset=.</div></div>
      <div class="row" style="margin-top:10px">
        <input id="file" type="file">
        <button onclick="upload()">Send to Switch</button>
        <button class="ghost" onclick="download()">Download from Switch</button>
      </div>
      <div class="bar"><i id="bar"></i></div>
      <div id="stat" class="small" style="margin-top:8px">????.</div>
      <div id="log" class="mono small" style="margin-top:10px"></div>
    </div>
    <div class="card">
      <div class="row" style="justify-content:space-between">
        <div><span class="pill">Capabilities</span></div>
        <div id="capsState" class="small">??? ?????</div>
      </div>
      <div id="caps" class="mono small" style="margin-top:10px;color:#c9d5ea">???? Probe ???? /api/capabilities.</div>
      <hr style="border:0;border-top:1px solid #2a3345;margin:14px 0">
      <div class="small"><b>????? V5</b></div>
      <ul class="small">
        <li>Windows Explorer MTP ?? ???? ??????? &gt;4GiB (??? ??????). ?????? USB Turbo.</li>
        <li>??? ????? ???? ?????? ?? SHA-256 ??? <span class="mono">/api/hash?path=...</span>.</li>
        <li>Wi?Fi ?USB ?????? ???? ?? NEXUS (??? ???? ??????).</li>
      </ul>
      <div class="small">Remote files</div>
      <div id="list" class="list" style="margin-top:8px"></div>
    </div>
  </div>
</div>
<script>
const $=id=>document.getElementById(id);
function log(m){ $('log').textContent = (m+"\\n"+$('log').textContent).slice(0,4000); }
function setStat(m,cls=''){ const e=$('stat'); e.className='small '+cls; e.textContent=m; }
function mode(){ return $('mode').value; }
function switchUrl(){ let v=$('switch').value; while(v.endsWith('/')) v=v.slice(0,-1); return v; }
async function probe(){
  try{
    const r=await fetch('/api/probe?mode='+encodeURIComponent(mode())+'&switch='+encodeURIComponent(switchUrl()));
    const j=await r.json();
    $('caps').textContent = JSON.stringify(j,null,2);
    $('capsState').innerHTML = j.ok?'<span class="ok">????</span>':'<span class="bad">??? ????</span>';
    log((j.ok?'OK ':'ERR ')+ (j.mode||mode()) + ' ' + (j.error||j.name||''));
  }catch(e){ $('capsState').innerHTML='<span class="bad">???</span>'; log(String(e)); }
}
async function listDir(){
  try{
    const p=$('remote').value||'/';
    const r=await fetch('/api/list?mode='+encodeURIComponent(mode())+'&switch='+encodeURIComponent(switchUrl())+'&path='+encodeURIComponent(p));
    const j=await r.json();
    const box=$('list'); box.innerHTML='';
    if(!j.ok){ box.innerHTML='<div class="item"><span class="bad">'+(j.error||'error')+'</span></div>'; return; }
    (j.items||[]).forEach(it=>{
      const d=document.createElement('div'); d.className='item';
      const n=document.createElement('div'); n.className='name'; n.textContent=(it.dir?'?? ':'?? ')+it.name; n.title=it.path||it.name;
      n.onclick=()=>{ if(it.dir){ $('remote').value = (p.endsWith('/')?p:p+'/')+it.name+'/'; listDir(); } else { $('remote').value = (p.endsWith('/')?p:p+'/')+it.name; } };
      const m=document.createElement('div'); m.className='small'; m.textContent=it.dir?'':(it.size||'');
      d.appendChild(n); d.appendChild(m); box.appendChild(d);
    });
  }catch(e){ log(String(e)); }
}
async function upload(){
  const f=$('file').files[0]; if(!f){ setStat('???? ????? ?????','warnc'); return; }
  const fd=new FormData(); fd.append('file',f); fd.append('remote',$('remote').value); fd.append('mode',mode()); fd.append('switch',switchUrl());
  setStat('???? ???????: '+f.name); $('bar').style.width='0%';
  const r=await fetch('/api/upload',{method:'POST',body:fd});
  const j=await r.json();
  if(j.ok){ $('bar').style.width='100%'; setStat('?? ??????? ? '+(j.detail||'')+' '+(j.sha256?'SHA256='+j.sha256.slice(0,12)+'?':''),'ok'); }
  else { setStat('???: '+(j.error||'error'),'bad'); }
  log(JSON.stringify(j)); listDir();
}
async function download(){
  const remote=$('remote').value; if(!remote || remote.endsWith('/')){ setStat('??? ????? ?????? ???????','warnc'); return; }
  setStat('???? ????? '+remote+' ...');
  const r=await fetch('/api/download?mode='+encodeURIComponent(mode())+'&switch='+encodeURIComponent(switchUrl())+'&path='+encodeURIComponent(remote));
  const j=await r.json();
  if(!j.ok){ setStat('??? ???????: '+(j.error||''),'bad'); log(JSON.stringify(j)); return; }
  $('bar').style.width='100%'; setStat('???? ????? ? '+(j.detail||''),'ok');
  window.location='/api/file?token='+encodeURIComponent(j.token);
}
const drop=$('drop');
drop.ondragover=e=>{e.preventDefault(); drop.classList.add('on');};
drop.ondragleave=()=>drop.classList.remove('on');
drop.ondrop=e=>{e.preventDefault(); drop.classList.remove('on'); if(e.dataTransfer.files.length){ $('file').files=e.dataTransfer.files; upload(); }};
setInterval(async()=>{ try{ const r=await fetch('/api/state'); const s=await r.json(); if(s.busy&&s.total>0){ $('bar').style.width=Math.min(100,(100*s.done/s.total))+'%'; setStat((s.what||'')+'  '+(s.done/1048576).toFixed(1)+' / '+(s.total/1048576).toFixed(1)+' MiB  '+(s.speed/1048576).toFixed(1)+' MiB/s'); } }catch(e){} }, 800);
probe();
</script>
"""

class Handler(BaseHTTPRequestHandler):
    server_version = "NexusCompanion/5.0"
    def log_message(self, *a): pass
    def _send(self, code, body, ctype='application/json'):
        b = body if isinstance(body,(bytes,bytearray)) else body.encode('utf-8')
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(b)))
        self.send_header('Cache-Control','no-store')
        self.end_headers()
        self.wfile.write(b)
    def _json(self, obj, code=200): self._send(code, json.dumps(obj, ensure_ascii=False), 'application/json; charset=utf-8')
    def _read_body(self):
        n=int(self.headers.get('Content-Length') or 0)
        return self.rfile.read(n) if n>0 else b''

    def do_GET(self):
        u=urllib.parse.urlparse(self.path)
        q=urllib.parse.parse_qs(u.query)
        if u.path == '/':
            page = PAGE.replace('__SWITCH__', self.server.switch_url)
            return self._send(200, page, 'text/html; charset=utf-8')
        if u.path == '/api/state':
            return self._json(STATE)
        if u.path == '/api/probe':
            mode=(q.get('mode',['usb'])[0] or 'usb').lower()
            sw=(q.get('switch',[self.server.switch_url])[0] or '').rstrip('/')
            if mode=='wifi':
                try:
                    caps=http_json(sw+'/api/capabilities', timeout=5)
                    st=http_json(sw+'/api/status', timeout=5)
                    return self._json({'ok':True,'mode':'wifi','switch':sw,'capabilities':caps,'status':st,'name':st.get('name')})
                except Exception as e:
                    return self._json({'ok':False,'mode':'wifi','switch':sw,'error':str(e)})
            # usb
            rc,out = run_client(['info'], timeout=30)
            return self._json({'ok': rc==0, 'mode':'usb', 'output': out.strip()[-2000:], 'error': None if rc==0 else out.strip()[-500:]})
        if u.path == '/api/list':
            mode=(q.get('mode',['usb'])[0] or 'usb').lower()
            sw=(q.get('switch',[self.server.switch_url])[0] or '').rstrip('/')
            path=q.get('path',['/'])[0] or '/'
            if mode=='wifi':
                try:
                    j=http_json(sw+'/api/list?path='+urllib.parse.quote(path), timeout=20)
                    items=[]
                    for it in j.get('items',[]):
                        items.append({'name':it.get('name'), 'dir':bool(it.get('dir')), 'size':fmt_bytes(it.get('size',0)) if not it.get('dir') else '', 'path': (path.rstrip('/')+'/'+it.get('name')).replace('//','/')})
                    return self._json({'ok':True,'path':path,'items':items})
                except Exception as e:
                    return self._json({'ok':False,'error':str(e)})
            # usb: parse ls
            rp = path.lstrip('/')
            rc,out = run_client(['ls', rp], timeout=60)
            if rc!=0: return self._json({'ok':False,'error':out.strip()[-500:]})
            items=[]
            for line in out.splitlines():
                line=line.strip()
                if not line or line.startswith('Listing') or line.startswith('Error'): continue
                # turbo_client ls format may vary; keep best-effort
                if line.endswith('/'):
                    name=line[:-1]; items.append({'name':os.path.basename(name) or name,'dir':True,'size':'','path':'/'+name.strip('/')})
                else:
                    parts=line.split()
                    name=parts[-1] if parts else line
                    items.append({'name':os.path.basename(name),'dir':False,'size':'','path':'/'+name.lstrip('/')})
            return self._json({'ok':True,'path':path,'items':items,'raw':out[-1000:]})
        if u.path == '/api/download':
            mode=(q.get('mode',['usb'])[0] or 'usb').lower()
            sw=(q.get('switch',[self.server.switch_url])[0] or '').rstrip('/')
            path=q.get('path',[''])[0]
            if not path: return self._json({'ok':False,'error':'missing path'})
            name=os.path.basename(path.rstrip('/')) or 'download.bin'
            token=str(int(time.time()*1000))
            tmp=os.path.join(self.server.tmp_dir, token+'_'+name)
            STATE.update(busy=True,what='Downloading '+name,started=time.time(),done=0,total=0,speed=0,error='',last='')
            try:
                if mode=='wifi':
                    url=sw+'/dl'+('/' if not path.startswith('/') else '')+path.lstrip('/')
                    def prog(done,total,speed): STATE.update(done=done,total=total,speed=speed)
                    done,total=http_download(url,tmp,prog)
                    sha=sha256_file(tmp)
                    STATE.update(busy=False,done=done,total=total or done,last=name)
                    self.server.tokens[token]=tmp
                    return self._json({'ok':True,'token':token,'name':name,'detail':fmt_bytes(done),'sha256':sha})
                else:
                    rc,out=run_client(['pull', path.lstrip('/'), tmp], timeout=7200)
                    if rc!=0:
                        STATE.update(busy=False,error=out.strip()[-500:])
                        return self._json({'ok':False,'error':out.strip()[-800:]})
                    size=os.path.getsize(tmp) if os.path.exists(tmp) else 0
                    sha=sha256_file(tmp) if size else ''
                    STATE.update(busy=False,done=size,total=size,last=name)
                    self.server.tokens[token]=tmp
                    return self._json({'ok':True,'token':token,'name':name,'detail':fmt_bytes(size),'sha256':sha})
            except Exception as e:
                STATE.update(busy=False,error=str(e)); return self._json({'ok':False,'error':str(e)})
        if u.path == '/api/file':
            token=q.get('token',[''])[0]
            path=self.server.tokens.get(token)
            if not path or not os.path.isfile(path): return self._json({'ok':False,'error':'not found'},404)
            name=os.path.basename(path).split('_',1)[-1]
            data=open(path,'rb').read()
            self.send_response(200)
            self.send_header('Content-Type','application/octet-stream')
            self.send_header('Content-Disposition','attachment; filename="'+name.replace('"','')+'"')
            self.send_header('Content-Length',str(len(data)))
            self.end_headers(); self.wfile.write(data); return
        return self._json({'ok':False,'error':'not found'},404)

    def do_POST(self):
        u=urllib.parse.urlparse(self.path)
        if u.path != '/api/upload':
            return self._json({'ok':False,'error':'not found'},404)
        ctype=self.headers.get('Content-Type','')
        body=self._read_body()
        if 'multipart/form-data' not in ctype:
            return self._json({'ok':False,'error':'expected multipart form-data'})
        # minimal multipart parser
        import re
        m=re.search(r'boundary=(.+)', ctype)
        if not m: return self._json({'ok':False,'error':'missing boundary'})
        boundary=('--'+m.group(1).strip()).encode()
        parts=body.split(boundary)
        fields={}; filename='upload.bin'; filedata=b''
        for part in parts:
            if b'\r\n\r\n' not in part: continue
            head, data = part.split(b'\r\n\r\n',1)
            data=data.rstrip(b'\r\n').rstrip(b'--')
            head=head.decode('utf-8','ignore')
            name_m=re.search(r'name="([^"]+)"', head)
            fn_m=re.search(r'filename="([^"]*)"', head)
            if not name_m: continue
            key=name_m.group(1)
            if fn_m and fn_m.group(1):
                filename=os.path.basename(fn_m.group(1)); filedata=data
            else:
                fields[key]=data.decode('utf-8','ignore')
        mode=(fields.get('mode','usb') or 'usb').lower()
        sw=(fields.get('switch',self.server.switch_url) or self.server.switch_url).rstrip('/')
        remote=(fields.get('remote','/switch/') or '/switch/').strip()
        if remote.endswith('/') or remote=='':
            remote = remote.rstrip('/') + '/' + filename
        if not remote.startswith('/'): remote='/'+remote
        tmp=os.path.join(self.server.tmp_dir, 'up_'+filename)
        open(tmp,'wb').write(filedata)
        size=len(filedata)
        STATE.update(busy=True,what='Uploading '+filename,started=time.time(),done=0,total=size,speed=0,error='',last='')
        try:
            if mode=='wifi':
                # ensure parent dir exists (best effort)
                parent=os.path.dirname(remote)
                try: http_json(sw+'/api/mkdir?path='+urllib.parse.quote(parent), method='GET', timeout=10)
                except Exception: pass
                try: http_json(sw+'/api/create?path='+urllib.parse.quote(remote)+'&size='+str(size), method='GET', timeout=10)
                except Exception: pass
                session='nexus-'+str(int(time.time()*1000))
                # query existing size for resume
                offset=0
                try:
                    st=http_json(sw+'/api/stat?path='+urllib.parse.quote(remote), timeout=10)
                    if st.get('ok') and st.get('exists') and not st.get('dir'):
                        existing=int(st.get('size') or 0)
                        if 0 < existing <= size: offset=existing
                except Exception: pass
                sent=offset
                t0=time.time()
                with open(tmp,'rb') as f:
                    if offset: f.seek(offset)
                    while True:
                        chunk=f.read(4*1024*1024)
                        if not chunk: break
                        url=sw+'/ul'+remote+'?offset='+str(sent)+'&total='+str(size)+'&x='+session
                        req=urllib.request.Request(url,data=chunk,method='PUT')
                        req.add_header('Content-Type','application/octet-stream')
                        req.add_header('Content-Length',str(len(chunk)))
                        with urllib.request.urlopen(req,timeout=300) as r:
                            r.read()
                        sent += len(chunk)
                        STATE.update(done=sent,total=size,speed=sent/max(0.001,time.time()-t0))
                # verify hash when available
                sha_local=sha256_file(tmp)
                sha_remote=''
                try:
                    hj=http_json(sw+'/api/hash?path='+urllib.parse.quote(remote), timeout=120)
                    if hj.get('ok'): sha_remote=hj.get('sha256','')
                except Exception: pass
                ok = (not sha_remote) or (sha_remote.lower()==sha_local.lower())
                STATE.update(busy=False,done=sent,total=size,last=filename,error='' if ok else 'hash mismatch')
                try: os.remove(tmp)
                except Exception: pass
                detail=fmt_bytes(sent)+' -> '+remote + (' (resumed @'+fmt_bytes(offset)+')' if offset else '')
                return self._json({'ok':ok,'mode':'wifi','detail':detail,'sha256':sha_local,'remote_sha256':sha_remote,'offset_start':offset})
            else:
                rc,out=run_client(['push', tmp, remote.lstrip('/')], timeout=7200)
                STATE.update(busy=False,done=size,total=size,last=filename)
                os.remove(tmp)
                if rc!=0: return self._json({'ok':False,'mode':'usb','error':out.strip()[-800:]})
                return self._json({'ok':True,'mode':'usb','detail':fmt_bytes(size)+' -> '+remote,'output':out.strip()[-500:]})
        except Exception as e:
            STATE.update(busy=False,error=str(e))
            try: os.remove(tmp)
            except Exception: pass
            return self._json({'ok':False,'error':str(e)})

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--port', type=int, default=8099)
    ap.add_argument('--bind', default='127.0.0.1')
    ap.add_argument('--switch', default=os.environ.get('NEXUS_SWITCH_URL','http://192.168.1.1:7777'))
    ap.add_argument('--open', action='store_true')
    ap.add_argument('--mode', choices=['usb','wifi'], default='usb')
    args=ap.parse_args()
    srv=ThreadingHTTPServer((args.bind,args.port), Handler)
    srv.switch_url=args.switch
    srv.tmp_dir=os.path.join(os.environ.get('TEMP') or os.environ.get('TMP') or HERE, 'nexus-bridge')
    os.makedirs(srv.tmp_dir, exist_ok=True)
    srv.tokens={}
    url=f'http://{args.bind}:{args.port}'
    print('NEXUS V5 Companion ready: '+url)
    print('Mode default:', args.mode, ' Switch:', args.switch)
    if not CLIENT: print('Warning: turbo_client.py not found; USB mode unavailable until placed next to bridge.')
    if args.open:
        try: webbrowser.open(url)
        except Exception: pass
    srv.serve_forever()

if __name__=='__main__':
    main()
