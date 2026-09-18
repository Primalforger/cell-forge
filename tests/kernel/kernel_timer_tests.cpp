#include <cstdint>
#include <cstring>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::ppu::PpuState;
using cellforge::memory::MemorySpace;

namespace {

std::uint32_t addi(std::uint32_t rt, std::uint32_t ra, std::int16_t imm)
{
	return (14u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t li(std::uint32_t rt, std::int16_t imm)
{
	return addi(rt, 0, imm);
}

void put32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
}

std::uint32_t rd32(const std::uint8_t* p)
{
	return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
	       (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}

std::uint64_t rdu64(const std::uint8_t* p)
{
	std::uint64_t v = 0;
	for (std::size_t i = 0; i < 8; i++)
	{
		v = (v << 8) | p[i];
	}
	return v;
}

void ev_attr(MemorySpace& mem, std::uint32_t ea, std::uint32_t protocol, std::uint32_t type)
{
	put32(mem.raw() + ea, protocol);
	put32(mem.raw() + ea + 4, type);
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

// Creates a queue (id out at 0x2000) and returns its id.
u32 make_queue(PpuKernel& k, MemorySpace& mem, u32 size = 8)
{
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuState q{mem};
	q.gpr[3] = 0x2000;
	q.gpr[4] = 0x1000;
	q.gpr[6] = size;
	setup_syscall(q, kSysEventQueueCreate);
	EXPECT_TRUE(k.dispatch(q).handled);
	EXPECT_EQ(q.gpr[3], kCellOk);
	return rd32(mem.raw() + 0x2000);
}

// Creates a timer (id out at 0x2010) and returns its id.
u32 make_timer(PpuKernel& k, MemorySpace& mem)
{
	PpuState t{mem};
	t.gpr[3] = 0x2010;
	setup_syscall(t, kSysTimerCreate);
	EXPECT_TRUE(k.dispatch(t).handled);
	EXPECT_EQ(t.gpr[3], kCellOk);
	return rd32(mem.raw() + 0x2010);
}

void do_usleep(PpuKernel& k, MemorySpace& mem, u64 usec)
{
	PpuState s{mem};
	s.gpr[3] = usec;
	setup_syscall(s, kSysTimerUsleep);
	ASSERT_TRUE(k.dispatch(s).handled);
	ASSERT_EQ(s.gpr[3], kCellOk);
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, TimerSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {70u, 71u, 72u, 73u, 74u, 75u, 76u, 141u, 142u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(70)->name, "sys_timer_create");
	EXPECT_EQ(syscall_lookup(73)->name, "_sys_timer_start");
	EXPECT_EQ(syscall_lookup(75)->name, "sys_timer_connect_event_queue");
}

// ---------------------------------------------------------------------------
// Dispatch-level lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchTimer, CreateWritesIdAndValidatesPointer)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2010;
	setup_syscall(st, kSysTimerCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellOk);
	ASSERT_EQ(k.timer_count(), 1u);
	EXPECT_EQ(k.timer_at(0).id, 1u);
	EXPECT_EQ(k.timer_at(0).state, kSysTimerStateStop);
	EXPECT_EQ(k.timer_at(0).queue_id, 0u);

	PpuState bad{mem};
	bad.gpr[3] = 0;
	setup_syscall(bad, kSysTimerCreate);
	ASSERT_TRUE(k.dispatch(bad).handled);
	EXPECT_EQ(bad.gpr[3], kCellEfault);
	EXPECT_EQ(k.timer_count(), 1u);
}

TEST(DispatchTimer, StartValidation)
{
	MemorySpace mem;
	PpuKernel k;
	const u32 timer = make_timer(k, mem);

	// Unconnected timer: ENOTCONN.
	{
		PpuState st{mem};
		st.gpr[3] = timer;
		st.gpr[4] = 1000;
		st.gpr[5] = 0;
		setup_syscall(st, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEnotconn);
	}
	// Bad periodic value is rejected before the id lookup.
	{
		PpuState st{mem};
		st.gpr[3] = 999;
		st.gpr[4] = 0;
		st.gpr[5] = 50;
		setup_syscall(st, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEinval);
	}
	// Unknown id.
	{
		PpuState st{mem};
		st.gpr[3] = 999;
		st.gpr[4] = 1000;
		st.gpr[5] = 0;
		setup_syscall(st, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEsrch);
	}

	// Connect so the remaining cases reach the state machine.
	const u32 queue = make_queue(k, mem);
	{
		PpuState c{mem};
		c.gpr[3] = timer;
		c.gpr[4] = queue;
		c.gpr[5] = 0xABCD;
		c.gpr[6] = 0x11;
		c.gpr[7] = 0x22;
		setup_syscall(c, kSysTimerConnectEventQueue);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.timer_at(0).queue_id, queue);
		EXPECT_EQ(k.timer_at(0).source, 0xABCDu);
	}

	// One-shot whose base time is already in the past: ETIMEDOUT.
	{
		PpuState st{mem};
		st.gpr[3] = timer;
		st.gpr[4] = 0; // now (0) >= base (0)
		st.gpr[5] = 0;
		setup_syscall(st, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEtimedout);
		EXPECT_EQ(k.timer_at(0).state, kSysTimerStateStop);
	}

	// Successful start, then a second start while running: EBUSY.
	{
		PpuState st{mem};
		st.gpr[3] = timer;
		st.gpr[4] = 1000;
		st.gpr[5] = 0;
		setup_syscall(st, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellOk);
		EXPECT_EQ(k.timer_at(0).state, kSysTimerStateRun);
		EXPECT_EQ(k.timer_at(0).expire, 1000u);
	}
	{
		PpuState st{mem};
		st.gpr[3] = timer;
		st.gpr[4] = 2000;
		st.gpr[5] = 0;
		setup_syscall(st, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEbusy);
	}
}

TEST(DispatchTimer, OneShotFiresIntoConnectedQueue)
{
	MemorySpace mem;
	PpuKernel k;
	const u32 queue = make_queue(k, mem);
	const u32 timer = make_timer(k, mem);

	{
		PpuState c{mem};
		c.gpr[3] = timer;
		c.gpr[4] = queue;
		c.gpr[5] = 0xABCD;
		c.gpr[6] = 0x11;
		c.gpr[7] = 0x22;
		setup_syscall(c, kSysTimerConnectEventQueue);
		ASSERT_TRUE(k.dispatch(c).handled);
		ASSERT_EQ(c.gpr[3], kCellOk);
	}
	// Stopped information reads as zeroed.
	{
		PpuState g{mem};
		g.gpr[3] = timer;
		g.gpr[4] = 0x3000;
		setup_syscall(g, kSysTimerGetInformation);
		ASSERT_TRUE(k.dispatch(g).handled);
		EXPECT_EQ(g.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x3000), 0u);
		EXPECT_EQ(rdu64(mem.raw() + 0x3008), 0u);
		EXPECT_EQ(rd32(mem.raw() + 0x3010), kSysTimerStateStop);
	}
	{
		PpuState s{mem};
		s.gpr[3] = timer;
		s.gpr[4] = 1000000; // 1 ms in the future
		s.gpr[5] = 0;
		setup_syscall(s, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(s).handled);
		ASSERT_EQ(s.gpr[3], kCellOk);
	}
	// Running information exposes expire/period/state.
	{
		PpuState g{mem};
		g.gpr[3] = timer;
		g.gpr[4] = 0x3000;
		setup_syscall(g, kSysTimerGetInformation);
		ASSERT_TRUE(k.dispatch(g).handled);
		EXPECT_EQ(g.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x3000), 1000000u);
		EXPECT_EQ(rdu64(mem.raw() + 0x3008), 0u);
		EXPECT_EQ(rd32(mem.raw() + 0x3010), kSysTimerStateRun);
	}

