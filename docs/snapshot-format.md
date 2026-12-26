# Snapshot format v1

The public types and buffer codec are declared in `include/synctoy/snapshot.h`.
`SyncPair` binds a nonzero 128-bit pair ID to ordered left and right roots.
`PairSnapshot` holds that pair, one generation number and two inventories.
`serialize_snapshot` produces a complete byte buffer.
`deserialize_snapshot` requires the expected pair and can also check an
expected generation. Invalid data raises `SnapshotFormatError`. A successful
parse returns both inventories together.

The binary layout of v1 is unchanged. The current implementation applies
stricter validation and may reject older v1 snapshots that previous
implementations accepted.

## Byte layout

All integers are little-endian. Widths below are in bytes. There is no padding.
ASCII literals are stored as bytes. A text field is a two-byte unsigned length
followed by that many UTF-8 bytes, without a terminator. All text fields are
nonempty and exclude NUL.

| Order | Field | Encoding |
| --- | --- | --- |
| 1 | Magic | Eight bytes, `STNGSNAP` |
| 2 | Format version | u32, currently 1 |
| 3 | Pair ID | 16 bytes in caller-supplied order, all-zero value reserved |
| 4 | Generation | u64, minimum 1 |
| 5 | Left section | Section tagged `L` (0x4c) |
| 6 | Right section | Section tagged `R` (0x52) |
| 7 | CRC32C | u32 over all preceding bytes |

CRC32C uses the reflected Castagnoli polynomial `0x82f63b78`, with initial
value and final XOR both set to `0xffffffff`. It detects accidental corruption.

Each section starts with its one-byte tag and a u32 payload length. The
length counts only the bytes following the length field in this section.
The payload contains the root location text, the expected root identity text,
a u32 entry count, and exactly that many inventory entries. The two locations
must differ. Locations and identities are opaque values compared byte for byte
to the expected pair, in their original side order.

Each entry consists of the following fields in order.

| Field | Encoding |
| --- | --- |
| Path | u16 component count, then one text field per component |
| Entry type | u8, 1 regular file, 2 directory, 3 symlink, 4 other, 5 reparse point |
| Metadata flags | u8, bit 0 means size is present, bit 1 means modification time is present |
| Size | u64 byte count, present only when bit 0 is set |
| Modification time | i64 seconds (two's complement) and u32 nanoseconds, present only when bit 1 is set |

Seconds are measured from the Unix epoch, rounded toward negative infinity.
The fraction is in 0 through 999,999,999. For example, a quarter second before
the epoch is represented by seconds `-1` and nanoseconds `750000000`. The
format uses explicit entry tags and has a fixed time scale across platforms.

## Validation and limits

- All sections must occur once, in order, and consume their declared lengths.
  The checksum ends the buffer. Unknown versions, flags and tags are rejected.
- The parser checks the declared lengths before reading and bounds buffers at
  64 MiB, entries at 1,000,000 per inventory, root fields at 4096 bytes, and
  paths at 256 components and 4096 bytes including implicit separators. Each
  component is limited to 1024 bytes.
- A single 128 MiB decoded-memory budget applies to both inventories and their
  root bindings. Accounting charges 128 bytes per entry, 64 bytes per path
  component, and the UTF-8 length plus one byte per component or root text
  field. Counts and text lengths are charged before reserving entry and
  component storage or constructing strings. The serializer applies the same
  budget so it cannot produce a buffer the decoder would reject for this limit.
  This is a fixed accounting bound for decoded data. Actual process memory
  also depends on the input buffer, allocator and container implementation.
  Exceeding either size limit rejects the entire snapshot.
- Paths are nonempty and strictly sorted by their exact UTF-8 components, using
  lexicographic byte order. Duplicates are rejected. The codec preserves case
  and Unicode spelling. The portable component profile rejects empty names, dot
  components, separators, ASCII control characters (0x00–0x1f and 0x7f),
  Windows-reserved punctuation and device names, and names ending with a dot or
  space. These checks also reject some names accepted by Linux. No entry is
  renamed or omitted.
- A recorded ancestor must be a directory. Regular files, symlinks, reparse
  points and other non-directory entries cannot have descendants. The codec
  does not require every ancestor to be recorded.
- File size is allowed only on regular files. Modification time is allowed on
  regular files, directories and other entries. Symlinks and reparse points have
  neither metadata field. A missing field is distinct from a recorded zero.

The codec checks the stored binding against the caller's expected binding.
Live root identification, native path and timestamp conversion, case or Unicode
aliasing on a particular destination, generation discovery and publication are
responsibilities of subsequent layers. The codec operates only on supplied
buffers and introduces no file I/O or dependency.

## Work package 2b status

The paired snapshot model and in-memory v1 codec are implemented. The decoder
validates pair and generation metadata, CRC32C, entry ordering, path components
and recorded ancestors. Both inventories share a 128 MiB decoded-data budget.
The regression suite exercises acceptance at the exact limit and rejection
when the right root identity adds one byte. [Public API](../include/synctoy/snapshot.h) · [Snapshot tests](../tests/snapshot_tests.cpp)

The implementation was introduced in `69010fb`, hardened in `dcb33a3`, and
given exact budget-boundary coverage in `e01c9e6`. Both CTest suites passed on
Linux with GCC 14.2 in Debug, Release, and with UndefinedBehaviorSanitizer.
Native Windows verification passed on Windows 11 Pro with Visual Studio 18 2026 (MSVC 19.50, Windows SDK 10.0.26100). Both Debug and Release builds succeeded; both CTest suites passed in both configurations.

The read-only store resolves the generation named by `CURRENT` in work package
2c.1. Further work covers native path and timestamp conversion, live root
identity verification, publication, and synchronization planning and execution.
[Snapshot store](snapshot-store.md)

## Konsolidierung 2026-12-26

Im konsolidierten Windows-Stand bestanden Debug und Release jeweils Build und
9/9 CTest-Suites. `snapshot_tests` und `snapshot_store_tests` liefen nativ;
der UNC/SMB-Test wurde in beiden Konfigurationen ausgeführt und bestand. Die
früheren Windows-Ergebnisse im Abschnitt 2b beziehen sich weiterhin auf den
damaligen Stand. Details stehen im
[Konsolidierungsbericht](../artifacts/project-consolidation/v1/summary.md).
