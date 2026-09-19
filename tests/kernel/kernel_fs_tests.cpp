#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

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

std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t ds)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(ds) & 0xffffu);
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

void putstr(MemorySpace& mem, std::uint32_t ea, const char* s)
{
	std::size_t i = 0;
	for (; s[i] != '\0'; i++)
	{
		mem.raw()[ea + i] = static_cast<std::uint8_t>(s[i]);
	}
	mem.raw()[ea + i] = 0;
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

std::uint32_t lbz(std::uint32_t rt, std::uint32_t ra, std::int16_t ds)
{
	return (34u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(ds) & 0xffffu);
}

std::uint32_t open_file(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                        std::int32_t flags, std::uint32_t fd_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = static_cast<std::uint32_t>(flags);
	c.gpr[5] = fd_ea;
	setup_syscall(c, kSysFsOpen);
	EXPECT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	return rd32(mem.raw() + fd_ea);
}

std::uint32_t open_dir(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                       std::uint32_t fd_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = fd_ea;
	setup_syscall(c, kSysFsOpendir);
	EXPECT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	return rd32(mem.raw() + fd_ea);
}

struct DirEntResult
{
	std::uint8_t type = 0;
	std::uint8_t namlen = 0;
	std::string name;
	std::uint64_t nread = 0;
};

DirEntResult read_dir(PpuKernel& k, MemorySpace& mem, std::uint32_t fd,
                      std::uint32_t dirent_ea, std::uint32_t nread_ea)
{
	PpuState c{mem};
	c.gpr[3] = fd;
	c.gpr[4] = dirent_ea;
	c.gpr[5] = nread_ea;
	setup_syscall(c, kSysFsReaddir);
	EXPECT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	DirEntResult r;
	r.type = mem.raw()[dirent_ea];
	r.namlen = mem.raw()[dirent_ea + 1];
	r.name.assign(reinterpret_cast<const char*>(mem.raw() + dirent_ea + 2), r.namlen);
	r.nread = rdu64(mem.raw() + nread_ea);
	return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, FsSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {801u, 802u, 803u, 804u, 805u, 806u, 807u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(801)->name, "sys_fs_open");
	EXPECT_EQ(syscall_lookup(801)->nargs, 6);
	EXPECT_EQ(syscall_lookup(802)->name, "sys_fs_read");
	EXPECT_EQ(syscall_lookup(802)->nargs, 5);
	EXPECT_EQ(syscall_lookup(803)->name, "sys_fs_write");
	EXPECT_EQ(syscall_lookup(803)->nargs, 5);
	EXPECT_EQ(syscall_lookup(804)->name, "sys_fs_close");
	EXPECT_EQ(syscall_lookup(804)->nargs, 1);
	EXPECT_EQ(syscall_lookup(805)->name, "sys_fs_opendir");
	EXPECT_EQ(syscall_lookup(805)->nargs, 2);
	EXPECT_EQ(syscall_lookup(806)->name, "sys_fs_readdir");
	EXPECT_EQ(syscall_lookup(806)->nargs, 3);
	EXPECT_EQ(syscall_lookup(807)->name, "sys_fs_closedir");
	EXPECT_EQ(syscall_lookup(807)->nargs, 1);
}

// ---------------------------------------------------------------------------
// Dispatch-level (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchFs, OpenWriteReadClose)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "a.txt");

	// Open an absent path without O_CREAT -> ENOENT.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsORdonly;
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnoent);
		EXPECT_EQ(k.fs_file_count(), 0u);
	}
	// Create with O_CREAT|O_RDWR -> fd 1.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOCreat | kFsORdwr;
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u);
		EXPECT_EQ(k.fs_file_count(), 1u);
		EXPECT_EQ(k.fs_open_fd_count(), 1u);
	}
	// Write "hello".
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x3000 + i] = "hello"[i];
	}
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 5;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x2010), 5ull);
	}
	// A second, independent O_RDONLY fd reads from offset 0.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsORdonly;
		c.gpr[5] = 0x2004;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2004), 2u);
		EXPECT_EQ(k.fs_open_fd_count(), 2u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 2;
		c.gpr[4] = 0x3004;
		c.gpr[5] = 5;
		c.gpr[6] = 0x2020;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x2020), 5ull);
		EXPECT_EQ(std::memcmp(mem.raw() + 0x3004, "hello", 5), 0);
	}
	// Close twice: second is EBADF.
	{
		PpuState c{mem};
		c.gpr[3] = 2;
		setup_syscall(c, kSysFsClose);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 2;
		setup_syscall(c, kSysFsClose);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	EXPECT_EQ(k.fs_open_fd_count(), 1u);
}

