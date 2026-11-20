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

// --- big-endian PPU instruction helpers ------------------------------------

std::uint32_t addi(std::uint32_t rt, std::uint32_t ra, std::int16_t imm)
{
	return (14u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t li(std::uint32_t rt, std::int16_t imm)
{
	return addi(rt, 0, imm);
}

// addis rt, 0, imm (load-shifted-immediate alias `lis`).
std::uint32_t lis(std::uint32_t rt, std::int16_t imm)
{
	return (15u << 26) | (rt << 21) | (0u << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

// add rt, ra, rb (X-form; XO field lives in bits 1-10, so shift by 1).
std::uint32_t add(std::uint32_t rt, std::uint32_t ra, std::uint32_t rb)
{
	return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (266u << 1);
}

// ld rt, ds(ra) (DS-form; `ds` is the byte displacement, must be % 4 == 0).
std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (58u << 26) | (rt << 21) | (ra << 16) | (d << 2);
}

// std rs, ds(ra) (DS-form 64-bit store, same layout as `ld`, opcode 62).
std::uint32_t std_inst(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2);
}

// lwz rt, d(ra) (D-form, 32-bit load).
std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t sc_inst()
{
	return 17u << 26; // lev = 0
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
	return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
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

// Installs `words` big-endian at `ea` in guest RAM.
void program(MemorySpace& mem, std::uint32_t ea, std::initializer_list<std::uint32_t> words)
{
	std::uint32_t at = ea;
	for (std::uint32_t w : words)
	{
		put32(mem.raw() + at, w);
		at += 4;
	}
}

// Fills a big-endian sys_event_queue_attribute_t at `ea`:
// protocol (+0), type (+4), name_u64 (+8).
void ev_attr(MemorySpace& mem, std::uint32_t ea, std::uint32_t protocol, std::uint32_t type, std::uint64_t name = 0)
{
	put32(mem.raw() + ea, protocol);
	put32(mem.raw() + ea + 4, type);
	for (std::size_t i = 0; i < 8; i++)
	{
		mem.raw()[ea + 8 + i] = static_cast<std::uint8_t>(name >> (8 * (7 - i)));
	}
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, EventSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {128u, 129u, 130u, 131u, 133u, 134u, 135u, 136u, 137u, 138u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(128)->name, "sys_event_queue_create");
	EXPECT_EQ(syscall_lookup(130)->name, "sys_event_queue_receive");
	EXPECT_EQ(syscall_lookup(134)->name, "sys_event_port_create");
	EXPECT_EQ(syscall_lookup(138)->name, "sys_event_port_send");
}

// ---------------------------------------------------------------------------
// Dispatch-level object lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchEvent, CreateWritesIdAndReturnsOk)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu, 0x1122334455667788ull);
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[6] = 4; // size
	setup_syscall(st, kSysEventQueueCreate);
	PpuKernel k;

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u); // first object id
	ASSERT_EQ(k.event_queue_count(), 1u);
	EXPECT_TRUE(k.event_queue_at(0).alive);
	EXPECT_EQ(k.event_queue_at(0).id, 1u);
	EXPECT_EQ(k.event_queue_at(0).protocol, kSyncProtocolFifo);
	EXPECT_EQ(k.event_queue_at(0).type, kEventQueuePpu);
	EXPECT_EQ(k.event_queue_at(0).size, 4u);
	EXPECT_EQ(k.event_queue_at(0).name, 0x1122334455667788ull);
}

TEST(DispatchEvent, CreateStoresTheIpcKeyAndRejectsDuplicates)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	constexpr u64 kKey = 0x80004d494f323221ull;
	PpuState first{mem};
	first.gpr[3] = 0x2000;
	first.gpr[4] = 0x1000;
	first.gpr[5] = kKey;
	first.gpr[6] = 8;
	setup_syscall(first, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(first).handled);
	ASSERT_EQ(first.gpr[3], kCellOk);
	ASSERT_EQ(k.event_queue_count(), 1u);
	EXPECT_EQ(k.event_queue_at(0).ipc_key, kKey);
	EXPECT_EQ(k.find_event_queue_by_key(kKey), 1);

	PpuState second{mem};
	second.gpr[3] = 0x2004;
	second.gpr[4] = 0x1000;
	second.gpr[5] = kKey;
	second.gpr[6] = 8;
	setup_syscall(second, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(second).handled);
	EXPECT_EQ(second.gpr[3], kCellEexist);
	EXPECT_EQ(k.event_queue_count(), 1u);
}

