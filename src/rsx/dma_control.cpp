#include "dma_control.h"

namespace cellforge::rsx {

void DmaControl::write_put(u32 value)
{
	// The guest stages words into the DMA window and then publishes how far it
	// got. `set_put` masks to the window, so a wrapped cursor is fine.
	put_ = value & (kDmaWindowSize - 1);
	fifo_.set_put(put_);
}

void DmaControl::write_ref(u32 value)
{
	// The guest is asking for a sync point; the puller's position is published
	// to `get` in response, not here.
	ref_ = value;
	sync_pending_ = true;
}

bool DmaControl::service_sync()
{
	if (!sync_pending_)
	{
		return false;
	}
	// The hardware side of the handshake. `get` tracks the puller, so the
	// guest can poll it to see how far the FIFO has been consumed.
	get_ = fifo_.get();
	sync_pending_ = false;
	return true;
}

u32 DmaControl::read(u32 offset) const
{
	switch (offset)
	{
	case kDmaCtrlPut:
		return put_;
	case kDmaCtrlGet:
		return get_;
	case kDmaCtrlRef:
		return ref_;
	default:
		// The 0x40 reserved bytes and any offset past the struct read as 0.
		return 0;
	}
}

bool DmaControl::write(u32 offset, u32 value)
{
	if (offset >= kDmaCtrlSize)
	{
		// Not part of the block at all.
		return false;
	}

	switch (offset)
	{
	case kDmaCtrlPut:
		write_put(value);
		return true;
	case kDmaCtrlGet:
		// The guest does not drive `get` in the reference handshake; the
		// hardware publishes it. Treat a guest write as the rewind/recovery
		// hook rather than silently dropping it.
		get_ = value;
		fifo_.set_get(value);
		return true;
	case kDmaCtrlRef:
		write_ref(value);
		return true;
	default:
		reserved_writes_++;
		return true;
	}
}

} // namespace cellforge::rsx