TEST(DispatchFs, BadDescriptors)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "b.txt");

	// Create read-only and write-only descriptors.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOCreat | kFsORdonly;
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOWronly;
		c.gpr[5] = 0x2004;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(rd32(mem.raw() + 0x2004), 2u);
	}
	// Unknown fd -> EBADF with nread/nwrite zeroed.
	{
		PpuState c{mem};
		c.gpr[3] = 99;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
		EXPECT_EQ(rdu64(mem.raw() + 0x2010), 0ull);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 99;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2018;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
		EXPECT_EQ(rdu64(mem.raw() + 0x2018), 0ull);
	}
	// Write to a read-only fd and read from a write-only fd -> EBADF.
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2020;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 2;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2028;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	// Close unknown fd -> EBADF.
	{
		PpuState c{mem};
		c.gpr[3] = 99;
		setup_syscall(c, kSysFsClose);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
}

TEST(DispatchFs, Faults)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "c.txt");

	// open: bad fd out-ptr, then bad path pointer.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOCreat | kFsORdwr;
		c.gpr[5] = 0;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000; // beyond main RAM
		c.gpr[4] = kFsOCreat | kFsORdwr;
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	// read: nread missing, then null buf.
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(rdu64(mem.raw() + 0x2010), 0ull);
	}
	// write: nwrite missing, then null buf.
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2018;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(rdu64(mem.raw() + 0x2018), 0ull);
	}
}

TEST(DispatchFs, FlagSemantics)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "flags.txt");

	// Unknown flag bits and reserved access mode 3 -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = 0x8; // not a CELL_FS_O_* bit
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOAccmode;
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Create the file, then O_CREAT|O_EXCL over it -> EEXIST.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOCreat | kFsORdwr;
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOCreat | kFsOExcl | kFsORdwr;
		c.gpr[5] = 0x2004;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEexist);
	}
	// Write 3 bytes via fd 1, then O_TRUNC wipes them.
	for (std::size_t i = 0; i < 3; i++)
	{
		mem.raw()[0x3000 + i] = "xyz"[i];
	}
	{
		PpuState c{mem};
		c.gpr[3] = 1;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 3;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOTrunc | kFsORdwr;
		c.gpr[5] = 0x2008;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 2;
		c.gpr[4] = 0x3004;
		c.gpr[5] = 8;
		c.gpr[6] = 0x2018;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x2018), 0ull); // truncated to empty
	}

	// O_APPEND writes past existing content.
	putstr(mem, 0x1100, "app.txt");
	{
		PpuState c{mem};
		c.gpr[3] = 0x1100;
		c.gpr[4] = kFsOCreat | kFsORdwr;
		c.gpr[5] = 0x200c;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(rd32(mem.raw() + 0x200c), 3u);
	}
	// write "AB" to fd 3
	mem.raw()[0x3010] = 'A';
	mem.raw()[0x3011] = 'B';
	{
		PpuState c{mem};
		c.gpr[3] = 3;
		c.gpr[4] = 0x3010;
		c.gpr[5] = 2;
		c.gpr[6] = 0x2020;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	// append "CD" with O_APPEND|O_WRONLY (fd 4)
	mem.raw()[0x3012] = 'C';
	mem.raw()[0x3013] = 'D';
	{
		PpuState c{mem};
		c.gpr[3] = 0x1100;
		c.gpr[4] = kFsOAppend | kFsOWronly;
		c.gpr[5] = 0x2014;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(rd32(mem.raw() + 0x2014), 4u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 4;
		c.gpr[4] = 0x3012;
		c.gpr[5] = 2;
		c.gpr[6] = 0x2028;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x2028), 2ull);
	}
	// reopen read-only and verify "ABCD"
	{
		PpuState c{mem};
		c.gpr[3] = 0x1100;
		c.gpr[4] = kFsORdonly;
		c.gpr[5] = 0x201c;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 5;
		c.gpr[4] = 0x3020;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2030;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x2030), 4ull);
		EXPECT_EQ(std::memcmp(mem.raw() + 0x3020, "ABCD", 4), 0);
	}
}

