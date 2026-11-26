# Brother MFC-L2700DN: print data format (HBP)

Recovered on 2026-11-26 from Brother's `mfcl2700dnlpr 3.2.0` (`rawtobr3`, a 32-bit
i386 binary). Every rule below was confirmed by running `rawtobr3` on test pages
and decoding its output back to the input bitmap **bit for bit**. The brmfc
encoder (`printer/src/hbp.c`) was then checked against `rawtobr3` on 25 cases:
3 resolutions, 8 paper sizes, duplex, manual feed and toner save. All of them
give identical page bitmaps and byte-identical PJL/PCL headers, and every
brmfc block decodes on its own (see "Raster blocks").
`tools/hbp/compare_reference.py` reruns that comparison.

## Running Brother's 32-bit encoder without installing anything

```sh
mkdir i686 && cd i686 && dnf download --arch i686 glibc && rpm2cpio glibc-*.rpm | cpio -idm
./usr/lib/ld-linux.so.2 --library-path ./usr/lib .../rawtobr3 -rc brMFCL2700DNrc \
    -flags 0000000000000000 -offset 0 -ps 4961x7016 < page.bit > page.hbp
```

`page.bit` is a raw 1-bit bitmap: rows of `ceil(W/8)` bytes, MSB first,
1 = black. Ghostscript's `-sDEVICE=bit` produces it, as Brother's filter does.

## What the printer accepts

Its IEEE-1284 device ID:

```
MFG:Brother;CMD:PJL,HBP,URF;MDL:MFC-L2700DN series;CLS:PRINTER;CID:Brother Laser Type1;
URF:W8,CP1,IS4-1,MT1-3-4-5-8,OB10,PQ4,RS200-300-600,V1.3,DM1;
```

It accepts PJL, HBP (Brother's host-based raster, below) and URF (Apple raster).
It does not accept PostScript or PCL5/6 text. Data goes to USB interface 0,
bulk OUT `0x01`.

## Job layout

```
ESC %-12345X@PJL\n
@PJL JOB NAME="<name>"\n
@PJL SET RAS1200MODE = OFF\n            \  300/600 dpi
@PJL SET RESOLUTION = 600\n             /
   (1200 dpi: "@PJL SET RESOLUTION = 1200\n@PJL SET PAPERFEEDSPEED=FULL\n", see below)
@PJL SET ECONOMODE = OFF|ON\n           toner save
@PJL SET SOURCETRAY = TRAY1|AUTO|MPTRAY\n   (omitted for manual feed)
@PJL SET MEDIATYPE = REGULAR|THIN|THICK|THICK2|TRANSPARENCY|ENVELOPES|ENVTHICK|RECYCLED\n
@PJL SET ORIENTATION = PORTRAIT\n
@PJL SET PAGEPROTECT = AUTO\n
@PJL ENTER LANGUAGE = PCL\n
ESC E                                   reset
ESC &l4096a<paper>a6d1E                 paper code (table below), 6 lpi, top margin 1
ESC &u<res>D ESC *t<res>R               units and raster resolution
[ESC &l2H]                              manual feed slot
[ESC &l1S | ESC &l2S]                   duplex long edge | short edge
--- per page ---
ESC *b1030m                             compression mode 1030
<n>w <block>  <n>w <block> ...          raster blocks (below)
1030M FF                                end of raster, form feed
--- end ---
ESC %-12345X@PJL EOJ NAME="<name>"\n ESC %-12345X
```

Media mapping in Brother's driver: Bond becomes `THICK2`; thin envelopes
become `REGULAR`. The duplex back side is sent unrotated; the printer turns
the sheet over itself.

| Paper | PCL code | Full-page bitmap at 600 dpi |
|---|---|---|
| A4 | 26 | 4961 × 7016 |
| Letter | 2 | 5100 × 6600 |
| Legal | 3 | 5100 × 8400 |
| Folio | 3 | 5100 × 7800 |
| Executive | 1 | 4350 × 6300 |
| A5 | 25 | 3505 × 4960 |
| A6 | 24 | 2480 × 3496 |
| ISO B5 / JIS B5 | 100 / 45 | 4157 × 5900 / 4299 × 6071 |
| ISO B6 / JIS B6 | 1024 / 44 | 2953 × 4157 / 3024 × 4299 |
| Com-10 / 4×6 | 81 / 81 | 2475 × 5700 / 2409 × 3591 |
| DL / C5 / Monarch | 90 / 91 / 80 | 2599 × 5197 / 3835 × 5410 / 2325 × 4500 |
| Postcard | 71 | 2362 × 3496 |

The bitmap is halved at 300 dpi (integer division) and doubled at 1200 dpi.

## Page geometry

The encoder starts from a full-sheet bitmap W × H and sends only the
printable window:

| dpi | rows dropped top & bottom | pixels dropped left | total horizontal margin M |
|---|---|---|---|
| 300 | 50 | 48 | 92 |
| 600 | 100 | 96 | 185 |
| 1200 | 200 | 200 | 394 |

* Lines sent per page: `H − 2·top`.
* Bytes per line: `ceil(W / 8)`, the full sheet width.
* Each line holds source pixels `[left, left + P)` with
  `P = floor((W − M) / 8) · 8`. The rest of the line is zero, which blanks the
  unprintable right margin.

## Raster blocks

```
"<size>w"  where size = 2 + payload bytes
00 <lines>          line count, big-endian 16 bit (at most 128)
<encoded line> × lines
```

The reference line starts as all zeros on each page.

### Bands: the two rules that cost a dropped page each **[device]**

The printer handles a page in **bands of 128 lines**, starting at row 0 of the
page (rows 0–127, 128–255, …):

1. **A block must never cross a band boundary.** Every band starts a new
   block. A band whose data doesn't fit into one block (~16 350 bytes; the
   largest allowed `<size>w` lies between 16 335 and 16 464) continues in
   further blocks *within the band*. Brother's encoder does this in every
   stream examined (157 size splits, never a crossing). At 600 dpi a band
   almost never overflows a block, so the rule rarely shows. At 1200 dpi dense
   areas overflow it. A stream whose later blocks were shifted off the band
   grid (54 crossings) was **silently discarded by the printer**: no page and
   no error. The identical page with band-aligned blocks printed.