	do_usleep(k, mem, 3000); // 3 ms

	// Fired and stopped.
	EXPECT_EQ(k.timer_at(0).state, kSysTimerStateStop);
	ASSERT_EQ(k.event_queue_at(0).events.size(), 1u);
	EXPECT_EQ(k.event_queue_at(0).events[0].source, 0xABCDu);
	EXPECT_EQ(k.event_queue_at(0).events[0].data1, 0x11u);
	EXPECT_EQ(k.event_queue_at(0).events[0].data2, 0x22u);
	EXPECT_EQ(k.event_queue_at(0).events[0].data3, 1000000u);

	// One-shot does not re-fire.
	do_usleep(k, mem, 5000);
	EXPECT_EQ(k.event_queue_at(0).events.size(), 1u);
}

TEST(DispatchTimer, PeriodicFiresEachPeriodUntilStopped)
{
	MemorySpace mem;
	PpuKernel k;
	const u32 queue = make_queue(k, mem);
	const u32 timer = make_timer(k, mem);

	{
		PpuState c{mem};
		c.gpr[3] = timer;
		c.gpr[4] = queue;
		setup_syscall(c, kSysTimerConnectEventQueue);
		ASSERT_TRUE(k.dispatch(c).handled);
		ASSERT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState s{mem};
		s.gpr[3] = timer;
		s.gpr[4] = 0; // base_time 0 -> first expiry at now + period
		s.gpr[5] = 1000000; // 1 ms
		setup_syscall(s, kSysTimerStart);
		ASSERT_TRUE(k.dispatch(s).handled);
		ASSERT_EQ(s.gpr[3], kCellOk);
		EXPECT_EQ(k.timer_at(0).expire, 1000000u);
	}

	do_usleep(k, mem, 2500); // 2.5 ms -> two expiries
	ASSERT_EQ(k.event_queue_at(0).events.size(), 2u);
	EXPECT_EQ(k.event_queue_at(0).events[0].data3, 1000000u);
	EXPECT_EQ(k.event_queue_at(0).events[1].data3, 2000000u);
	EXPECT_EQ(k.timer_at(0).state, kSysTimerStateRun);

	{
		PpuState stop{mem};
		stop.gpr[3] = timer;
		setup_syscall(stop, kSysTimerStop);
		ASSERT_TRUE(k.dispatch(stop).handled);
		EXPECT_EQ(stop.gpr[3], kCellOk);
		EXPECT_EQ(k.timer_at(0).state, kSysTimerStateStop);
	}
	do_usleep(k, mem, 10000); // 10 ms, no further expiries
	EXPECT_EQ(k.event_queue_at(0).events.size(), 2u);
}

