# Brother MFC-L2700DN — USB scanner protocol

Reverse-engineered on 2026-11-26 from the official `brscan4 0.4.11` backend
(`libsane-brother4.so.1.0.7`) and confirmed against the real device
(USB `04f9:03bc`, firmware as shipped). Every statement below was checked in
at least one of three ways:

* **[trace]** – captured from the official driver with `tools/usbtrace`
* **[device]** – tested directly on the scanner with `tools/proto/brproto.py` or the `brmfc` driver
* **[binary]** – read from the disassembly / strings of `libsane-brother4.so`

Statements based on other people's work are marked **[external]**.

---

## 1. USB layout

| Interface | Class | Endpoints | Used for |
|---|---|---|---|
| 0 | 7/1/2 (printer, bidirectional) | 0x01 OUT, 0x82 IN | printing (`usblp`) |
| **1** | **0xFF vendor** | **0x04 bulk OUT, 0x85 bulk IN**, 0x86 interrupt IN | **scanner** |
| 2 | 0xFF vendor | 0x07 bulk OUT, 0x88 bulk IN, 0x89 interrupt IN | not used by brscan4 (probably fax/remote setup) |

There is **no IPP-over-USB interface** (class 7/1/4), so `ipp-usb`/eSCL/AirScan
cannot reach the scanner over USB. **[device]**

Interface 1 has no kernel driver; a user-space program claims it with libusb.
Printing on interface 0 is independent.

## 2. Session

A scan job is wrapped in a vendor control-request "session" on the default pipe:

| Purpose | bmRequestType | bRequest | wValue | wIndex | wLength | Reply |
|---|---|---|---|---|---|---|
| open session | `0xC0` | `0x01` | `0x0002` | 0 | 5 | `05 10 01 02 00` |
| close session | `0xC0` | `0x02` | `0x0002` | 0 | 5 | `05 10 02 02 00` |

Reply layout: `[0]` length (5), `[1]` `0x10`, `[2]` echo of bRequest,
`[3..4]` LE16 `0x0002` (scanner unit). If bit 15 is set (`[4] & 0x80`) the
scanner is busy (copying, printing a scan job, …); close and retry. **[trace]**,
busy bit **[external]**

Brother's driver also issues `set_configuration(1)` (fails harmlessly with
BUSY because `usblp` holds interface 0) and `clear_halt(0x04)` before
claiming interface 1. **[trace]**

### Rules the scanner enforces **[device]**

1. **After `ESC Q` the scanner ignores every further command until the
   session is closed and reopened.** Brother's driver runs `ESC Q` in a
   session of its own for this reason.
2. **`ESC D` is only answered after an `ESC I`** in the same session.
3. **When idle, a bulk-IN request is answered with a zero-length packet**,
   not left to time out. A reader must treat 0-byte reads as "nothing yet"
   and enforce its own deadline. Brother's driver drains the IN pipe for
   ~1 s after opening a session ("OpenDevice Recovery Read").

## 3. Commands

All commands are sent on bulk OUT `0x04`:

```
ESC <letter> '\n' [ <param> '\n' ]* 0x80
```

| Command | Bytes / parameters | Reply on bulk IN `0x85` |
|---|---|---|
| Query | `1B 51 0A 80` | 72-byte capability block (§3.1) |
| Inquiry | `ESC I \n R=<x>,<y> \n M=<mode> \n 0x80` | resolution + area (§3.2) |
| ADF check | `ESC D \n ADF \n 0x80` | 1 status byte: `0x80` paper loaded (verified), `0xC2` empty, `0xC3` jam, `0xC4` cover open |
| Start scan | `ESC X \n …parameters… 0x80` (§3.3) | the image stream (§4) |
| Cancel | `1B 52` (`ESC R`, **no** terminator) | stream continues until `0x83` (cancel acknowledged) |
| Scan-key settings | `ESC K \n 0x80` | used by `brscan-skey` only |

### 3.1 `ESC Q` capability block **[device]**

```
c1 00 46 0b ff 3f 00 00 00 00 00 00 00 01 04 01
01 01 02 01 00 00 00 00 00 00 00 00 01 01 34 08
5f 0b 34 08 a9 0d 00 00 00 00 79 05 a1 05 00 00
00 00 1d 00 1d 00 00 01 01 58 02 60 09 58 02 58
02 00 00 00 00 0f 23 00
```

| Offset | Value | Meaning |
|---|---|---|
| 0 | `0xC1` | block id |
| 2 | `0x46` (70) | length of the rest |
| 30–31 | 2100 | flatbed width, 0.1 mm (210.0 mm) |
| 32–33 | 2911 | flatbed length, 0.1 mm (291.1 mm) |
| 34–35 | 2100 | ADF width, 0.1 mm |
| 36–37 | 3497 | ADF max length, 0.1 mm (349.7 mm) |
| 57–58 / 59–60 | 600 / 2400 | flatbed optical resolution X / Y |
| 61–62 / 63–64 | 600 / 600 | ADF optical resolution X / Y |

