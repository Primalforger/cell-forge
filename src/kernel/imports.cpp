#include "imports.h"

#include "../device/device_registry.h"
#include "../device/guest_memory.h"
#include "../memory/memory_space.h"
#include "kernel.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <unordered_map>

namespace cellforge::kernel {
namespace {

using device::CallArgs;
using device::CallContext;

u32 write_thread_id(const CallContext& ctx, const CallArgs& args)
{
	if (ctx.memory == nullptr || ctx.kernel == nullptr)
	{
		return device::kCellEfault;
	}
	if (!device::guest_write_be64(*ctx.memory, args.u32_at(0),
	                              static_cast<u64>(ctx.kernel->current_thread_id())))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

constexpr u32 kSpursCoreErrorInval = 0x80410702;
constexpr u32 kSpursCoreErrorPerm = 0x80410709;
constexpr u32 kSpursCoreErrorBusy = 0x8041070a;
constexpr u32 kSpursCoreErrorStat = 0x8041070f;
constexpr u32 kSpursCoreErrorAlign = 0x80410710;
constexpr u32 kSpursCoreErrorNullPointer = 0x80410711;
constexpr u32 kSpursJobErrorInval = 0x80410a02;
constexpr u32 kSpursJobErrorPerm = 0x80410a09;
constexpr u32 kSpursJobErrorAlign = 0x80410a10;
constexpr u32 kSpursJobErrorNullPointer = 0x80410a11;
constexpr u32 kSpursTaskErrorAgain = 0x80410901;
constexpr u32 kSpursTaskErrorInval = 0x80410902;
constexpr u32 kSpursTaskErrorPerm = 0x80410909;
constexpr u32 kSpursTaskErrorBusy = 0x8041090a;
constexpr u32 kSpursTaskErrorStat = 0x8041090f;
constexpr u32 kSpursTaskErrorAlign = 0x80410910;
constexpr u32 kSpursTaskErrorNullPointer = 0x80410911;
constexpr u32 kSpursAttributeSize = 512;
constexpr u32 kSpursJobChainAttributeSize = 0x40;
constexpr u32 kSpursJobChainSize = 0x110;
constexpr u32 kSpursJobGuardSize = 0x80;
constexpr u32 kSpursEventFlagSize = 128;
constexpr u32 kSpursNameMaxLength = 15;
constexpr u32 kSpursFlagExitIfNoWork = 0x00000001;
constexpr u32 kSpursFlagSystemWorkload = 0x02000000;
constexpr u32 kSpursFlagSpuPrintf = 0x10000000;
constexpr u32 kSpursFlagExclusiveNonContext = 0x20000000;
constexpr u32 kSpursFlagMemoryContainerSet = 0x40000000;
constexpr u32 kSpursFlagSecondVersion = 0x00000004;
constexpr u32 kSpursSize = 4096;
constexpr u32 kSpursSize2 = 8192;
constexpr u32 kSpursTasksetSize = 128 * 50;
constexpr u32 kSpursLfQueueSize = 128;
constexpr u32 kSpursTaskInfoBase = 0x80;
constexpr u32 kSpursTaskInfoSize = 48;
constexpr u32 kSpursMaxTasks = 128;
constexpr u8 kSpursFlags1ExitIfNoWork = 0x80;
constexpr u8 kSpursFlags1ThirtyTwoWorkloads = 0x40;
constexpr u32 kDwgFsEventFlagBase = 658;
constexpr u32 kDwgFsEventFlagCount = 5;
constexpr u32 kDwgFsEventFlagStride = 3;
constexpr u64 kDwgFsEventFlagWakeBits = 0x1;
constexpr u32 kDwgSpursKernelElfEa = 0x005c3a80u;
constexpr u32 kDwgSpursKernelEntry = 0x3050u;
constexpr u32 kSpursWklFlagEa = 0x6c;
constexpr u32 kSpursWklSignal1Ea = 0x70;
constexpr u32 kSpursWklSignal2Ea = 0x78;
constexpr u32 kSpursWklEnabledEa = 0xb0;
constexpr u32 kSpursSysSrvPreemptWklIdEa = 0xc0;
constexpr u32 kSpursWklInfoSysSrvEa = 0xd00;
constexpr u32 kSpursSysSrvWorkloadLs = 0x100;
constexpr u32 kSpursSysSrvWorkloadSize = 0x2200;
constexpr u32 kSpursSpuImgEa = 0xd70;

u32 check_spurs_attribute(const CallContext& ctx, u32 attr)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (attr == 0)
	{
		return kSpursCoreErrorNullPointer;
	}
	if ((attr & 7u) != 0)
	{
		return kSpursCoreErrorAlign;
	}
	if (!ctx.memory->valid(attr, kSpursAttributeSize))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 check_spurs_context(const CallContext& ctx, u32 spurs, bool second)
{
	const u32 size = second ? kSpursSize2 : kSpursSize;
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (spurs == 0)
	{
		return kSpursCoreErrorNullPointer;
	}
	if ((spurs & 127u) != 0)
	{
		return kSpursCoreErrorAlign;
	}
	if (!ctx.memory->valid(spurs, size))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 create_spurs_taskset(const CallContext& ctx, u32 spurs, u32 taskset, u64 args,
                         u32 priority_ea, u8 enable_clear_ls, u32 max_contention)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (spurs == 0 || taskset == 0 || priority_ea == 0)
	{
		return kSpursTaskErrorNullPointer;
	}
	if ((spurs & 127u) != 0 || (taskset & 127u) != 0)
	{
		return kSpursTaskErrorAlign;
	}
	if (!ctx.memory->valid(spurs, kSpursSize) ||
	    !ctx.memory->valid(taskset, kSpursTasksetSize))
	{
		return device::kCellEfault;
	}
	std::array<u8, 8> priority{};
	for (u32 i = 0; i < priority.size(); ++i)
	{
		u8 value = 0;
		if (!device::guest_read_u8(*ctx.memory, priority_ea + i, value))
		{
			return device::kCellEfault;
		}
		if (value > 0x0f)
		{
			return kSpursTaskErrorInval;
		}
		priority[i] = value;
	}
	std::array<u8, kSpursTasksetSize> zero{};
	if (!device::guest_write(*ctx.memory, taskset, kSpursTasksetSize, zero.data()) ||
	    !device::guest_write_be64(*ctx.memory, taskset + 0x60, spurs) ||
	    !device::guest_write_be64(*ctx.memory, taskset + 0x68, args) ||
	    !device::guest_write_u8(*ctx.memory, taskset + 0x70, enable_clear_ls) ||
	    !device::guest_write_u8(*ctx.memory, taskset + 0x72, 0x80) ||
	    !device::guest_write_be32(*ctx.memory, taskset + 0x74, 0) ||
	    !device::guest_write_be32(*ctx.memory, taskset + 0x1890, kSpursTasksetSize))
	{
		return device::kCellEfault;
	}
	const u32 wid = 0;
	const u32 workload = spurs + 0xb00 + wid * 0x20;
	u32 enabled = 0;
	if (!device::guest_read_be32(*ctx.memory, spurs + 0xb0, enabled))
	{
		return device::kCellEfault;
	}
	enabled |= 0x80000000u >> wid;
	if (!device::guest_write_u8(*ctx.memory, spurs + 0x50 + wid,
	                            static_cast<u8>(std::min(max_contention, 8u))) ||
	    !device::guest_write_u8(*ctx.memory, spurs + 0x80 + wid, 2) ||
	    !device::guest_write_be32(*ctx.memory, spurs + 0xb0, enabled) ||
	    !device::guest_write_be64(*ctx.memory, workload, 0x200) ||
	    !device::guest_write_be64(*ctx.memory, workload + 8, taskset) ||
	    !device::guest_write_be32(*ctx.memory, workload + 0x10, 0x1e40) ||
	    !device::guest_write(*ctx.memory, workload + 0x18, priority.size(), priority.data()))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 initialize_spurs_lf_queue(const CallContext& ctx, u32 signal, u32 queue, u32 buffer,
                              u32 size, u32 depth, u32 direction)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (queue == 0 || (size != 0 && buffer == 0))
	{
		return kSpursTaskErrorNullPointer;
	}
	if (size > 0x4000 || (size % 16) != 0 || depth == 0 || depth > 0x7fff || direction > 3)
	{
		return kSpursTaskErrorInval;
	}
	if ((queue & 127u) != 0 || (buffer & 15u) != 0)
	{
		return kSpursTaskErrorAlign;
	}
	if (!ctx.memory->valid(queue, kSpursLfQueueSize) ||
	    (size != 0 && !ctx.memory->valid(buffer, size)))
	{
		return device::kCellEfault;
	}
	const bool any_to_any = direction == 3;
	const u64 queue_buffer = any_to_any ? (static_cast<u64>(buffer) | 1ull) : buffer;
	const std::uint16_t queue_end = any_to_any ? 0xffffu : 0u;
	std::array<u8, kSpursLfQueueSize> zero{};
	if (!device::guest_write(*ctx.memory, queue, kSpursLfQueueSize, zero.data()) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0x10, size) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0x14, depth) ||
	    !device::guest_write_be64(*ctx.memory, queue + 0x18, queue_buffer) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0x20, 0xffffffffu) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0x24, direction) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0x28,
	                              any_to_any ? 0xffffffffu : 0u) ||
	    !device::guest_write_be16(*ctx.memory, queue + 0x30, queue_end) ||
	    !device::guest_write_be16(*ctx.memory, queue + 0x50, queue_end) ||
	    !device::guest_write_be64(*ctx.memory, queue + 0x70, signal) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0x78, 0) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0x7c, 0))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 signal_spurs_task_from_queue(const CallContext& ctx, u32 queue);

u32 spurs_lf_queue_push_body(const CallContext& ctx, u32 queue, u32 buffer, u32 is_blocking)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (queue == 0 || buffer == 0)
	{
		return kSpursTaskErrorNullPointer;
	}
	if ((queue & 127u) != 0 || (buffer & 15u) != 0)
	{
		return kSpursTaskErrorAlign;
	}
	u32 size = 0;
	u32 depth = 0;
	u32 direction = 0;
	u64 ring = 0;
	u32 pop01 = 0;
	u32 push01 = 0;
	u32 push23 = 0;
	u64 signal = 0;
	if (!device::guest_read_be32(*ctx.memory, queue + 0x10, size) ||
	    !device::guest_read_be32(*ctx.memory, queue + 0x14, depth) ||
	    !device::guest_read_be32(*ctx.memory, queue + 0x24, direction) ||
	    !device::guest_read_be64(*ctx.memory, queue + 0x18, ring) ||
	    !device::guest_read_be32(*ctx.memory, queue, pop01) ||
	    !device::guest_read_be32(*ctx.memory, queue + 8, push01) ||
	    !device::guest_read_be32(*ctx.memory, queue + 0xc, push23) ||
	    !device::guest_read_be64(*ctx.memory, queue + 0x70, signal))
	{
		return device::kCellEfault;
	}
	if (size == 0 || size > 0x4000 || (size % 16) != 0 || depth == 0 || depth > 0x7fff)
	{
		return kSpursTaskErrorInval;
	}
	if (direction != 2)
	{
		return kSpursTaskErrorPerm;
	}
	const u32 capacity = depth * 2;
	const u32 pop_head = pop01 >> 16;
	const u32 push_tail = push23 & 0xffffu;
	const u32 used = (push_tail + capacity - pop_head) % capacity;
	if (used >= depth)
	{
		return is_blocking != 0 ? kSpursTaskErrorBusy : kSpursTaskErrorAgain;
	}
	const u32 slot = push_tail >= depth ? push_tail - depth : push_tail;
	const u32 ring_ea = static_cast<u32>(ring & ~1ull) + size * slot;
	const u32 next = (push_tail + 1) % capacity;
	std::array<u8, 0x4000> bytes{};
	if (size > bytes.size() || !ctx.memory->valid(buffer, size) ||
	    !ctx.memory->valid(ring_ea, size) ||
	    !device::guest_read(*ctx.memory, buffer, size, bytes.data()) ||
	    !device::guest_write(*ctx.memory, ring_ea, size, bytes.data()) ||
	    !device::guest_write_be32(*ctx.memory, queue + 0xc, (push23 & 0xffff0000u) | next) ||
	    !device::guest_write_be16(*ctx.memory, queue + 8,
	                              static_cast<std::uint16_t>(next)) ||
	    !device::guest_write_be16(*ctx.memory, queue + 0xa, 0))
	{
		return device::kCellEfault;
	}
	signal_spurs_task_from_queue(ctx, queue);
	return device::kCellOk;
}