TEST(DispatchEvent, CreateRejectsBadArgs)
{
	// size out of range (0 and 128).
	{
		MemorySpace mem;
		ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
		PpuState st{mem};
		st.gpr[3] = 0x2000;
		st.gpr[4] = 0x1000;
		st.gpr[6] = 0;
		setup_syscall(st, kSysEventQueueCreate);
		PpuKernel k;
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEinval);
		EXPECT_EQ(k.event_queue_count(), 0u);
	}
	// bad protocol.
	{
		MemorySpace mem;
		ev_attr(mem, 0x1000, kSyncProtocolPriorityInherit, kEventQueuePpu);
		PpuState st{mem};
		st.gpr[3] = 0x2000;
		st.gpr[4] = 0x1000;
		st.gpr[6] = 4;
		setup_syscall(st, kSysEventQueueCreate);
		PpuKernel k;
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEinval);
	}
	// bad type.
	{
		MemorySpace mem;
		ev_attr(mem, 0x1000, kSyncProtocolFifo, 9);
		PpuState st{mem};
		st.gpr[3] = 0x2000;
		st.gpr[4] = 0x1000;
		st.gpr[6] = 4;
		setup_syscall(st, kSysEventQueueCreate);
		PpuKernel k;
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEinval);
	}
	// null id pointer.
	{
		MemorySpace mem;
		ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
		PpuState st{mem};
		st.gpr[3] = 0;
		st.gpr[4] = 0x1000;
		st.gpr[6] = 4;
		setup_syscall(st, kSysEventQueueCreate);
		PpuKernel k;
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEfault);
	}
}

TEST(DispatchEvent, DestroyByIdAndModes)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[6] = 4;
	setup_syscall(st, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	ASSERT_EQ(k.event_queue_count(), 1u);

	// Invalid mode is rejected before the id lookup.
	PpuState bad_mode{mem};
	bad_mode.gpr[3] = 999;
	bad_mode.gpr[4] = 5;
	setup_syscall(bad_mode, kSysEventQueueDestroy);
	ASSERT_TRUE(k.dispatch(bad_mode).handled);
	EXPECT_EQ(bad_mode.gpr[3], kCellEinval);

	// Unknown id.
	PpuState unknown{mem};
	unknown.gpr[3] = 999;
	unknown.gpr[4] = 0;
	setup_syscall(unknown, kSysEventQueueDestroy);
	ASSERT_TRUE(k.dispatch(unknown).handled);
	EXPECT_EQ(unknown.gpr[3], kCellEsrch);

	// Valid destroy.
	PpuState del{mem};
	del.gpr[3] = 1;
	del.gpr[4] = 0;
	setup_syscall(del, kSysEventQueueDestroy);
	ASSERT_TRUE(k.dispatch(del).handled);
	EXPECT_EQ(del.gpr[3], kCellOk);
	EXPECT_FALSE(k.event_queue_at(0).alive);
}

