#pragma once

#include "fifo.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// The guest-visible RSX DMA control block.
//
// Layout from `RsxDmaControl` (Emu/Cell/lv2/sys_rsx.h):
//
//   0x00  u8 resv[0x40]
//   0x40  atomic_be_t<u32> put
//   0x44  atomic_be_t<u32> get
//   0x48  atomic_be_t<u32> ref
//
// Every field is big-endian, because the guest is PPC64 and reads these as
// network-order words. Getting that wrong is silent: the values still look
// plausible, just permuted.
//
// The protocol is two-sided, which is easy to get backwards. From
// `nv406e::set_reference` (NV47/HW/nv406e.cpp):
//
//   void set_reference(context*, u32, u32 arg)
//   {
//       RSX(ctx)->sync();
//       auto& dma = *vm::_ptr<RsxDmaControl>(RSX(ctx)->dma_address);
//       dma.get.release(RSX(ctx)->fifo_ctrl->get_pos());
//       dma.ref.store(arg);
//   }
//
// So the *guest* writes `ref` to request a sync point, and the *hardware*
// answers by writing `get` with the puller's current position. The guest then
// polls `get` to learn the puller has caught up. The guest never writes `get`
// itself in this path.
//
// `put` is the one field the guest pushes: it publishes how far the guest
// staged commands into the DMA window.
// ---------------------------------------------------------------------------

// Field offsets within the control block (sys_rsx.h, RsxDmaControl).
inline constexpr u32 kDmaCtrlPut = 0x40;
inline constexpr u32 kDmaCtrlGet = 0x44;
inline constexpr u32 kDmaCtrlRef = 0x48;
// The struct runs to 0x58 (0x40 reserved + put/get/ref + 3 more words).
inline constexpr u32 kDmaCtrlSize = 0x58;

class DmaControl
{
public:
	explicit DmaControl(FifoControl& fifo)
		: fifo_(fifo)
	{
	}

	// ---- guest side ------------------------------------------------------

	// Publishes the guest's staged command count. This is the release point:
	// the window writes the guest already made must be visible to the puller
	// before this lands.
	void write_put(u32 value);

	// Requests a sync point. The hardware answers by publishing `get`; see
	// `service_sync`.
	void write_ref(u32 value);

	// ---- hardware side ---------------------------------------------------

	// Answers a pending `ref` by writing the puller's position to `get`.
	// Returns true when a sync was serviced, i.e. when `get` was written.
	bool service_sync();

	// True while a guest-written `ref` is still unanswered.
	bool sync_pending() const { return sync_pending_; }

	// ---- raw block access ------------------------------------------------

	// Reads a field by offset within the block, decoded from big-endian.
	// Reserved and out-of-block offsets read as 0.
	u32 read(u32 offset) const;

	// Writes a field by offset, encoded big-endian. Reserved offsets are
	// ignored. Returns false when the offset is outside the block.
	bool write(u32 offset, u32 value);

	// Count of writes that landed on a reserved offset, for diagnostics.
	u32 reserved_writes() const { return reserved_writes_; }

	u32 put() const { return put_; }
	u32 get() const { return get_; }
	u32 ref() const { return ref_; }

private:
	FifoControl& fifo_;
	u32 put_ = 0;
	u32 get_ = 0;
	u32 ref_ = 0;
	bool sync_pending_ = false;
	u32 reserved_writes_ = 0;
};

} // namespace cellforge::rsx
