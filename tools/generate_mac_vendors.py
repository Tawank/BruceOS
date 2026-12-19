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
    # Header: BE16 row count. Rows: sorted 3-byte prefix and 1-byte vendor ID.
    # After the rows: BE16 name offsets relative to the name table, then strings.
    names = bytearray()
    offsets = bytearray()
    for name in VENDORS:
        offsets.extend(struct.pack(">H", len(VENDORS) * 2 + len(names)))
        names.extend(name.encode("ascii") + b"\0")
    rows = b"".join(prefix + bytes([index]) for prefix, index in sorted(records.items()))
    destination.write_bytes(struct.pack(">H", len(records)) + rows + offsets + names)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument(
        "--output", type=Path,
        default=Path(__file__).resolve().parents[1] / "embedded_resources/data/mac_vendors.bin",
    )
    args = parser.parse_args()
    generate(args.source, args.output)
