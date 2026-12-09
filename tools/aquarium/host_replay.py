import json
from pathlib import Path
import subprocess
from .assets import decode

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
