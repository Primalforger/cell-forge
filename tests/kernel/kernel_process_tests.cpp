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

std::uint32_t lis(std::uint32_t rt, std::int16_t imm)
{
	return (15u << 26) | (rt << 21) | (0u << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t ori(std::uint32_t ra, std::uint32_t rs, std::int16_t imm)
{
	return (24u << 26) | (ra << 21) | (rs << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (58u << 26) | (rt << 21) | (ra << 16) | (d << 2);
}

std::uint32_t std_inst(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2);
}

std::uint32_t sc_inst()
{
	return 17u << 26;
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

void program(MemorySpace& mem, std::uint32_t ea, std::initializer_list<std::uint32_t> words)
{
	std::uint32_t at = ea;
	for (std::uint32_t w : words)
	{
		put32(mem.raw() + at, w);
		at += 4;
	}
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

void write_mutex_attr(MemorySpace& mem, std::uint32_t ea, std::uint32_t protocol,
                      std::uint32_t recursive)
{
	put32(mem.raw() + ea, protocol);
	put32(mem.raw() + ea + 4, recursive);
	put32(mem.raw() + ea + 8, 0);
	put32(mem.raw() + ea + 12, 0);
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, ProcessIntrospectionSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {2u, 4u, 12u, 13u, 18u, 25u, 47u, 48u, 49u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(2)->name, "sys_process_wait_for_child");
	EXPECT_EQ(syscall_lookup(2)->nargs, 3);
	EXPECT_EQ(syscall_lookup(4)->name, "sys_process_get_status");
	EXPECT_EQ(syscall_lookup(12)->name, "sys_process_get_number_of_object");
	EXPECT_EQ(syscall_lookup(13)->name, "sys_process_get_id");
	EXPECT_EQ(syscall_lookup(18)->name, "sys_process_getppid");
	EXPECT_EQ(syscall_lookup(25)->name, "sys_process_get_sdk_version");
	EXPECT_EQ(syscall_lookup(47)->name, "sys_ppu_thread_set_priority");
	EXPECT_EQ(syscall_lookup(48)->name, "sys_ppu_thread_get_priority");
	EXPECT_EQ(syscall_lookup(49)->name, "sys_ppu_thread_get_stack_information");
	EXPECT_EQ(syscall_lookup(49)->nargs, 1);
}

// ---------------------------------------------------------------------------
// Dispatch-level (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchProcess, SimpleQueries)
{
	MemorySpace mem;
	PpuKernel k;

	// sys_process_getppid() -> 0 (no parents exist).
	{
		PpuState c{mem};
		setup_syscall(c, kSysProcessGetppid);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], 0u);
	}
	// sys_process_get_sdk_version: bad out-ptr -> EFAULT, else writes current.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		setup_syscall(c, kSysProcessGetSdkVersion);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0x2000;
		setup_syscall(c, kSysProcessGetSdkVersion);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2000), 0u);
	}
	k.set_process_sdk_version(0x12345678);
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0x2004;
		setup_syscall(c, kSysProcessGetSdkVersion);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2004), 0x12345678u);
	}
	// wait_for_child is ESRCH with no process table; get_status is a OK stub.
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0x2008;
		c.gpr[5] = 0;
		setup_syscall(c, kSysProcessWaitForChild);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		setup_syscall(c, kSysProcessGetStatus);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
}

TEST(DispatchProcess, ObjectCounts)
{
	MemorySpace mem;
	PpuKernel k;

	// Bad nump -> EFAULT; unknown type before any count -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = kSysMutexObject;
		c.gpr[4] = 0;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x55; // not a SYS_*_OBJECT id
		c.gpr[4] = 0x2000;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Non-modeled types count 0 (RPCS3 counts empty idm sets).
	{
		PpuState c{mem};
		c.gpr[3] = kSysMemObject;
		c.gpr[4] = 0x2000;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2000), 0u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kSysTraceObject;
		c.gpr[4] = 0x2004;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2004), 0u);
	}
	// Empty modeled table: 0 live mutexes.
	{
		PpuState c{mem};
		c.gpr[3] = kSysMutexObject;
		c.gpr[4] = 0x2008;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2008), 0u);
	}
	// Create one mutex, count 1, and confirm ids via get_id.
	write_mutex_attr(mem, 0x3000, kSyncProtocolFifo, kSyncNotRecursive);
	{
		PpuState c{mem};
		c.gpr[3] = 0x200c;
		c.gpr[4] = 0x3000;
		setup_syscall(c, kSysMutexCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kSysMutexObject;
		c.gpr[4] = 0x2010;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2010), 1u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kSysRwlockObject;
		c.gpr[4] = 0x2014;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2014), 0u);
	}
}

