# NEXUS USB/Wi-Fi Companion (V5)

Local PC companion for All NRO Store V5 (NEXUS).

## Use
```bash
python bridge.py --open
```
Then open http://127.0.0.1:8099.

## Modes
- **USB Turbo (recommended):** best for very large files; avoids Windows Explorer MTP >4GiB failures.
- **Wi-Fi (7777):** uses `/api/create` + `/ul?offset=` chunked upload, can resume by existing file size, verifies with `/api/hash`.

## Notes
- USB mode needs `pyusb` + libusb/WinUSB binding for turbo_client.
- This tool does not bypass DRM or unsupported install flows.