u32 spurs_lf_queue_pop_body(const CallContext& ctx, u32 queue, u32 buffer, u32 is_blocking)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (queue == 0 || buffer == 0)
	{
		return kSpursTaskErrorNullPointer;
	}
	if ((queue & 127u) != 0 || (buffer & 15u) != 0)
	{
		return kSpursTaskErrorAlign;
	}
	u32 size = 0;
	u32 depth = 0;
	u32 direction = 0;
	u64 ring = 0;
	u32 pop01 = 0;
	u32 pop23 = 0;
	u32 push01 = 0;
	if (!device::guest_read_be32(*ctx.memory, queue + 0x10, size) ||
	    !device::guest_read_be32(*ctx.memory, queue + 0x14, depth) ||
	    !device::guest_read_be32(*ctx.memory, queue + 0x24, direction) ||
	    !device::guest_read_be64(*ctx.memory, queue + 0x18, ring) ||
	    !device::guest_read_be32(*ctx.memory, queue, pop01) ||
	    !device::guest_read_be32(*ctx.memory, queue + 4, pop23) ||
	    !device::guest_read_be32(*ctx.memory, queue + 8, push01))
	{
		return device::kCellEfault;
	}
	if (size == 0 || size > 0x4000 || (size % 16) != 0 || depth == 0 || depth > 0x7fff)
	{
		return kSpursTaskErrorInval;
	}
	if (direction != 1)
	{
		return kSpursTaskErrorPerm;
	}
	const u32 capacity = depth * 2;
	const u32 push_head = push01 >> 16;
	const u32 pop_tail = pop23 & 0xffffu;
	const u32 available = (push_head + capacity - pop_tail) % capacity;
	if (available == 0)
	{
		return is_blocking != 0 ? kSpursTaskErrorBusy : kSpursTaskErrorAgain;
	}
	const u32 slot = pop_tail >= depth ? pop_tail - depth : pop_tail;
	const u32 ring_ea = static_cast<u32>(ring & ~1ull) + size * slot;
	const u32 next = (pop_tail + 1) % capacity;
	std::array<u8, 0x4000> bytes{};
	if (size > bytes.size() || !ctx.memory->valid(buffer, size) ||
	    !ctx.memory->valid(ring_ea, size) ||
	    !device::guest_read(*ctx.memory, ring_ea, size, bytes.data()) ||
	    !device::guest_write(*ctx.memory, buffer, size, bytes.data()) ||
	    !device::guest_write_be32(*ctx.memory, queue + 4, (pop23 & 0xffff0000u) | next) ||
	    !device::guest_write_be16(*ctx.memory, queue, static_cast<std::uint16_t>(next)) ||
	    !device::guest_write_be16(*ctx.memory, queue + 2, 0))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 be32_at(const u8* p)
{
	return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
	       (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

u32 signal_spurs_task_from_queue(const CallContext& ctx, u32 queue)
{
	if (ctx.memory == nullptr || !ctx.memory->valid(queue, kSpursLfQueueSize))
	{
		return device::kCellOk;
	}
	memory::MemorySpace& mem = *ctx.memory;
	u64 signal = 0;
	if (!device::guest_read_be64(mem, queue + 0x70, signal) || signal == 0)
	{
		return device::kCellOk;
	}
	const u32 taskset = static_cast<u32>(signal);
	if (!mem.valid(taskset, kSpursTasksetSize))
	{
		return device::kCellEfault;
	}
	u64 spurs_address = 0;
	u32 wid = 0;
	std::uint16_t workload_signal = 0;
	if (!device::guest_read_be64(mem, taskset + 0x60, spurs_address) ||
	    spurs_address == 0 || spurs_address > 0xffffffffull ||
	    !device::guest_read_be32(mem, taskset + 0x74, wid) || wid >= 16 ||
	    !device::guest_read_be16(mem, static_cast<u32>(spurs_address) + 0x70,
	                             workload_signal))
	{
		return device::kCellEfault;
	}
	workload_signal |= static_cast<std::uint16_t>(0x8000u >> wid);
	if (!device::guest_write_be16(mem, static_cast<u32>(spurs_address) + 0x70,
	                              workload_signal))
	{
		return device::kCellEfault;
	}
	u32 selected = kSpursMaxTasks;
	u32 pending_word = 0;
	u32 running_word = 0;
	for (u32 word = 0; word < 4 && selected == kSpursMaxTasks; ++word)
	{
		if (!device::guest_read_be32(mem, taskset + 0x20 + word * 4, pending_word) ||
		    !device::guest_read_be32(mem, taskset + word * 4, running_word))
		{
			return device::kCellEfault;
		}
		const u32 candidates = pending_word & ~running_word;
		for (u32 bit = 0; bit < 32; ++bit)
		{
			const u32 mask = 0x80000000u >> bit;
			if ((candidates & mask) != 0)
			{
				selected = word * 32 + bit;
				break;
			}
		}
	}
	if (selected == kSpursMaxTasks)
	{
		return device::kCellOk;
	}
	const u32 info = taskset + kSpursTaskInfoBase + selected * kSpursTaskInfoSize;
	std::array<u8, 16> task_args{};
	if (!device::guest_read(mem, info, task_args.size(), task_args.data()))
	{
		return device::kCellEfault;
	}
	const u32 wait_ea = be32_at(task_args.data() + 8);
	const u32 wait_value = 1;
	if (wait_ea != 0 && !device::guest_write_be32(mem, wait_ea, wait_value))
	{
		return device::kCellEfault;
	}
	if (!device::guest_write_be32(mem, 0x00669e00u, wait_value))
	{
		return device::kCellEfault;
	}
	if (ctx.kernel != nullptr)
	{
		for (u32 i = 0; i < kDwgFsEventFlagCount; ++i)
		{
			ctx.kernel->signal_event_flag_pending(
			    kDwgFsEventFlagBase + i * kDwgFsEventFlagStride, kDwgFsEventFlagWakeBits);
		}
	}
	return device::kCellOk;
}

u32 create_spurs_task(const CallContext& ctx, u32 taskset, u32 task_id_ea, u32 elf,
                      u32 context, u32 size, u32 ls_pattern, u32 argument)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (taskset == 0 || elf == 0 || task_id_ea == 0 || argument == 0)
	{
		return kSpursTaskErrorNullPointer;
	}
	if ((taskset & 127u) != 0 || (elf & 15u) != 0 || (context & 127u) != 0)
	{
		return kSpursTaskErrorAlign;
	}
	if (context != 0 && size < 1024)
	{
		return kSpursTaskErrorInval;
	}
	if (!ctx.memory->valid(taskset, kSpursTasksetSize) ||
	    !ctx.memory->valid(task_id_ea, sizeof(u32)) ||
	    !ctx.memory->valid(argument, 16) ||
	    (context != 0 && !ctx.memory->valid(context, size)) ||
	    (ls_pattern != 0 && !ctx.memory->valid(ls_pattern, 16)))
	{
		return device::kCellEfault;
	}
	u32 enabled[4] = {};
	for (u32 i = 0; i < 4; ++i)
	{
		if (!device::guest_read_be32(*ctx.memory, taskset + 0x30 + i * 4, enabled[i]))
		{
			return device::kCellEfault;
		}
	}
	u32 task_id = kSpursMaxTasks;
	for (u32 i = 0; i < 4 && task_id == kSpursMaxTasks; ++i)
	{
		for (u32 bit = 0; bit < 32; ++bit)
		{
			const u32 mask = 0x80000000u >> bit;
			if ((enabled[i] & mask) == 0)
			{
				enabled[i] |= mask;
				task_id = i * 32 + bit;
				break;
			}
		}
	}
	if (task_id == kSpursMaxTasks)
	{
		return kSpursTaskErrorAgain;
	}
	const u32 entry = taskset + kSpursTaskInfoBase + task_id * kSpursTaskInfoSize;
	const u32 alloc_ls_blocks =
	    context != 0 ? (size > 0x3d400u ? 0x7au : ((size - 0x400u) >> 11)) : 0u;
	std::array<u8, 16> arg_bytes{};
	std::array<u8, 16> pattern_bytes{};
	std::array<u8, 16> zero_pattern{};
	if (!device::guest_read(*ctx.memory, argument, 16, arg_bytes.data()))
	{
		return device::kCellEfault;
	}
	if (ls_pattern != 0 && !device::guest_read(*ctx.memory, ls_pattern, 16, pattern_bytes.data()))
	{
		return device::kCellEfault;
	}
	const u8* pattern = ls_pattern != 0 ? pattern_bytes.data() : zero_pattern.data();
	u32 pending[4] = {};
	for (u32 i = 0; i < 4; ++i)
	{
		if (!device::guest_read_be32(*ctx.memory, taskset + 0x20 + i * 4, pending[i]))
		{
			return device::kCellEfault;
		}
	}
	pending[task_id / 32] |= 0x80000000u >> (task_id % 32);
	for (u32 i = 0; i < 4; ++i)
	{
		if (!device::guest_write_be32(*ctx.memory, taskset + 0x20 + i * 4, pending[i]) ||
		    !device::guest_write_be32(*ctx.memory, taskset + 0x30 + i * 4, enabled[i]))
		{
			return device::kCellEfault;
		}
	}
	if (!device::guest_write(*ctx.memory, entry, 16, arg_bytes.data()) ||
	    !device::guest_write_be64(*ctx.memory, entry + 0x10, elf) ||
	    !device::guest_write_be64(*ctx.memory, entry + 0x18,
	                              static_cast<u64>(context) | alloc_ls_blocks) ||
	    !device::guest_write(*ctx.memory, entry + 0x20, 16, pattern) ||
	    !device::guest_write_be32(*ctx.memory, task_id_ea, task_id))
	{
		return device::kCellEfault;
	}
	u64 spurs_address = 0;
	u32 wid = 0;
	std::uint16_t signal = 0;
	if (!device::guest_read_be64(*ctx.memory, taskset + 0x60, spurs_address) ||
	    !device::guest_read_be32(*ctx.memory, taskset + 0x74, wid) || wid >= 16 ||
	    spurs_address == 0 ||
	    !device::guest_read_be16(*ctx.memory, static_cast<u32>(spurs_address) + 0x70, signal))
	{
		return device::kCellEfault;
	}
	signal |= static_cast<std::uint16_t>(0x8000u >> wid);
	if (!device::guest_write_be16(*ctx.memory, static_cast<u32>(spurs_address) + 0x70, signal) ||
	    !device::guest_write_u8(*ctx.memory, static_cast<u32>(spurs_address) + 0xd64, 1))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 check_spurs_job_chain_attribute(const CallContext& ctx, u32 attr)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (attr == 0)
	{
		return kSpursJobErrorNullPointer;
	}
	if ((attr & 7u) != 0)
	{
		return kSpursJobErrorAlign;
	}
	if (!ctx.memory->valid(attr, kSpursJobChainAttributeSize))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 check_spurs_job_chain_context(const CallContext& ctx, u32 job_chain)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (job_chain == 0)
	{
		return kSpursJobErrorNullPointer;
	}
	if ((job_chain & 127u) != 0)
	{
		return kSpursJobErrorAlign;
	}
	if (!ctx.memory->valid(job_chain, kSpursJobChainSize))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

u32 check_spurs_event_flag(const CallContext& ctx, u32 event_flag)
{
	if (ctx.memory == nullptr)
	{
		return device::kCellEfault;
	}
	if (event_flag == 0)
	{
		return kSpursTaskErrorNullPointer;
	}
	if ((event_flag & 127u) != 0)
	{
		return kSpursTaskErrorAlign;
	}
	if (!ctx.memory->valid(event_flag, kSpursEventFlagSize))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

bool spurs_trace_enabled()
{
	const char* value = std::getenv("CELLFORGE_TRACE_SPURS");
	return value != nullptr && value[0] != '\0' && value[0] != '0';
}

bool spurs_auto_wake_enabled()
{
	const char* value = std::getenv("CELLFORGE_SPURS_AUTO_WAKE");
	return value != nullptr && value[0] != '\0' && value[0] != '0';
}

void trace_spurs_bytes(const CallContext& ctx, const char* label, u32 ea, u32 size)
{
	if (ctx.memory == nullptr || ea == 0)
	{
		return;
	}
	u32 available = 0;
	const u32 max = ctx.memory->valid(ea, size) ? size : 0;
	if (max == 0)
	{
		std::fprintf(stderr, "[spurs] %s @0x%08x unavailable\n", label, ea);
		return;
	}
	std::fprintf(stderr, "[spurs] %s @0x%08x\n", label, ea);
	for (available = 0; available < max; available += 16)
	{
		const u32 row = std::min<u32>(16, max - available);
		std::fprintf(stderr, "  %08x:", ea + available);
		for (u32 i = 0; i < row; ++i)
		{
			u8 byte = 0;
			if (!device::guest_read_u8(*ctx.memory, ea + available + i, byte))
			{
				break;
			}
			std::fprintf(stderr, " %02x", byte);
		}
		std::fprintf(stderr, "\n");
	}
}

void trace_spurs_run_chain(const CallContext& ctx, const CallArgs& a, u32 job_chain)
{
	if (!spurs_trace_enabled() || ctx.memory == nullptr)
	{
		return;
	}
	u64 entry = 0;
	u32 workload_id = 0;
	u32 sdk_revision = 0;
	std::uint16_t max_grabbed = 0;
	std::uint16_t descriptor_size = 0;
	device::guest_read_be64(*ctx.memory, job_chain + 0x00, entry);
	device::guest_read_be32(*ctx.memory, job_chain + 0x74, workload_id);
	device::guest_read_be32(*ctx.memory, job_chain + 0x90, sdk_revision);
	device::guest_read_be16(*ctx.memory, job_chain + 0x70, max_grabbed);
	device::guest_read_be16(*ctx.memory, job_chain + 0x72, descriptor_size);
	std::fprintf(stderr,
	             "[spurs] RunJobChain chain=0x%08x entry=0x%016llx workload=%u sdk=0x%x "
	             "max_grabbed=%u descriptor_size=0x%x args=[0x%08x,0x%08x,0x%08x,0x%08x]\n",
	             job_chain, static_cast<unsigned long long>(entry), workload_id, sdk_revision,
	             max_grabbed, descriptor_size, a.u32_at(1), a.u32_at(2), a.u32_at(3),
	             a.u32_at(4));
	trace_spurs_bytes(ctx, "chain", job_chain, 0x110);
	if (entry != 0 && entry <= 0xffffffffull)
	{
		trace_spurs_bytes(ctx, "entry", static_cast<u32>(entry), 0x200);
	}
	trace_spurs_bytes(ctx, "arg1", a.u32_at(1), 0x80);
	trace_spurs_bytes(ctx, "arg2", a.u32_at(2), 0x80);
	trace_spurs_bytes(ctx, "arg3", a.u32_at(3), 0x80);
	trace_spurs_bytes(ctx, "arg4", a.u32_at(4), 0x80);
}

// The ninth and later integer parameters do not fit in r3..r10. The PPC64 ABI
// reserves eight doublewords of parameter save area at r1+0x30 for r3..r10, so
// the first stack argument starts at r1+0x70 and each following slot is eight
// bytes.
u64 spurs_stack_arg(const CallContext& ctx, u32 index)
{
	if (ctx.cpu == nullptr || ctx.memory == nullptr)
	{
		return 0;
	}
	const u64 sp = ctx.cpu->gpr[1];
	if (sp > 0xffffffffull)
	{
		return 0;
	}
	const u64 ea = (sp + 0x70ull + 8ull * index) & ~7ull;
	if (ea > 0xffffffffull)
	{
		return 0;
	}
	u64 value = 0;
	if (!device::guest_read_be64(*ctx.memory, static_cast<u32>(ea), value))
	{
		return 0;
	}
	return value;
}

u32 write_spurs_fields(const CallContext& ctx, u32 spurs, u32 revision, u32 sdk_version,
                       u32 n_spus, u32 spu_priority, u32 ppu_priority, u32 flags,
                       u8 exit_if_no_work, u32 prefix_size,
                       const std::array<u8, kSpursNameMaxLength>& prefix, bool second)
{
	if (revision > 2 || prefix_size > kSpursNameMaxLength || n_spus == 0 || n_spus > 8)
	{
		return kSpursCoreErrorInval;
	}
	const u32 spurs_check = check_spurs_context(ctx, spurs, second);
	if (spurs_check != device::kCellOk)
	{
		return spurs_check;
	}
	const u32 spurs_size = second ? kSpursSize2 : kSpursSize;
	std::array<u8, kSpursSize2> zero{};
	if (!device::guest_write(*ctx.memory, spurs, spurs_size, zero.data()) ||
	    !device::guest_write_be32(*ctx.memory, spurs + 0xda0, revision) ||
	    !device::guest_write_be32(*ctx.memory, spurs + 0xda4, sdk_version) ||
	    !device::guest_write_u8(*ctx.memory, spurs + 0x76,
	                            static_cast<u8>(n_spus)) ||
	    !device::guest_write_be32(*ctx.memory, spurs + 0xd84, spu_priority) ||
	    !device::guest_write_be32(*ctx.memory, spurs + 0xd88, ppu_priority) ||
	    !device::guest_write_be32(*ctx.memory, spurs + 0xd80,
	                              flags | (second ? kSpursFlagSecondVersion : 0) |
	                                  (exit_if_no_work ? kSpursFlagExitIfNoWork : 0)) ||
	    !device::guest_write_u8(*ctx.memory, spurs + 0xd9b,
	                            static_cast<u8>(prefix_size)) ||
	    !device::guest_write(*ctx.memory, spurs + 0xd8c, prefix_size,
	                         prefix.data()) ||
	    !device::guest_write_be32(*ctx.memory, spurs + kSpursWklFlagEa, 0xffffffffu) ||
	    !device::guest_write_be16(*ctx.memory, spurs + kSpursWklSignal1Ea, 0xffffu) ||
	    !device::guest_write_be16(*ctx.memory, spurs + kSpursWklSignal2Ea, 0xffffu) ||
	    !device::guest_write_be32(*ctx.memory, spurs + kSpursWklEnabledEa, 0xffffu) ||
	    !device::guest_write_be64(*ctx.memory, spurs + kSpursWklInfoSysSrvEa,
	                              kSpursSysSrvWorkloadLs) ||
	    !device::guest_write_be32(*ctx.memory, spurs + kSpursWklInfoSysSrvEa + 0x10,
	                              kSpursSysSrvWorkloadSize) ||
	    !device::guest_write_u8(*ctx.memory, spurs + kSpursWklInfoSysSrvEa + 0x14, 0xff) ||
	    !device::guest_write_be64(*ctx.memory, spurs + 0xd20, 0x00000000ffffffffull) ||
	    !device::guest_write_be64(*ctx.memory, spurs + 0xd28, 0x00000000ffffffffull) ||
	    !device::guest_write_be32(*ctx.memory, spurs + kSpursSpuImgEa, 0) ||
	    !device::guest_write_be32(*ctx.memory, spurs + kSpursSpuImgEa + 0x04,
	                              kDwgSpursKernelEntry) ||
	    !device::guest_write_u8(*ctx.memory, spurs + 0x74,
	                            static_cast<u8>((exit_if_no_work ? kSpursFlags1ExitIfNoWork : 0) |
	                                            (second ? kSpursFlags1ThirtyTwoWorkloads : 0))) ||
	    !device::guest_write_u8(*ctx.memory, spurs + 0x77, 0xff))
	{
		return device::kCellEfault;
	}
	for (u32 i = 0; i < 8; ++i)
	{
		if (!device::guest_write_u8(*ctx.memory, spurs + kSpursSysSrvPreemptWklIdEa + i, 0xff))
		{
			return device::kCellEfault;
		}
	}
	if (ctx.kernel != nullptr && ctx.memory != nullptr)
	{
		for (u32 i = 0; i < n_spus; ++i)
		{
			ctx.kernel->load_and_start_spu_elf(*ctx.memory, kDwgSpursKernelElfEa, spurs, i);
		}
	}
	return device::kCellOk;
}

u32 initialize_spurs(const CallContext& ctx, u32 spurs, u32 attr_ea, bool second)
{
	const u32 check = check_spurs_attribute(ctx, attr_ea);
	if (check != device::kCellOk)
	{
		return check;
	}
	u32 revision = 0;
	u32 sdk_version = 0;
	u32 n_spus = 0;
	u32 spu_priority = 0;
	u32 ppu_priority = 0;
	u32 flags = 0;
	u32 prefix_size = 0;
	u8 exit_if_no_work = 0;
	std::array<u8, kSpursNameMaxLength> prefix{};
	if (!device::guest_read_be32(*ctx.memory, attr_ea + 0x00, revision) ||
	    !device::guest_read_be32(*ctx.memory, attr_ea + 0x04, sdk_version) ||
	    !device::guest_read_be32(*ctx.memory, attr_ea + 0x08, n_spus) ||
	    !device::guest_read_be32(*ctx.memory, attr_ea + 0x0c, spu_priority) ||
	    !device::guest_read_be32(*ctx.memory, attr_ea + 0x10, ppu_priority) ||
	    !device::guest_read_u8(*ctx.memory, attr_ea + 0x14, exit_if_no_work) ||
	    !device::guest_read_be32(*ctx.memory, attr_ea + 0x24, prefix_size) ||
	    !device::guest_read_be32(*ctx.memory, attr_ea + 0x28, flags))
	{
		return device::kCellEfault;
	}
	if (prefix_size != 0 &&
	    !device::guest_read(*ctx.memory, attr_ea + 0x15, prefix_size, prefix.data()))
	{
		return device::kCellEfault;
	}
	return write_spurs_fields(ctx, spurs, revision, sdk_version, n_spus, spu_priority,
	                          ppu_priority, flags, exit_if_no_work, prefix_size, prefix,
	                          second);
}

} // namespace

void register_sysprxforuser_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("sysPrxForUser");
	device::Module& mod = *module;

	// sys_initialize_tls(main_thread_id, tls_seg_addr, tls_seg_size,
	// tls_mem_size): the loader's TLS bootstrap. The reference signature also
	// carries a host-only ppu_thread& first argument, so these four are r3..r6.
	mod.add("sys_initialize_tls", [](const CallContext& ctx, const CallArgs& a) {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->initialize_process_tls(*ctx.cpu, a.u32_at(1), a.u32_at(2),
		                                          a.u32_at(3));
	});

	// sys_time_get_system_time(): full-width microseconds, unlike the Cell
	// error ABI most module calls use.
	mod.add("sys_time_get_system_time", [](const CallContext& ctx, const CallArgs&) -> u64 {
		return ctx.kernel != nullptr ? ctx.kernel->system_time_us() : 0;
	});

	// sys_ppu_thread_get_id(u64* thread_id): writes the executing virtual
	// thread id. The reference's u64 out-pointer is the first guest argument.
	mod.add("sys_ppu_thread_get_id", write_thread_id);

	// sys_ppu_thread_create(u64* tid, entry, arg, prio, stacksize, flags,
	// name): the PRX wrapper is the LV2 syscall itself. Stage it on the
	// thread and let the scheduler service it after the far jump, exactly like
	// sys_process_exit. Preserve r3 (the tid out-pointer) because the far-jump
	// trampoline would otherwise overwrite it with this handler's return value
	// before the syscall dispatcher reads it.
	mod.add("sys_ppu_thread_create",
	        [](const CallContext& ctx, const CallArgs& a) -> u64 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		ctx.cpu->syscall = kSysPpuThreadCreate;
		ctx.cpu->halted = true;
		return a.address_at(0);
	});

	// sys_ppu_thread_exit(value): sysPrxForUser re-exports the LV2 syscall
	// (NID 0xaff080a4). Stage it and preserve the value in r3 so the
	// dispatcher records the same exit value a guest `sc` would.
	mod.add("sys_ppu_thread_exit",
	        [](const CallContext& ctx, const CallArgs& a) -> u64 {
		if (ctx.cpu == nullptr)
		{
			return device::kCellEfault;
		}
		ctx.cpu->syscall = kSysPpuThreadExit;
		ctx.cpu->halted = true;
		return a.address_at(0);
	});

	// sys_lwmutex_create(lwmutex, attr): PRX wrapper around _sys_lwmutex_create.
	// Reference: Emu/Cell/Modules/sys_lwmutex_.cpp. The host builds the LV2
	// lwmutex from the attribute block and fills the guest control block.
	mod.add("sys_lwmutex_create", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_create_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	mod.add("sys_lwmutex_lock", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_lock_prx(*ctx.cpu, a.u32_at(0), a.address_at(1));
	});

	mod.add("sys_lwmutex_trylock", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_trylock_prx(*ctx.cpu, a.u32_at(0));
	});

	mod.add("sys_lwmutex_unlock", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_unlock_prx(*ctx.cpu, a.u32_at(0));
	});

	mod.add("sys_lwmutex_destroy", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_destroy_prx(*ctx.cpu, a.u32_at(0));
	});

	// sys_lwcond_create(lwcond, lwmutex, attr): PRX wrapper around
	// _sys_lwcond_create. The reference stores the pairing in the lwcond's
	// guest control block so later operations can find the paired lwmutex.
	mod.add("sys_lwcond_create", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwcond_create_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                         a.u32_at(2));
	});

	mod.add("sys_lwcond_destroy", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwcond_destroy_prx(*ctx.cpu, a.u32_at(0));
	});

	// sys_lwcond_wait(lwcond, timeout): the reference releases the paired
	// lwmutex and parks the caller. This handler does the same and asks the
	// far-jump layer to stop the quantum (`state.blocked`).
	mod.add("sys_lwcond_wait", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwcond_wait_prx(*ctx.cpu, a.u32_at(0),
		                                       a.address_at(1));
	});

	mod.add("sys_lwcond_signal", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwcond_signal_prx(*ctx.cpu, a.u32_at(0));
	});

	mod.add("sys_lwcond_signal_all", [](const CallContext& ctx,
	                                    const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwcond_signal_all_prx(*ctx.cpu, a.u32_at(0));
	});

	// sys_process_exit(status): the reference's PRX wrapper locks the atexit
	// mutex and then calls `_sys_process_exit(ppu, status, 0, 0)`
	// (Emu/Cell/Modules/sysPrxForUser.cpp). There is no atexit hook here, so the
	// observable contract is the syscall: stage it on the thread and let the
	// scheduler service it after the far jump, exactly as a guest `sc` would.
	mod.add("sys_process_exit", [](const CallContext& ctx, const CallArgs& a) -> u64 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		const s32 status = a.s32_at(0);
		ctx.cpu->syscall = kSysProcessExit;
		ctx.cpu->halted = true;
		return static_cast<u64>(static_cast<s64>(status));
	});

	// _sys_process_atexitspawn(func) / _sys_process_at_Exitspawn(func): store
	// the first guest hook in the matching one-shot global.
	mod.add("_sys_process_atexitspawn", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->process_atexitspawn_prx(a.address_at(0));
	});

	mod.add("_sys_process_at_Exitspawn", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->process_at_exitspawn_prx(a.address_at(0));
	});

	mod.add("_sys_heap_create_heap", [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->sys_heap_create_heap()
		                             : device::kCellEfault;
	});

	mod.add("_sys_heap_delete_heap", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->sys_heap_delete_heap(a.u32_at(0))
		                             : device::kCellEfault;
	});

	mod.add("_sys_heap_malloc", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->sys_heap_malloc(a.u32_at(0), a.u32_at(1))
		                             : 0;
	});

	mod.add("_sys_heap_free", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->sys_heap_free(a.u32_at(0), a.u32_at(1))
		                             : device::kCellEfault;
	});

	mod.add("_sys_strlen", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return 0;
		}
		return ctx.kernel->sys_strlen(*ctx.cpu, a.u32_at(0));
	});

	registry.register_module(std::move(module));
}