TEST(DispatchProcess, GetId)
{
	MemorySpace mem;
	PpuKernel k;

	// SYS_SPUPORT_OBJECT and SYS_TRACE_OBJECT are rejected (EINVAL here;
	// RPCS3 returns EINVAL for the port and throws for trace).
	{
		PpuState c{mem};
		c.gpr[3] = kSysSpuPortObject;
		c.gpr[4] = 0x2000;
		c.gpr[5] = 16;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kSysTraceObject;
		c.gpr[4] = 0x2000;
		c.gpr[5] = 16;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Unknown type -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x66;
		c.gpr[4] = 0x2000;
		c.gpr[5] = 16;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Empty modeled table: OK, set_size 0, nothing written.
	{
		PpuState c{mem};
		c.gpr[3] = kSysRwlockObject;
		c.gpr[4] = 0x2000;
		c.gpr[5] = 16;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2010), 0u);
	}
	// Out-ptr validation: bad set_size -> EFAULT. A bad buffer only faults when
	// at least one id would be written (rpcs3 derefs the loop, never the NULL
	// buffer on an empty table, so the null-buffer check comes after creation).
	{
		PpuState c{mem};
		c.gpr[3] = kSysMutexObject;
		c.gpr[4] = 0x2000;
		c.gpr[5] = 16;
		c.gpr[6] = 0;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	// With two live mutexes, get_id lists both ascending ids and honors size.
	write_mutex_attr(mem, 0x3000, kSyncProtocolFifo, kSyncNotRecursive);
	{
		PpuState c{mem};
		c.gpr[3] = 0x2020;
		c.gpr[4] = 0x3000;
		setup_syscall(c, kSysMutexCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x2024;
		c.gpr[4] = 0x3000;
		setup_syscall(c, kSysMutexCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kSysMutexObject;
		c.gpr[4] = 0x2030;
		c.gpr[5] = 8; // room for two ids
		c.gpr[6] = 0x2040;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2030), 1u);
		EXPECT_EQ(rd32(mem.raw() + 0x2034), 2u);
		EXPECT_EQ(rd32(mem.raw() + 0x2040), 2u);
	}
	// size 0 caps the copy at one entry (RPCS3 max(size, 1)).
	{
		PpuState c{mem};
		c.gpr[3] = kSysMutexObject;
		c.gpr[4] = 0x2048;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2050;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2048), 1u);
		EXPECT_EQ(rd32(mem.raw() + 0x2050), 1u);
	}
	// Now a write is guaranteed, so a null buffer faults.
	{
		PpuState c{mem};
		c.gpr[3] = kSysMutexObject;
		c.gpr[4] = 0;
		c.gpr[5] = 16;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysProcessGetId);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchThreadInfo, PriorityAndStackValidation)
{
	MemorySpace mem;
	PpuKernel k;

	// set_priority: range violations -> EINVAL (checked before the lookup) and
	// unknown ids -> ESRCH. No threads exist, so every id is unknown here.
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 4000;
		setup_syscall(c, kSysPpuThreadSetPriority);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = -1;
		setup_syscall(c, kSysPpuThreadSetPriority);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0;
		setup_syscall(c, kSysPpuThreadSetPriority);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// get_priority: bad out-ptr -> EFAULT; unknown id -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0;
		setup_syscall(c, kSysPpuThreadGetPriority);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0x2000;
		setup_syscall(c, kSysPpuThreadGetPriority);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// get_stack_information: bad out-ptr -> EFAULT (checked before the table).
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		setup_syscall(c, kSysPpuThreadGetStackInformation);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

// ---------------------------------------------------------------------------
// Run-level semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunProcess, ObjectIntrospection)
{
	MemorySpace mem;
	program(mem, 0x100, {
		// getppid() -> 0
		li(11, kSysProcessGetppid), sc_inst(),
		std_inst(3, 0, 0x3000),
		// get_status(0) -> OK
		li(3, 0), li(11, kSysProcessGetStatus), sc_inst(),
		std_inst(3, 0, 0x3008),
		// wait_for_child(1, &0x3010, 0) -> EPERM (a process cannot wait on itself)
		li(3, 1), li(4, 0x3010), li(5, 0), li(11, kSysProcessWaitForChild), sc_inst(),
		std_inst(3, 0, 0x3018),
		// get_sdk_version(0, &0x3020) -> 0
		li(3, 0), li(4, 0x3020), li(11, kSysProcessGetSdkVersion), sc_inst(),
		std_inst(3, 0, 0x3028),
		// create mutex: attr at 0x3040 (FIFO, non-recursive), id -> 0x3048
		li(3, 0x3048), li(4, 0x3040), li(11, kSysMutexCreate), sc_inst(),
		std_inst(3, 0, 0x3050),
		// count mutexes -> 1
		li(3, kSysMutexObject), li(4, 0x3058), li(11, kSysProcessGetNumberOfObject), sc_inst(),
		std_inst(3, 0, 0x3060),
		// count memory objects -> 0 (non-modeled type)
		li(3, kSysMemObject), li(4, 0x3068), li(11, kSysProcessGetNumberOfObject), sc_inst(),
		std_inst(3, 0, 0x3070),
		// count unknown type -> EINVAL
		li(3, 0x55), li(4, 0x3078), li(11, kSysProcessGetNumberOfObject), sc_inst(),
		std_inst(3, 0, 0x3080),
		// get_id(mutex, &0x3088, size 16, &0x3090) -> one id
		li(3, kSysMutexObject), li(4, 0x3088), li(5, 16), li(6, 0x3090),
		li(11, kSysProcessGetId), sc_inst(),
		std_inst(3, 0, 0x3098),
		// get_id(rwlock, ...) -> empty, set_size 0
		li(3, kSysRwlockObject), li(4, 0x30a0), li(5, 16), li(6, 0x30a8),
		li(11, kSysProcessGetId), sc_inst(),
		std_inst(3, 0, 0x30b0),
		// get_id(mutex, size 0) caps the copy at one entry
		li(3, kSysMutexObject), li(4, 0x30b8), li(5, 0), li(6, 0x30c0),
		li(11, kSysProcessGetId), sc_inst(),
		std_inst(3, 0, 0x30c8),
		// get_id(spu port) -> EINVAL
		li(3, kSysSpuPortObject), li(4, 0x30d0), li(5, 16), li(6, 0x30d8),
		li(11, kSysProcessGetId), sc_inst(),
		std_inst(3, 0, 0x30e0),
		// get_id(unknown) -> EINVAL
		li(3, 0x66), li(4, 0x30e8), li(5, 16), li(6, 0x30f0),
		li(11, kSysProcessGetId), sc_inst(),
		std_inst(3, 0, 0x30f8),
		// exit 0x4141
		li(3, 0x4141), li(11, kSysProcessExit), sc_inst(),
	});
	put32(mem.raw() + 0x3040, kSyncProtocolFifo);
	put32(mem.raw() + 0x3044, kSyncNotRecursive);
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x4141);
	EXPECT_EQ(r.steps, 76u);

	EXPECT_EQ(rdu64(mem.raw() + 0x3000), 0ull);                // getppid
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3018), static_cast<std::uint64_t>(kCellEperm));
	EXPECT_EQ(rdu64(mem.raw() + 0x3028), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3020), 0u);                  // sdk version
	EXPECT_EQ(rdu64(mem.raw() + 0x3050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3048), 1u);                  // first mutex id
	EXPECT_EQ(rdu64(mem.raw() + 0x3060), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3058), 1u);                  // one live mutex
	EXPECT_EQ(rdu64(mem.raw() + 0x3070), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3068), 0u);                  // mem objects: 0
	EXPECT_EQ(rdu64(mem.raw() + 0x3080), static_cast<std::uint64_t>(kCellEinval));
	EXPECT_EQ(rdu64(mem.raw() + 0x3098), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3088), 1u);                  // listed mutex id
	EXPECT_EQ(rd32(mem.raw() + 0x3090), 1u);                  // set_size
	EXPECT_EQ(rdu64(mem.raw() + 0x30b0), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x30a8), 0u);                  // rwlocks: empty
	EXPECT_EQ(rdu64(mem.raw() + 0x30c8), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x30b8), 1u);                  // size 0 still writes one
	EXPECT_EQ(rd32(mem.raw() + 0x30c0), 1u);
	EXPECT_EQ(rdu64(mem.raw() + 0x30e0), static_cast<std::uint64_t>(kCellEinval));
	EXPECT_EQ(rdu64(mem.raw() + 0x30f8), static_cast<std::uint64_t>(kCellEinval));
}

