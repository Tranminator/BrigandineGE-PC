# Brigandine GE — Bản đồ đĩa (bản J + English Patch Subbed)

Nguồn: `iso/Disc 1`, `iso/Disc 2` (MODE2/2352, 1 track). Tách bằng `tools/extract_disc.py` → `extracted/disc1|disc2`.
Volume ID: `BRIGANDINE_GE`. File Form2 (XA/STR) được lưu **raw 2352 byte/sector** để giữ subheader.

## Kết luận nhanh
- Hai đĩa dùng **chung toàn bộ file code + dữ liệu**. Chỉ khác `SYSTEM.CNF`, tên EXE, `XA/MUSIC0.XA`, danh sách `MOVIE/*.STR`, file đệm `DUMMY*.DAT`.
- `SLPS_026.61` vs `SLPS_026.62`: khác **5 byte** (ID đĩa) → chỉ decompile **một** EXE.
- Bản patch EN **sửa trực tiếp EXE** (text mô tả tướng/quái nằm trong EXE) → decompile bản đã patch.
- PsyQ SDK: `sys.c 1998/01/12`, `bios.c 1997/03/28`, `intr.c 1997/02/07` → khoảng PsyQ 4.3–4.4. Có libmcrd (memory card).

## EXE chính `SLPS_026.61`
| Trường | Giá trị |
|---|---|
| Entry (pc0) | `0x8006C4EC` |
| Load addr | `0x80010000` |
| Text size | `0x96800` (kết thúc `0x800A6800`) |
| Stack | `0x801FFF00` (SYSTEM.CNF), header `0x801FFFF0` |
| gp | 0 (không dùng $gp-relative) |
| SHA1 | `20845e0a661ceb9cb07ddff41e053d29792f68ad` |

## Overlay — tất cả nạp tại `0x800B6838` (dùng chung 1 slot)
Word đầu = ID overlay (5..9), tiếp theo là bảng con trỏ.
| File | ID | Kích thước | Kết thúc | Vai trò |
|---|---|---|---|---|
| OVER1.BIN | 5 | 0x26590 | 0x800DCDC8 | Giai đoạn chiến lược (bản đồ, di chuyển/tấn công thành, chọn quân) |
| OVER2.BIN | 6 | 0x31D18 | 0x800E8550 | Trận đánh (hex, phép, AUTO, Death Match) |
| OVER3.BIN | 7 | 0x10350 | 0x800C6B88 | Chọn chế độ / multiplayer tournament (6/4/3 người, ULTRA) |
| OVER4.BIN | 8 | 0xC800  | 0x800C3038 | Phần phụ: Music Memories, xem phim, credits |
| OVER5.BIN | 9 | 0x9D5C  | 0x800C0594 | Kết thúc / lịch sử / thống kê |

Vùng `0x800A6800–0x800B6838` nằm giữa EXE và overlay → nhiều khả năng là BSS/biến toàn cục;
các địa chỉ cheat (`0x800A79D8…`, `0x800ADD40…`) rơi đúng vùng này.

## File dữ liệu (đoán theo tên — cần xác nhận định dạng)
| Nhóm | File | Ghi chú |
|---|---|---|
| Âm thanh | `SE/VB.BIN`, `SE/SE.BIN`, `SE/BGMSEQ.BIN` | VAB (sample) + SEQ (nhạc MIDI-like) + hiệu ứng |
| | `XA/MUSIC0.XA`, `MUSIC1.XA`, `VOICE.XA` | XA-ADPCM nhạc nền + lồng tiếng (VOICE 313 MB) |
| Video | `MOVIE/BUG*.STR`, `BRGBOSS*.STR` | MDEC/STR; đĩa 1 & 2 có bộ phim khác nhau |
| Bản đồ | `MAP/MAP.BIN` (8.8 MB), `SR_MAP.BIN`, `CELANM.BIN`, `CLOUD*.TIM` | Chiến trường hex + bản đồ chiến lược |
| Nhân vật | `ETC/ACT.BIN` (1.8 MB), `ETC/FACE.BIN` (2.2 MB), `ETC/SPR.BIN` | Animation trận đánh, chân dung, sprite |
| Màn hình | `ETC/TITLE.BIN`, `OPEN_BG.BIN`, `LORDSEL.BIN`, `WALL.TIM`, `VSFONT.TIM` | Tiêu đề, chọn lãnh chúa, font |
| Sự kiện | `ETC/EVENT.BIN`, `ENTRY0..5.BIN`, `QUEST*.BIN`, `DISPUTE*.BIN`, `DOWNFALL.BIN`, `RUIN.BIN` | Kịch bản theo 6 nước, quest |
| Hiệu ứng | `ETC/EFF.BIN`, `EFFECT.TIM` | Hiệu ứng phép |
| Khác | `ETC/VISUAL.BIN` (19 MB), `STAFF_X.BIN` (8 MB), `STAY.BIN`, `TUTORIAL.BIN`, `MULTI*.BIN` | |