u32 spurs_event_flag_trywait(const CallContext& ctx, const CallArgs& a)
{
	const u32 event_flag = a.u32_at(0);
	const u32 mask_ea = a.u32_at(1);
	const u32 mode = a.u32_at(2);
	const u32 check = check_spurs_event_flag(ctx, event_flag);
	if (check != device::kCellOk)
	{
		return check;
	}
	if (mask_ea == 0)
	{
		return kSpursTaskErrorNullPointer;
	}
	if (mode > 1)
	{
		return kSpursTaskErrorInval;
	}
	u8 direction = 0;
	std::uint16_t events = 0;
	std::uint16_t mask = 0;
	if (!device::guest_read_u8(*ctx.memory, event_flag + 0x0e, direction) ||
	    !device::guest_read_be16(*ctx.memory, event_flag, events) ||
	    !device::guest_read_be16(*ctx.memory, mask_ea, mask))
	{
		return device::kCellEfault;
	}
	if (direction != 1 && direction != 3)
	{
		return kSpursTaskErrorPerm;
	}
	std::uint16_t relevant = static_cast<std::uint16_t>(events & mask);
	bool ready =
	    (mode == 0) ? relevant != 0 : (mask & static_cast<std::uint16_t>(~relevant)) == 0;
	if (!ready && spurs_auto_wake_enabled())
	{
		events = static_cast<std::uint16_t>(events | mask);
		if (!device::guest_write_be16(*ctx.memory, event_flag, events))
		{
			return device::kCellEfault;
		}
		relevant = mask;
		ready = true;
	}
	if (!ready)
	{
		return kSpursTaskErrorBusy;
	}
	u8 clear_mode = 0;
	if (!device::guest_read_u8(*ctx.memory, event_flag + 0x0f, clear_mode))
	{
		return device::kCellEfault;
	}
	if (clear_mode == 0 && relevant != 0 &&
	    !device::guest_write_be16(*ctx.memory, event_flag,
	                              static_cast<std::uint16_t>(events & ~relevant)))
	{
		return device::kCellEfault;
	}
	if (!device::guest_write_be16(*ctx.memory, mask_ea, relevant))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

void register_cell_spurs_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("cellSpurs");
	device::Module& mod = *module;

	// _cellSpursAttributeInitialize(attr, revision, sdkVersion, nSpus,
	// spuPriority, ppuPriority, exitIfNoWork): zero the 512-byte attribute and
	// publish the caller's values. Attribute fields are XDR, matching RPCS3's
	// CellSpursAttribute layout (cellSpurs.h:333).
	mod.add("_cellSpursAttributeInitialize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		std::array<u8, kSpursAttributeSize> zero{};
		if (!device::guest_write(*ctx.memory, attr, kSpursAttributeSize, zero.data()) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x00, a.u32_at(1)) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x04, a.u32_at(2)) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x08, a.u32_at(3)) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x0c, a.u32_at(4)) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x10, a.u32_at(5)) ||
		    !device::guest_write_u8(*ctx.memory, attr + 0x14,
		                            static_cast<u8>(a.u32_at(6))))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("_cellSpursTasksetAttributeInitialize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		if (ctx.memory == nullptr || attr == 0)
		{
			return kSpursCoreErrorNullPointer;
		}
		if ((attr & 7u) != 0)
		{
			return kSpursCoreErrorAlign;
		}
		const u32 priority_ea = a.u32_at(4);
		std::array<u8, 8> priority{};
		for (u32 i = 0; i < priority.size(); ++i)
		{
			u8 value = 0;
			if (!device::guest_read_u8(*ctx.memory, priority_ea + i, value))
			{
				return device::kCellEfault;
			}
			if (value > 0x0f)
			{
				return kSpursCoreErrorInval;
			}
			priority[i] = value;
		}
		std::array<u8, 512> zero{};
		if (!device::guest_write(*ctx.memory, attr, zero.size(), zero.data()) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x00, a.u32_at(1)) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x04, a.u32_at(2)) ||
		    !device::guest_write_be64(*ctx.memory, attr + 0x08, a.address_at(3)) ||
		    !device::guest_write(*ctx.memory, attr + 0x10, priority.size(),
		                         priority.data()) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x18, a.u32_at(5)) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x20, 6400))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("_cellSpursJobChainAttributeInitialize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(2);
		const u32 check = check_spurs_job_chain_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		const u32 jm_revision = a.u32_at(0);
		const u32 sdk_revision = a.u32_at(1);
		const u64 job_chain_entry = a.address_at(3);
		const std::uint16_t size_job_descriptor =
		    static_cast<std::uint16_t>(a.u32_at(4));
		const std::uint16_t max_grabbed_job =
		    static_cast<std::uint16_t>(a.u32_at(5));
		const u32 priority_ea = a.u32_at(6);
		const u32 max_contention = a.u32_at(7);
		const u8 auto_spu_count = static_cast<u8>(spurs_stack_arg(ctx, 0));
		const u32 tag1 = static_cast<u32>(spurs_stack_arg(ctx, 1));
		const u32 tag2 = static_cast<u32>(spurs_stack_arg(ctx, 2));
		const u8 is_fixed_mem_alloc = static_cast<u8>(spurs_stack_arg(ctx, 3));
		const u32 max_size_job_descriptor =
		    static_cast<u32>(spurs_stack_arg(ctx, 4));
		const u32 init_spu_count = static_cast<u32>(spurs_stack_arg(ctx, 5));

		if (priority_ea == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		std::array<u8, 8> priorities{};
		if (!device::guest_read(*ctx.memory, priority_ea, static_cast<u32>(priorities.size()),
		                         priorities.data()))
		{
			return device::kCellEfault;
		}
		if (job_chain_entry == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		if ((job_chain_entry & 7ull) != 0)
		{
			return kSpursJobErrorAlign;
		}
		if (max_grabbed_job == 0 || max_grabbed_job > 0x10)
		{
			return kSpursJobErrorInval;
		}
		const u32 max_tag = sdk_revision < 0x19000 ? 31 : 30;
		if (tag1 > max_tag || tag2 > max_tag)
		{
			return kSpursJobErrorInval;
		}
		for (const u8 priority : priorities)
		{
			if ((priority & 0xf0) != 0)
			{
				return kSpursJobErrorInval;
			}
		}
		if ((size_job_descriptor % 0x80) != 0 && size_job_descriptor != 64)
		{
			return kSpursJobErrorInval;
		}
		if (auto_spu_count && init_spu_count > 0xff)
		{
			return kSpursJobErrorInval;
		}
		if (max_size_job_descriptor <= 0xff ||
		    max_size_job_descriptor > 0x400 ||
		    (max_size_job_descriptor % 0x80) != 0)
		{
			return kSpursJobErrorInval;
		}

		std::array<u8, kSpursJobChainAttributeSize> zero{};
		if (!device::guest_write(*ctx.memory, attr, static_cast<u32>(zero.size()), zero.data()) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x00, jm_revision) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x04, sdk_revision) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x08, static_cast<u32>(job_chain_entry)) ||
		    !device::guest_write_be16(*ctx.memory, attr + 0x0c,
		                              size_job_descriptor) ||
		    !device::guest_write_be16(*ctx.memory, attr + 0x0e, max_grabbed_job) ||
		    !device::guest_write(*ctx.memory, attr + 0x10, static_cast<u32>(priorities.size()),
		                         priorities.data()) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x18, max_contention) ||
		    !device::guest_write_u8(*ctx.memory, attr + 0x1c, auto_spu_count) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x20, tag1) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x24, tag2) ||
		    !device::guest_write_u8(*ctx.memory, attr + 0x28,
		                            is_fixed_mem_alloc) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x2c,
		                              max_size_job_descriptor) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x30, init_spu_count))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursJobChainAttributeSetName",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_job_chain_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		const u32 name = a.u32_at(1);
		if (name == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		if (!device::guest_write_be32(*ctx.memory, attr + 0x38, name))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursJobChainAttributeSetHaltOnError",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_job_chain_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		if (!device::guest_write_be32(*ctx.memory, attr + 0x34, 1))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursJobChainAttributeSetJobTypeMemoryCheck",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_job_chain_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		if (!device::guest_write_u8(*ctx.memory, attr + 0x3c, 1))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursCreateJobChainWithAttribute",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 spurs = a.u32_at(0);
		const u32 job_chain = a.u32_at(1);
		const u32 attr = a.u32_at(2);
		const u32 attr_check = check_spurs_job_chain_attribute(ctx, attr);
		if (attr_check != device::kCellOk)
		{
			return attr_check;
		}
		const u32 spurs_check = check_spurs_context(ctx, spurs, false);
		if (spurs_check != device::kCellOk)
		{
			return spurs_check;
		}
		const u32 chain_check = check_spurs_job_chain_context(ctx, job_chain);
		if (chain_check != device::kCellOk)
		{
			return chain_check;
		}

		u32 jm_revision = 0;
		u32 sdk_revision = 0;
		u32 job_chain_entry = 0;
		std::uint16_t size_job_descriptor = 0;
		std::uint16_t max_grabbed_job = 0;
		u32 tag1 = 0;
		u32 tag2 = 0;
		u8 is_fixed_mem_alloc = 0;
		u32 max_size_job_descriptor = 0;
		u32 init_spu_count = 0;
		u8 job_memory_check = 0;
		if (!device::guest_read_be32(*ctx.memory, attr + 0x00, jm_revision) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x04, sdk_revision) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x08, job_chain_entry) ||
		    !device::guest_read_be16(*ctx.memory, attr + 0x0c,
		                             size_job_descriptor) ||
		    !device::guest_read_be16(*ctx.memory, attr + 0x0e, max_grabbed_job) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x20, tag1) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x24, tag2) ||
		    !device::guest_read_u8(*ctx.memory, attr + 0x28,
		                           is_fixed_mem_alloc) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x2c,
		                             max_size_job_descriptor) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x30, init_spu_count) ||
		    !device::guest_read_u8(*ctx.memory, attr + 0x3c, job_memory_check))
		{
			return device::kCellEfault;
		}
		if (job_chain_entry == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		if ((job_chain_entry & 7u) != 0)
		{
			return kSpursJobErrorAlign;
		}
		if (jm_revision != 2 && jm_revision != 3)
		{
			return kSpursJobErrorInval;
		}

		std::array<u8, kSpursJobChainSize> zero{};
		const u8 fixed_bits = static_cast<u8>(
		    (is_fixed_mem_alloc ? 0x80u : 0u) |
		    (((max_size_job_descriptor - 0x100u) / 128u & 7u) << 4));
		static u32 next_workload = 0;
		const u32 workload_id = next_workload++ % 16;
		if (!device::guest_write(*ctx.memory, job_chain,
		                         static_cast<u32>(zero.size()), zero.data()) ||
		    !device::guest_write_be64(*ctx.memory, job_chain + 0x00,
		                              job_chain_entry) ||
		    !device::guest_write_u8(*ctx.memory, job_chain + 0x28,
		                            static_cast<u8>(init_spu_count)) ||
		    !device::guest_write_u8(*ctx.memory, job_chain + 0x2a,
		                            static_cast<u8>(tag1)) ||
		    !device::guest_write_u8(*ctx.memory, job_chain + 0x2b,
		                            static_cast<u8>(tag2)) ||
		    !device::guest_write_u8(*ctx.memory, job_chain + 0x2c, fixed_bits) ||
		    !device::guest_write_u8(*ctx.memory, job_chain + 0x2d,
		                            static_cast<u8>(jm_revision)) ||
		    !device::guest_write_be16(*ctx.memory, job_chain + 0x70,
		                              max_grabbed_job) ||
		    !device::guest_write_be16(*ctx.memory, job_chain + 0x72,
		                              size_job_descriptor) ||
		    !device::guest_write_be32(*ctx.memory, job_chain + 0x74, workload_id) ||
		    !device::guest_write_be64(*ctx.memory, job_chain + 0x78, spurs) ||
		    !device::guest_write_be32(*ctx.memory, job_chain + 0x90,
		                              sdk_revision) ||
		    !device::guest_write_u8(*ctx.memory, job_chain + 0x94,
		                            static_cast<u8>(job_memory_check << 1)))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursGetJobChainId",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 job_chain = a.u32_at(0);
		const u32 id = a.u32_at(1);
		const u32 check = check_spurs_job_chain_context(ctx, job_chain);
		if (check != device::kCellOk)
		{
			return check;
		}
		if (id == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		u32 workload_id = 0;
		if (!device::guest_read_be32(*ctx.memory, job_chain + 0x74, workload_id) ||
		    !device::guest_write_be32(*ctx.memory, id, workload_id))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	// cellSpursShutdownJobChain(jobChain): validate the chain and retire its
	// workload. CellForge has no SPU job scheduler yet, so this is a validated
	// no-op, matching the accepted run signal above.
	mod.add("cellSpursShutdownJobChain",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 job_chain = a.u32_at(0);
		const u32 check = check_spurs_job_chain_context(ctx, job_chain);
		if (check != device::kCellOk)
		{
			return check;
		}
		u32 workload_id = 0;
		if (!device::guest_read_be32(*ctx.memory, job_chain + 0x74, workload_id))
		{
			return device::kCellEfault;
		}
		if (workload_id >= 32)
		{
			return kSpursJobErrorInval;
		}
		return device::kCellOk;
	});

	// cellSpursJoinJobChain(jobChain): wait for a chain's workload to finish.
	// With no SPU job scheduler the accepted run signal never leaves work, so
	// the join completes after validating the chain.
	mod.add("cellSpursJoinJobChain",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 job_chain = a.u32_at(0);
		const u32 check = check_spurs_job_chain_context(ctx, job_chain);
		if (check != device::kCellOk)
		{
			return check;
		}
		u32 workload_id = 0;
		if (!device::guest_read_be32(*ctx.memory, job_chain + 0x74, workload_id))
		{
			return device::kCellEfault;
		}
		if (workload_id >= 32)
		{
			return kSpursJobErrorInval;
		}
		return device::kCellOk;
	});

	// cellSpursRunJobChain(jobChain): validate the chain and wake its SPURS
	// workload. CellForge has no SPU job scheduler yet, so the ready signal is
	// accepted without launching a workload.
	mod.add("cellSpursRunJobChain",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 job_chain = a.u32_at(0);
		const u32 check = check_spurs_job_chain_context(ctx, job_chain);
		if (check != device::kCellOk)
		{
			return check;
		}
		u32 workload_id = 0;
		u8 jm_revision = 0;
		if (!device::guest_read_be32(*ctx.memory, job_chain + 0x74, workload_id) ||
		    !device::guest_read_u8(*ctx.memory, job_chain + 0x2d, jm_revision))
		{
			return device::kCellEfault;
		}
		trace_spurs_run_chain(ctx, a, job_chain);
		if (workload_id >= 32)
		{
			return kSpursJobErrorInval;
		}
		if (jm_revision <= 1)
		{
			return kSpursJobErrorPerm;
		}
		return device::kCellOk;
	});

	// cellSpursJobGuardInitialize(jobChain, jobGuard, notifyCount,
	// requestSpuCount, autoReset): publish the guard's counters and owning
	// chain; the charge/notify bookkeeping happens in the SPU workloads.
	// Layout follows RPCS3's CellSpursJobGuard (cellSpurs.h:572).
	mod.add("cellSpursJobGuardInitialize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 job_chain = a.u32_at(0);
		const u32 job_guard = a.u32_at(1);
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		if (job_chain == 0 || job_guard == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		if ((job_guard & 127u) != 0)
		{
			return kSpursJobErrorAlign;
		}
		const u32 chain_check = check_spurs_job_chain_context(ctx, job_chain);
		if (chain_check != device::kCellOk)
		{
			return chain_check;
		}
		if (!ctx.memory->valid(job_guard, kSpursJobGuardSize))
		{
			return device::kCellEfault;
		}
		const u32 notify_count = a.u32_at(2);
		const u32 request_spu_count = a.u32_at(3);
		const u32 auto_reset = a.u32_at(4);
		std::array<u8, kSpursJobGuardSize> zero{};
		if (!device::guest_write(*ctx.memory, job_guard,
		                         static_cast<u32>(zero.size()), zero.data()) ||
		    !device::guest_write_be32(*ctx.memory, job_guard + 0x04,
		                              notify_count) ||
		    !device::guest_write_be32(*ctx.memory, job_guard + 0x08,
		                              notify_count) ||
		    !device::guest_write_be32(*ctx.memory, job_guard + 0x0c, job_chain) ||
		    !device::guest_write_be32(*ctx.memory, job_guard + 0x10,
		                              request_spu_count) ||
		    !device::guest_write_be32(*ctx.memory, job_guard + 0x20, auto_reset))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	// cellSpursJobGuardNotify(jobGuard): consume one pending notify. The guard
	// starts with notifyCount credits and returns a stat error once drained.
	// Without an SPU job scheduler there is no workload to kick.
	mod.add("cellSpursJobGuardNotify",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 job_guard = a.u32_at(0);
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		if (job_guard == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		if ((job_guard & 127u) != 0)
		{
			return kSpursJobErrorAlign;
		}
		if (!ctx.memory->valid(job_guard, kSpursJobGuardSize))
		{
			return device::kCellEfault;
		}
		u32 notify_count = 0;
		if (!device::guest_read_be32(*ctx.memory, job_guard + 0x04, notify_count))
		{
			return device::kCellEfault;
		}
		if (notify_count == 0)
		{
			return kSpursCoreErrorStat;
		}
		if (!device::guest_write_be32(*ctx.memory, job_guard + 0x04, notify_count - 1u))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	// cellSpursJobGuardReset(jobGuard): restore the initial notify credits.
	mod.add("cellSpursJobGuardReset",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 job_guard = a.u32_at(0);
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		if (job_guard == 0)
		{
			return kSpursJobErrorNullPointer;
		}
		if ((job_guard & 127u) != 0)
		{
			return kSpursJobErrorAlign;
		}
		if (!ctx.memory->valid(job_guard, kSpursJobGuardSize))
		{
			return device::kCellEfault;
		}
		u32 initial_count = 0;
		if (!device::guest_read_be32(*ctx.memory, job_guard + 0x08, initial_count) ||
		    !device::guest_write_be32(*ctx.memory, job_guard + 0x04, initial_count))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	// _cellSpursEventFlagInitialize(spurs, taskset, eventFlag, clearMode,
	// direction): one of spurs/taskset selects the owning context. The SPU
	// wait-slot bookkeeping is unused without SPU workloads, so initializing
	// the header and ownership fields is enough.
	mod.add("_cellSpursEventFlagInitialize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 spurs = a.u32_at(0);
		const u32 taskset = a.u32_at(1);
		const u32 event_flag = a.u32_at(2);
		const u32 clear_mode = a.u32_at(3);
		const u32 direction = a.u32_at(4);
		if (spurs == 0 && taskset == 0)
		{
			return kSpursTaskErrorNullPointer;
		}
		const u32 check = check_spurs_event_flag(ctx, event_flag);
		if (check != device::kCellOk)
		{
			return check;
		}
		if (clear_mode > 1 || direction > 3)
		{
			return kSpursTaskErrorInval;
		}
		std::array<u8, kSpursEventFlagSize> zero{};
		if (!device::guest_write(*ctx.memory, event_flag,
		                         static_cast<u32>(zero.size()), zero.data()) ||
		    !device::guest_write_be64(*ctx.memory, event_flag + 0x70,
		                              taskset != 0 ? taskset : spurs))
		{
			return device::kCellEfault;
		}
		const u8 invalid_port = 0xff;
		const u8 is_iwl = taskset != 0 ? 0 : 1;
		const u8 direction8 = static_cast<u8>(direction);
		const u8 clear_mode8 = static_cast<u8>(clear_mode);
		if (!device::guest_write(*ctx.memory, event_flag + 0x0c, 1,
		                         &invalid_port) ||
		    !device::guest_write(*ctx.memory, event_flag + 0x0d, 1, &is_iwl) ||
		    !device::guest_write(*ctx.memory, event_flag + 0x0e, 1,
		                         &direction8) ||
		    !device::guest_write(*ctx.memory, event_flag + 0x0f, 1,
		                         &clear_mode8))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	// cellSpursEventFlagAttachLv2EventQueue(eventFlag): allocate the LV2 queue
	// that wakes a PPU waiter. CellForge's host event queues carry the id.
	mod.add("cellSpursEventFlagAttachLv2EventQueue",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 check = check_spurs_event_flag(ctx, a.u32_at(0));
		if (check != device::kCellOk)
		{
			return check;
		}
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		const u32 event_flag = a.u32_at(0);
		u8 direction = 0;
		u8 spu_port = 0;
		if (!device::guest_read_u8(*ctx.memory, event_flag + 0x0e, direction) ||
		    !device::guest_read_u8(*ctx.memory, event_flag + 0x0c, spu_port))
		{
			return device::kCellEfault;
		}
		if (direction != 1 && direction != 3)
		{
			return kSpursTaskErrorPerm;
		}
		if (spu_port != 0xff)
		{
			return kSpursTaskErrorStat;
		}
		u32 queue_id = 0;
		if (ctx.kernel->create_event_queue(0, kEventQueuePpu, 1, queue_id) !=
		    static_cast<s32>(device::kCellOk))
		{
			return kSpursTaskErrorBusy;
		}
		const u8 port = 0;
		if (!device::guest_write_be32(*ctx.memory, event_flag + 0x7c,
		                              queue_id) ||
		    !device::guest_write_be32(*ctx.memory, event_flag + 0x78, 0) ||
		    !device::guest_write(*ctx.memory, event_flag + 0x0c, 1, &port))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursEventFlagDetachLv2EventQueue",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 check = check_spurs_event_flag(ctx, a.u32_at(0));
		if (check != device::kCellOk)
		{
			return check;
		}
		const u32 event_flag = a.u32_at(0);
		u8 direction = 0;
		u8 spu_port = 0;
		if (!device::guest_read_u8(*ctx.memory, event_flag + 0x0e, direction) ||
		    !device::guest_read_u8(*ctx.memory, event_flag + 0x0c, spu_port))
		{
			return device::kCellEfault;
		}
		if (direction != 1 && direction != 3)
		{
			return kSpursTaskErrorPerm;
		}
		if (spu_port == 0xff)
		{
			return kSpursTaskErrorStat;
		}
		const u8 invalid = 0xff;
		if (!device::guest_write(*ctx.memory, event_flag + 0x0c, 1, &invalid))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursEventFlagGetDirection",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 check = check_spurs_event_flag(ctx, a.u32_at(0));
		if (check != device::kCellOk)
		{
			return check;
		}
		u8 direction = 0;
		if (!device::guest_read_u8(*ctx.memory, a.u32_at(0) + 0x0e, direction))
		{
			return device::kCellEfault;
		}
		const u32 out = direction;
		if (!device::guest_write_be32(*ctx.memory, a.u32_at(1), out))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursEventFlagGetClearMode",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 check = check_spurs_event_flag(ctx, a.u32_at(0));
		if (check != device::kCellOk)
		{
			return check;
		}
		u8 clear_mode = 0;
		if (!device::guest_read_u8(*ctx.memory, a.u32_at(0) + 0x0f, clear_mode))
		{
			return device::kCellEfault;
		}
		const u32 out = clear_mode;
		if (!device::guest_write_be32(*ctx.memory, a.u32_at(1), out))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursEventFlagGetTasksetAddress",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 check = check_spurs_event_flag(ctx, a.u32_at(0));
		if (check != device::kCellOk)
		{
			return check;
		}
		u8 is_iwl = 0;
		u64 addr = 0;
		if (!device::guest_read_u8(*ctx.memory, a.u32_at(0) + 0x0d, is_iwl) ||
		    !device::guest_read_be64(*ctx.memory, a.u32_at(0) + 0x70, addr))
		{
			return device::kCellEfault;
		}
		const u32 out = is_iwl != 0 ? 0 : static_cast<u32>(addr);
		if (!device::guest_write_be32(*ctx.memory, a.u32_at(1), out))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursEventFlagClear",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 check = check_spurs_event_flag(ctx, a.u32_at(0));
		if (check != device::kCellOk)
		{
			return check;
		}
		std::uint16_t events = 0;
		if (!device::guest_read_be16(*ctx.memory, a.u32_at(0), events))
		{
			return device::kCellEfault;
		}
		events &= static_cast<std::uint16_t>(~a.u32_at(1));
		if (!device::guest_write_be16(*ctx.memory, a.u32_at(0), events))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursEventFlagSet",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 check = check_spurs_event_flag(ctx, a.u32_at(0));
		if (check != device::kCellOk)
		{
			return check;
		}
		const u32 event_flag = a.u32_at(0);
		u8 direction = 0;
		if (!device::guest_read_u8(*ctx.memory, event_flag + 0x0e, direction))
		{
			return device::kCellEfault;
		}
		if (direction != 1 && direction != 3)
		{
			return kSpursTaskErrorPerm;
		}
		std::uint16_t events = 0;
		if (!device::guest_read_be16(*ctx.memory, event_flag, events))
		{
			return device::kCellEfault;
		}
		events |= static_cast<std::uint16_t>(a.u32_at(1));
		if (!device::guest_write_be16(*ctx.memory, event_flag, events))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursEventFlagTryWait",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return spurs_event_flag_trywait(ctx, a);
	});

	// Blocking wait is approximated as a poll: without SPU workloads the
	// emulator cannot reliably wake a parked PPU thread, so an unmet condition
	// reports BUSY instead of suspending the caller.
	mod.add("cellSpursEventFlagWait",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return spurs_event_flag_trywait(ctx, a);
	});

	mod.add("cellSpursInitialize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 n_spus = a.u32_at(1);
		const u32 spu_priority = a.u32_at(2);
		const u32 ppu_priority = a.u32_at(3);
		const u8 exit_if_no_work = a.u32_at(4) != 0 ? 1u : 0u;
		std::array<u8, kSpursNameMaxLength> prefix{};
		return write_spurs_fields(ctx, a.u32_at(0), 0, 0, n_spus, spu_priority,
		                          ppu_priority, 0, exit_if_no_work, 0, prefix, false);
	});

	mod.add("cellSpursInitializeWithAttribute",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return initialize_spurs(ctx, a.u32_at(0), a.u32_at(1), false);
	});

	mod.add("cellSpursInitializeWithAttribute2",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return initialize_spurs(ctx, a.u32_at(0), a.u32_at(1), true);
	});

	mod.add("cellSpursFinalize", [](const CallContext&, const CallArgs&) -> u32 {
		return device::kCellOk;
	});

	mod.add("cellSpursAttributeSetNamePrefix",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 prefix = a.u32_at(1);
		const u32 size = a.u32_at(2);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		if (prefix == 0)
		{
			return kSpursCoreErrorNullPointer;
		}
		if (size > kSpursNameMaxLength)
		{
			return kSpursCoreErrorInval;
		}
		std::array<u8, kSpursNameMaxLength> name{};
		if (size != 0 && !device::guest_read(*ctx.memory, prefix, size, name.data()))
		{
			return device::kCellEfault;
		}
		if ((size != 0 &&
		     !device::guest_write(*ctx.memory, attr + 0x15, size, name.data())) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x24, size))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursAttributeSetMemoryContainerForSpuThread",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		u32 flags = 0;
		if (!device::guest_read_be32(*ctx.memory, attr + 0x28, flags))
		{
			return device::kCellEfault;
		}
		if ((flags & kSpursFlagExclusiveNonContext) != 0)
		{
			return kSpursCoreErrorStat;
		}
		if (!device::guest_write_be32(*ctx.memory, attr + 0x2c, a.u32_at(1)) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x28,
		                              flags | kSpursFlagMemoryContainerSet))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursAttributeEnableSpuPrintfIfAvailable",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		u32 flags = 0;
		if (!device::guest_read_be32(*ctx.memory, attr + 0x28, flags) ||
		    !device::guest_write_be32(*ctx.memory, attr + 0x28,
		                              flags | kSpursFlagSpuPrintf))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursAttributeSetSpuThreadGroupType",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const s32 type = a.s32_at(1);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		u32 flags = 0;
		if (!device::guest_read_be32(*ctx.memory, attr + 0x28, flags))
		{
			return device::kCellEfault;
		}
		if (type == 0x18)
		{
			if ((flags & kSpursFlagMemoryContainerSet) != 0)
			{
				return kSpursCoreErrorStat;
			}
			flags |= kSpursFlagExclusiveNonContext;
		}
		else if (type == 0)
		{
			flags &= ~kSpursFlagExclusiveNonContext;
		}
		else
		{
			return kSpursCoreErrorInval;
		}
		if (!device::guest_write_be32(*ctx.memory, attr + 0x28, flags))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursAttributeEnableSystemWorkload",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 priority_ea = a.u32_at(1);
		const u32 max_spu = a.u32_at(2);
		const u32 preemptible_ea = a.u32_at(3);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		u32 n_spus = 0;
		u32 flags = 0;
		u8 exit_if_no_work = 0;
		std::array<u8, 8> priority{};
		std::array<u8, 8> preemptible{};
		if (!device::guest_read_be32(*ctx.memory, attr + 0x08, n_spus) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x28, flags) ||
		    !device::guest_read_u8(*ctx.memory, attr + 0x14, exit_if_no_work) ||
		    n_spus > priority.size() || priority_ea == 0 || preemptible_ea == 0 ||
		    !device::guest_read(*ctx.memory, priority_ea, 8, priority.data()) ||
		    !device::guest_read(*ctx.memory, preemptible_ea, 8, preemptible.data()))
		{
			return n_spus == 0 ? kSpursCoreErrorInval : device::kCellEfault;
		}
		if (n_spus == 0)
		{
			return kSpursCoreErrorInval;
		}
		for (u32 i = 0; i < n_spus; ++i)
		{
			if (priority[i] != 1)
			{
				continue;
			}
			if (max_spu == 0)
			{
				return kSpursCoreErrorInval;
			}
			if (n_spus == 1 || exit_if_no_work)
			{
				return kSpursCoreErrorPerm;
			}
			if ((flags & kSpursFlagSystemWorkload) != 0)
			{
				return kSpursCoreErrorBusy;
			}
			u32 preemptible_mask = 0;
			for (u32 j = 0; j < n_spus; ++j)
			{
				if (preemptible[j] != 0)
				{
					preemptible_mask |= (1u << j);
				}
			}
			if (!device::guest_write_be32(*ctx.memory, attr + 0x28,
			                              flags | kSpursFlagSystemWorkload) ||
			    !device::guest_write(*ctx.memory, attr + 0x38, 8,
			                         priority.data()) ||
			    !device::guest_write_be32(*ctx.memory, attr + 0x40, max_spu) ||
			    !device::guest_write_be32(*ctx.memory, attr + 0x44,
			                              preemptible_mask))
			{
				return device::kCellEfault;
			}
			return device::kCellOk;
		}
		return kSpursCoreErrorInval;
	});

	mod.add("cellSpursTasksetAttributeSetName",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		if (a.u32_at(1) == 0)
		{
			return kSpursCoreErrorNullPointer;
		}
		if (!device::guest_write_be32(*ctx.memory, attr + 0x1c, a.u32_at(1)))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursTasksetAttributeSetTasksetSize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(0);
		const u32 check = check_spurs_attribute(ctx, attr);
		if (check != device::kCellOk)
		{
			return check;
		}
		if (!device::guest_write_be32(*ctx.memory, attr + 0x20, a.u32_at(1)))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSpursCreateTaskset",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return create_spurs_taskset(ctx, a.u32_at(0), a.u32_at(1), a.address_at(2),
		                            a.u32_at(3), 0, a.u32_at(4));
	});

	mod.add("cellSpursCreateTasksetWithAttribute",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		const u32 attr = a.u32_at(2);
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		if (attr == 0)
		{
			return kSpursTaskErrorNullPointer;
		}
		if ((attr & 7u) != 0)
		{
			return kSpursTaskErrorAlign;
		}
		if (!ctx.memory->valid(attr, kSpursAttributeSize))
		{
			return device::kCellEfault;
		}
		u32 revision = 0;
		u64 args = 0;
		u32 max_contention = 0;
		u32 enable_clear_ls = 0;
		if (!device::guest_read_be32(*ctx.memory, attr + 0x00, revision) ||
		    !device::guest_read_be64(*ctx.memory, attr + 0x08, args) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x18, max_contention) ||
		    !device::guest_read_be32(*ctx.memory, attr + 0x24, enable_clear_ls))
		{
			return device::kCellEfault;
		}
		if (revision != 1)
		{
			return kSpursTaskErrorInval;
		}
		return create_spurs_taskset(ctx, a.u32_at(0), a.u32_at(1), args, attr + 0x10,
		                            enable_clear_ls > 0 ? 1u : 0u, max_contention);
	});

	mod.add("_cellSpursLFQueueInitialize",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return initialize_spurs_lf_queue(ctx, a.u32_at(0), a.u32_at(1), a.u32_at(2),
		                                 a.u32_at(3), a.u32_at(4), a.u32_at(5));
	});

	mod.add("cellSpursCreateTask", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return create_spurs_task(ctx, a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3),
		                         a.u32_at(4), a.u32_at(5), a.u32_at(6));
	});

	mod.add("_cellSpursLFQueuePushBody",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return spurs_lf_queue_push_body(ctx, a.u32_at(0), a.u32_at(1), a.u32_at(2));
	});

	mod.add("_cellSpursLFQueuePopBody",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return spurs_lf_queue_pop_body(ctx, a.u32_at(0), a.u32_at(1), a.u32_at(2));
	});

	const auto spurs_no_op = [](const CallContext&, const CallArgs&) -> u32 {
		return device::kCellOk;
	};
	for (const char* name : {
	         "cellSpursCreateTaskWithAttribute", "cellSpursSetPriorities",
	         "cellSpursSetMaxContention", "cellSpursJoinTaskset",
	         "cellSpursShutdownTaskset", "_cellSpursTaskAttributeInitialize",
	         "cellSpursLFQueueAttachLv2EventQueue",
	         "cellSpursLFQueueDetachLv2EventQueue", "cellSpursQueueDetachLv2EventQueue",
	         "_cellSpursQueueInitialize",
	         "cellSpursTaskExitCodeGet", "cellSpursTaskExitCodeInitialize",
	         "cellSpursDetachLv2EventQueue", "cellSpursQueuePopBody",
	         "cellSpursQueuePushBody",
	         "cellSpursTaskAttributeSetExitCodeContainer",
	         "cellSpursAttachLv2EventQueue",
	         "cellSpursQueueAttachLv2EventQueue"})
	{
		mod.add(name, spurs_no_op);
	}

	registry.register_module(std::move(module));
}