TEST(DispatchFs, FileDescriptorLimit)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "em.txt");

	// Create the file (fd 1), then fill the table to kFsMaxOpenFds.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsOCreat | kFsORdonly;
		c.gpr[5] = 0x2000;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	while (k.fs_open_fd_count() < kFsMaxOpenFds)
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsORdonly;
		c.gpr[5] = 0x2004;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = kFsORdonly;
		c.gpr[5] = 0x2008;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEmfile);
	}
	EXPECT_EQ(k.fs_open_fd_count(), kFsMaxOpenFds);
}

// ---------------------------------------------------------------------------
// Run-level semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunFs, WriteReadRoundTrip)
{
	MemorySpace mem;
	putstr(mem, 0x1000, "log");
	putstr(mem, 0x1004, "hi");
	program(mem, 0x100, {
		// open(path, O_CREAT|O_RDWR, &0x2000)
		li(3, 0x1000), li(4, kFsOCreat | kFsORdwr), li(5, 0x2000),
		li(11, kSysFsOpen), sc_inst(), std_inst(3, 0, 0x2030),
		// write(fd, 0x1004, 2, &0x2010)
		lwz(3, 0, 0x2000), li(4, 0x1004), li(5, 2), li(6, 0x2010),
		li(11, kSysFsWrite), sc_inst(), std_inst(3, 0, 0x2038),
		// close(fd)
		lwz(3, 0, 0x2000), li(11, kSysFsClose), sc_inst(), std_inst(3, 0, 0x2040),
		// open(path, O_RDONLY, &0x2018)
		li(3, 0x1000), li(4, kFsORdonly), li(5, 0x2018),
		li(11, kSysFsOpen), sc_inst(), std_inst(3, 0, 0x2048),
		// read(fd, 0x1008, 2, &0x2020)
		lwz(3, 0, 0x2018), li(4, 0x1008), li(5, 2), li(6, 0x2020),
		li(11, kSysFsRead), sc_inst(), std_inst(3, 0, 0x2050),
		// exit 0x5A5A
		li(3, 0x5A5A), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x5A5A);
	EXPECT_EQ(r.steps, 33u);

	EXPECT_EQ(rdu64(mem.raw() + 0x2030), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u);
	EXPECT_EQ(rdu64(mem.raw() + 0x2038), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2010), 2ull);
	EXPECT_EQ(rdu64(mem.raw() + 0x2040), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2048), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x2018), 2u);
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2020), 2ull);
	EXPECT_EQ(std::memcmp(mem.raw() + 0x1008, "hi", 2), 0);
	EXPECT_EQ(k.fs_file_count(), 1u);
	EXPECT_EQ(k.fs_open_fd_count(), 1u);
}

// ---------------------------------------------------------------------------
// Slice O: directory enumeration
// ---------------------------------------------------------------------------

