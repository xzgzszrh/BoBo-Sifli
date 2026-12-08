"""The U6 patch's helper block (from '#if BOBO_DISPLAY_INK4' + '// The full-screen preview' to its '#endif') out of
the patched HuabaoActivity.cpp, unchanged, into u6_block.inc.  usage: python -I extract.py <patched.cpp> <out.inc>"""
import sys

lines = open(sys.argv[1], encoding="utf-8").read().replace("\r\n", "\n").split("\n")
start = next(i for i in range(len(lines) - 1)
             if lines[i].strip() == "#if BOBO_DISPLAY_INK4" and lines[i + 1].startswith("// The full-screen preview"))
end = next(i for i in range(start + 1, len(lines)) if lines[i].strip() == "#endif")
open(sys.argv[2], "w", encoding="utf-8", newline="\n").write("\n".join(lines[start + 1:end]) + "\n")
print("extracted lines %d-%d" % (start + 2, end))
