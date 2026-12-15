# All NRO Store V5 (NEXUS) ? Spec (P0 implemented foundation + roadmap)

## Goal
Make All NRO Store a fast, modern Switch 2/kaiHEN hub for store + transfer + library/tools, with reliable USB+Wi?Fi transfers for large files.

## P0 (implemented in this codebase now)
- **Version/branding:** 5.0.0, NEXUS branding in UI.
- **Unified transfer messaging:** Transfer Nexus panel clearly recommends USB Turbo for Windows >4GiB (Explorer MTP can abort with host-side error).
- **Wi?Fi + USB together:** USB mode no longer pauses Wi?Fi 7777 by default; both can remain available (user can still stop Wi?Fi manually).
- **Nexus API:** `/api/status` enriched; `/api/capabilities` added; `/api/hash?path=` added for SHA-256 verification.
- **PC Companion (`tools/bridge/bridge.py`):** USB Turbo + Wi?Fi modes, probe/list/upload/download, progress, Wi?Fi chunked offset upload, resume by existing remote size, SHA-256 verify after Wi?Fi upload.
- **Safety:** no DRM/bypass features; hash verification kept.

## P0 next (code)
- Build/test on device (`make` with devkitPro/libnx/Switch2 toolchain).
- Add progress WebSocket/SSE endpoint for 7777.
- Add QR/mDNS discovery (`allnrostore.local`) where supported.
- Turbo v2 protocol: session manifest, resumable bitmap, per-chunk CRC32C, final SHA-256, pipelined chunks.
- Companion: native Windows package + auto-detect device + drag/drop queue + resume UI.

## P1
- New Nexus UI layout (Home/Store/Library/Transfer/Tools/Status/Settings).
- Library manager (homebrew/media/files), safe launch hooks only where supported.
- Dual-pane file manager.
- Rich store pages, offline cache, filters.

## P2
- Saves/mods/backup tools (safe), diagnostics, themes, plugin/add-on system.

## >4GiB reality (evidence-driven)
- Windows Explorer/WPD MTP can abort >4GiB copy (host-side). Do not claim Explorer fixed.
- Supported safe paths: USB Turbo companion (64-bit offsets), Wi?Fi 7777 chunked `/api/create` + `/ul?offset=`.