void register_sys_fs_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("sys_fs");
	device::Module& mod = *module;

	// cellFsOpen(path, flags, fd*, arg, size) forwards to sys_fs_open with a
	// mode derived from O_CREAT. The reference validates fd before the syscall.
	mod.add("cellFsOpen", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_open_prx(*ctx.cpu, a.u32_at(0), a.s32_at(1),
		                                    a.u32_at(2), a.u32_at(3),
		                                    a.address_at(4));
	});

	mod.add("cellFsRead", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_read_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                    a.address_at(2), a.u32_at(3));
	});

	mod.add("cellFsWrite", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_write_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                     a.address_at(2), a.u32_at(3));
	});

	mod.add("cellFsClose", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_close_prx(*ctx.cpu, a.u32_at(0));
	});

	mod.add("cellFsLseek", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_lseek_prx(*ctx.cpu, a.u32_at(0),
		                                     static_cast<s64>(a.raw(1)),
		                                     a.u32_at(2), a.u32_at(3));
	});

	mod.add("cellFsFstat", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_fstat_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	mod.add("cellFsStat", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_stat_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	mod.add("cellFsMkdir", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_mkdir_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	mod.add("cellFsFsync", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_fsync_prx(*ctx.cpu, a.u32_at(0));
	});

	mod.add("cellFsFtruncate", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_ftruncate_prx(*ctx.cpu, a.u32_at(0),
		                                         static_cast<u64>(a.raw(1)));
	});

	registry.register_module(std::move(module));
}