2. **The first line of a band must decode on its own.** On the back of a
   duplex sheet the printer resets the reference to blank at each band; on
   the front it carries it over. A stream relying on carry-over printed the
   back side corrupted: vertical lines vanished, with a white stripe every
   128 lines. brmfc encodes the first line of every block so that both
   readings give the same line (a byte may be skipped only if it is 0 in both
   the new and the previous line; `block_start_ref()` in `printer/src/hbp.c`).

`tools/hbp/hbp_decode.py` checks both rules (`band_crossings()`, and decoding
with and without the reset), and `make check` enforces them.

## Line encoding (mode 1030)

Each line is encoded against the **previous line** of the page:

| First byte | Meaning |
|---|---|
| `0xFF` | blank line (all white) |
| `0x00` | identical to the previous line |
| `n` (1–254) | `n` edits follow |

An edit starts at "offset" bytes after the end of the previous edit (the
first edit counts from the start of the line):

| Op byte | Edit | Fields |
|---|---|---|
| `0 OOOO CCC` | literal | offset O (0–14, 15 = extended), count−1 C (0–6, 7 = extended), then `count` data bytes |
| `1 OO CCCCC` | repeat | offset O (0–2, 3 = extended), count−2 C (0–30, 31 = extended), then 1 byte to repeat |

Extended fields add following bytes `255, 255, …, r` (r < 255) to the field
value: first the offset extension, then the count extension.

Example from Brother's output: `04 78 7c 07 …` means 4 edits. The first is a
literal (`0x78`) with offset 15 + `0x7c` = 139 and count 1, data `0x07`.

### How Brother's encoder chooses edits (brmfc does the same)

* Only bytes that **differ from the previous line** are written. Each run of
  changed bytes becomes one group of edits; unchanged bytes are never written,
  except to bridge a long skip (below).
