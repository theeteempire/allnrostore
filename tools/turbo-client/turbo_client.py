#!/usr/bin/env python3
"""
turbo_client.py — fast USB transfer for All NRO Store (Switch 2).

Why this exists: Windows' own MTP client (WPD) aborts any single file above
4 GiB and is slow. The console app exposes a vendor "Turbo" command set on the
same USB link that uses 64-bit offsets and large chunks, so this little client
talks to it directly through libusb. Measured on the console: ~306 MiB/s for a
343 MiB file.

Setup (Windows, once):
  1. pip install pyusb libusb-package
  2. On the console: All NRO Store -> Transfer panel -> USB tab -> press Y.
  3. Plug the bottom USB-C port into the PC.
  4. Run:  python turbo_client.py devices
     It prints the Switch 2 MTP interface.
  5. Bind WinUSB to that device with Zadig (Options -> List All Devices,
     pick the MTP device, target driver = WinUSB, Install Driver).
     Explorer will stop showing the console while WinUSB is bound; that is
     expected. Switch back to the original driver in Device Manager when done.

Usage:
  python turbo_client.py devices
  python turbo_client.py info
  python turbo_client.py ls roms/nups
  python turbo_client.py push  D:\\file.nup  roms/nups
  python turbo_client.py pull  roms/nups/file.nup  D:\\Downloads
  python turbo_client.py mkdir switch/backup
  python turbo_client.py rm    switch/backup/old.nup
"""
import argparse
import os
import struct
import sys
import time

import usb.core
import usb.util

try:  # libusb-package ships libusb-1.0.dll; without it pyusb finds nothing on Windows
    import libusb_package

    _BACKEND = libusb_package.get_libusb1_backend()
except Exception:  # pragma: no cover - falls back to a system libusb
    _BACKEND = None
# ---------------------------------------------------------------- MTP framing
CMD, DATA, RESP = 1, 2, 3

OP_GET_DEVICE_INFO = 0x1001
OP_OPEN_SESSION = 0x1002
OP_CLOSE_SESSION = 0x1003

OP_TURBO_WRITE_CHUNK = 0x9F01
OP_TURBO_READ_CHUNK = 0x9F02
OP_TURBO_SET_PATH = 0x9F03
OP_TURBO_OPEN = 0x9F04
OP_TURBO_COMMIT = 0x9F05
OP_TURBO_LIST = 0x9F06
OP_TURBO_INFO = 0x9F07
OP_TURBO_MKDIR = 0x9F08
OP_TURBO_DELETE = 0x9F09
OP_TURBO_ABORT = 0x9F0A

RC_OK = 0x2001
RC_NAMES = {
    0x2001: "OK", 0x2002: "GeneralError", 0x2003: "SessionNotOpen",
    0x2004: "OperationNotSupported", 0x2005: "OperationNotSupported",
    0x2006: "InvalidParameter", 0x2007: "InvalidObjectHandle",
    0x2008: "InvalidStorageId", 0x2009: "AccessDenied",
    0x200A: "StoreFull", 0x200B: "ObjectTooLarge", 0x200C: "IncompleteTransfer",
    0x200D: "ObjectWriteProtected", 0x200E: "PartialDeletion",
    0x200F: "SessionAlreadyOpen", 0x2010: "NoValidObjectInfo",
}

NINTENDO_VID = 0x057E


def rc_name(code):
    if isinstance(code, int) and code >= 0x2000:
        return RC_NAMES.get(code, f"0x{code:04X}")
    return f"0x{code:04X}"


def human(n):
    for unit in ("B", "KiB", "MiB", "GiB"):
        if abs(n) < 1024 or unit == "GiB":
            return f"{n:.1f} {unit}" if unit != "B" else f"{n} B"
        n /= 1024.0