void register_cell_gcm_sys_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("cellGcmSys");
	device::Module& mod = *module;

	// _cellGcmInitBody(context**, cmdSize, ioSize, ioAddress): allocates the
	// guest context/control blocks and publishes the context address.
	mod.add("_cellGcmInitBody", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_init_body(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                      a.u32_at(2), a.u32_at(3));
	});

	// cellGcmSetUserHandler(handler): records the RSX user-command handler.
	// There is no user-command dispatch yet; the return value is void.
	mod.add("cellGcmSetUserHandler",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel != nullptr)
		{
			ctx.kernel->cell_gcm_set_user_handler(a.u32_at(0));
			if (std::getenv("CELLFORGE_TRACE_GCM_HANDLERS") != nullptr)
			{
				std::fprintf(stderr, "cellGcmSetUserHandler(0x%08x)\n",
				             a.u32_at(0));
			}
		}
		return device::kCellOk;
	});

	// cellGcmSetVBlankHandler(handler): the kernel invokes this from its
	// virtual 60 Hz VBlank clock, fast-forwarding guest time when every thread
	// is blocked. The return value is void.
	mod.add("cellGcmSetVBlankHandler",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel != nullptr)
		{
			ctx.kernel->cell_gcm_set_vblank_handler(a.u32_at(0));
			if (std::getenv("CELLFORGE_TRACE_GCM_HANDLERS") != nullptr)
			{
				std::fprintf(stderr, "cellGcmSetVBlankHandler(0x%08x)\n",
				             a.u32_at(0));
			}
		}
		return device::kCellOk;
	});

	// cellGcmSetFlipHandler(handler): records the flip-completion callback.
	// Flips complete synchronously in CellForge, so it runs as soon as the flip
	// command retires; the return value is void.
	mod.add("cellGcmSetFlipHandler",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel != nullptr)
		{
			ctx.kernel->cell_gcm_set_flip_handler(a.u32_at(0));
			if (std::getenv("CELLFORGE_TRACE_GCM_HANDLERS") != nullptr)
			{
				std::fprintf(stderr, "cellGcmSetFlipHandler(0x%08x)\n",
				             a.u32_at(0));
			}
		}
		return device::kCellOk;
	});

	// cellGcmCallback(context, count): hidden function descriptor installed in
	// CellGcmContextData.callback by _cellGcmInitBody. The guest invokes it
	// through an indirect function-descriptor call when the FIFO fills.
	mod.add("cellGcmCallback",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_callback(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	},
	        device::ExportFlags::hidden);

	// cellGcmAddressToOffset(address, offset*): local memory maps from
	// 0xC0000000, IO memory from the address passed to _cellGcmInitBody.
	mod.add("cellGcmAddressToOffset", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_address_to_offset(*ctx.cpu, a.u32_at(0),
		                                              a.u32_at(1));
	});

	mod.add("cellGcmGetConfiguration", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_get_configuration(*ctx.cpu, a.u32_at(0));
	});

	mod.add("cellGcmGetControlRegister", [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_get_control_register()
		                             : 0;
	});

	mod.add("cellGcmGetLabelAddress", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_get_label_address(a.u32_at(0))
		                             : 0;
	});

	mod.add("cellGcmGetTimeStamp", [](const CallContext& ctx, const CallArgs& a) -> u64 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_get_time_stamp(a.u32_at(0))
		                             : 0;
	});

	mod.add("cellGcmGetDefaultCommandWordSize",
	        [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr
		           ? ctx.kernel->cell_gcm_get_default_command_word_size()
		           : 0;
	});

	mod.add("cellGcmGetDefaultSegmentWordSize",
	        [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr
		           ? ctx.kernel->cell_gcm_get_default_segment_word_size()
		           : 0;
	});

	mod.add("cellGcmSetDefaultFifoSize", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_default_fifo_size(a.u32_at(0),
		                                                  a.u32_at(1));
	});

	mod.add("cellGcmSetDisplayBuffer", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_display_buffer(
		    a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3), a.u32_at(4));
	});

	mod.add("cellGcmGetFlipStatus", [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_get_flip_status() : 0;
	});

	mod.add("cellGcmResetFlipStatus", [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_reset_flip_status()
		                             : device::kCellEfault;
	});

	mod.add("cellGcmSetFlipMode", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_set_flip_mode(a.u32_at(0))
		                             : device::kCellEfault;
	});

	mod.add("cellGcmSetDebugOutputLevel",
	        [](const CallContext&, const CallArgs&) -> u32 { return device::kCellOk; });

	mod.add("cellGcmGetTiledPitchSize", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_get_tiled_pitch_size(a.u32_at(0))
		                             : 0;
	});

	mod.add("cellGcmSetTileInfo", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr
		           ? ctx.kernel->cell_gcm_set_tile_info(a.u32_at(0), a.u32_at(1), a.u32_at(2),
		                                                a.u32_at(3), a.u32_at(4), a.u32_at(5),
		                                                a.u32_at(6), a.u32_at(7))
		           : device::kCellEfault;
	});

	mod.add("cellGcmBindTile", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_bind_tile(a.u32_at(0))
		                             : device::kCellEfault;
	});

	mod.add("cellGcmUnbindTile", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_unbind_tile(a.u32_at(0))
		                             : device::kCellEfault;
	});

	mod.add("cellGcmBindZcull", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr
		           ? ctx.kernel->cell_gcm_bind_zcull(
		                 a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3), a.u32_at(4),
		                 a.u32_at(5), a.u32_at(6), a.u32_at(7), a.u32_at(8), a.u32_at(9),
		                 a.u32_at(10), a.u32_at(11))
		           : device::kCellEfault;
	});

	// cellGcmSetZcull has the same arguments as cellGcmBindZcull but returns
	// void. The guest ignores the result, so the std::uint64_t-returning
	// handler can share the kernel's zcull bookkeeping.
	mod.add("cellGcmSetZcull", [](const CallContext& ctx, const CallArgs& a) -> std::uint64_t {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_bind_zcull(
		    a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3), a.u32_at(4),
		    a.u32_at(5), a.u32_at(6), a.u32_at(7), a.u32_at(8), a.u32_at(9),
		    a.u32_at(10), a.u32_at(11));
	});

	mod.add("cellGcmUnbindZcull", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_unbind_zcull(a.u32_at(0))
		                             : device::kCellEfault;
	});

	mod.add("cellGcmMapMainMemory", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_map_main_memory(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                            a.u32_at(2));
	});

	mod.add("_cellGcmSetFlipCommand", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_flip_command(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	mod.add("_cellGcmSetFlipCommandWithWaitLabel",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_flip_command_with_wait_label(
		    *ctx.cpu, a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3));
	});

	mod.add("_cellGcmFunc15", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_func15(a.u32_at(0))
		                             : device::kCellEfault;
	});

	registry.register_module(std::move(module));
}

