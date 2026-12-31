"""Write ldpc_tables.h from ht/ldpc_tables.py. Run from the project folder: python3 -m native.gen_tables"""
from pathlib import Path

from ht.ldpc_tables import RATE_1_2

lines = ["/* Made by gen_tables.py from ht/ldpc_tables.py. */", "static const int8_t BASE[3][12][24] = {"]
for n in (648, 1296, 1944):
    lines.append(f"    {{ /* {n} */")
    lines += ["        {" + ", ".join(map(str, row)) + "}," for row in RATE_1_2[n]]
    lines.append("    },")
Path(__file__).with_name("ldpc_tables.h").write_text("\n".join(lines + ["};", ""]))