Other fields are not decoded; nothing in a scan depends on them.

### 3.2 `ESC I` (inquiry)

Sent with the wanted resolution and mode; the scanner answers with what it
will actually use:

```
00 1d 00 "300,300,2,209,2480,291,3437," 00
^^ ^^^^^ ASCII: xres,yres,?,max_width_mm,max_width_px,max_height_mm,max_height_px
|  LE16 length of the text
0x00
```

Negotiation observed on the device **[device]**:

| Requested | GRAY64 / TEXT / ERRDIF | CGRAY |
|---|---|---|
| 50, 75 | 100×100 | 100×100 |
| 100–400, 600 | same | same |
| 1200×1200 | **600×1200** | 600×2400 |
| 2400×2400, 4800 | **600×1200** | **600×2400** |

So the optical limit is **600 dpi across**, and **1200 (gray/mono) or
2400 (colour) lines/inch along** the page. Brother's driver interpolates
anything beyond that in software (e.g. its "2400 dpi" gray scan is
`R=600,1200` stretched ×4/×2). **[trace]**

### 3.3 `ESC X` (start scan)

Exact command sent by Brother's driver for a 100 dpi gray flatbed scan **[trace]**:

```
ESC X \n R=100,100 \n M=GRAY64 \n C=RLENGTH \n B=50 \n N=50 \n
A=0,0,384,385 \n S=NORMAL_SCAN \n P=0 \n G=0 \n L=0 \n 0x80
```

| Param | Values | Meaning |
|---|---|---|
| `R=x,y` | from `ESC I` | resolution |
| `M=` | `TEXT` (B&W), `ERRDIF` (error-diffusion halftone), `GRAY64` (8-bit gray), `CGRAY` (24-bit colour), `C256` (8-bit palette) | mode |
| `C=` | `RLENGTH` (PackBits), `NONE`, `JPEG` | compression |
| `J=MID` | only with `C=JPEG` | JPEG quality |
| `B=`, `N=` | 0–100, 50 = neutral | brightness / contrast. **Only affect TEXT/ERRDIF**; no effect in GRAY64/CGRAY **[device]** |
| `A=x1,y1,x2,y2` | pixels at the scan resolution | scan window, `x2-x1` = width |
| `D=SIN` / `D=DUP` | ADF only | simplex / duplex (the L2700DN has no duplex scanning) |
| `S=NORMAL_SCAN`, `P=0`, `G=0`, `L=0` | constant | always sent by brscan4; meaning unknown |

Window rules **[device]**:

* Gray and colour accept **any width** (tested 250 px).
* TEXT/ERRDIF return **whole bytes only**: a 250 px request yields 31 bytes
  (248 px) per line. Use widths that are a multiple of 8.
* The device may deliver a line or two **fewer** than requested (3435 of 3437
  at 300 dpi gray, 3436 in colour). Brother pads the page with white
  ("AddSpace" in its log strings); so does `brmfc`.
* Brother's driver shifts the window by about −2.1 mm (25 px at 300 dpi) in
  X and Y and rounds the width down to a multiple of 16/32
  (`margin_adjust`). This is why a 100 × 100 mm request becomes
  384 × 385 px instead of 394 × 394. **[trace]** `brmfc` maps millimetres
  straight to pixels and doesn't apply this shift.

`C256` returns 1 byte/pixel blocks of type `0x5C` (palette index). Brother's
driver does not offer it for this model and the palette is unknown.

## 4. Image stream

After `ESC X` the scanner warms up (~3–6 s), then sends a byte stream on bulk
IN that is independent of USB transfer boundaries (blocks straddle reads).

### 4.1 Data block

```
offset  0      1  2   3  4    5    6  7  8  9   10 11
        type   07 00  page   84   00 00 00 00   LE16 length   payload...
```

Bytes 1–9 are constant within a job (`07 00 01 00 84 00 00 00 00` on page 1);
bytes 3–4 are the page number **[external]**. `brmfc` only uses `type` and
`length`.

| Type | Content | Seen with |
|---|---|---|
| `0x40` | one gray (or 1-bit) line, raw | GRAY64/TEXT/ERRDIF, when packing would not help |
| `0x42` | one gray (or 1-bit) line, **PackBits** | GRAY64/TEXT/ERRDIF with `C=RLENGTH` |
| `0x44` / `0x48` / `0x4C` | one **Cr / Y / Cb** plane of a colour line, raw | CGRAY with `C=RLENGTH` or `C=NONE` |
| `0x46` / `0x4A` / `0x4E` | same, PackBits | (decoder supports; not observed) |
| `0x5C` | palette-index line | C256 |
| `0x64` | a chunk of one **JPEG** file per page (≤ 65 524 bytes per block) | CGRAY with `C=JPEG` |