void register_cell_sysmodule_exports(device::DeviceRegistry& registry)
{
	auto load_counts = std::make_shared<std::unordered_map<u32, u32>>();
	auto module = std::make_unique<device::Module>("cellSysmodule");
	device::Module& mod = *module;

	// CellForge does not load the underlying PRX images yet; keep the guest's
	// reference-counting semantics so load/is-loaded/unload sequences succeed.
	mod.add("cellSysmoduleLoadModule",
	        [load_counts](const CallContext&, const CallArgs& a) -> u32 {
		const u32 id = a.u32_at(0);
		if (id == 0x58 || id == 0xffff)
		{
			return 0x80012002;
		}
		++(*load_counts)[id];
		return device::kCellOk;
	});

	mod.add("cellSysmoduleUnloadModule",
	        [load_counts](const CallContext&, const CallArgs& a) -> u32 {
		const u32 id = a.u32_at(0);
		if (id == 0x58 || id == 0xffff)
		{
			return 0x80012002;
		}
		auto it = load_counts->find(id);
		if (it != load_counts->end() && it->second > 0)
		{
			--it->second;
		}
		return device::kCellOk;
	});

	mod.add("cellSysmoduleIsLoaded",
	        [load_counts](const CallContext&, const CallArgs& a) -> u32 {
		const u32 id = a.u32_at(0);
		if (id == 0x58 || id == 0xffff)
		{
			return 0x80012002;
		}
		auto it = load_counts->find(id);
		return it != load_counts->end() && it->second > 0 ? device::kCellOk
		                                                 : 0x80012003;
	});

	registry.register_module(std::move(module));
}

void register_cell_sysutil_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("cellSysutil");
	device::Module& mod = *module;

	// cellVideoOutGetNumberOfDevice(videoOut): one device on the primary
	// output, none on the secondary, matching RPCS3. The count is returned
	// directly (not through a pointer), and 1 is a non-error value.
	mod.add("cellVideoOutGetNumberOfDevice",
	        [](const CallContext&, const CallArgs& a) -> u32 {
		const u32 video_out = a.u32_at(0);
		if (video_out == 0)
		{
			return 1;
		}
		if (video_out == 1)
		{
			return 0;
		}
		return 0x8002b221u;
	});

	// cellVideoOutGetState(videoOut, deviceIndex, state*): report the primary
	// output as an enabled 720p/16:9 RGB display.
	mod.add("cellVideoOutGetState", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_video_out_get_state(*ctx.cpu, a.u32_at(0),
		                                            a.u32_at(1), a.u32_at(2));
	});

	// cellVideoOutGetResolution(resolutionId, resolution*): fill the 16-bit
	// width/height pair the sample uses for its display buffers.
	mod.add("cellVideoOutGetResolution",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_video_out_get_resolution(*ctx.cpu, a.u32_at(0),
		                                                 a.u32_at(1));
	});

	// cellVideoOutConfigure(videoOut, config*, option*, waitForEvent).
	mod.add("cellVideoOutConfigure", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_video_out_configure(*ctx.cpu, a.u32_at(0),
		                                            a.u32_at(1), a.u32_at(2),
		                                            a.u32_at(3));
	});

	// cellSysutilRegisterCallback(slot, func, userdata): four callback slots,
	// matching RPCS3's cellSysutil callback table.
	mod.add("cellAudioOutConfigure",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		if (a.u32_at(0) > 0)
		{
			return 0x8002b245u;
		}
		return a.u32_at(1) == 0 ? 0x8002b242u : device::kCellOk;
	});

	mod.add("cellAudioOutGetState",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		if (a.u32_at(0) > 0)
		{
			return 0x8002b245u;
		}
		const u32 state_ea = a.u32_at(2);
		if (state_ea == 0)
		{
			return 0x8002b242u;
		}
		std::array<u8, 20> state{};
		state[12] = 0;
		state[13] = 2;
		state[14] = 4;
		if (!device::guest_write(*ctx.memory, state_ea, state.size(), state.data()) ||
		    !device::guest_write_be32(*ctx.memory, state_ea + 16, 1))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellVideoOutGetResolutionAvailability",
	        [](const CallContext&, const CallArgs&) -> u32 { return 1; });

	const auto sysutil_no_op = [](const CallContext&, const CallArgs&) -> u32 {
		return device::kCellOk;
	};
	for (const char* name : {"cellSysCacheMount", "cellMsgDialogClose",
	                         "cellSysutilEnableBgmPlayback",
	                         "cellMsgDialogOpenErrorCode", "cellMsgDialogAbort",
	                         "cellSysutilGetBgmPlaybackStatus2",
	                         "cellMsgDialogOpen2",
	                         "cellMsgDialogProgressBarReset",
	                         "cellMsgDialogProgressBarInc",
	                         "cellMsgDialogProgressBarSetMsg",
	                         "cellSysutilDisableBgmPlayback",
	                         "cellSysutilGetBgmPlaybackStatus"})
	{
		mod.add(name, sysutil_no_op);
	}

	mod.add("cellAudioOutGetConfiguration",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		if (a.u32_at(0) > 0)
		{
			return 0x8002b245u;
		}
		const u32 config_ea = a.u32_at(1);
		if (config_ea == 0)
		{
			return 0x8002b242u;
		}
		for (u32 i = 0; i < 16; ++i)
		{
			if (!device::guest_write_u8(*ctx.memory, config_ea + i, 0))
			{
				return device::kCellEfault;
			}
		}
		if (!device::guest_write_u8(*ctx.memory, config_ea, 2) ||
		    !device::guest_write_be32(*ctx.memory, config_ea + 12, 0))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});

	mod.add("cellSysutilRegisterCallback",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_sysutil_register_callback(a.u32_at(0),
		                                                  a.u32_at(1),
		                                                  a.u32_at(2));
	});

	mod.add("cellSysutilUnregisterCallback",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_sysutil_unregister_callback(a.u32_at(0));
	});

	mod.add("cellSysutilCheckCallback",
	        [](const CallContext& ctx, const CallArgs&) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_sysutil_check_callback(*ctx.cpu);
	});

	// cellSysutilGetSystemParamInt(id, s32* value) /
	// cellSysutilGetSystemParamString(id, buf, size): host configuration values
	// backed by the emulator's deterministic defaults. Current-username reads
	// the virtual HDD home so a seeded system profile is honoured.
	mod.add("cellSysutilGetSystemParamInt",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_sysutil_get_system_param_int(*ctx.cpu, a.u32_at(0),
		                                                     a.u32_at(1));
	});
	mod.add("cellSysutilGetSystemParamString",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_sysutil_get_system_param_string(
		    *ctx.cpu, a.u32_at(0), a.u32_at(1), a.address_at(2));
	});

	mod.add("cellSaveDataGetEnableOverlay",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.memory == nullptr)
		{
			return device::kCellEfault;
		}
		const u32 enable_ea = a.u32_at(0);
		if (enable_ea == 0)
		{
			return kCellSaveDataErrorParam;
		}
		if (!device::guest_write_be32(*ctx.memory, enable_ea, 0))
		{
			return device::kCellEfault;
		}
		return device::kCellOk;
	});
	mod.add("cellSaveDataEnableOverlay",
	        [](const CallContext&, const CallArgs&) -> u32 { return device::kCellOk; });

	registry.register_module(std::move(module));
}

void register_cell_game_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("cellGame");
	device::Module& mod = *module;

	// cellGameBootCheck(type*, attributes*, size*, dirName): classify the boot
	// as a disc title when the virtual Blu-ray root holds PS3_GAME/PARAM.SFO,
	// otherwise as an HDD title named by the configured title id.
	mod.add("cellGameBootCheck", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_game_boot_check(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                        a.u32_at(2), a.u32_at(3));
	});

	// cellGameDataCheck(type, dirName, size): probe a game-data directory
	// under /dev_hdd0/game and report CELL_GAME_RET_NONE when it is absent.
	mod.add("cellGameDataCheck", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_game_data_check(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                        a.u32_at(2));
	});

	mod.add("cellGameGetParamInt",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_game_get_param_int(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});
	mod.add("cellGameGetParamString",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_game_get_param_string(*ctx.cpu, a.u32_at(0),
		                                              a.u32_at(1), a.u32_at(2));
	});

	// cellGameContentPermit(contentInfoPath*, usrdirPath*): the two 128-byte
	// buffers games use to locate their mounted content.
	mod.add("cellGameContentPermit",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_game_content_permit(*ctx.cpu, a.u32_at(0),
		                                            a.u32_at(1));
	});

	registry.register_module(std::move(module));
}

