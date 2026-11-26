#!/bin/sh
# roundtrip.sh BUILD_DIR - encode Ghostscript-rendered pages with hbp_rawtest,
# decode the HBP stream again (tools/hbp/hbp_decode.py) and check that every
# printable pixel survived. Needs gs and python3; no printer, no Brother code.
set -eu
B=$1
HERE=$(cd "$(dirname "$0")" && pwd)
DEC="$HERE/../../tools/hbp/hbp_decode.py"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
cat > "$T/page.ps" <<'PS'
%!PS
/Helvetica-Bold findfont 30 scalefont setfont 60 760 moveto (brmfc round trip) show
2 setlinewidth 40 40 moveto 550 40 lineto 550 800 lineto 40 800 lineto closepath stroke
0 1 9 { /i exch def i 0.1 mul setgray 60 i 48 mul add 500 40 120 rectfill } for
0 setgray 300 250 160 0 360 arc stroke showpage
%!PS
clippath fill showpage
PS
fail=0
for res in 300 600 1200; do
  case $res in 300) w=2480 h=3508 top=50 left=6 margin=92;; 600) w=4961 h=7016 top=100 left=12 margin=185;; 1200) w=9922 h=14032 top=200 left=25 margin=394;; esac
  gs -q -dNOPAUSE -dSAFER -sDEVICE=bit -r$res -g${w}x$h -sOutputFile="$T/in.bit" "$T/page.ps" -c quit
  "$B/hbp_rawtest" $w $h $res 595.3 841.9 < "$T/in.bit" > "$T/out.hbp" 2>/dev/null
  if python3 -I - "$DEC" "$T/in.bit" "$T/out.hbp" $w $h $top $left $margin <<'PY'
import sys, importlib.util
spec = importlib.util.spec_from_file_location("d", sys.argv[1]); d = importlib.util.module_from_spec(spec); spec.loader.exec_module(d)
raw = open(sys.argv[2], "rb").read(); w, h, top, left, margin = map(int, sys.argv[4:9])
bpl = (w + 7) // 8; keep = (w - margin) // 8
stream = open(sys.argv[3], "rb").read()
pages = d.decode(stream, w)
# the printer reads duplex back sides with a per-block reference reset and
# other pages with the reference carried over: both must give the same page
ok = len(pages) == len(raw) // (bpl * h) and pages == d.decode(stream, w, reset_per_block=False)
# the printer drops pages with a skip of 1024 bytes or more (1200 dpi lines are 1241 bytes)
if d.MAX_OFFSET_SEEN[0] >= 1024:
    print("offset %d too long" % d.MAX_OFFSET_SEEN[0]); ok = False
# blocks must stay inside the printer's 128-line bands
if d.band_crossings(stream):
    print("blocks cross band boundaries: %s" % d.band_crossings(stream)[:3]); ok = False
for n, p in enumerate(pages):
    src = raw[n * bpl * h:(n + 1) * bpl * h]
    for y, line in enumerate(p):
        s = src[(y + top) * bpl:(y + top + 1) * bpl]
        if line != s[left:left + keep] + bytes(bpl - keep) or len(p) != h - 2 * top:
            ok = False; break
sys.exit(0 if ok else 1)
PY
  then echo "ok   $res dpi: $(stat -c %s "$T/out.hbp") bytes, pages decode exactly"; else echo "FAIL $res dpi"; fail=1; fi
done
exit $fail
