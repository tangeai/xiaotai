"""Normal builds remain link-only. Explicit packaging enumerates BR28 itself.
An offline snapshot is sufficient; never ask for a human confirmation token.
"""
from pathlib import Path
import os,subprocess,sys
from br28_offline_gate import collect

args=sys.argv[1:]
explicit='--offline-package' in args
if explicit:args.remove('--offline-package')
if not explicit and os.environ.get('BR28_OFFLINE_PACK_ACK')!='USB_DISCONNECTED':
    sys.exit('B1: link complete; packaging disabled. Explicit offline packaging automatically checks BR28 presence.')
evidence=Path(os.environ.get('BR28_ENUMERATION_EVIDENCE',str(Path(__file__).resolve().parent.parent/'build/offline-pack-enumeration.json')))
try:collect(evidence)
except Exception as exc:sys.exit('B1: '+str(exc))
print('B1: PnP/disk/COM snapshot is offline; packaging without operator confirmation.',flush=True)
sys.exit(subprocess.run(['cmd.exe','/d','/c',r'byletools\download_byle.bat',*args]).returncode)