TEST(SyncRunProcess, ThreadIntrospection)
{
	MemorySpace mem;
	// Child (0x300): reports its own stack info, then exits 7.
	program(mem, 0x300, {
		li(3, 0x2060), li(11, kSysPpuThreadGetStackInformation), sc_inst(),
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	// Root (0x100).
	program(mem, 0x100, {
		// create child (prio 600, joinable), tid -> 0x2000
		li(3, 0x2000), li(4, 0x300), li(5, 0), li(6, 600), li(7, 0x1000),
		lis(8, 0x1000), li(9, 0), li(11, kSysPpuThreadCreate), sc_inst(),
		// set_priority(child, 400) -> OK
		ld(3, 0, 0x2000), li(4, 400), li(11, kSysPpuThreadSetPriority), sc_inst(),
		std_inst(3, 0, 0x2008),
		// get_priority(child, &0x2010) -> 400
		ld(3, 0, 0x2000), li(4, 0x2010), li(11, kSysPpuThreadGetPriority), sc_inst(),
		std_inst(3, 0, 0x2018),
		// set_priority(self tid 0, 300) -> OK
		li(3, 0), li(4, 300), li(11, kSysPpuThreadSetPriority), sc_inst(),
		std_inst(3, 0, 0x2020),
		// get_priority(self, &0x2028) -> 300
		li(3, 0), li(4, 0x2028), li(11, kSysPpuThreadGetPriority), sc_inst(),
		std_inst(3, 0, 0x2030),
		// get_stack_information(self, &0x2038)
		li(3, 0x2038), li(11, kSysPpuThreadGetStackInformation), sc_inst(),
		// set_priority invalid (4000, then -1) -> EINVAL
		li(3, 1), li(4, 4000), li(11, kSysPpuThreadSetPriority), sc_inst(),
		std_inst(3, 0, 0x2040),
		li(3, 1), li(4, -1), li(11, kSysPpuThreadSetPriority), sc_inst(),
		std_inst(3, 0, 0x2048),
		// set_priority unknown id 999 -> ESRCH
		li(3, 999), li(4, 0), li(11, kSysPpuThreadSetPriority), sc_inst(),
		std_inst(3, 0, 0x2050),
		// get_priority unknown id 999 -> ESRCH; bad ptr -> EFAULT
		li(3, 999), li(4, 0x2058), li(11, kSysPpuThreadGetPriority), sc_inst(),
		std_inst(3, 0, 0x2068),
		li(3, 1), li(4, 0), li(11, kSysPpuThreadGetPriority), sc_inst(),
		std_inst(3, 0, 0x2070),
		// get_stack_information(NULL) -> EFAULT
		li(3, 0), li(11, kSysPpuThreadGetStackInformation), sc_inst(),
		std_inst(3, 0, 0x2078),
		// let the child run, then join (exit value -> 0x2080)
		li(11, kSysPpuThreadYield), sc_inst(),
		ld(3, 0, 0x2000), li(4, 0x2080), li(11, kSysPpuThreadJoin), sc_inst(),
		// exit 0x11223344
		lis(3, 0x1122), ori(3, 3, 0x3344), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x11223344);
	EXPECT_EQ(r.steps, 77u);

	EXPECT_EQ(rdu64(mem.raw() + 0x2008), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2018), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x2010), 400u);
	EXPECT_EQ(rdu64(mem.raw() + 0x2020), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2030), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x2028), 300u);
	// Primary stack: fixed 64 KiB at the top of the stack region.
	EXPECT_EQ(rd32(mem.raw() + 0x2038), kStackRegionEnd - kPrimaryStackSize);
	EXPECT_EQ(rd32(mem.raw() + 0x203c), kPrimaryStackSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x2040), static_cast<std::uint64_t>(kCellEinval));
	EXPECT_EQ(rdu64(mem.raw() + 0x2048), static_cast<std::uint64_t>(kCellEinval));
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), static_cast<std::uint64_t>(kCellEsrch));
	EXPECT_EQ(rdu64(mem.raw() + 0x2068), static_cast<std::uint64_t>(kCellEsrch));
	EXPECT_EQ(rdu64(mem.raw() + 0x2070), static_cast<std::uint64_t>(kCellEfault));
	EXPECT_EQ(rdu64(mem.raw() + 0x2078), static_cast<std::uint64_t>(kCellEfault));
	EXPECT_EQ(rdu64(mem.raw() + 0x2080), 7ull);
	// Child stack: 4 KiB slice just below the primary stack.
	EXPECT_EQ(rd32(mem.raw() + 0x2060), kStackRegionEnd - kPrimaryStackSize - 0x1000u);
	EXPECT_EQ(rd32(mem.raw() + 0x2064), 0x1000u);
}