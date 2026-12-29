"""Build utilities. No serial port code, no download manager."""
import os
import json
import hashlib
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CFLAGS = ['-mcpu=cortex-m3', '-mthumb', '-mfloat-abi=soft', '-fshort-enums',
          '-ffunction-sections', '-fdata-sections', '-Os', '-std=gnu99']

def need(cond, why):
    if not cond:
        raise ValueError(why)

def sha(data):
    return hashlib.sha256(data).hexdigest()

def run(cmd, **kw):
    p = subprocess.run([str(i) for i in cmd], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       encoding='utf-8', errors='replace', **kw)
    if p.returncode:
        raise RuntimeError(f"{cmd[0]} failed with {p.returncode}\n{p.stdout[-4800:]}")
    return p.stdout

class Arm:
    def __init__(self, bindir=None):
        self.bin = bindir or os.getenv('ARM_BIN')
    def __call__(self, tool, *args, **kw):
        prog = 'arm-none-eabi-' + tool
        if self.bin:
            prog = Path(self.bin).resolve() / prog
        return run([prog, *args], **kw)
    def symbols(self, path):
        result = {}
        for line in self('nm','--defined-only','-S',path).splitlines():
            part = line.split()
            if len(part) == 4:
                result[part[-1]] = (int(part[0],16),int(part[1],16))
        return result

def dump(path, obj):
    Path(path).write_text(json.dumps(obj,indent=2,ensure_ascii=False,sort_keys=True)+'\n',encoding='utf8')
