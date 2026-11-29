"""Read VDAC4 console and summarize ROOMTEST windows. Never flashes or starts apps."""
import argparse
import json
import re
import socket
import time
from pathlib import Path


def summarize(text):
    # Console begins with history. Restrict to the most recent roomtest run in that history.
    at = text.rfind("roomtest: API ")
    if at >= 0:
        text = text[at:]
    groups = {}
    pattern = r"ROOMTEST frames=(\d+) ms=(\d+) fps100=(\d+) bl100=(\d+) tri=(\d+) peak=(\d+) res=(\d+x\d+) aa=(\d+) lamp=(\d+) light=(\d+)"
    for match in re.finditer(pattern, text):
        values = match.groups()
        frames, ms, fps100, bl100, tri, peak = map(int, values[:6])
        key = f"{values[6]} aa={values[7]} lamp={values[8]} light={values[9]}"
        group = groups.setdefault(key, {"frames": 0, "ms": 0, "bl_weighted": 0, "peak_triangles": 0, "windows": 0})
        group["frames"] += frames
        group["ms"] += ms
        group["bl_weighted"] += bl100 * frames
        group["peak_triangles"] = max(group["peak_triangles"], peak, tri)
        group["windows"] += 1
    for group in groups.values():
        group["fps"] = round(group["frames"] * 1000 / group["ms"], 3)
        group["bl616_ms"] = round(group.pop("bl_weighted") / group["frames"] / 100, 3)
    return groups


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="ZX-Evo")
    parser.add_argument("--seconds", type=float, default=30)
    parser.add_argument("--log", type=Path, help="Analyze existing log instead of connecting")
    args = parser.parse_args()
    out = Path(__file__).resolve().parents[1] / "build"
    out.mkdir(exist_ok=True)
    if args.log:
        log = args.log
        text = log.read_text(encoding="utf-8", errors="replace")
    else:
        if not 0 < args.seconds <= 3600:
            parser.error("--seconds must be in (0, 3600]")
        log = out / f"board-{int(time.time())}.log"
        data = bytearray()
        with socket.create_connection((args.host, 23), timeout=5) as sock:
            sock.settimeout(.5)
            end = time.monotonic() + args.seconds
            while time.monotonic() < end:
                try:
                    part = sock.recv(8192)
                except socket.timeout:
                    continue
                if not part:
                    break
                data.extend(part)
        log.write_bytes(data)
        text = data.decode("utf-8", "replace")
    groups = summarize(text)
    report = log.with_suffix(".json")
    report.write_text(json.dumps(groups, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"Log: {log}")
    print(json.dumps(groups, indent=2, ensure_ascii=False))
    if not groups:
        print("No ROOMTEST measurement windows. Start ROOMTEST.SPG on Evo and collect again.")
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