TEST(DispatchEvent, PortLifecycleConnectDisconnectDestroy)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	// queue id 1
	PpuState q{mem};
	q.gpr[3] = 0x2000;
	q.gpr[4] = 0x1000;
	q.gpr[6] = 4;
	setup_syscall(q, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(q).handled);

	// local port id 2
	PpuState p{mem};
	p.gpr[3] = 0x2010;
	p.gpr[4] = kEventPortLocal;
	p.gpr[5] = 0;
	setup_syscall(p, kSysEventPortCreate);
	ASSERT_TRUE(k.dispatch(p).handled);
	EXPECT_EQ(p.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2010), 2u);
	ASSERT_EQ(k.event_port_count(), 1u);
	EXPECT_EQ(k.event_port_at(0).type, kEventPortLocal);

	// connect local port to the queue
	PpuState c{mem};
	c.gpr[3] = 2;
	c.gpr[4] = 1;
	setup_syscall(c, kSysEventPortConnectLocal);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	EXPECT_EQ(k.event_port_at(0).queue_id, 1u);

	// double connect -> EISCONN
	PpuState c2{mem};
	c2.gpr[3] = 2;
	c2.gpr[4] = 1;
	setup_syscall(c2, kSysEventPortConnectLocal);
	ASSERT_TRUE(k.dispatch(c2).handled);
	EXPECT_EQ(c2.gpr[3], kCellEisconn);

	// destroying a connected port -> EISCONN
	PpuState dp{mem};
	dp.gpr[3] = 2;
	setup_syscall(dp, kSysEventPortDestroy);
	ASSERT_TRUE(k.dispatch(dp).handled);
	EXPECT_EQ(dp.gpr[3], kCellEisconn);

	// disconnect -> OK, then destroy -> OK
	PpuState dc{mem};
	dc.gpr[3] = 2;
	setup_syscall(dc, kSysEventPortDisconnect);
	ASSERT_TRUE(k.dispatch(dc).handled);
	EXPECT_EQ(dc.gpr[3], kCellOk);

	PpuState dc2{mem};
	dc2.gpr[3] = 2;
	setup_syscall(dc2, kSysEventPortDisconnect);
	ASSERT_TRUE(k.dispatch(dc2).handled);
	EXPECT_EQ(dc2.gpr[3], kCellEnotconn);

	PpuState dp2{mem};
	dp2.gpr[3] = 2;
	setup_syscall(dp2, kSysEventPortDestroy);
	ASSERT_TRUE(k.dispatch(dp2).handled);
	EXPECT_EQ(dp2.gpr[3], kCellOk);
	EXPECT_FALSE(k.event_port_at(0).alive);
}

TEST(DispatchEvent, IpcPortRejectedByConnectLocal)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	PpuState q{mem};
	q.gpr[3] = 0x2000;
	q.gpr[4] = 0x1000;
	q.gpr[6] = 4;
	setup_syscall(q, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(q).handled);

	// IPC port (type 3) is created but cannot connect locally.
	PpuState p{mem};
	p.gpr[3] = 0x2010;
	p.gpr[4] = kEventPortIpc;
	setup_syscall(p, kSysEventPortCreate);
	ASSERT_TRUE(k.dispatch(p).handled);
	EXPECT_EQ(p.gpr[3], kCellOk);

	PpuState c{mem};
	c.gpr[3] = 2;
	c.gpr[4] = 1;
	setup_syscall(c, kSysEventPortConnectLocal);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEinval);

	// Bad port type -> EINVAL.
	PpuState bad{mem};
	bad.gpr[3] = 0x2020;
	bad.gpr[4] = 2;
	setup_syscall(bad, kSysEventPortCreate);
	ASSERT_TRUE(k.dispatch(bad).handled);
	EXPECT_EQ(bad.gpr[3], kCellEinval);
}

TEST(DispatchEvent, PortSendQueuesThenTryreceiveDrains)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	PpuState q{mem};
	q.gpr[3] = 0x2000;
	q.gpr[4] = 0x1000;
	q.gpr[6] = 8;
	setup_syscall(q, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(q).handled);

	PpuState p{mem};
	p.gpr[3] = 0x2010;
	p.gpr[4] = kEventPortLocal;
	setup_syscall(p, kSysEventPortCreate);
	ASSERT_TRUE(k.dispatch(p).handled);

	PpuState c{mem};
	c.gpr[3] = 2;
	c.gpr[4] = 1;
	setup_syscall(c, kSysEventPortConnectLocal);
	ASSERT_TRUE(k.dispatch(c).handled);

	// Three queued sends (no receiver waiting).
	for (u64 d1 = 0x11; d1 <= 0x33; d1 += 0x11)
	{
		PpuState s{mem};
		s.gpr[3] = 2;
		s.gpr[4] = d1;
		s.gpr[5] = d1 + 1;
		s.gpr[6] = d1 + 2;
		setup_syscall(s, kSysEventPortSend);
		ASSERT_TRUE(k.dispatch(s).handled);
		ASSERT_EQ(s.gpr[3], kCellOk);
	}
	ASSERT_EQ(k.event_queue_at(0).events.size(), 3u);

	// tryreceive copies two and reports the count.
	PpuState t{mem};
	t.gpr[3] = 1;
	t.gpr[4] = 0x4000;
	t.gpr[5] = 2;
	t.gpr[6] = 0x5000;
	setup_syscall(t, kSysEventQueueTryreceive);
	ASSERT_TRUE(k.dispatch(t).handled);
	EXPECT_EQ(t.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x5000), 2u);
	EXPECT_EQ(k.event_queue_at(0).events.size(), 1u);

	// source is (pid << 32) | port id.
	const u64 source = (u64{1} << 32) | 2u;
	EXPECT_EQ(rdu64(mem.raw() + 0x4000), source);
	EXPECT_EQ(rdu64(mem.raw() + 0x4008), 0x11u);
	EXPECT_EQ(rdu64(mem.raw() + 0x4010), 0x12u);
	EXPECT_EQ(rdu64(mem.raw() + 0x4020), source);
	EXPECT_EQ(rdu64(mem.raw() + 0x4028), 0x22u);

	// drain clears the last event.
	PpuState dr{mem};
	dr.gpr[3] = 1;
	setup_syscall(dr, kSysEventQueueDrain);
	ASSERT_TRUE(k.dispatch(dr).handled);
	EXPECT_EQ(dr.gpr[3], kCellOk);
	EXPECT_TRUE(k.event_queue_at(0).events.empty());
}

