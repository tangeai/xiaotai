import argparse
from contextlib import ExitStack
from http.server import BaseHTTPRequestHandler, HTTPServer
from ipaddress import IPv4Address, IPv4Network
import json
from pathlib import Path
import subprocess
import tempfile
from .assets import MAX_JSON, basic, decode, encode, load_json, parse_json

ROOT=Path(__file__).resolve().parents[2]

def compile_demo(output):
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT/'product/include'),
                    str(ROOT/'product/src/xiaotai_aquarium.c'),str(Path(__file__).with_name('native_demo.c')),
                    '-o',str(output)],check=True)

def render(node):
    """Render the same normalized view on any SVG viewport; never evaluates scene data."""
    scene=decode(bytes.fromhex(node['sceneHex']))
    parts=[f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1000 600" role="img" aria-label="鱼缸">',
           f'<rect width="1000" height="600" fill="#{scene["background"]:06x}"/>']
    for e in scene['elements']:
        x,y,w,h=[e[k]/65535*s for k,s in [('x',1000),('y',600),('w',1000),('h',600)]]
        color=f'#{e["color"]:06x}'
        if e['kind'] in ('ellipse','rock'):
            parts.append(f'<ellipse cx="{x+w/2:.2f}" cy="{y+h/2:.2f}" rx="{w/2:.2f}" ry="{h/2:.2f}" fill="{color}"/>')
        elif e['kind']=='seaweed':
            for dx in (0,w/3,w*2/3):
                parts.append(f'<path d="M{x+dx:.2f},{y+h:.2f} Q{x+dx+w/3:.2f},{y+h/2:.2f} {x+dx:.2f},{y:.2f}" stroke="{color}" stroke-width="12" fill="none"/>')
        else: parts.append(f'<rect x="{x:.2f}" y="{y:.2f}" width="{w:.2f}" height="{h:.2f}" fill="{color}"/>')
    fish=[scene['fish']]
    if node['fishCount']==2: fish.append(dict(color=node['guestColor'],outline=node['guestOutline']))
    for i,f in enumerate(fish):
        x=node['positions'][i*2]/65535*1000;y=node['positions'][i*2+1]/65535*600
        points=' '.join(f'{px/65535*120-60:.2f},{py/65535*70-35:.2f}' for px,py in f['outline'])
        parts.append(f'<g transform="translate({x:.2f} {y:.2f})"><polygon points="{points}" fill="#{f["color"]:06x}"/>'
                     f'<circle cx="34" cy="-5" r="4" fill="#12253c"/><text y="-52" text-anchor="middle" fill="white" font-size="26">{"主人" if i==0 else "客人"}</text></g>')
    parts.append('</svg>')
    return ''.join(parts)

class NativeDemo:
    def __init__(self, directory, scenes=None):
        binary=Path(directory)/'aquarium-native';compile_demo(binary)
        command=[str(binary)]
        if scenes: command.extend(map(str,scenes))
        self.proc=subprocess.Popen(command,stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True,bufsize=1)
    def action(self, action):
        if action not in {'request','accept','reject','return','delete','drop','feed','host-mic','guest-mic','tick','status'}:
            raise ValueError('unsupported local action')
        self.proc.stdin.write(action+'\n');self.proc.stdin.flush()
        line=self.proc.stdout.readline()
        if not line: raise RuntimeError('native simulator exited')
        state=json.loads(line)
        for n in state['nodes']: n['svg']=render(n)
        return state
    def close(self):
        self.proc.stdin.close();self.proc.wait(timeout=5);self.proc.stdout.close()

