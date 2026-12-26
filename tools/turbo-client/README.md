# Turbo client — fast USB transfers for All NRO Store

Windows' own MTP client (WPD) **aborts every file above 4 GiB** and is slow. The
console app exposes a vendor "Turbo" command set on the same USB link that uses
**64-bit offsets** and 8 MiB chunks. This client talks to it directly through
libusb.

Measured on the console transport (standard MTP path, same buffers):

| File | Time | Speed |
|---|---|---|
| 343.4 MiB | 1.113 s | **306 MiB/s** (677 ms of it inside the SD write) |

So 300 MB/s is a property of the hardware + transport; the only thing missing for
big games was a client that can express sizes above 4 GiB.

## One-time setup (Windows)

1. `pip install pyusb libusb-package`
2. On the console: **All NRO Store → L (transfer panel) → USB tab → Y**.
   The header shows `USB SuperSpeed …`. Plug the **bottom** USB-C port into the PC.
3. `python turbo_client.py devices`
   This lists the Nintendo device and its bulk endpoints.
4. Bind **WinUSB** to that device with [Zadig](https://zadig.akeo.ie/):
   Options → *List All Devices* → pick the console's MTP entry → target **WinUSB**
   → *Install Driver*.
   While WinUSB is bound, Explorer no longer shows the console — that is expected.
   To get Explorer back: Device Manager → the device → *Update driver* → restore the
   original MTP/USB driver, or use Zadig's *Replace Driver* with the previous one.

## Usage

```text
python turbo_client.py info                       # JSON: SD space, link speed, net URL
python turbo_client.py ls roms/nups               # JSON listing of a folder
python turbo_client.py mkdir switch/backup
python turbo_client.py push  "D:\file.nup"  roms/nups
python turbo_client.py pull  roms/nups/file.nup  "D:\Downloads"
python turbo_client.py rm    switch/backup/old.nup
```

`push`/`pull` print live MiB/s. `--chunk` changes the chunk size (default 8 MiB,
which matches the responder's buffers). `--vid/--pid` override detection.

## How it works (protocol)

Standard MTP containers over the bulk endpoint pair:

```text
command : <len:u32> <type=1:u16> <code:u16> <tid:u32> <params…>
data    : <len=12+n:u32> <type=2:u16> <code:u16> <tid:u32> <payload:n>
response: <len:u32> <type=3:u16> <code:u16> <tid:u32> <params…>
```

The Turbo opcodes used here:

| Op | Code | Parameters |
|---|---|---|
| WriteChunk | `0x9F01` | `slot, off_lo, off_hi, length` + data-out |
| ReadChunk | `0x9F02` | `slot, off_lo, off_hi, length` → data |
| SetPath | `0x9F03` | data-out = UTF-8 path |
| Open | `0x9F04` | `mode(0=w,1=r), total_lo, total_hi` → `slot, size_lo, size_hi` |
| Commit | `0x9F05` | `slot` |
| List / Info / Mkdir / Delete / Abort | `0x9F06…0x9F0A` | — |

The device resolves `SetPath` against the SD root (`sdmc:/`), so paths are
relative: `roms/nups/game.nup`, `switch/backup/x.bin`.

## Safety

* Writes go through the responder's staging file and are committed atomically;
  an interrupted push never publishes a truncated file.
* `rm` goes to `sdmc:/allnrostore/trash/` (kept 3 days) since All NRO Store
  4.4.39, so a mistaken delete is recoverable.

## Troubleshooting

| Symptom | Cause |
|---|---|
| `No Switch 2 MTP interface found` | USB mode not started, or WinUSB not bound yet |
| `Access denied` / `Entity not found` | driver still WPD — finish the Zadig step |
| `timeout waiting for the console` | the console left USB mode (Y) or the cable dropped |
| `op 0x9F04 failed: InvalidParameter` | the path does not exist (for `pull`) or is unwritable |