TEST(DispatchEvent, ReceiveDeliversPayloadThroughRegisters)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	PpuState q{mem};
	q.gpr[3] = 0x2000;
	q.gpr[4] = 0x1000;
	q.gpr[6] = 4;
	setup_syscall(q, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(q).handled);

	PpuState p{mem};
	p.gpr[3] = 0x2010;
	p.gpr[4] = kEventPortLocal;
	setup_syscall(p, kSysEventPortCreate);
	ASSERT_TRUE(k.dispatch(p).handled);

	PpuState c{mem};
	c.gpr[3] = 2;
	c.gpr[4] = 1;
	setup_syscall(c, kSysEventPortConnectLocal);
	ASSERT_TRUE(k.dispatch(c).handled);

	PpuState s{mem};
	s.gpr[3] = 2;
	s.gpr[4] = 0xaaaa;
	s.gpr[5] = 0xbbbb;
	s.gpr[6] = 0xcccc;
	setup_syscall(s, kSysEventPortSend);
	ASSERT_TRUE(k.dispatch(s).handled);

	PpuState r{mem};
	r.gpr[3] = 1;
	setup_syscall(r, kSysEventQueueReceive);
	ASSERT_TRUE(k.dispatch(r).handled);
	EXPECT_EQ(r.gpr[3], kCellOk);
	EXPECT_EQ(r.gpr[4], (u64{1} << 32) | 2u); // source
	EXPECT_EQ(r.gpr[5], 0xaaaau);
	EXPECT_EQ(r.gpr[6], 0xbbbbu);
	EXPECT_EQ(r.gpr[7], 0xccccu);
}

TEST(DispatchEvent, TryreceiveValidatesPointers)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	PpuState q{mem};
	q.gpr[3] = 0x2000;
	q.gpr[4] = 0x1000;
	q.gpr[6] = 4;
	setup_syscall(q, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(q).handled);

	PpuState p{mem};
	p.gpr[3] = 0x2010;
	p.gpr[4] = kEventPortLocal;
	setup_syscall(p, kSysEventPortCreate);
	ASSERT_TRUE(k.dispatch(p).handled);

	PpuState c{mem};
	c.gpr[3] = 2;
	c.gpr[4] = 1;
	setup_syscall(c, kSysEventPortConnectLocal);
	ASSERT_TRUE(k.dispatch(c).handled);

	PpuState s{mem};
	s.gpr[3] = 2;
	setup_syscall(s, kSysEventPortSend);
	ASSERT_TRUE(k.dispatch(s).handled);

	// Null number pointer.
	PpuState t1{mem};
	t1.gpr[3] = 1;
	t1.gpr[4] = 0x4000;
	t1.gpr[5] = 1;
	t1.gpr[6] = 0;
	setup_syscall(t1, kSysEventQueueTryreceive);
	ASSERT_TRUE(k.dispatch(t1).handled);
	EXPECT_EQ(t1.gpr[3], kCellEfault);

	// Null event array with a pending event.
	PpuState t2{mem};
	t2.gpr[3] = 1;
	t2.gpr[4] = 0;
	t2.gpr[5] = 1;
	t2.gpr[6] = 0x5000;
	setup_syscall(t2, kSysEventQueueTryreceive);
	ASSERT_TRUE(k.dispatch(t2).handled);
	EXPECT_EQ(t2.gpr[3], kCellEfault);
	EXPECT_EQ(k.event_queue_at(0).events.size(), 1u); // untouched
}