def serve(port, scenes=None, *, author_host=None):
    host=author_host or '127.0.0.1'
    with ExitStack() as resources:
        demo=None
        if author_host is None:
            directory=resources.enter_context(tempfile.TemporaryDirectory(prefix='aquarium-local-'))
            demo=NativeDemo(directory, scenes)
            resources.callback(demo.close)
        class Handler(BaseHTTPRequestHandler):
            timeout=5

            def log_message(self,*args): pass
            def reply(self,status,data,mime):
                self.send_response(status);self.send_header('Content-Type',mime)
                self.send_header('X-Content-Type-Options','nosniff');self.end_headers();self.wfile.write(data)
            def do_GET(self):
                if self.path=='/' and demo is not None: self.reply(200,Path(__file__).with_name('preview.html').read_bytes(),'text/html; charset=utf-8')
                elif self.path=='/state' and demo is not None: self.reply(200,json.dumps(demo.action('tick')).encode(),'application/json')
                elif self.path=='/author':
                    self.reply(200,Path(__file__).with_name('author.html').read_bytes(),'text/html; charset=utf-8')
                elif self.path=='/author/template':
                    self.reply(200,json.dumps(basic()).encode(),'application/json')
                else: self.reply(404,b'not found','text/plain')
            def do_POST(self):
                if self.path=='/action' and demo is None:
                    self.reply(404,b'not found','text/plain');return
                if self.path not in ('/action','/author/validate') or self.headers.get('Content-Type')!='application/json':
                    self.reply(400,b'invalid request','text/plain');return
                actual_port=self.server.server_port
                origins={None,f'http://{host}:{actual_port}'}
                if author_host is None: origins.add(f'http://localhost:{actual_port}')
                if self.headers.get('Origin') not in origins:
                    self.reply(403,b'origin rejected','text/plain');return
                if self.path=='/author/validate':
                    try:
                        n=int(self.headers.get('Content-Length','0'))
                        if not 0<n<=MAX_JSON: raise ValueError('场景文件须为 1 到 16384 字节。')
                        scene=parse_json(self.rfile.read(n))
                    except ValueError as error:
                        self.reply(400,str(error).encode(),'text/plain; charset=utf-8');return
                    self.reply(200,json.dumps(scene).encode(),'application/json');return
                try:
                    n=int(self.headers.get('Content-Length','0'))
                    if not 0<n<=128: raise ValueError('length')
                    body=json.loads(self.rfile.read(n));state=demo.action(body['action'])
                except (ValueError,KeyError,TypeError): self.reply(400,b'invalid action','text/plain');return
                self.reply(200,json.dumps(state).encode(),'application/json')
        server=resources.enter_context(HTTPServer((host,port),Handler))
        if demo is None:
            print(f'Aquarium asset editor: http://{host}:{server.server_port}/author',flush=True)
        else:
            print(f'Local C-core simulation only (no real RTC/audio): http://{host}:{server.server_port}',flush=True)
        try: server.serve_forever()
        except KeyboardInterrupt: pass

def main():
    parser=argparse.ArgumentParser(description='Local aquarium data interchange and actual C-core simulation')
    sub=parser.add_subparsers(dest='cmd',required=True)
    init=sub.add_parser('init');init.add_argument('output');init.add_argument('--fish-id',default='local-fish')
    for name in ('import','export'):
        p=sub.add_parser(name);p.add_argument('input');p.add_argument('--output',required=True)
    sim=sub.add_parser('simulate');sim.add_argument('--port',type=int,default=8765)
    sim.add_argument('--host-scene');sim.add_argument('--guest-scene')
    author=sub.add_parser('author',help='serve only the asset editor on one private IPv4 address')
    author.add_argument('--host',type=IPv4Address,default=IPv4Address('127.0.0.1'))
    author.add_argument('--port',type=int,default=8767)
    args=parser.parse_args()
    try:
        if args.cmd=='init': result=json.dumps(basic(args.fish_id),ensure_ascii=False,indent=2).encode()+b'\n'
        elif args.cmd=='import': result=encode(load_json(args.input))
        elif args.cmd=='export':
            p=Path(args.input)
            if p.stat().st_size>338: raise ValueError('AQS1 too large')
            with p.open('rb') as stream: raw=stream.read(339)
            result=json.dumps(decode(raw),ensure_ascii=False,indent=2).encode()+b'\n'
        elif args.cmd=='author':
            private_networks=('10.0.0.0/8','172.16.0.0/12','192.168.0.0/16')
            if not args.host.is_loopback and not any(args.host in IPv4Network(network) for network in private_networks):
                raise ValueError('choose a loopback address or a private LAN IPv4 address')
            serve(args.port,author_host=str(args.host));return
        else:
            if bool(args.host_scene)!=bool(args.guest_scene): raise ValueError('provide both scene files or neither')
            serve(args.port,[args.host_scene,args.guest_scene] if args.host_scene else None);return
        output=Path(args.output)
        if output.exists(): raise ValueError('output exists; choose a new path')
        with output.open('xb') as stream: stream.write(result)
    except (ValueError,OSError,UnicodeError) as error: parser.exit(2,str(error)+'\n')