TEST(DispatchFs, OpenDirEnumerate)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "dir/a.txt");
	putstr(mem, 0x1010, "dir/b.txt");
	putstr(mem, 0x1020, "dir/sub/c.txt");
	putstr(mem, 0x1030, "top.txt");
	putstr(mem, 0x1040, "dir");
	putstr(mem, 0x1050, "dir/sub");
	putstr(mem, 0x1060, "/");

	open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	open_file(k, mem, 0x1010, kFsOCreat | kFsORdwr, 0x2004);
	open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2008);
	open_file(k, mem, 0x1030, kFsOCreat | kFsORdwr, 0x200c);
	EXPECT_EQ(k.fs_file_count(), 4u);

	// Enumerate "dir": ".", "..", then sorted children.
	const std::uint32_t d = open_dir(k, mem, 0x1040, 0x2010);
	EXPECT_EQ(k.fs_dir_count(), 1u);

	DirEntResult e = read_dir(k, mem, d, 0x2100, 0x2020);
	EXPECT_EQ(e.type, kFsTypeDirectory);
	EXPECT_EQ(e.namlen, 1u);
	EXPECT_EQ(e.name, ".");
	EXPECT_EQ(e.nread, kFsDirentSize);

	e = read_dir(k, mem, d, 0x2100, 0x2020);
	EXPECT_EQ(e.type, kFsTypeDirectory);
	EXPECT_EQ(e.name, "..");

	e = read_dir(k, mem, d, 0x2100, 0x2020);
	EXPECT_EQ(e.type, kFsTypeRegular);
	EXPECT_EQ(e.name, "a.txt");

	e = read_dir(k, mem, d, 0x2100, 0x2020);
	EXPECT_EQ(e.type, kFsTypeRegular);
	EXPECT_EQ(e.name, "b.txt");

	e = read_dir(k, mem, d, 0x2100, 0x2020);
	EXPECT_EQ(e.type, kFsTypeDirectory);
	EXPECT_EQ(e.name, "sub");

	// Exhausted: a zeroed entry with nread = 0.
	e = read_dir(k, mem, d, 0x2100, 0x2020);
	EXPECT_EQ(e.nread, 0u);
	EXPECT_EQ(e.type, 0u);
	EXPECT_EQ(e.namlen, 0u);
	EXPECT_EQ(e.name, "");

	{
		PpuState c{mem};
		c.gpr[3] = d;
		setup_syscall(c, kSysFsClosedir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	EXPECT_EQ(k.fs_dir_count(), 0u);
	{
		PpuState c{mem};
		c.gpr[3] = d;
		setup_syscall(c, kSysFsClosedir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}

	// A nested directory lists only its own children.
	const std::uint32_t sub = open_dir(k, mem, 0x1050, 0x2014);
	EXPECT_EQ(read_dir(k, mem, sub, 0x2100, 0x2020).name, ".");
	EXPECT_EQ(read_dir(k, mem, sub, 0x2100, 0x2020).name, "..");
	EXPECT_EQ(read_dir(k, mem, sub, 0x2100, 0x2020).name, "c.txt");

	// Root lists top-level files and first-level directories.
	const std::uint32_t root = open_dir(k, mem, 0x1060, 0x2018);
	EXPECT_EQ(read_dir(k, mem, root, 0x2100, 0x2020).name, ".");
	EXPECT_EQ(read_dir(k, mem, root, 0x2100, 0x2020).name, "..");
	e = read_dir(k, mem, root, 0x2100, 0x2020);
	EXPECT_EQ(e.type, kFsTypeDirectory);
	EXPECT_EQ(e.name, "dir");
	e = read_dir(k, mem, root, 0x2100, 0x2020);
	EXPECT_EQ(e.type, kFsTypeRegular);
	EXPECT_EQ(e.name, "top.txt");
}

TEST(DispatchFs, OpenDirErrors)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "d2/f");
	putstr(mem, 0x1010, "d2");
	putstr(mem, 0x1020, "missing");

	const std::uint32_t file_fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1010, 0x2004);

	// An exact file path and a non-existent path are rejected.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = 0x2008;
		setup_syscall(c, kSysFsOpendir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnotdir);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x1020;
		c.gpr[4] = 0x2008;
		setup_syscall(c, kSysFsOpendir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnoent);
	}
	// Faults: bad out-ptr / path pointer.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1010;
		c.gpr[4] = 0;
		setup_syscall(c, kSysFsOpendir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0x2008;
		setup_syscall(c, kSysFsOpendir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000;
		c.gpr[4] = 0x2008;
		setup_syscall(c, kSysFsOpendir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	// readdir faults on a null out-param.
	{
		PpuState c{mem};
		c.gpr[3] = dir_fd;
		c.gpr[4] = 0;
		c.gpr[5] = 0x2030;
		setup_syscall(c, kSysFsReaddir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = dir_fd;
		c.gpr[4] = 0x2100;
		c.gpr[5] = 0;
		setup_syscall(c, kSysFsReaddir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	// readdir on a file fd / unknown fd is EBADF.
	{
		PpuState c{mem};
		c.gpr[3] = file_fd;
		c.gpr[4] = 0x2100;
		c.gpr[5] = 0x2030;
		setup_syscall(c, kSysFsReaddir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 99;
		c.gpr[4] = 0x2100;
		c.gpr[5] = 0x2030;
		setup_syscall(c, kSysFsReaddir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	// closedir on a file fd / unknown fd is EBADF.
	{
		PpuState c{mem};
		c.gpr[3] = file_fd;
		setup_syscall(c, kSysFsClosedir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 99;
		setup_syscall(c, kSysFsClosedir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	// File read/write/close on a directory fd is EBADF.
	{
		PpuState c{mem};
		c.gpr[3] = dir_fd;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2038;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
		EXPECT_EQ(rdu64(mem.raw() + 0x2038), 0ull);
	}
	{
		PpuState c{mem};
		c.gpr[3] = dir_fd;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2040;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	{
		PpuState c{mem};
		c.gpr[3] = dir_fd;
		setup_syscall(c, kSysFsClose);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	// The directory fd still works after those rejected calls.
	EXPECT_EQ(read_dir(k, mem, dir_fd, 0x2100, 0x2030).name, ".");
}

TEST(DispatchFs, OpenDirDescriptorLimit)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "dir/a.txt");
	putstr(mem, 0x1010, "dir");

	open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	while (k.fs_open_fd_count() < kFsMaxOpenFds)
	{
		open_file(k, mem, 0x1000, kFsORdonly, 0x2004);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x1010;
		c.gpr[4] = 0x2008;
		setup_syscall(c, kSysFsOpendir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEmfile);
	}
}

TEST(SyncRunDir, EnumerateFirstEntry)
{
	MemorySpace mem;
	putstr(mem, 0x1000, "d/x");
	putstr(mem, 0x1004, "d");

	program(mem, 0x100, {
		// open("d/x", O_CREAT|O_RDWR, &0x2000) then close
		li(3, 0x1000), li(4, kFsOCreat | kFsORdwr), li(5, 0x2000),
		li(11, kSysFsOpen), sc_inst(), std_inst(3, 0, 0x2030),
		lwz(3, 0, 0x2000), li(11, kSysFsClose), sc_inst(), std_inst(3, 0, 0x2038),
		// opendir("d", &0x2004)
		li(3, 0x1004), li(4, 0x2004),
		li(11, kSysFsOpendir), sc_inst(), std_inst(3, 0, 0x2040),
		// readdir(fd, 0x2100, &0x2010)
		lwz(3, 0, 0x2004), li(4, 0x2100), li(5, 0x2010),
		li(11, kSysFsReaddir), sc_inst(), std_inst(3, 0, 0x2048),
		// exit with the first entry's d_type (directory == 1)
		lbz(3, 0, 0x2100), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 1);
	EXPECT_EQ(r.steps, 24u);

	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u);
	EXPECT_EQ(rd32(mem.raw() + 0x2004), 2u);
	EXPECT_EQ(rdu64(mem.raw() + 0x2010), static_cast<std::uint64_t>(kFsDirentSize));
	EXPECT_EQ(mem.raw()[0x2100], kFsTypeDirectory);
	EXPECT_EQ(mem.raw()[0x2101], 1u);
	EXPECT_EQ(mem.raw()[0x2102], '.');
	EXPECT_EQ(mem.raw()[0x2103], 0);
	EXPECT_EQ(k.fs_dir_count(), 1u);
}