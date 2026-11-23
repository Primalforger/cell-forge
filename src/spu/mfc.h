#pragma once

#include "state.h"

namespace cellforge::spu {

// MFC DMA command bytes (RPCS3 MFC.h).
namespace mfccmd {
inline constexpr u8 PUT = 0x20;
inline constexpr u8 PUTB = 0x21;
inline constexpr u8 PUTF = 0x22;
inline constexpr u8 PUTS = 0x28;
inline constexpr u8 PUTBS = 0x29;
inline constexpr u8 PUTFS = 0x2A;
inline constexpr u8 PUTR = 0x30;
inline constexpr u8 PUTRB = 0x31;
inline constexpr u8 PUTRF = 0x32;
inline constexpr u8 GET = 0x40;
inline constexpr u8 GETB = 0x41;
inline constexpr u8 GETF = 0x42;
inline constexpr u8 GETS = 0x48;
inline constexpr u8 GETBS = 0x49;
inline constexpr u8 GETFS = 0x4A;
inline constexpr u8 PUTL = 0x24;
inline constexpr u8 PUTLB = 0x25;
inline constexpr u8 PUTLF = 0x26;
inline constexpr u8 PUTRL = 0x34;
inline constexpr u8 PUTRLB = 0x35;
inline constexpr u8 PUTRLF = 0x36;
inline constexpr u8 GETL = 0x44;
inline constexpr u8 GETLB = 0x45;
inline constexpr u8 GETLF = 0x46;
inline constexpr u8 GETLLAR = 0xD0;
inline constexpr u8 PUTLLC = 0xB4;
inline constexpr u8 PUTLLUC = 0xB0;
inline constexpr u8 PUTQLLUC = 0xB8;
inline constexpr u8 SNDSIG = 0xA0;
inline constexpr u8 SNDSIGB = 0xA1;
inline constexpr u8 SNDSIGF = 0xA2;
inline constexpr u8 BARRIER_CMD = 0xC0;
inline constexpr u8 EIEIO_CMD = 0xC8;
inline constexpr u8 SYNC_CMD = 0xCC;
inline constexpr u8 SDCRT = 0x80;
inline constexpr u8 SDCRTST = 0x81;
inline constexpr u8 SDCRZ = 0x89;

inline constexpr u8 BARRIER_MASK = 0x01;
inline constexpr u8 FENCE_MASK = 0x02;
inline constexpr u8 START_MASK = 0x08;
} // namespace mfccmd

// DMA-list element (8 bytes, stored big-endian in main memory). Mirrors RPCS3
// `spu_thread::do_list_transfer`'s list_element.
struct DmaListElement
{
	u8 stall_notify = 0; // bit 0x80 of the command octet
	u32 transfer_size = 0; // bytes (field masked with 0x7fff)
	u32 ea = 0; // 32-bit effective address
};

// Read the 8-byte list element at `ea` in main memory. Returns false when the
// element lies outside the addressable range.
bool spu_read_list_element(SpuState& s, u32 ea, DmaListElement& out);

// Execute a bulk DMA transfer of `size` bytes between the local store (lsa)
// and main memory (eal). On bounds violation the SPU is faulted and false is
// returned.
bool spu_dma_transfer(SpuState& s, bool is_get, u32 lsa, u32 eal, u32 size, bool spu_origin = true);

// Write `size` zero bytes at `eal`, never reading the local store. This is SDCRZ:
// the reference swaps a static zero buffer in as the transfer *source*
// (`SPUThread.cpp:2142-2147`), which is neither a GET nor an ordinary PUT -- the
// local store is not consulted at all. Same bounds and fault behaviour as
// `spu_dma_transfer`.
bool spu_dma_zero(SpuState& s, u32 eal, u32 size, bool spu_origin = true);

// Process the DMA list described by `cmd` (list base = cmd.eal, byte budget =
// cmd.size, LSA cursor = cur_lsa) from `list_ea`. `bytes_left` is the remaining
// list byte budget (cmd.size for a fresh list, the saved resume count when
// continuing after a stall-and-notify). Stops (returns false with
// state.mfc_list_stalled set) at stall-and-notify elements.
bool spu_process_list(SpuState& s, const MfcCommand& cmd, bool is_get, u32 list_ea, u32 cur_lsa, u32 bytes_left);

// Execute one MFC command (issued via MFC_Cmd). Updates tags, events, and
// atomic state. Faults the SPU on unattached memory / bad addresses.
void spu_execute_mfc(SpuState& s, const MfcCommand& cmd, bool clear_mfc_param = true);
void spu_submit_mfc(SpuState& s, const MfcCommand& cmd);
u32 spu_progress_mfc(SpuState& s, u32 max_completions = 16);
u32 spu_pending_mfc_count(const SpuState& s);

// Channel read / write / count semantics (WRCH/RDCH/RCHCNT helpers). Reads of
// an empty counting channel return 0 (reference model is non-blocking).
u32 spu_read_channel(SpuState& s, u32 ch);
void spu_write_channel(SpuState& s, u32 ch, u32 value);
u32 spu_channel_count(SpuState& s, u32 ch);
bool spu_event_stat_pending(SpuState& s);

} // namespace cellforge::spu