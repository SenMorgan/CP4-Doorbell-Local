#!/usr/bin/env python3
"""Insert the firmware blocks into the stock app0 initrun.sh.

Usage: patch_initrun.py INITRUN SERVICES_BLOCK [SSH_BLOCK]

Each block goes in front of an anchor line that must occur exactly once in
the stock script, so a different vendor build fails loudly instead of being
patched in the wrong place:
  - SSH block (optional) before 'echo "execSystemCmd beg!"': the shell then
    starts before the vendor apps and survives an ezapp failure.
  - services block before 'echo "initrun end!"': after ezapp is started.
"""
import sys

SSH_ANCHOR = 'echo "execSystemCmd beg!"'
SERVICES_ANCHOR = 'echo "initrun end!"'


def read_block(path, lead, tail):
    with open(path, encoding="utf-8") as f:
        block = f.read().split("\n")
    while block and block[-1] == "":
        block.pop()
    return [""] * lead + block + [""] * tail


def insert_before(lines, anchor, block):
    hits = [i for i, line in enumerate(lines) if line.strip() == anchor]
    if len(hits) != 1:
        sys.exit("anchor %r found %d times, expected exactly 1" % (anchor, len(hits)))
    return lines[:hits[0]] + block + lines[hits[0]:]


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    path = sys.argv[1]
    with open(path, encoding="utf-8") as f:
        text = f.read()
    if "#!/cp4-local services beg" in text or "#!/cp4re app0 SSH beg" in text:
        sys.exit("%s is already patched" % path)
    lines = text.split("\n")
    if len(sys.argv) == 4:
        lines = insert_before(lines, SSH_ANCHOR, read_block(sys.argv[3], 0, 1))
    lines = insert_before(lines, SERVICES_ANCHOR, read_block(sys.argv[2], 1, 1))
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))


if __name__ == "__main__":
    main()