## Nhạc (xác định 2026-12-11)
Không có track CD-DA: đĩa chỉ có 1 track dữ liệu. Nhạc gồm hai loại:
- **song 0..30**: 31 bài nhạc chip (SEQ) xếp liền nhau trong `SE/BGMSEQ.BIN` (canh 0x800). Bảng kích thước ở main `0x8006C9BC`. Game nạp bằng main `8001B7BC(n)`; `8001B898(n, addr)` là hàm nạp + phát. Âm sắc = `SE/VB.BIN` (VAB 0).
- **XA 0..5**: bản thu sẵn. Bảng main `0x8009C94C` (4 byte: file, channel, ...), LBA file ở `0x8006C6E0` (0 = `XA/MUSIC0.XA`, 1 = `XA/MUSIC1.XA`). XA 0/1 = MUSIC0 kênh 0/1, XA 2/3 = MUSIC0 kênh 2/3 (chỉ đĩa 2), XA 4/5 = MUSIC1 kênh 0/1. Game phát bằng main `80022AE4(n)`.
- **Số và tên chính thức của game**: màn extra **"Music Memories"** (OVER4, bảng `0x800C29A4`, mỗi mục 8 byte: con trỏ tên, giá trị; giá trị >= 100 = XA giá trị-100). 36 bài; XA 3 (đĩa 2, 5 phút) không có trong danh sách. Số thứ tự album OST khác số của game.
- Đã thấy trong save state: song 4 = bản đồ chiến lược Iscalio (song 0..5 là nhạc 6 vua), 6 = màn chọn quân trước trận, 11 = trận đánh lượt mình, 12 = lượt địch, 18 / 19 = sự kiện, 30 = menu tiêu đề / chọn vua.

Công cụ (chạy từ thư mục gốc repo; file nhạc sinh ra là dữ liệu của game, để trong `build/`, không commit):
- `BRIG_BGMTRACE=1`: log mỗi bài game nạp (`[bgm] song n loaded`) và mỗi sequence bắt đầu / dừng phát (kèm vị trí trong file `BRIG_WAV`). `python3 tools/music/bgm_match.py <thư mục chạy>` đổi các dòng đó ra số bài.
- `BRIG_BGM_FORCE=n`: mọi lần game nạp nhạc đều nạp song n thay vào (để nghe một bài trong game).
- `tools/music/render_song.sh <n> [build/bgm]`: thu song n đúng như game phát (save `build/mtest/orig/u_slot4.state` → vào trận), 75 giây, ra `songNN.m4a`. Chạy song song được, mỗi bài ~2 phút.
- `python3 tools/music/xa_extract.py extracted/disc1/XA/MUSIC0.XA <kênh> out.wav`: giải mã một bản XA (đĩa 2 cho kênh 2, 3).
- `python3 tools/music/music_memories.py [build/bgm]`: in danh sách Music Memories (số, tên, song / XA); có thư mục thì chép `songNN.m4a` / `xaN.m4a` thành `Music Memories/NN - tên (song n).m4a`.
- `tools/seq_render.c`: thu một SEQ không cần chạy game (`SE/BGMSEQ.BIN@<offset>`), nhanh, cả bài; chưa so kỹ với bản trong game.


## Bố cục EXE (đã xác định)
| Vùng | Nội dung | Ghi chú |
|---|---|---|
| `0x80010000–0x8004D05C` | **Code game** — 409 hàm (`decomp/asm/game.s`) | cần decompile |
| `0x8004D05C–0x8006FC00` | PsyQ 4.6/4.7 — 543 hàm, ~466 đã đặt tên bằng chữ ký (`asm/psyq.s`) | thay bằng backend PC |
| `0x8006FC00–0x800A6800` | Dữ liệu tĩnh (text, bảng, bảng tướng `0x800973B0`) | `asm/data/` |
| `0x800A6800–0x800B6838` | BSS / biến toàn cục (`$gp = 0x800A5FC8`) | |
| `0x800B6838–…` | Slot overlay (OVER1–5: 222/163/24/21/31 hàm) | cần decompile |

Tổng code riêng của game ≈ **870 hàm**.

## Hệ thống đã hiểu
- `main` = `0x8001A4E0` (gọi từ `__SN_ENTRY_POINT`). State machine: `D_800A67D0` = chế độ game, `D_800A67BC` = cờ toàn cục, `setjmp(&D_800A7978)` làm điểm reset.
- `LoadOverlay(n)` = `0x8001A6BC`: đọc OVER(n+1) **theo LBA** từ bảng `g_OverlayLba` (`0x8006C680`: 539, 616, 716, 749, 774) và `g_OverlaySize` (`0x8006C694`) qua `func_8001F924` (hàm đọc CD).
  ⇒ Backend CD trên PC phải hỗ trợ **đọc theo LBA** (map LBA → file qua `_manifest.json`, hoặc đọc thẳng ảnh đĩa).
- Thư viện dùng: LIBGPU, LIBGTE, LIBCD, LIBSND, LIBSPU, LIBPRESS (MDEC), LIBMCRD/LIBCARD, LIBPAD, LIBAPI, LIBETC, LIBC2.
- Struct đã biết (`decomp/include/brigandine.h`): `Kingdom` (0x9E byte, mảng 6 tại `0x800ADD38`), `Knight` (layout từ bảng CE).

## Trạng thái
- splat: `decomp/brigandine.yaml` (EXE) + `over1..5.yaml`. Chạy: `cd decomp && ../.venv/bin/splat split <yaml>`.
- Tên ký hiệu: `decomp/symbol_addrs.txt` (PsyQ + tên tự đặt).
- C đầu tiên: `decomp/src/main.c` (m2c thô, chưa matching).
