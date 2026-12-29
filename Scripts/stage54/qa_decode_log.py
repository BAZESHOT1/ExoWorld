import re
import sys

raw = open(sys.argv[1], "rb").read()
txt = raw.decode("cp1251", errors="replace")
pat = sys.argv[2] if len(sys.argv) > 2 else r"Con: preview"
rx = re.compile(pat)
seen = set()
for line in txt.splitlines():
    if rx.search(line):
        s = re.sub(r"^\[[^\]]+\]\[[^\]]+\]\w+: ?", "", line)
        if s not in seen:
            seen.add(s)
            print(s[:300])