TEST(DispatchTimer, ConnectErrorsAndDestroyWhileConnected)
{
	MemorySpace mem;
	PpuKernel k;
	const u32 queue = make_queue(k, mem);
	const u32 timer = make_timer(k, mem);

	// Unknown queue.
	{
		PpuState c{mem};
		c.gpr[3] = timer;
		c.gpr[4] = 999;
		setup_syscall(c, kSysTimerConnectEventQueue);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// Unknown timer.
	{
		PpuState c{mem};
		c.gpr[3] = 999;
		c.gpr[4] = queue;
		setup_syscall(c, kSysTimerConnectEventQueue);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// Connect, then a second connect: EISCONN.
	{
		PpuState c{mem};
		c.gpr[3] = timer;
		c.gpr[4] = queue;
		setup_syscall(c, kSysTimerConnectEventQueue);
		ASSERT_TRUE(k.dispatch(c).handled);
		ASSERT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = timer;
		c.gpr[4] = queue;
		setup_syscall(c, kSysTimerConnectEventQueue);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEisconn);
	}
	// Destroy while connected: EISCONN.
	{
		PpuState d{mem};
		d.gpr[3] = timer;
		setup_syscall(d, kSysTimerDestroy);
		ASSERT_TRUE(k.dispatch(d).handled);
		EXPECT_EQ(d.gpr[3], kCellEisconn);
		EXPECT_TRUE(k.timer_at(0).alive);
	}
	// Disconnect, a second disconnect (ENOTCONN), then destroy.
	{
		PpuState d{mem};
		d.gpr[3] = timer;
		setup_syscall(d, kSysTimerDisconnectEventQueue);
		ASSERT_TRUE(k.dispatch(d).handled);
		EXPECT_EQ(d.gpr[3], kCellOk);
		EXPECT_EQ(k.timer_at(0).queue_id, 0u);
	}
	{
		PpuState d{mem};
		d.gpr[3] = timer;
		setup_syscall(d, kSysTimerDisconnectEventQueue);
		ASSERT_TRUE(k.dispatch(d).handled);
		EXPECT_EQ(d.gpr[3], kCellEnotconn);
	}
	{
		PpuState d{mem};
		d.gpr[3] = timer;
		setup_syscall(d, kSysTimerDestroy);
		ASSERT_TRUE(k.dispatch(d).handled);
		EXPECT_EQ(d.gpr[3], kCellOk);
		EXPECT_FALSE(k.timer_at(0).alive);
	}
}

TEST(DispatchTimer, SleepAndUsleepAdvanceVirtualClock)
{
	MemorySpace mem;
	PpuKernel k;
	EXPECT_EQ(k.guest_time(), 0u);

	do_usleep(k, mem, 1000); // 1000 us == 1_000_000 ns
	EXPECT_EQ(k.guest_time(), 1000000u);

	PpuState sleep{mem};
	sleep.gpr[3] = 2;
	setup_syscall(sleep, kSysTimerSleep);
	ASSERT_TRUE(k.dispatch(sleep).handled);
	EXPECT_EQ(sleep.gpr[3], kCellOk);
	EXPECT_EQ(k.guest_time(), 2001000000u);
}