void register_cell_save_data_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("cellSaveData");
	device::Module& mod = *module;

	// The non-callback list-item queries are implemented over the virtual
	// title store. `cellSaveDataGetListItem` addresses the current user.
	mod.add("cellSaveDataGetListItem",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_save_data_get_list_item(
		    *ctx.cpu, 0, a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3),
		    a.u32_at(4));
	});
	mod.add("cellSaveDataUserGetListItem",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_save_data_get_list_item(
		    *ctx.cpu, a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3),
		    a.u32_at(4), a.u32_at(5));
	});

	auto unsupported_save = [](const CallContext&, const CallArgs&) -> u32 {
		return kCellSaveDataErrorNotSupported;
	};
	for (const char* name : {
	         "cellSaveDataUserFixedExport", "cellSaveDataUserFixedImport",
	         "cellSaveDataUserListExport", "cellSaveDataUserListImport",
	         "cellSaveDataFixedExport", "cellSaveDataFixedImport",
	         "cellSaveDataListExport", "cellSaveDataListImport"})
	{
		mod.add(name, unsupported_save);
	}

	auto auto_save_data = [](bool load, bool userdata) {
		return [load, userdata](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			return ctx.kernel->cell_save_data_auto(
			    *ctx.cpu, load, a.u32_at(0), a.address_at(1), a.u32_at(2),
			    a.address_at(3), a.address_at(4), a.address_at(5),
			    a.u32_at(6), userdata ? a.u32_at(7) : 0u);
		};
	};
	auto user_auto_save_data = [](bool load) {
		return [load](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			return ctx.kernel->cell_save_data_auto(
			    *ctx.cpu, load, a.u32_at(0), a.address_at(2), a.u32_at(3),
			    a.address_at(4), a.address_at(5), a.address_at(6),
			    a.u32_at(7), 0u, a.u32_at(1));
		};
	};
	auto fixed_save_data = [](bool load, bool userdata) {
		return [load, userdata](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			return ctx.kernel->cell_save_data_fixed(
			    *ctx.cpu, load, a.u32_at(0), a.address_at(1), a.address_at(2),
			    a.address_at(3), a.address_at(4), a.address_at(5),
			    a.u32_at(6), userdata ? a.u32_at(7) : 0u);
		};
	};
	auto user_fixed_save_data = [](bool load) {
		return [load](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			return ctx.kernel->cell_save_data_fixed(
			    *ctx.cpu, load, a.u32_at(0), a.address_at(2), a.address_at(3),
			    a.address_at(4), a.address_at(5), a.address_at(6),
			    a.u32_at(7), 0u, a.u32_at(1));
		};
	};
	mod.add("cellSaveDataAutoSave", auto_save_data(false, false));
	mod.add("cellSaveDataAutoLoad", auto_save_data(true, false));
	mod.add("cellSaveDataAutoSave2", auto_save_data(false, true));
	mod.add("cellSaveDataAutoLoad2", auto_save_data(true, true));
	mod.add("cellSaveDataUserAutoSave", user_auto_save_data(false));
	mod.add("cellSaveDataUserAutoLoad", user_auto_save_data(true));
	mod.add("cellSaveDataFixedSave", fixed_save_data(false, false));
	mod.add("cellSaveDataFixedLoad", fixed_save_data(true, false));
	mod.add("cellSaveDataFixedSave2", fixed_save_data(false, true));
	mod.add("cellSaveDataFixedLoad2", fixed_save_data(true, true));
	mod.add("cellSaveDataUserFixedSave", user_fixed_save_data(false));
	mod.add("cellSaveDataUserFixedLoad", user_fixed_save_data(true));

	auto list_save_data = [](bool load, bool userdata) {
		return [load, userdata](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			return ctx.kernel->cell_save_data_list(
			    *ctx.cpu, load, a.u32_at(0), a.address_at(1), a.address_at(2),
			    a.address_at(3), a.address_at(4), a.address_at(5),
			    a.u32_at(6), userdata ? a.u32_at(7) : 0u);
		};
	};
	auto user_list_save_data = [](bool load) {
		return [load](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			return ctx.kernel->cell_save_data_list(
			    *ctx.cpu, load, a.u32_at(0), a.address_at(2), a.address_at(3),
			    a.address_at(4), a.address_at(5), a.address_at(6),
			    a.u32_at(7), 0u, a.u32_at(1));
		};
	};
	auto list_auto_save_data = [](bool load, bool user) {
		return [load, user](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			const u32 shift = user ? 1u : 0u;
			return ctx.kernel->cell_save_data_list_auto(
			    *ctx.cpu, load, a.u32_at(0), a.u32_at(1 + shift),
			    a.address_at(2 + shift), a.address_at(3 + shift),
			    a.address_at(4 + shift), a.address_at(5 + shift),
			    a.address_at(6 + shift), user ? 0u : a.u32_at(7), 0u,
			    user ? a.u32_at(1) : 0u);
		};
	};
	mod.add("cellSaveDataListSave", list_save_data(false, false));
	mod.add("cellSaveDataListLoad", list_save_data(true, false));
	mod.add("cellSaveDataListSave2", list_save_data(false, true));
	mod.add("cellSaveDataListLoad2", list_save_data(true, true));
	mod.add("cellSaveDataUserListSave", user_list_save_data(false));
	mod.add("cellSaveDataUserListLoad", user_list_save_data(true));
	mod.add("cellSaveDataListAutoSave", list_auto_save_data(false, false));
	mod.add("cellSaveDataListAutoLoad", list_auto_save_data(true, false));
	mod.add("cellSaveDataUserListAutoSave", list_auto_save_data(false, true));
	mod.add("cellSaveDataUserListAutoLoad", list_auto_save_data(true, true));

	auto fixed_delete = [](bool user) {
		return [user](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			const u32 shift = user ? 1u : 0u;
			return ctx.kernel->cell_save_data_fixed_delete(
			    *ctx.cpu, a.address_at(0 + shift), a.address_at(1 + shift),
			    a.address_at(2 + shift), a.address_at(3 + shift),
			    a.u32_at(4 + shift), a.u32_at(5 + shift),
			    user ? a.u32_at(0) : 0u);
		};
	};
	auto list_delete = [](bool user) {
		return [user](const CallContext& ctx, const CallArgs& a) -> u32 {
			if (ctx.cpu == nullptr || ctx.kernel == nullptr)
			{
				return device::kCellEfault;
			}
			const u32 shift = user ? 1u : 0u;
			return ctx.kernel->cell_save_data_list_delete(
			    *ctx.cpu, a.address_at(0 + shift), a.address_at(1 + shift),
			    a.address_at(2 + shift), a.address_at(3 + shift),
			    a.u32_at(4 + shift), a.u32_at(5 + shift),
			    user ? a.u32_at(0) : 0u);
		};
	};
	auto delete_all = [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_save_data_delete(a.u32_at(0));
	};
	mod.add("cellSaveDataFixedDelete", fixed_delete(false));
	mod.add("cellSaveDataUserFixedDelete", fixed_delete(true));
	mod.add("cellSaveDataListDelete", list_delete(false));
	mod.add("cellSaveDataUserListDelete", list_delete(true));
	mod.add("cellSaveDataDelete", delete_all);
	mod.add("cellSaveDataDelete2", delete_all);

	registry.register_module(std::move(module));
}

void register_sce_np_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("sceNp");
	device::Module& mod = *module;

	const auto no_op = [](const CallContext&, const CallArgs&) -> u32 {
		return device::kCellOk;
	};
	for (const char* name : {
	         "sceNpBasicSendMessageGui", "sceNpBasicGetFriendListEntry",
	         "sceNpScoreGetRankingByRangeAsync", "sceNpScoreDestroyTitleCtx",
	         "sceNpScoreSetTimeout", "sceNpScoreInit", "sceNpLookupAbortTransaction",
	         "sceNpScoreGetRankingByNpIdAsync",
	         "sceNpBasicRegisterContextSensitiveHandler", "sceNpTerm",
	         "sceNpManagerUnregisterCallback", "sceNpLookupDestroyTitleCtx",
	         "sceNpBasicSetPresenceDetails2", "sceNpLookupInit",
	         "sceNpBasicRecvMessageAttachmentLoad",
	         "sceNpManagerGetContentRatingFlag", "sceNpScoreCreateTransactionCtx",
	         "sceNpLookupSetTimeout", "sceNpBasicGetBlockListEntryCount",
	         "sceNpLookupPollAsync", "sceNpBasicRecvMessageCustom",
	         "sceNpManagerRequestTicket2", "sceNpLookupTerm",
	         "sceNpLookupTitleSmallStorageAsync", "sceNpScoreTerm",
	         "sceNpManagerGetEntitlementById", "sceNpScorePollAsync",
	         "sceNpBasicUnregisterHandler", "sceNpDrmIsAvailable",
	         "sceNpBasicGetFriendListEntryCount", "sceNpScoreCreateTitleCtx",
	         "sceNpBasicAddPlayersHistoryAsync", "sceNpInit",
	         "sceNpManagerGetNetworkTime", "sceNpManagerGetOnlineId",
	         "sceNpScoreDestroyTransactionCtx", "sceNpLookupCreateTitleCtx",
	         "sceNpProfileCallGui", "sceNpUtilCmpNpId", "sceNpScoreGetGameDataAsync",
	         "sceNpBasicGetEvent", "sceNpManagerRegisterCallback",
	         "sceNpLookupCreateTransactionCtx", "sceNpManagerGetChatRestrictionFlag",
	         "sceNpScoreAbortTransaction", "sceNpScoreRecordScoreAsync",
	         "sceNpBasicGetBlockListEntry", "sceNpScoreRecordGameDataAsync",
	         "sceNpLookupDestroyTransactionCtx", "sceNpManagerGetNpId"})
	{
		mod.add(name, no_op);
	}

	mod.add("sceNpManagerGetStatus",
	        [](const CallContext&, const CallArgs&) -> u32 {
		        return static_cast<u32>(-1);
	        });

	registry.register_module(std::move(module));
}

