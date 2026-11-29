"""Найти плату по имени ZX-Evo и не спутать её с другим устройством, когда поиск SMB выключен.

Плагин SMB, закрываясь, выключает NBNS/LLMNR. Тогда MAC платы и адрес, выданный DHCP, берутся
из ранее снятого журнала загрузки консоли ESP, а не из вписанного в код адреса. Любой такой
запасной адрес проверяется по текущей записи ARP и приветствию службы Tang.
"""
from pathlib import Path
import re
import socket
import subprocess


def resolve_board(hostname="ZX-Evo"):
    try:
        return socket.gethostbyname(hostname)
    except OSError:
        pass
    cache=subprocess.check_output(["nbtstat","-c"],encoding="utf-8",errors="replace")
    match=re.search(r"^\s*"+re.escape(hostname)+r"\s+<20>\s+\S+\s+(\d+\.\d+\.\d+\.\d+)\s+",cache,re.M|re.I)
    if match:
        return match[1]
    root=Path(__file__).resolve().parents[1]
    for log in sorted((root/"build").glob("board-*.log"),key=lambda p:p.stat().st_mtime,reverse=True):
        text=log.read_text(encoding="utf-8",errors="replace")
        mac=re.search(r"mode : sta \(([0-9a-f:]{17})\)",text,re.I)
        leases=re.findall(r"sta ip: (\d+\.\d+\.\d+\.\d+)",text)
        if not mac or not leases:
            continue
        expected=mac[1].lower().replace(":","-")
        arp=subprocess.check_output(["arp","-a"],encoding="utf-8",errors="replace")
        candidates=re.findall(r"^\s*(\d+\.\d+\.\d+\.\d+)\s+"+expected+r"\s+",arp,re.M|re.I)
        candidates=list(dict.fromkeys(candidates+leases[-1:]))
        for address in candidates:
            try:
                with socket.create_connection((address,8268),timeout=15) as s:
                    s.settimeout(5);banner=b""
                    while b"\n" not in banner and len(banner)<128:
                        part=s.recv(128-len(banner))
                        if not part:break
                        banner+=part
                current=subprocess.check_output(["arp","-a"],encoding="utf-8",errors="replace")
                if banner.startswith(b"ZIFI-TANG/1 ") and re.search(r"^\s*"+re.escape(address)+r"\s+"+expected+r"\s+",current,re.M|re.I):
                    return address
            except OSError:
                pass
        break
    raise OSError(hostname+" is unavailable by name or verified device identity")