* Inside a changed run, stretches of **3 or more equal bytes** become
  repeats. Shorter stretches merge into literals: `(1,2)` → literal 3,
  `(1,41,1)` → literal 1 + repeat 41 + literal 1. There are no 2-byte repeats.
* Edits stay within the printable width (`P` above); the blank right margin
  is never written.
* Skips (offsets) stay below 1024 bytes. Brother's largest is 968 and brmfc's
  limit is 1000; a longer gap is bridged by rewriting unchanged bytes. Only
  1200 dpi lines are long enough for this to matter.

With these rules, all 13 484 lines of a 1200 dpi test page (13 632 lines)
that start a block in neither stream are byte-identical to Brother's encoding,
and total stream sizes match Brother's within 0.1%.

## Status (toner, paper, cover)

The printer answers PJL queries on the same USB interface (bulk IN `0x82`),
in a job or on their own wrapped in UEL (`ESC %-12345X`):

```
@PJL INFO STATUS        ->  CODE=40000  DISPLAY="<display text>"  ONLINE=TRUE  FF
@PJL INFO PAGECOUNT     ->  PAGECOUNT=1410  FF
```

* **There is no toner level.** `INFO SUPPLIES`, `INFO PRODINFO` and
  `INQUIRE LANG` are answered with `"?"`. Toner, drum, paper and cover
  conditions appear only as the status code and the display text.
* The display text is sent in the charset of the printer's menu language
  and is not labelled. brmfc recognises Latin-1 and ISO-8859-5 text and
  converts it to UTF-8.
* Codes follow the standard PJL table. Observed on this printer: `10001`
  ready, `40000` sleep, `40021` cover open (ONLINE=FALSE), `41213` no paper.
* A missing tray or paper is reported only once a job tries to feed. While
  idle the printer still says ready. The USB printer-class `GET_PORT_STATUS`
  "paper empty" bit is set slightly earlier.

brmfc maps the conditions to CUPS printer-state-reasons:

| Condition | Code (standard PJL) | Display text (fallback when the code is not specific) | CUPS reason |
|---|---|---|---|
| toner low | 10006, 40038 | Toner Low | `toner-low-warning` |
| replace toner | 40010 | Replace Toner, Toner Ended | `toner-empty-error`, marker level 0 |
| drum near end | — | Drum End Soon | `opc-near-eol-warning` |
| replace drum | — | Replace Drum, Drum Stop | `opc-life-over-warning` |
| no paper | 41xxx | No Paper | `media-empty-error` |
| paper jam | 40022, 42xxx, 44xxx | Jam … | `media-jam-error` |
| cover open | 40021 | Cover is Open | `cover-open-error` |
| machine error | 5xxxx | | `other-error` |
| anything else | | | `other-warning` |

The printer's own display text is passed on as the printer-state-message
and `marker-message`. With no gauge, the toner marker level is reported
as `-3` ("unknown, not empty").

Status is queried at the start of every print job; the queries are in the
job header and the answer comes back over the CUPS back channel. It is also
queried for the CUPS command `ReportLevels` ("Refresh supply levels",
`commandtobrmfc`) and on demand with `brmfc-status`.

## Not implemented

* `RAS1200MODE = TRUE` (`HQ1200A`: `ESC &u1200D ESC *t600R`). Brother
  preprocesses the bitmap for it, so the output isn't a plain copy of the
  input. Brother's PPD doesn't offer it for this model.

1200 dpi = Brother's **"HQ1200"** (PPD `2400x600dpi`, rc value `HQ1200B`):
`RESOLUTION = 1200` + `PAPERFEEDSPEED=FULL`, with a 1200 × 1200 raster. The
half-speed variant (`PAPERFEEDSPEED=HALF`, rc value `1200`) is not offered by
Brother for this model. Printed and verified: text is crisp down to 3 pt.
Halftoned grays come out darker than at 600 dpi (dot gain of the finer
screen).
* Custom paper sizes: unknown sizes are sent as the smallest standard sheet
  that holds them.
