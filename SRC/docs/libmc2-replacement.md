# libmc2 replacement (`compatibility/libmc2`)

Part of [function-replacement.md](function-replacement.md). Labels follow AGENTS.md §15.

## 1. The original library (SLES-55354)

* **Fact:** the executable links an EE memory card library that identifies itself as
  `PsIIlibmc2  3100` (0x00784A48) and names its objects `sceMc2_sema_main`, `sceMc2_sema_start`,
  `sceMc2_sema_end`, `sceMc2_basic_thread` (0x007C07B0–0x007C07F0).
* **Observed (disassembly):** its code spans 0x00515328–0x0051E5F0. Public functions queue one
  request at a time in a block at 0x009714C0 (+0 port, +4 request number, +8 result, +0xC.. extra
  arguments, +0x41C and +0x49C path buffers) and signal a semaphore; a library thread (entry
  0x00516838, created by init with priority 1) runs the request through a jump table at
  0x007C0830 and stores the result. The game polls with a check function.
* **Observed:** the library implements the PS2 card file system **on the EE** (superblock check
  against `Sony PS2 Memory Card Format`, FAT, directory entries) and reaches the card through
  thirteen low-level operations (0x0051D218–0x0051E2FC) that send DBCMAN socket commands 1–4, 6,
  9–0xD, 0x11 to **MC2_S1.IRX**, which drives the card over SIO2 and imports `secrman`.
  Replacing those operations would mean reimplementing MC2_S1; the owner chose to replace the EE
  library instead (function-replacement.md).

### Entry points and requests

| Address | Request | Arguments | Game call sites | Native |
|---|---|---|---|---|
| 0x00515328 | init | — | 0x00190874 | yes |
| 0x005155A8 | register port | a0 = {?, type 2/3, slot 0} | 0x001908A8 | yes |
| 0x00515938 | 2 get info | port, info* (3 words) | 11 sites | yes |
| 0x005159F8 | 0xE get entry | port, path, out* | 4 sites | yes |
| 0x00515BA8 | 5 read file | port, path, buffer, offset, size | 0x001922F4, 0x001926EC | yes |
| 0x00515F08 | 6 write file | port, path, buffer, offset, size | 3 sites | yes |
| 0x00516028 | 7 create file (attribute 0x8417) | port, path | 0x00191618 | yes |
| 0x00516338 | 0xB make directory (attribute 0x8427) | port, path | 0x00191234 | yes |
| 0x00516A98 | internal poll | wait flag, request*, result* | via 0x00516B40/0x00516B68 | yes |
| 0x005157D8 | 3 (format, **Hypothesis**: issued when info says unformatted) | port | 0x00190DFC | stops |
| others | 4, 8, 9, 0xA, 0xC, 0xD, 0xF, 0x20, 0x21, 0x64, end, thread | | none | stop |

The two public check functions (0x00516B40 no-wait, 0x00516B68 wait) and the synchronous wrappers
after them stay original code; they call the replaced poll and request functions.

### Result codes (all **Observed** in the library)

| Code | Meaning (from where it is produced) |
|---|---|
| 0 | success; read and write return the byte count instead |
| 0x81010002 | entry not found (end of a directory chain); also reading or writing a directory |
| 0x8101000D | access refused by the entry's mode |
| 0x81010010 | a request is still waiting to be collected |
| 0x81010011 | entry exists (create); the lookup's internal "found" |
| 0x81010013 | no card, or a new card not yet acknowledged by a get-info request |
| 0x81010016 | invalid argument (offset past the end, bad port descriptor) |
| 0x8101001C | not enough free clusters |
| 0x8101002F | card not formatted |
| 0x8101005B | path of 0x80 characters or more (refused when queued) |
| 0x8101006F | card read failure |
| 0x81018001 / 0x81018002 | library not initialised / unknown port handle |
| 0x81019002 | path component of 32 characters or more |
| 0x81019003 | first get-info after a card was inserted (info is still filled in) |
| 0x81019004 | directory below the first level |

### Structures (**Observed** from the copies the library makes)

* get info: `{u32 type = 2 (PS2 card), u32 formatted, u32 free clusters}`; the free count is in
  1 KiB clusters (the write path compares it with `(size + 0x3FF) >> 10`).
* get entry: `+0x00` creation time (8 bytes), `+0x08` modification time (8 bytes), `+0x10` u32
  length, `+0x14` u16 mode, `+0x18` name (NUL-terminated). The times are the card's 8-byte layout
  `{resv, sec, min, hour, day, month, u16 year}`, JST (**Fact**, public card format).
* read: the file must exist and be readable; offset past the end is 0x81010016; size 0 reads to
  the end; a longer size is shortened; returns the byte count.
* write: the file must exist; extends it; checks free clusters; returns the byte count
  (**Hypothesis**: the value returned is the counter the write loop advances, as for read).

## 2. The replacement

`Libmc2` keeps the library's request/poll contract: each request is checked in the library's
order (initialised → port handle → path length → busy), carried out on a `FolderCard` at once, and
reported complete by the first poll. **Difference:** on hardware a request takes frames and the
poll returns 0 meanwhile; the game polls until done, so completing at once is within its
expectations (**Hypothesis**, revisit if a timing dependency appears).

`FolderCard` is the card in slot 1 as a host folder (`p3fes-run --memcard <folder>`); without a
folder no card is inserted. Rules: names up to 31 characters, no `.`/`..`, no host-reserved
characters; directories only directly under the root; free space = 8135 allocatable clusters
(**Hypothesis**: PCSX2's folder card superblock values) minus files (1 KiB clusters) and
directories (one cluster per two entries including `.` and `..`). The card is always formatted, so
the format request is never needed; it stops the run if reached. Modes are synthesised (0x8417
files, 0x8427 directories, the values the game passes when creating them), and the modification
time of the host file serves as both times.

**Decision:** the port handle returned by register port is 1; the original returns a DBCMAN socket
id, and the game only stores it and passes it back.

**Not replaced (yet):** `sceDbcInit` (0x0051E5F8) still runs original code and talks to the DBCMAN
HLE server (version and work-area calls, docs/iop-hle.md); nothing else in libdbc is reached once
libmc2 is replaced. Saves are written by the game as files in the card folder; they are user data
(`UserData/`, ignored by git), never committed.

## 3. Bindings

`game/sles55354/src/sles55354_hle.cpp` binds all 26 entry points above. Call sites and argument
use come from the game's memory card code at 0x00190860–0x00193170 (`H_Memcard_Init` and the state
machine `func_00190A20`), which builds paths such as `/BESLES-55354Save%d/BESLES-55354Save%d` and
`/BESLES-99998Save%d/icon.sys`.

## 4. Tests

`compatibility.libmc2` (synthetic data, temporary folders): calls before init and with a wrong
handle, no card, new-card acknowledgement, busy, create/mkdir/exists/too deep, write then read back,
size 0 and offset past the end, entry information, free-space accounting, missing entries, name
checks that leave the host folder untouched; and the hook table itself (return to `$ra`, sign
extension, delay slots, stop, refused bindings).
