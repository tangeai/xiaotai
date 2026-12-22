"""Read-only BR28 presence gate. Offline enumeration authorizes packaging.
No human confirmation flag; unknown/failed inventory is not absence.
"""
from pathlib import Path
import json,re,subprocess,datetime

QUERY=r'''
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[System.Text.UTF8Encoding]::new($false)
$p=@(Get-PnpDevice -PresentOnly -ErrorAction Stop)
$d=@(Get-CimInstance Win32_DiskDrive -ErrorAction Stop)
$c=@(Get-CimInstance Win32_SerialPort -ErrorAction Stop)
[pscustomobject]@{
 utc=(Get-Date).ToUniversalTime().ToString('o')
 pnp_count=$p.Count
 pnp=@($p | Select-Object Status,Class,FriendlyName,InstanceId)
 disks=@($d | Select-Object Caption,InterfaceType,PNPDeviceID)
 ports=@($c | Select-Object DeviceID,Name,PNPDeviceID)
} | ConvertTo-Json -Depth 7
'''

def evaluate(snapshot):
    assert snapshot.get('pnp_count',0)>0,'Empty/unverified PnP inventory'
    assert isinstance(snapshot.get('pnp'),list) and len(snapshot['pnp'])==snapshot['pnp_count']
    matches=[]
    for group in ['pnp','disks','ports']:
        assert isinstance(snapshot.get(group),list),group
        for row in snapshot[group]:
            if re.search(r'VID_4C4A|UBOOT|U-BOOT|BR28',' '.join(str(v) for v in row.values()),re.I):
                matches.append(dict(group=group,device=row))
    return dict(offline=not matches,blocking_devices=matches,
                rule='No present VID_4C4A device and no BR28/UBOOT disk or device')

def collect(path):
    path=Path(path);path.parent.mkdir(parents=True,exist_ok=True)
    p=subprocess.run(['powershell.exe','-NoProfile','-Command',QUERY],capture_output=True,text=True,encoding='utf8',errors='strict')
    if p.returncode:
        path.write_text(json.dumps(dict(offline=False,enumeration_failed=True,exit=p.returncode,error=p.stderr),indent=2)+'\n',encoding='utf8')
        raise RuntimeError('PnP/CIM enumeration failed; packaging refused')
    try:
        s=json.loads(p.stdout.lstrip('\ufeff'));s.update(evaluate(s))
    except Exception as exc:
        path.write_text(json.dumps(dict(offline=False,enumeration_failed=True,error=str(exc)),indent=2)+'\n',encoding='utf8')
        raise
    path.write_text(json.dumps(s,ensure_ascii=False,indent=2)+'\n',encoding='utf8')
    if not s['offline']:raise RuntimeError('BR28/UBOOT is online; disconnect it before packaging')
    return s

if __name__=='__main__':
    import sys
    s=collect(sys.argv[1]);print(json.dumps(dict(offline=True,pnp_count=s['pnp_count'],blocking_devices=s['blocking_devices'])))