class Mtp:
    def __init__(self, dev, intf, ep_out, ep_in, mps, timeout=15000):
        self.dev = dev
        self.intf = intf
        self.ep_out = ep_out
        self.ep_in = ep_in
        self.mps = mps
        self.timeout = timeout
        self.tid = 0

    # ---- low level -------------------------------------------------------
    def _write(self, data):
        if data:
            self.dev.write(self.ep_out, data, timeout=self.timeout)
        else:
            try:
                self.dev.write(self.ep_out, b"", timeout=self.timeout)
            except Exception:
                pass  # zero length packet: not fatal on all backends

    def _read_transfer(self):
        """One device->host transfer: read until a short packet."""
        acc = bytearray()
        want = max(self.mps * 64, 4 << 20)
        while True:
            try:
                chunk = bytes(self.dev.read(self.ep_in, want, timeout=self.timeout))
            except usb.core.USBTimeoutError:
                raise RuntimeError("timeout waiting for the console")
            acc += chunk
            if len(chunk) == 0 or len(chunk) < want:
                return bytes(acc)

    def op(self, code, params=(), data_out=None, expect_data=False):
        self.tid = (self.tid + 1) & 0xFFFFFFFF
        cmd = struct.pack("<IHHI", 12 + 4 * len(params), CMD, code, self.tid)
        cmd += b"".join(struct.pack("<I", p & 0xFFFFFFFF) for p in params)
        self._write(cmd)

        if data_out is not None:
            total = 12 + len(data_out)
            self._write(struct.pack("<IHHI", total, DATA, code, self.tid) + data_out)
            if total % self.mps == 0:
                self._write(b"")  # spec ZLP

        payload = None
        blob = self._read_transfer()
        if len(blob) < 12:
            raise RuntimeError(f"short response ({len(blob)} bytes) for op 0x{code:04X}")
        ln, ty, cd, tid = struct.unpack_from("<IHHI", blob, 0)
        if ty == DATA:
            payload = blob[12:]
            blob = self._read_transfer()
            ln, ty, cd, tid = struct.unpack_from("<IHHI", blob, 0)
        if ty != RESP:
            raise RuntimeError(f"op 0x{code:04X}: expected response, got type {ty}")
        if tid != self.tid:
            raise RuntimeError(f"op 0x{code:04X}: tid mismatch")
        rparams = list(struct.unpack_from(f"<{(ln - 12) // 4}I", blob, 12)) if ln > 12 else []
        if cd != RC_OK:
            raise RuntimeError(f"op 0x{code:04X} failed: {rc_name(cd)}")
        if expect_data and payload is None:
            raise RuntimeError(f"op 0x{code:04X}: expected a data phase")
        return cd, rparams, payload

    # ---- MTP / turbo ops -------------------------------------------------
    def open_session(self):
        try:
            self.op(OP_OPEN_SESSION, (1,))
        except RuntimeError as exc:
            if "SessionAlreadyOpen" not in str(exc):
                raise

    def close_session(self):
        try:
            self.op(OP_CLOSE_SESSION)
        except Exception:
            pass

    def set_path(self, path):
        self.op(OP_TURBO_SET_PATH, data_out=path.encode("utf-8"))
        return path

    def open_file(self, path, size=None, read=False):
        """-> (slot, size). The path is the full remote file path."""
        self.set_path(path)
        if read:
            _, params, _ = self.op(OP_TURBO_OPEN, (1, 0, 0))
            slot, lo, hi = params[0], params[1], params[2]
            return slot, (hi << 32) | lo
        size = 0 if size is None else size
        _, params, _ = self.op(OP_TURBO_OPEN,
                               (0, size & 0xFFFFFFFF, (size >> 32) & 0xFFFFFFFF))
        return params[0], size

    def write_chunk(self, slot, offset, blob):
        self.op(OP_TURBO_WRITE_CHUNK,
                (slot, offset & 0xFFFFFFFF, (offset >> 32) & 0xFFFFFFFF, len(blob)),
                data_out=blob)

    def read_chunk(self, slot, offset, length):
        _, params, payload = self.op(OP_TURBO_READ_CHUNK,
                                     (slot, offset & 0xFFFFFFFF, (offset >> 32) & 0xFFFFFFFF, length),
                                     expect_data=True)
        got = params[0] if params else length
        return payload or b"", got

    def commit(self, slot):
        self.op(OP_TURBO_COMMIT, (slot,))

    def abort(self, slot):
        try:
            self.op(OP_TURBO_ABORT, (slot,))
        except Exception:
            pass

    def list_dir(self, path):
        self.set_path(path)
        _, _, payload = self.op(OP_TURBO_LIST, expect_data=True)
        return payload.decode("utf-8", "replace")

    def info(self):
        _, _, payload = self.op(OP_TURBO_INFO, expect_data=True)
        return payload.decode("utf-8", "replace")

    def mkdir(self, path):
        self.set_path(path)
        self.op(OP_TURBO_MKDIR)

    def delete(self, path):
        self.set_path(path)
        self.op(OP_TURBO_DELETE)