TEST(DispatchEvent, SendFullQueueFaultsBusyAndUnconnectedFaults)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	PpuKernel k;

	PpuState q{mem};
	q.gpr[3] = 0x2000;
	q.gpr[4] = 0x1000;
	q.gpr[6] = 1; // capacity one
	setup_syscall(q, kSysEventQueueCreate);
	ASSERT_TRUE(k.dispatch(q).handled);

	PpuState p{mem};
	p.gpr[3] = 0x2010;
	p.gpr[4] = kEventPortLocal;
	setup_syscall(p, kSysEventPortCreate);
	ASSERT_TRUE(k.dispatch(p).handled);

	// Unconnected send -> ENOTCONN.
	PpuState u{mem};
	u.gpr[3] = 2;
	setup_syscall(u, kSysEventPortSend);
	ASSERT_TRUE(k.dispatch(u).handled);
	EXPECT_EQ(u.gpr[3], kCellEnotconn);

	PpuState c{mem};
	c.gpr[3] = 2;
	c.gpr[4] = 1;
	setup_syscall(c, kSysEventPortConnectLocal);
	ASSERT_TRUE(k.dispatch(c).handled);

	PpuState s1{mem};
	s1.gpr[3] = 2;
	setup_syscall(s1, kSysEventPortSend);
	ASSERT_TRUE(k.dispatch(s1).handled);
	EXPECT_EQ(s1.gpr[3], kCellOk);

	// Queue is full: second send -> EBUSY.
	PpuState s2{mem};
	s2.gpr[3] = 2;
	setup_syscall(s2, kSysEventPortSend);
	ASSERT_TRUE(k.dispatch(s2).handled);
	EXPECT_EQ(s2.gpr[3], kCellEbusy);
}

// ---------------------------------------------------------------------------
// Run-level event semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunEvent, ReceiveBlocksUntilPortSendWakes)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	program(mem, 0x400, {
		lwz(3, 0, 0x2010),                 // port id (written by the parent)
		li(4, 7), li(5, 0), li(6, 0),      // data1 = 7
		li(11, kSysEventPortSend), sc_inst(),
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(6, 4), li(11, kSysEventQueueCreate), sc_inst(),
		li(3, 0x2010), li(4, kEventPortLocal), li(5, 0), li(11, kSysEventPortCreate), sc_inst(),
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(11, kSysEventPortConnectLocal), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(4, 0), li(5, 0), li(11, kSysEventQueueReceive), sc_inst(), // blocks
		add(30, 5, 0),                     // acc = delivered data1 (r5)
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0x1800), add(3, 3, 30), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1807);
	EXPECT_EQ(r.steps, 46u);
}

TEST(SyncRunEvent, ForceDestroyWakesReceiverCanceled)
{
	MemorySpace mem;
	ev_attr(mem, 0x1000, kSyncProtocolFifo, kEventQueuePpu);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(4, 0), li(5, 0), li(11, kSysEventQueueReceive), sc_inst(), // blocks
		std_inst(3, 0, 0x3010),            // save the cancel status (r3)
		li(3, 3), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(6, 4), li(11, kSysEventQueueCreate), sc_inst(),
		li(3, 0x2010), li(4, kEventPortLocal), li(5, 0), li(11, kSysEventPortCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child blocks on receive
		lwz(3, 0, 0x2000), li(4, kEventQueueDestroyForce), li(11, kSysEventQueueDestroy), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1900), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1903);
	EXPECT_EQ(rdu64(mem.raw() + 0x3010), static_cast<std::uint64_t>(kCellEcanceled));
	EXPECT_EQ(r.steps, 44u);
}