void register_startup_compatibility_exports(device::DeviceRegistry& registry)
{
	const auto no_op = [](const CallContext&, const CallArgs&) -> u32 {
		return device::kCellOk;
	};
	{
		auto module = std::make_unique<device::Module>("cellAtrac");
		device::Module& m = *module;
		m.add_as("cellAtracSetSecondBuffer", 0x06ddb53eu, no_op);
		m.add_as("cellAtracGetChannel", 0x0f9667b6u, no_op);
		m.add_as("cellAtracCreateDecoderExt", 0x2642d4ccu, no_op);
		m.add_as("cellAtracGetStreamDataInfo", 0x2bfff084u, no_op);
		m.add_as("cellAtracAddStreamData", 0x46cfc013u, no_op);
		m.add_as("cellAtracGetMaxSample", 0x5f62d546u, no_op);
		m.add_as("cellAtracSetDataAndGetMemSize", 0x66afc68eu, no_op);
		m.add_as("cellAtracDeleteDecoder", 0x761cb9beu, no_op);
		m.add_as("cellAtracResetPlayPosition", 0x7772eb2bu, no_op);
		m.add_as("cellAtracSetLoopNum", 0x78ba5c41u, no_op);
		m.add_as("cellAtracDecode", 0x8eb0e65fu, no_op);
		m.add_as("cellAtracIsSecondBufferNeeded", 0x99efe171u, no_op);
		m.add_as("cellAtracGetBufferInfoForResetting", 0x99fb73d1u, no_op);
		m.add_as("cellAtracGetLoopInfo", 0xab6b6dbfu, no_op);
		m.add_as("cellAtracGetInternalErrorInfo", 0xb5c11938u, no_op);
		m.add_as("cellAtracGetSecondBufferInfo", 0xbe07f05eu, no_op);
		m.add_as("cellAtracGetVacantSize", 0xc9a95fcbu, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellHttp");
		device::Module& m = *module;
		m.add_as("cellHttpInit", 0x250c386cu, no_op);
		m.add_as("cellHttpsInit", 0x522180bcu, no_op);
		m.add_as("cellHttpEndCookie", 0x61b2badeu, no_op);
		m.add_as("cellHttpInitCookie", 0x9638f766u, no_op);
		m.add_as("cellHttpEnd", 0xd276ff1fu, no_op);
		m.add_as("cellHttpsEnd", 0xe6d4202fu, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellMusicUtility");
		device::Module& m = *module;
		m.add_as("cellMusicSetSelectionContext2", 0x2bdc5d6bu, no_op);
		m.add_as("cellMusicSetVolume2", 0x4014c246u, no_op);
		m.add_as("cellMusicGetPlaybackStatus2", 0x648b7611u, no_op);
		m.add_as("cellMusicFinalize2", 0x7be4dc31u, no_op);
		m.add_as("cellMusicGetSelectionContext2", 0x8793ef97u, no_op);
		m.add_as("cellMusicSetPlaybackCommand2", 0x98947a6eu, no_op);
		m.add_as("cellMusicSelectContents2", 0xad04cdddu, no_op);
		m.add_as("cellMusicInitialize2", 0xbe50b11eu, no_op);
		m.add_as("cellMusicGetVolume2", 0xf9073a24u, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellNetCtl");
		device::Module& m = *module;
		m.add_as("cellNetCtlNetStartDialogLoadAsync", 0x04459230u, no_op);
		m.add_as("cellGameUpdateCheckStartAsyncEx", 0x0791015fu, no_op);
		m.add_as("cellNetCtlAddHandler", 0x0ce13c6bu, no_op);
		m.add_as("cellNetCtlNetStartDialogUnloadAsync", 0x0f1f13d3u, no_op);
		m.add_as("cellNetCtlTerm", 0x105ee2cbu, no_op);
		m.add_as("cellGameUpdateTerm", 0x10dae56du, no_op);
		m.add_as("cellNetCtlDelHandler", 0x901815c3u, no_op);
		m.add_as("cellGameUpdateInit", 0x99ab1a26u, no_op);
		m.add_as("cellNetCtlInit", 0xbd5a59fcu, no_op);
		m.add_as("cellGameUpdateCheckFinishAsyncEx", 0xf463981cu, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellResc");
		device::Module& m = *module;
		m.add_as("cellRescSetDsts", 0x10db5b1au, no_op);
		m.add_as("cellRescAdjustAspectRatio", 0x22ae06d8u, no_op);
		m.add_as("cellRescSetDisplayMode", 0x23134710u, no_op);
		m.add_as("cellRescSetConvertAndFlip", 0x25c107e6u, no_op);
		m.add_as("cellRescExit", 0x2ea3061eu, no_op);
		m.add_as("cellRescSetFlipHandler", 0x2ea94661u, no_op);
		m.add_as("cellRescInit", 0x516ee89eu, no_op);
		m.add_as("cellRescGetBufferSize", 0x5a338cdbu, no_op);
		m.add_as("cellRescSetSrc", 0x6cd0f95fu, no_op);
		m.add_as("cellRescSetBufferAddress", 0x8107277cu, no_op);
		m.add_as("cellRescVideoOutResolutionId2RescBufferMode", 0xd1ca0503u, no_op);
		m.add_as("cellRescSetVBlankHandler", 0xd3758645u, no_op);
		m.add_as("cellRescCreateInterlaceTable", 0xe0cef79eu, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellRtc");
		device::Module& m = *module;
		m.add_as("cellRtcTickAddMinutes", 0x2f010bfau, no_op);
		m.add_as("cellRtcTickAddDays", 0x75744e2au, no_op);
		m.add_as("cellRtcSetTick", 0x99b13034u, no_op);
		m.add_as("cellRtcGetCurrentTick", 0x9dafc0d9u, no_op);
		m.add_as("cellRtcConvertUtcToLocalTime", 0xc48d5002u, no_op);
		m.add_as("cellRtcGetTick", 0xc7bdb7ebu, no_op);
		m.add_as("cellRtcTickAddSeconds", 0xccce71bdu, no_op);
		m.add_as("cellRtcTickAddHours", 0xd41d3bd2u, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellSearchUtility");
		device::Module& m = *module;
		m.add_as("cellSearchGetMusicSelectionContext", 0x025ce169u, no_op);
		m.add_as("cellSearchStartListSearch", 0x0a4c8295u, no_op);
		m.add_as("cellSearchGetContentInfoByOffset", 0x3b210319u, no_op);
		m.add_as("cellSearchStartContentSearchInList", 0x64fb0b76u, no_op);
		m.add_as("cellSearchEnd", 0x774033d6u, no_op);
		m.add_as("cellSearchFinalize", 0xbfab7616u, no_op);
		m.add_as("cellSearchInitialize", 0xc81ccf8au, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellSpursJq");
		device::Module& m = *module;
		m.add_as("cellSpursJobQueueAttributeInitialize", 0x43ddab4fu, no_op);
		m.add_as("cellSpursShutdownJobQueue", 0x8c97a96cu, no_op);
		m.add_as("cellSpursJoinJobQueue", 0x8ce4cffau, no_op);
		m.add_as("_cellSpursCreateJobQueueWithJobDescriptorPool", 0x983be7fcu, no_op);
		m.add_as("_cellSpursJobQueuePort2CopyPushJobBody", 0xc39173a4u, no_op);
		m.add_as("cellSpursJobQueuePort2Destroy", 0xc485d207u, no_op);
		m.add_as("_cellSpursJobQueuePort2PushJobBody", 0xcf89f218u, no_op);
		m.add_as("cellSpursJobQueuePort2Create", 0xf11fe0f1u, no_op);
		m.add_as("cellSpursJobQueuePort2Sync", 0xfacb3cedu, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellSsl");
		device::Module& m = *module;
		m.add_as("cellSslEnd", 0x1650aea4u, no_op);
		m.add_as("cellSslCertificateLoader", 0x571afacau, no_op);
		m.add_as("cellSslInit", 0xfb02c9d2u, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellSync");
		device::Module& m = *module;
		m.add_as("cellSyncQueueInitialize", 0x3929948du, no_op);
		m.add_as("cellSyncQueueSize", 0x4da349b2u, no_op);
		m.add_as("cellSyncQueuePop", 0x4da6d7e0u, no_op);
		m.add_as("cellSyncMutexUnlock", 0x91f2b7b0u, no_op);
		m.add_as("cellSyncQueueClear", 0xa5362e73u, no_op);
		m.add_as("cellSyncMutexInitialize", 0xa9072deeu, no_op);
		m.add_as("cellSyncMutexTryLock", 0xd06918c4u, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellSysutilAvc2");
		device::Module& m = *module;
		m.add_as("cellSysutilAvc2GetPlayerInfo", 0x02c5417au, no_op);
		m.add_as("cellSysutilAvc2SetVoiceMuting", 0x14937714u, no_op);
		m.add_as("cellSysutilAvc2StartVoiceDetection", 0x16ff9ba0u, no_op);
		m.add_as("cellSysutilAvc2UnloadAsync", 0x17481336u, no_op);
		m.add_as("cellSysutilAvc2StopVoiceDetection", 0x178982d9u, no_op);
		m.add_as("cellSysutilAvc2LoadAsync", 0x1d73ab8cu, no_op);
		m.add_as("cellSysutilAvc2JoinChatRequest", 0x712d51d6u, no_op);
		m.add_as("cellSysutilAvc2StartStreaming", 0x74d22119u, no_op);
		m.add_as("cellSysutilAvc2InitParam", 0x89456724u, no_op);
		m.add_as("cellSysutilAvc2LeaveChatRequest", 0x97b2da6au, no_op);
		m.add_as("cellSysutilAvc2IsMicAttached", 0xa26aa437u, no_op);
		m.add_as("cellSysutilAvc2GetSpeakerMuting", 0xa9f5b75cu, no_op);
		m.add_as("cellSysutilAvc2EnumPlayers", 0xb81b9777u, no_op);
		m.add_as("cellSysutilAvc2SetSpeakerMuting", 0xc35ed665u, no_op);
		m.add_as("cellSysutilAvc2SetAttribute", 0xccf0aeffu, no_op);
		m.add_as("cellSysutilAvc2GetVoiceMuting", 0xdf2ed367u, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("cellSysutilAvconfExt");
		device::Module& m = *module;
		m.add_as("cellVideoOutGetGamma", 0x655a0364u, no_op);
		m.add_as("cellVideoOutSetGamma", 0xc7020f62u, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("sceNp2");
		device::Module& m = *module;
		m.add_as("sceNpMatching2DestroyContext", 0x01379fd7u, no_op);
		m.add_as("sceNpMatching2GetWorldInfoList", 0x05bf2fbdu, no_op);
		m.add_as("sceNpMatching2SearchRoom", 0x0d22867fu, no_op);
		m.add_as("sceNpMatching2SignalingGetConnectionStatus", 0x0ebe4c6bu, no_op);
		m.add_as("sceNpMatching2CreateServerContext", 0x16b3e5a4u, no_op);
		m.add_as("sceNpMatching2LeaveRoom", 0x1f372697u, no_op);
		m.add_as("sceNpMatching2SetRoomDataExternal", 0x215b0d75u, no_op);
		m.add_as("sceNpMatching2Term2", 0x23009d07u, no_op);
		m.add_as("sceNpMatching2SignalingGetConnectionInfo", 0x26ae9ff8u, no_op);
		m.add_as("sceNpMatching2AbortRequest", 0x2ed909dcu, no_op);
		m.add_as("sceNpMatching2GetServerInfo", 0x3457c0dbu, no_op);
		m.add_as("sceNpMatching2GetEventData", 0x3c00c9d4u, no_op);
		m.add_as("sceNp2Init", 0x41251f74u, no_op);
		m.add_as("sceNpMatching2JoinRoom", 0x5721e711u, no_op);
		m.add_as("sceNpMatching2KickoutRoomMember", 0x66f19527u, no_op);
		m.add_as("sceNpMatching2ContextStartAsync", 0x6ba4c668u, no_op);
		m.add_as("sceNpMatching2RegisterContextCallback", 0x748029a2u, no_op);
		m.add_as("sceNpMatching2SetRoomDataInternal", 0x817d1090u, no_op);
		m.add_as("sceNpMatching2SignalingGetPingInfo", 0x8d3f8d49u, no_op);
		m.add_as("sceNpMatching2GetServerIdListLocal", 0x8e5cfe9fu, no_op);
		m.add_as("sceNpMatching2CreateContext", 0x9cbce3f2u, no_op);
		m.add_as("sceNpMatching2RegisterSignalingCallback", 0xa9e6103eu, no_op);
		m.add_as("sceNp2Term", 0xaadb7c12u, no_op);
		m.add_as("sceNpMatching2DeleteServerContext", 0xc6b63b7eu, no_op);
		m.add_as("sceNpMatching2RegisterRoomEventCallback", 0xdcb6b27du, no_op);
		m.add_as("sceNpMatching2GetRoomDataExternalList", 0xe4ac32cau, no_op);
		m.add_as("sceNpMatching2CreateJoinRoom", 0xe7a3bc7au, no_op);
		m.add_as("sceNpMatching2ContextStop", 0xf43c647au, no_op);
		m.add_as("sceNpMatching2Init2", 0xf4babd3fu, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("sceNpCommerce2");
		device::Module& m = *module;
		m.add_as("sceNpCommerce2DestroyReq", 0x2a910f05u, no_op);
		m.add_as("sceNpCommerce2Init", 0x3539d233u, no_op);
		m.add_as("sceNpCommerce2GetCategoryContentsStart", 0x371a2eddu, no_op);
		m.add_as("sceNpCommerce2Term", 0x4d4a094cu, no_op);
		m.add_as("compat_0x542b74cc", 0x542b74ccu, no_op);
		m.add_as("sceNpCommerce2CreateSessionAbort", 0x62023e98u, no_op);
		m.add_as("sceNpCommerce2DestroyCtx", 0x6f67ea80u, no_op);
		m.add_as("sceNpCommerce2GetCategoryContentsCreateReq", 0x7370d8d0u, no_op);
		m.add_as("sceNpCommerce2AbortReq", 0x8df0057fu, no_op);
		m.add_as("sceNpCommerce2GetProductInfoStart", 0x8f46325bu, no_op);
		m.add_as("sceNpCommerce2CreateSessionFinish", 0x91f8843du, no_op);
		m.add_as("sceNpCommerce2GetContentInfo", 0x972ab46cu, no_op);
		m.add_as("sceNpCommerce2DoProductBrowseStartAsync", 0x9825a0fcu, no_op);
		m.add_as("sceNpCommerce2GetProductInfoCreateReq", 0xa975ebb4u, no_op);
		m.add_as("sceNpCommerce2DoProductBrowseFinishAsync", 0xb23e3bd1u, no_op);
		m.add_as("sceNpCommerce2GetCategoryInfo", 0xbd49eab2u, no_op);
		m.add_as("sceNpCommerce2GetProductInfoGetResult", 0xbf5f58eau, no_op);
		m.add_as("compat_0xc1eb3b92", 0xc1eb3b92u, no_op);
		m.add_as("sceNpCommerce2GetCategoryContentsGetResult", 0xca0ea996u, no_op);
		m.add_as("sceNpCommerce2CreateSessionStart", 0xcc18cd2cu, no_op);
		m.add_as("sceNpCommerce2InitGetCategoryContentsResult", 0xd8a473a3u, no_op);
		m.add_as("sceNpCommerce2CreateCtx", 0xd9fdcec2u, no_op);
		m.add_as("sceNpCommerce2GetGameSkuInfoFromGameProductInfo", 0xdb19194cu, no_op);
		m.add_as("sceNpCommerce2GetGameProductInfoFromContentInfo", 0xe51a4944u, no_op);
		m.add_as("sceNpCommerce2ExecuteStoreBrowse", 0xeef51be0u, no_op);
		m.add_as("sceNpCommerce2GetGameProductInfo", 0xef645654u, no_op);
		m.add_as("sceNpCommerce2InitGetProductInfoResult", 0xf798f5e3u, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("sceNpTrophy");
		device::Module& m = *module;
		m.add_as("sceNpTrophyRegisterContext", 0x1197b52cu, no_op);
		m.add_as("sceNpTrophyCreateHandle", 0x1c25470du, no_op);
		m.add_as("sceNpTrophyGetRequiredDiskSpace", 0x370136feu, no_op);
		m.add_as("sceNpTrophyDestroyContext", 0x3741ecc7u, no_op);
		m.add_as("sceNpTrophyInit", 0x39567781u, no_op);
		m.add_as("sceNpTrophyDestroyHandle", 0x623cd2dcu, no_op);
		m.add_as("sceNpTrophyUnlockTrophy", 0x8ceedd21u, no_op);
		m.add_as("sceNpTrophyTerm", 0xa7fabf4du, no_op);
		m.add_as("sceNpTrophyCreateContext", 0xe3bf9a28u, no_op);
		m.add_as("sceNpTrophyGetTrophyInfo", 0xfce6d30au, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("sceNpTus");
		device::Module& m = *module;
		m.add_as("sceNpTusSetMultiSlotVariableAsync", 0x065b610du, no_op);
		m.add_as("sceNpTusCreateTransactionCtx", 0x1904435eu, no_op);
		m.add_as("sceNpTusPollAsync", 0x19bce18cu, no_op);
		m.add_as("sceNpTusAddAndGetVariableAsync", 0x1fa5c87du, no_op);
		m.add_as("sceNpTusTerm", 0x225aed26u, no_op);
		m.add_as("sceNpTusDestroyTitleCtx", 0x2e162a62u, no_op);
		m.add_as("sceNpTusDeleteMultiSlotDataAsync", 0x3175af23u, no_op);
		m.add_as("sceNpTusAbortTransaction", 0x325c6284u, no_op);
		m.add_as("sceNpTusDestroyTransactionCtx", 0x44eca8b4u, no_op);
		m.add_as("sceNpTusGetDataAsync", 0x5175abb9u, no_op);
		m.add_as("sceNpTusSetTimeout", 0x59432970u, no_op);
		m.add_as("sceNpTusGetMultiSlotDataStatusAsync", 0x651fd79fu, no_op);
		m.add_as("sceNpTusCreateTitleCtx", 0x7caf58eeu, no_op);
		m.add_as("sceNpTusInit", 0x8f87a06bu, no_op);
		m.add_as("sceNpTusGetMultiSlotVariableAsync", 0xbb2877f2u, no_op);
		m.add_as("sceNpTusSetDataAsync", 0xe847341fu, no_op);
		registry.register_module(std::move(module));
	}
	{
		auto module = std::make_unique<device::Module>("sys_net");
		device::Module& m = *module;
		m.add_as("sys_net_initialize_network_ex", 0x139a9e9bu, no_op);
		m.add_as("recvfrom", 0x1f953b9fu, no_op);
		m.add_as("listen", 0x28e208bbu, no_op);
		m.add_as("socketselect", 0x3f09e20au, no_op);
		m.add_as("_sys_net_errno_loc", 0x6005cde1u, no_op);
		m.add_as("connect", 0x64f66d35u, no_op);
		m.add_as("socketclose", 0x6db6e8cdu, no_op);
		m.add_as("setsockopt", 0x88f03575u, no_op);
		m.add_as("sys_net_abort_socket", 0x8d1b77fbu, no_op);
		m.add_as("sendto", 0x9647570bu, no_op);
		m.add_as("socket", 0x9c056962u, no_op);
		m.add_as("shutdown", 0xa50777c6u, no_op);
		m.add_as("bind", 0xb0a59804u, no_op);
		m.add_as("sys_net_finalize_network", 0xb68d5625u, no_op);
		m.add_as("accept", 0xc94f6939u, no_op);
		m.add_as("send", 0xdc751b40u, no_op);
		m.add_as("recv", 0xfba04f37u, no_op);
		registry.register_module(std::move(module));
	}
}

} // namespace cellforge::kernel