def find_device(vid=None, pid=None, verbose=True):
    devs = list(usb.core.find(find_all=True, backend=_BACKEND))
    if verbose:
        print(f"USB devices: {len(devs)}")
    candidates = []
    for d in devs:
        try:
            vid_ = d.idVendor
        except Exception:
            continue
        if vid is not None and vid_ != vid:
            continue
        if pid is not None and d.idProduct != pid:
            continue
        try:
            manuf = usb.util.get_string(d, d.iManufacturer) or ""
            product = usb.util.get_string(d, d.iProduct) or ""
        except Exception:
            manuf = product = ""
        interesting = vid_ == NINTENDO_VID or "nintendo" in (manuf + product).lower()
        if verbose and (interesting or vid is not None):
            print(f"  {vid_:04x}:{d.idProduct:04x}  {manuf!r} {product!r}")
        if not interesting:
            continue
        try:
            cfg = d.get_active_configuration()
        except Exception:
            continue
        for intf in cfg:
            ep_in = ep_out = None
            for ep in intf:
                if usb.util.endpoint_direction(ep.bEndpointAddress) == usb.util.ENDPOINT_OUT:
                    if ep.bmAttributes == 2:
                        ep_out = ep
                else:
                    if ep.bmAttributes == 2:
                        ep_in = ep
            if ep_in and ep_out:
                # Interface 1 (vendor, class 0xFF) is the fast data channel; the
                # Still Image interface 0 belongs to Explorer/MTP.
                if intf.bInterfaceNumber == 1:
                    pref = 0
                elif intf.bInterfaceClass == 0xFF:
                    pref = 1
                else:
                    pref = 2
                candidates.append((pref, d, intf, ep_out, ep_in))
    if not candidates:
        raise SystemExit("No Switch 2 interface found. Is USB mode on in All NRO Store?")
    candidates.sort(key=lambda c: c[0])
    if verbose:
        print("interfaces: " + ", ".join("MI_%02d" % c[2].bInterfaceNumber for c in candidates)
              + " -> using MI_%02d" % candidates[0][2].bInterfaceNumber)
    _pref, d, intf, ep_out, ep_in = candidates[0]
    mps = ep_in.wMaxPacketSize
    usb.util.claim_interface(d, intf.bInterfaceNumber)
    return Mtp(d, intf, ep_out.bEndpointAddress, ep_in.bEndpointAddress, mps)


def transfer(mtp, local, remote, chunk=16 << 20):
    size = os.path.getsize(local)
    print(f"push {local} -> {remote}  ({human(size)})")
    slot, _ = mtp.open_file(remote, size, read=False)
    started = time.time()
    sent = 0
    with open(local, "rb") as fh:
        while True:
            blob = fh.read(chunk)
            if not blob:
                break
            mtp.write_chunk(slot, sent, blob)
            sent += len(blob)
            elapsed = max(time.time() - started, 1e-6)
            rate = sent / 1048576.0 / elapsed
            sys.stdout.write(f"\r  {human(sent)} / {human(size)}   {rate:6.1f} MiB/s")
            sys.stdout.flush()
    mtp.commit(slot)
    elapsed = max(time.time() - started, 1e-6)
    print(f"\n  done: {human(sent)} in {elapsed:.2f}s = {sent / 1048576.0 / elapsed:.1f} MiB/s")


def pull(mtp, remote, local_dir, chunk=16 << 20):
    slot, size = mtp.open_file(remote, read=True)
    name = remote.replace("\\", "/").rsplit("/", 1)[-1] or "download.bin"
    dest = os.path.join(local_dir, name)
    os.makedirs(local_dir, exist_ok=True)
    print(f"pull {remote} -> {dest}  ({human(size)})")
    started = time.time()
    got_total = 0
    with open(dest, "wb") as fh:
        while got_total < size:
            want = min(chunk, size - got_total)
            payload, got = mtp.read_chunk(slot, got_total, want)
            if not got:
                break
            fh.write(payload)
            got_total += got
            elapsed = max(time.time() - started, 1e-6)
            sys.stdout.write(f"\r  {human(got_total)} / {human(size)}   "
                             f"{got_total / 1048576.0 / elapsed:6.1f} MiB/s")
            sys.stdout.flush()
    mtp.abort(slot)  # release the read handle on the console
    elapsed = max(time.time() - started, 1e-6)
    print(f"\n  done: {human(got_total)} in {elapsed:.2f}s = {got_total / 1048576.0 / elapsed:.1f} MiB/s")


def main():
    ap = argparse.ArgumentParser(description="Turbo USB client for All NRO Store")
    ap.add_argument("--vid", type=lambda s: int(s, 0), default=None)
    ap.add_argument("--pid", type=lambda s: int(s, 0), default=None)
    ap.add_argument("--chunk", type=lambda s: int(s) << 20, default=16 << 20)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("devices")
    sub.add_parser("info")
    p = sub.add_parser("ls"); p.add_argument("path", nargs="?", default="/")
    p = sub.add_parser("mkdir"); p.add_argument("path")
    p = sub.add_parser("rm"); p.add_argument("path")
    p = sub.add_parser("push"); p.add_argument("local"); p.add_argument("remote")
    p = sub.add_parser("pull"); p.add_argument("remote"); p.add_argument("local")
    args = ap.parse_args()

    if args.cmd == "devices":
        find_device(args.vid, args.pid, verbose=True)
        return

    mtp = find_device(args.vid, args.pid, verbose=True)
    mtp.open_session()
    try:
        if args.cmd == "info":
            print(mtp.info())
        elif args.cmd == "ls":
            print(mtp.list_dir(args.path))
        elif args.cmd == "mkdir":
            mtp.mkdir(args.path); print("ok")
        elif args.cmd == "rm":
            mtp.delete(args.path); print("ok")
        elif args.cmd == "push":
            transfer(mtp, args.local, args.remote, args.chunk)
        elif args.cmd == "pull":
            pull(mtp, args.remote, args.local, args.chunk)
    finally:
        mtp.close_session()


if __name__ == "__main__":
    main()
