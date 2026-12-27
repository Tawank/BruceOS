"""Build the compact MAC vendor table from the IEEE MA-L registry.

Download https://standards-oui.ieee.org/oui/oui.csv, then run
python3 tools/generate_mac_vendors.py /path/to/oui.csv.
The table covers common router, phone, and computer vendors to fit in the
firmware. Names are display labels for registered MAC assignments.
"""

import argparse
import csv
import struct
from pathlib import Path


VENDORS = {
    "Amazon": ("amazon technologies", "eero inc"),
    "Apple": ("apple, inc", "apple computer"),
    "Arcadyan": ("arcadyan",),
    "ASUS": ("asustek",),
    "Brother": ("brother industries",),
    "Canon": ("canon inc",),
    "Cisco": ("cisco systems",),
    "CommScope": ("commscope",),
    "Dell": ("dell inc", "dell computer"),
    "D-Link": ("d-link",),
    "Epson": ("seiko epson",),
    "Espressif": ("espressif",),
    "FiberHome": ("fiberhome",),
    "Google": ("google,", "google llc"),
    "HP": ("hewlett packard", "hewlett-packard", "hp inc"),
    "Huawei": ("huawei",),
    "Intel": ("intel corporate",),
    "Juniper": ("juniper networks",),
    "Lenovo": ("lenovo",),
    "LG": ("lg electronics", "lg innotek"),
    "Microsoft": ("microsoft",),
    "MikroTik": ("mikrotik", "mikrotikls"),
    "Motorola": ("motorola",),
    "Netgear": ("netgear",),
    "Nintendo": ("nintendo",),
    "Nokia": ("nokia",),
    "OnePlus": ("oneplus",),
    "OPPO": ("guangdong oppo",),
    "Raspberry Pi": ("raspberry pi",),
    "Realtek": ("realtek",),
    "Ruckus": ("ruckus wireless",),
    "Sagemcom": ("sagemcom",),
    "Samsung": ("samsung electronics",),
    "Sercomm": ("sercomm",),
    "Sony": ("sony",),
    "Technicolor": ("technicolor",),
    "Tenda": ("shenzhen tenda",),
    "Texas Instruments": ("texas instruments",),
    "TP-Link": ("tp-link",),
    "Ubiquiti": ("ubiquiti",),
    "Vantiva": ("vantiva",),
    "Vivo": ("vivo mobile",),
    "Xiaomi": ("xiaomi", "beijing xiaomi"),
    "ZTE Corporation": ("zte corporation",),
    "Zyxel": ("zyxel",),
}


def generate(source: Path, destination: Path) -> None:
    records = {}
    with source.open(newline="", encoding="utf-8-sig") as file:
        for row in csv.DictReader(file):
            assignment = bytes.fromhex(row["Assignment"])
            organization = row["Organization Name"].casefold()
            if len(assignment) != 3 or assignment[0] & 3:
                continue
            for index, prefixes in enumerate(VENDORS.values()):
                if organization.startswith(prefixes):
                    records[assignment] = index
                    break
    if not records:
        raise ValueError("No matching MA-L assignments")
    destination.write_bytes(pack(records))


def pack(records: dict[bytes, int]) -> bytes:
    # Each valid first octet has its own bucket (the low two bits are zero).
    # Header: 65 BE16 row indices, including the final end index.
    # Rows: sorted 2-byte suffix and 1-byte vendor ID. Then name offsets and strings.
    buckets = [bytearray() for _ in range(64)]
    for prefix, index in sorted(records.items()):
        buckets[prefix[0] >> 2].extend(prefix[1:] + bytes([index]))
    starts = [0]
    for bucket in buckets:
        starts.append(starts[-1] + len(bucket) // 3)

    names = bytearray()
    offsets = bytearray()
    for name in VENDORS:
        offsets.extend(struct.pack(">H", len(VENDORS) * 2 + len(names)))
        names.extend(name.encode("ascii") + b"\0")
    return struct.pack(">65H", *starts) + b"".join(buckets) + offsets + names


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument(
        "--output", type=Path,
        default=Path(__file__).resolve().parents[1] / "embedded_resources/data/mac_vendors.bin",
    )
    args = parser.parse_args()
    generate(args.source, args.output)
