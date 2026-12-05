#!/usr/bin/env python3
"""Embed only the reviewed user-supplied v9.3 model; fail closed on replacement."""
import hashlib,pathlib,sys
source=pathlib.Path(sys.argv[1]);dest=pathlib.Path(sys.argv[2])
data=source.read_bytes()
if len(data)!=67336 or hashlib.sha256(data).hexdigest()!='1dcfe29a10733ec272854bfbafb8a231f10bf3b0399cf6192cc08b38006fac78':
    raise SystemExit('KWS model hash does not match reviewed v9.3')
dest.parent.mkdir(parents=True,exist_ok=True)
content='// Generated from reviewed nihaoxiaotai v9.3. Do not edit.\n'
content+='alignas(16) static const unsigned char kKwsModelData[] = {\n'
content+=''.join('  '+','.join(str(v) for v in data[i:i+24])+',\n' for i in range(0,len(data),24))
content+='};\n'
dest.write_text(content,encoding='ascii')