Bit layout of the type byte (consistent with Brother's GPL brscan-1 source **[external]**):
`0x40` = data, bits 2–4 = plane (0 gray, 1 Cr, 2 Y, 3 Cb, 7 palette),
bits 0–1 = encoding (0 raw, 2 PackBits).

**PackBits ("RLENGTH")** per line: control byte `n < 0x80` → copy `n+1`
literal bytes; `n > 0x80` → repeat next byte `257-n` times; `0x80` no-op.
Decoding this reproduces Brother's output **bit for bit** (verified on six
captures: gray 100/150/300/600 dpi, TEXT, ERRDIF).

**1-bit modes**: MSB first, **1 = black** (same as PBM P4 and SANE).

**Raw colour** is planar per line in the order **Cr, Y, Cb** (verified on the
device against the device's own JPEG of the same area: mean error 0.7
levels). Convert with JFIF:
`R = Y + 1.402 (Cr-128)`, `G = Y − 0.344136 (Cb-128) − 0.714136 (Cr-128)`,
`B = Y + 1.772 (Cb-128)`.
Raw colour is **lossless** and, at 300 dpi, exactly as fast as JPEG
(14 s per A4 page either way: the scan head is the bottleneck, not USB).
Brother's driver always uses JPEG.

### 4.2 Control bytes

| Byte | Length | Meaning (from `GetStatusCode` in brscan4 **[binary]**, plus **[external]**) |
|---|---|---|
| `0x80` | 1 | job finished, no more pages |
| `0x81` | 1 | another page follows (ADF) |
| `0x82` | **10** (`82 07 00 01 00 84 00 00 00 00`) | end of page |
| `0x83`, `0xE3` | 1 | cancel acknowledged |
| `0x84` / `0x85` | 1 | duplex front / back side |
| `0x86` | 1 | stop key pressed **[external]** |
| `0xC2` | 1 | no document |
| `0xC3`, `0xEA` | 1 | paper jam |
| `0xC4` | 1 | cover open |
| `0xC5` / `0xC6` | 1 | service error / scanner stuck **[external]** |
| `0xD0` | 1 | command not understood **[external]** |

A flatbed page ends with `… 82 07 00 01 00 84 00 00 00 00 80`. The `0x80`
arrives ~0.2 s later without any further command. **[trace]**

### 4.3 Multiple pages (ADF) **[device]**

`ESC X` (with `D=SIN`) is sent **once per job**; the scanner then feeds and
scans every sheet in the feeder on its own:

```
ESC D ADF                     -> 80            paper in the feeder
ESC I R=300,300 M=GRAY64      -> "300,300,1,209,2480,0,0,"   field 3 = 1 (feeder), length 0 = unlimited
ESC X ... A=0,0,2480,4130 D=SIN ...
  <lines of sheet 1>  82 07 00 01 00 84 00 00 00 00     page end, bytes 3-4 = page number
  <lines of sheet 2>  82 07 00 02 00 84 00 00 00 00     (no 0x81 between pages)
  <lines of sheet 3>  82 07 00 03 00 84 00 00 00 00
  80                                                     feeder empty, job finished
```

* The scanner stops each page at the paper's trailing edge: an A4 sheet gave
  3386–3391 lines at 300 dpi (≈ 287 mm) for a 4130-line window. Brother's
  driver pads the page with white up to the window; brmfc reports the page
  length as unknown (SANE `lines = -1`) and ends the image with the paper.
  The advanced option `adf-auto-length` / `--fixed-length` restores padding.
* Sheets 2 and following arrive about 4–5 s apart at 300 dpi gray.
* brscan4's cache layer (`make_cache_block`, `check_next_page_exist`) splits
  the same continuous stream at `0x82` **[binary]**. Families with older
  firmware send a bare `ESC X \n 0x80` per page; this one doesn't.

## 5. Complete flatbed sequence

```
claim interface 1
C0 01 0002            -> 05 10 01 02 00       open session
(drain bulk IN until quiet)
ESC I R=300,300 M=GRAY64            -> 00 1d 00 "300,300,2,209,2480,291,3437," 00
ESC D ADF                           -> c2       (feeder empty)
ESC X R=300,300 M=GRAY64 C=RLENGTH B=50 N=50 A=0,0,2480,3437 S=NORMAL_SCAN P=0 G=0 L=0
                                    <- 42 07 00 01 00 84 00 00 00 00 <len> <packbits line>   x lines
                                    <- 82 07 00 01 00 84 00 00 00 00
                                    <- 80
C0 02 0002            -> 05 10 02 02 00       close session
release interface 1
```

## 6. Network

The same command set runs over TCP when the scanner is used on the network:
the backend connects, expects the greeting `+OK 200\r\n`, then exchanges the
same `ESC` commands (strings `open_device_net`, `+OK 200` **[binary]**; port 54921
**[external]**). Not needed for USB and not implemented in `brmfc`.
