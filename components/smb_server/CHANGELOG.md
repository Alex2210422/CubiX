<!--
smb-server - change log of the smb_server component
Copyright (C) 2026 Willem Aandewiel (mrWheel)
This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.
-->

# Changelog

fileVersion: [6] - 27-11-2026 - 19:54

## [0.3.1] - 27-11-2026

- Fixed the `Failed to grow request buffer` disconnect that survived the
  grow-on-demand fix: that growth used plain `realloc()`, which can only
  allocate within internal RAM, and a 64 KB WRITE frame (the advertised
  `max_write_size`) needs a contiguous internal block that no longer
  exists while Wi-Fi, lwIP and the app tasks run — so uploads from
  clients honouring the advertised write size were still disconnected
  mid-copy (in a retry loop). Grown request buffers now migrate to PSRAM
  via `heap_caps_realloc()` (with an internal-RAM fallback when PSRAM is
  absent or exhausted); a grow failure logs the largest free internal
  block and the free PSRAM bytes as evidence.
- Always-grant `SMB2_LOCK` (0x0a): byte-range lock requests are answered
  with `STATUS_SUCCESS` (Samba `locking = off` style) instead of
  `STATUS_NOT_SUPPORTED`, which stricter SMB2 clients treat as fatal.
- Fixed `cp` exiting 1 with `fcopyfile failed: RPC struct is bad` on
  macOS while the copied bytes were already identical: the FLUSH and
  LOCK responses were sent header-only, but MS-SMB2 2.2.9/2.2.30 require
  a 4-byte body (`StructureSize = 4` + `Reserved = 0`); the macOS kernel
  decoder maps the short body to `EBADRPC` (errno 73, whose message is
  exactly "RPC struct is bad"). `cat >`/`dd` never send FLUSH, so only
  `cp` — which fsyncs before close — failed.
- Corrected `STATUS_NOT_SUPPORTED` to `0xC0000272` (MS-ERREF 2.3.1); the
  previous value `0xC00000BB` is not a documented NTSTATUS and the macOS
  client treats undocumented statuses like malformed responses.
- Laid out `FILE_ALL_INFORMATION` per MS-FSCC 2.4.2 as
  FileNetworkOpenInformation + FileStandardInformation + FileNameInformation;
  the old Basic-first layout made macOS read FileAttributes as
  AllocationSize and EndOfFile 0.
- Answer more `QUERY_INFO` classes with spec-correct data instead of
  `STATUS_NOT_SUPPORTED`: FileEaInformation, FilePositionInformation,
  FileAllocationInformation, FileAttributeTagInformation,
  FileStreamInformation, and a minimal self-relative security descriptor
  for info_type SECURITY (owner/group `S-1-1-0`). `SET_INFO`
  FileAllocationInformation is acknowledged.
- `TREE_DISCONNECT` now releases only the handles opened on the
  disconnected tree (file handles track their `tree_id`). The macOS
  kernel client keeps `IPC$` and the disk share on one TCP connection and
  disconnects `IPC$` mid-copy; the old connection-wide cleanup closed the
  in-flight copy's file handles underneath it.
- Added framing-desync diagnostics to the client receive loop: hex dump
  of the buffer front on an oversized announced NetBIOS frame, a WARN
  when a frame carries a non-`0x00` NetBIOS type byte, and a
  once-per-3 s WARN when a partial frame stops making progress. The
  mid-WRITE-stream desync seen during earlier testing did not reproduce
  after the FLUSH/LOCK response-body and tree-scoped TREE_DISCONNECT
  fixes — the acceptance copies complete with zero framing warnings.

- Fixed a forced disconnect during file uploads: the Negotiate response
  advertises `max_write_size` of 64 KB, and a client honouring it sends
  WRITE requests in a single NetBIOS frame far larger than the client
  handler's fixed 8 KB receive buffer; the receive loop now reads the
  announced NetBIOS frame length and grows the request buffer on demand
  (capped at the advertised IO size plus headroom) instead of
  disconnecting with `NetBIOS frame exceeds buffer size`.
- Moved the example app's `esp_log_level_set("smb_protocol", ...)` call
  from file scope (not valid C; broke the build) into `app_main()` right
  before `smb_server_start()`.
- Example: enabled octal 80 MHz PSRAM with `CONFIG_SPIRAM_IGNORE_NOTFOUND`
  so large WRITE frames can grow their request buffer into PSRAM while the
  example stays bootable on boards without PSRAM.
- Example: enlarged the LittleFS partition to 1.125 MB (shrinking the two
  OTA app slots to 1.375 MB each, table still fits 4 MB flash) so test
  uploads of ~150 KB files no longer fail with `No space left on device`.

## 0.3.0

- Added the standard GPL-3.0 copyright/license header to every `.c`, `.h`
  and `.md` file (Copyright (C) 2026 Willem Aandewiel (mrWheel)).
- `LICENSE` header now names the copyright holder.
- Removed development-tool directories from the example tree; the manifest
  no longer needs packaging filters for them.
- Verified all four declared targets (esp32, esp32s2, esp32s3, esp32c3) and
  the self-contained example from the packed component archive.

## 0.2.0

- Custom SMB2/SMB3 protocol implementation (no external SMB stack dependency).
- Negotiate (SMB 2.0.2 - 3.0.2 selection, SMB1 negotiate bridge only),
  Session Setup (guest), Tree Connect/Disconnect (disk share and `IPC$`).
- File operations: Create/Close, Read/Write, Query Info (file and volume
  size), Set Info (end-of-file, delete-on-close, basic-info acknowledgement),
  Query Directory, Flush, Echo, Logoff.
- DCE/RPC `srvsvc`/`NetrShareEnum` over `IPC$` for share browsing.
- `CHANGE_NOTIFY` with create/delete notifications (documented deviations)
  and `CANCEL` support.
- Compound-request handling, per-connection tree table and per-owner handle
  release for concurrent clients.
- Component packaging metadata: `idf_component.yml`, `Kconfig`, GPL-3.0
  license text, component README and self-contained basic example.

## 0.1.0 - development

- Initial `smb_server` component structure.
- Added ESP-IDF public API and Kconfig.
- Added bounded server state and FreeRTOS task.
- Added safe SMB path normalization and traversal prevention.
- Added ESP-IDF VFS/POSIX helpers.
- Added bounded session/file-handle table.
- Added guest access configuration and SMB2/SMB3 negotiation setup.
- Added LittleFS/WiFi/mDNS basic example.
