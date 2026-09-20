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

void put64(std::uint8_t* p, std::uint64_t v)
{
	for (std::size_t i = 0; i < 8; i++)
	{
		p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i));
	}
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

void write_at(PpuKernel& k, MemorySpace& mem, std::uint32_t fd, std::uint32_t buf_ea,
              std::uint64_t n, std::uint32_t nwrite_ea)
{
	PpuState c{mem};
	c.gpr[3] = fd;
	c.gpr[4] = buf_ea;
	c.gpr[5] = n;
	c.gpr[6] = nwrite_ea;
	setup_syscall(c, kSysFsWrite);
	EXPECT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
}

std::int64_t rds64(const std::uint8_t* p)
{
	return static_cast<std::int64_t>(rdu64(p));
}

struct StatView
{
	std::uint32_t mode = 0;
	std::uint32_t uid = 0;
	std::uint32_t gid = 0;
	std::int64_t atime = 0;
	std::int64_t mtime = 0;
	std::int64_t ctime = 0;
	std::uint64_t size = 0;
	std::uint64_t blksize = 0;
};

StatView stat_at(MemorySpace& mem, std::uint32_t ea)
{
	const std::uint8_t* p = mem.raw() + ea;
	StatView v;
	v.mode = rd32(p + 0);
	v.uid = rd32(p + 4);
	v.gid = rd32(p + 8);
	v.atime = rds64(p + 12);
	v.mtime = rds64(p + 20);
	v.ctime = rds64(p + 28);
	v.size = rdu64(p + 36);
	v.blksize = rdu64(p + 44);
	return v;
}

void stat_expect(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea, std::uint32_t sb_ea,
                 std::uint32_t expected_status)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = sb_ea;
	setup_syscall(c, kSysFsStat);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], expected_status);
}

void lseek_expect(PpuKernel& k, MemorySpace& mem, std::uint32_t fd, std::int64_t off,
                  std::int32_t whence, std::uint32_t pos_ea, std::uint32_t expected_status)
{
	PpuState c{mem};
	c.gpr[3] = fd;
	c.gpr[4] = static_cast<std::uint64_t>(off);
	c.gpr[5] = static_cast<std::uint32_t>(whence);
	c.gpr[6] = pos_ea;
	setup_syscall(c, kSysFsLseek);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], expected_status);
}

void truncate_expect(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                     std::uint64_t size, std::uint32_t expected_status)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = size;
	setup_syscall(c, kSysFsTruncate);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], expected_status);
}

void ftruncate_expect(PpuKernel& k, MemorySpace& mem, std::uint32_t fd, std::uint64_t size,
                      std::uint32_t expected_status)
{
	PpuState c{mem};
	c.gpr[3] = fd;
	c.gpr[4] = size;
	setup_syscall(c, kSysFsFtruncate);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], expected_status);
}

std::uint32_t mkdir_status(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                           std::int32_t mode = 0700)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = static_cast<std::uint32_t>(mode);
	setup_syscall(c, kSysFsMkdir);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t rmdir_status(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	setup_syscall(c, kSysFsRmdir);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t unlink_status(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	setup_syscall(c, kSysFsUnlink);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t rename_status(PpuKernel& k, MemorySpace& mem, std::uint32_t from_ea,
                            std::uint32_t to_ea)
{
	PpuState c{mem};
	c.gpr[3] = from_ea;
	c.gpr[4] = to_ea;
	setup_syscall(c, kSysFsRename);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t link_status(PpuKernel& k, MemorySpace& mem, std::uint32_t from_ea,
                          std::uint32_t to_ea)
{
	PpuState c{mem};
	c.gpr[3] = from_ea;
	c.gpr[4] = to_ea;
	setup_syscall(c, kSysFsLink);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, FsSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {800u, 801u, 802u, 803u, 804u, 805u, 806u, 807u, 808u, 809u, 810u, 811u, 812u, 813u, 814u, 815u, 816u, 817u, 818u, 819u, 820u, 821u, 822u, 831u, 832u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(800)->name, "sys_fs_test");
	EXPECT_EQ(syscall_lookup(800)->nargs, 6);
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
	EXPECT_EQ(syscall_lookup(808)->name, "sys_fs_stat");
	EXPECT_EQ(syscall_lookup(808)->nargs, 2);
	EXPECT_EQ(syscall_lookup(809)->name, "sys_fs_fstat");
	EXPECT_EQ(syscall_lookup(809)->nargs, 2);
	EXPECT_EQ(syscall_lookup(810)->name, "sys_fs_link");
	EXPECT_EQ(syscall_lookup(810)->nargs, 2);
	EXPECT_EQ(syscall_lookup(811)->name, "sys_fs_mkdir");
	EXPECT_EQ(syscall_lookup(811)->nargs, 2);
	EXPECT_EQ(syscall_lookup(812)->name, "sys_fs_rename");
	EXPECT_EQ(syscall_lookup(812)->nargs, 2);
	EXPECT_EQ(syscall_lookup(813)->name, "sys_fs_rmdir");
	EXPECT_EQ(syscall_lookup(813)->nargs, 1);
	EXPECT_EQ(syscall_lookup(814)->name, "sys_fs_unlink");
	EXPECT_EQ(syscall_lookup(814)->nargs, 1);
	EXPECT_EQ(syscall_lookup(815)->name, "sys_fs_utime");
	EXPECT_EQ(syscall_lookup(815)->nargs, 2);
	EXPECT_EQ(syscall_lookup(816)->name, "sys_fs_access");
	EXPECT_EQ(syscall_lookup(816)->nargs, 2);
	EXPECT_EQ(syscall_lookup(817)->name, "sys_fs_fcntl");
	EXPECT_EQ(syscall_lookup(817)->nargs, 4);
	EXPECT_EQ(syscall_lookup(818)->name, "sys_fs_lseek");
	EXPECT_EQ(syscall_lookup(818)->nargs, 4);
	EXPECT_EQ(syscall_lookup(819)->name, "sys_fs_fdatasync");
	EXPECT_EQ(syscall_lookup(819)->nargs, 1);
	EXPECT_EQ(syscall_lookup(820)->name, "sys_fs_fsync");
	EXPECT_EQ(syscall_lookup(820)->nargs, 1);
	EXPECT_EQ(syscall_lookup(821)->name, "sys_fs_fget_block_size");
	EXPECT_EQ(syscall_lookup(821)->nargs, 5);
	EXPECT_EQ(syscall_lookup(822)->name, "sys_fs_get_block_size");
	EXPECT_EQ(syscall_lookup(822)->nargs, 4);
	EXPECT_EQ(syscall_lookup(831)->name, "sys_fs_truncate");
	EXPECT_EQ(syscall_lookup(831)->nargs, 2);
	EXPECT_EQ(syscall_lookup(832)->name, "sys_fs_ftruncate");
	EXPECT_EQ(syscall_lookup(832)->nargs, 2);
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

// ---------------------------------------------------------------------------
// Slice P: metadata, seeking, truncation
// ---------------------------------------------------------------------------

TEST(DispatchFs, StatByPath)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "s.txt");
	putstr(mem, 0x1010, "dir/d.txt");
	putstr(mem, 0x1020, "dir");
	putstr(mem, 0x1030, "/");
	putstr(mem, 0x1040, "missing");

	open_file(k, mem, 0x1010, kFsOCreat | kFsORdwr, 0x2000); // creates dir/d.txt
	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2004);
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x3000 + i] = "hello"[i];
	}
	write_at(k, mem, fd, 0x3000, 5, 0x2010);

	stat_expect(k, mem, 0x1000, 0x2100, kCellOk);
	StatView v = stat_at(mem, 0x2100);
	EXPECT_EQ(v.mode, static_cast<std::uint32_t>(kFsSIfreg | 0666));
	EXPECT_EQ(v.uid, 0u);
	EXPECT_EQ(v.gid, 0u);
	EXPECT_EQ(v.atime, 0);
	EXPECT_EQ(v.mtime, 0);
	EXPECT_EQ(v.ctime, 0);
	EXPECT_EQ(v.size, 5u);
	EXPECT_EQ(v.blksize, kFsBlockSize);

	// An implicit directory reports the mount block size.
	stat_expect(k, mem, 0x1020, 0x2100, kCellOk);
	v = stat_at(mem, 0x2100);
	EXPECT_EQ(v.mode, static_cast<std::uint32_t>(kFsSIfdir | 0777));
	EXPECT_EQ(v.size, kFsBlockSize);
	EXPECT_EQ(v.blksize, kFsBlockSize);

	// Root mirrors RPCS3's admin mount.
	stat_expect(k, mem, 0x1030, 0x2100, kCellOk);
	v = stat_at(mem, 0x2100);
	EXPECT_EQ(v.mode, static_cast<std::uint32_t>(kFsSIfdir | 0711));
	EXPECT_EQ(v.uid, 0xffffffffu);
	EXPECT_EQ(v.gid, 0xffffffffu);
	EXPECT_EQ(v.atime, -1);
	EXPECT_EQ(v.mtime, -1);
	EXPECT_EQ(v.ctime, -1);
	EXPECT_EQ(v.size, 258u);
	EXPECT_EQ(v.blksize, kFsBlockSize);

	stat_expect(k, mem, 0x1040, 0x2100, kCellEnoent);
	// Faults.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = 0;
		setup_syscall(c, kSysFsStat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0x2100;
		setup_syscall(c, kSysFsStat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, Fstat)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "fstat.txt");

	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	for (std::size_t i = 0; i < 3; i++)
	{
		mem.raw()[0x3000 + i] = "abc"[i];
	}
	write_at(k, mem, fd, 0x3000, 3, 0x2010);

	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0x2100;
		setup_syscall(c, kSysFsFstat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	StatView v = stat_at(mem, 0x2100);
	EXPECT_EQ(v.mode, static_cast<std::uint32_t>(kFsSIfreg | 0666));
	EXPECT_EQ(v.size, 3u);
	EXPECT_EQ(v.blksize, kFsBlockSize);

	// Unknown fd, directory fd and null out-param.
	{
		PpuState c{mem};
		c.gpr[3] = 99;
		c.gpr[4] = 0x2100;
		setup_syscall(c, kSysFsFstat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	putstr(mem, 0x1010, "dir");
	putstr(mem, 0x1020, "dir/x");
	open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1010, 0x2008);
	{
		PpuState c{mem};
		c.gpr[3] = dir_fd;
		c.gpr[4] = 0x2100;
		setup_syscall(c, kSysFsFstat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}
	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0;
		setup_syscall(c, kSysFsFstat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, Lseek)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "l.txt");
	putstr(mem, 0x1010, "dir");
	putstr(mem, 0x1020, "dir/x");

	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x3000 + i] = "hello"[i];
	}
	write_at(k, mem, fd, 0x3000, 5, 0x2010);

	lseek_expect(k, mem, fd, 0, kFsSeekSet, 0x2100, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), 0ull);

	lseek_expect(k, mem, fd, 2, kFsSeekSet, 0x2100, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), 2ull);

	// Reading advances the offset; SEEK_CUR is relative to it.
	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0x3100;
		c.gpr[5] = 4;
		c.gpr[6] = 0x2020;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x2020), 3ull);
		EXPECT_EQ(std::memcmp(mem.raw() + 0x3100, "llo", 3), 0);
	}
	lseek_expect(k, mem, fd, -1, kFsSeekCur, 0x2100, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), 4ull);

	lseek_expect(k, mem, fd, 0, kFsSeekEnd, 0x2100, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), 5ull);

	// Seeking past EOF is legal.
	lseek_expect(k, mem, fd, 100, kFsSeekSet, 0x2100, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), 100ull);

	// Invalid whence and negative result.
	lseek_expect(k, mem, fd, 0, 3, 0x2100, kCellEinval);
	lseek_expect(k, mem, fd, -1, kFsSeekSet, 0x2100, kCellEinval);

	// Bad descriptor and fault.
	putstr(mem, 0x1030, "dir/x");
	open_file(k, mem, 0x1030, kFsOCreat | kFsORdwr, 0x2004);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1010, 0x2008);
	lseek_expect(k, mem, dir_fd, 0, kFsSeekSet, 0x2100, kCellEbadf);
	lseek_expect(k, mem, 99, 0, kFsSeekSet, 0x2100, kCellEbadf);
	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0;
		c.gpr[5] = kFsSeekSet;
		c.gpr[6] = 0;
		setup_syscall(c, kSysFsLseek);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, TruncateByPath)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "t.txt");
	putstr(mem, 0x1010, "dir");
	putstr(mem, 0x1020, "dir/x");
	putstr(mem, 0x1030, "/");
	putstr(mem, 0x1040, "missing");

	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x3000 + i] = "hello"[i];
	}
	write_at(k, mem, fd, 0x3000, 5, 0x2010);
	open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004); // makes "dir" exist

	truncate_expect(k, mem, 0x1000, 2, kCellOk);
	stat_expect(k, mem, 0x1000, 0x2100, kCellOk);
	EXPECT_EQ(stat_at(mem, 0x2100).size, 2u);

	// Growth zero-fills.
	truncate_expect(k, mem, 0x1000, 8, kCellOk);
	stat_expect(k, mem, 0x1000, 0x2100, kCellOk);
	EXPECT_EQ(stat_at(mem, 0x2100).size, 8u);

	// Directories, unknown paths, oversized requests and faults.
	truncate_expect(k, mem, 0x1030, 0, kCellEisdir);
	truncate_expect(k, mem, 0x1010, 0, kCellEisdir);
	truncate_expect(k, mem, 0x1040, 0, kCellEnoent);
	truncate_expect(k, mem, 0x1000, kFsMaxFileSize + 1, kCellEinval);
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		setup_syscall(c, kSysFsTruncate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, FtruncateByDescriptor)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "ft.txt");
	putstr(mem, 0x1010, "dir");
	putstr(mem, 0x1020, "dir/x");

	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x3000 + i] = "hello"[i];
	}
	write_at(k, mem, fd, 0x3000, 5, 0x2010);

	ftruncate_expect(k, mem, fd, 2, kCellOk);
	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0x2100;
		setup_syscall(c, kSysFsFstat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(stat_at(mem, 0x2100).size, 2u);
	}

	// Read-only descriptors and unknown/directory fds are rejected.
	const std::uint32_t ro = open_file(k, mem, 0x1000, kFsORdonly, 0x2004);
	ftruncate_expect(k, mem, ro, 2, kCellEbadf);
	open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2008);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1010, 0x200c);
	ftruncate_expect(k, mem, dir_fd, 2, kCellEbadf);
	ftruncate_expect(k, mem, 99, 2, kCellEbadf);
	ftruncate_expect(k, mem, fd, kFsMaxFileSize + 1, kCellEinval);
}

TEST(SyncRunFsMeta, TruncateThenSeekEnd)
{
	MemorySpace mem;
	putstr(mem, 0x1000, "m");
	putstr(mem, 0x1004, "abcd");

	program(mem, 0x100, {
		// open("m", O_CREAT|O_RDWR, &0x2000)
		li(3, 0x1000), li(4, kFsOCreat | kFsORdwr), li(5, 0x2000),
		li(11, kSysFsOpen), sc_inst(), std_inst(3, 0, 0x2030),
		// write(fd, 0x1004, 4, &0x2010)
		lwz(3, 0, 0x2000), li(4, 0x1004), li(5, 4), li(6, 0x2010),
		li(11, kSysFsWrite), sc_inst(), std_inst(3, 0, 0x2038),
		// ftruncate(fd, 2)
		lwz(3, 0, 0x2000), li(4, 2),
		li(11, kSysFsFtruncate), sc_inst(), std_inst(3, 0, 0x2040),
		// lseek(fd, 0, SEEK_END, &0x2020)
		lwz(3, 0, 0x2000), li(4, 0), li(5, kFsSeekEnd), li(6, 0x2020),
		li(11, kSysFsLseek), sc_inst(), std_inst(3, 0, 0x2048),
		// exit with the resulting offset (2) - low word of the big-endian u64
		lwz(3, 0, 0x2024), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 2);
	EXPECT_EQ(r.steps, 28u);

	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u);
	EXPECT_EQ(rdu64(mem.raw() + 0x2030), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2010), 4ull);
	EXPECT_EQ(rdu64(mem.raw() + 0x2040), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2020), 2ull);
}

// ---------------------------------------------------------------------------
// Slice Q: path mutations
// ---------------------------------------------------------------------------

TEST(DispatchFs, Mkdir)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "d1");
	putstr(mem, 0x1004, "d1/sub");
	putstr(mem, 0x1010, "file");
	putstr(mem, 0x1020, "file/x");
	putstr(mem, 0x1030, "nope/x");
	putstr(mem, 0x1040, "/");

	open_file(k, mem, 0x1010, kFsOCreat | kFsORdwr, 0x2000); // file "file"

	EXPECT_EQ(mkdir_status(k, mem, 0x1000), kCellOk);
	EXPECT_EQ(k.fs_dir_path_count(), 1u);
	stat_expect(k, mem, 0x1000, 0x2100, kCellOk);
	EXPECT_EQ(stat_at(mem, 0x2100).mode, static_cast<std::uint32_t>(kFsSIfdir | 0777));

	// mkdir on itself, an existing file, root, and a file parent.
	EXPECT_EQ(mkdir_status(k, mem, 0x1000), kCellEexist);
	EXPECT_EQ(mkdir_status(k, mem, 0x1010), kCellEexist);
	EXPECT_EQ(mkdir_status(k, mem, 0x1040), kCellEexist);
	EXPECT_EQ(mkdir_status(k, mem, 0x1020), kCellEnotdir);

	// A missing parent is ENOENT; a nested create under an existing dir is OK.
	EXPECT_EQ(mkdir_status(k, mem, 0x1030), kCellEnoent);
	EXPECT_EQ(mkdir_status(k, mem, 0x1004), kCellOk);
	EXPECT_EQ(k.fs_dir_path_count(), 2u);

	// The parent is now non-empty.
	EXPECT_EQ(rmdir_status(k, mem, 0x1000), kCellEnotempty);

	// Null path is EFAULT.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0700;
		setup_syscall(c, kSysFsMkdir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, Rmdir)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "d1");
	putstr(mem, 0x1004, "f");
	putstr(mem, 0x1008, "missing");
	putstr(mem, 0x1010, "/");
	putstr(mem, 0x1014, "d2");
	putstr(mem, 0x1018, "d2/x");

	open_file(k, mem, 0x1004, kFsOCreat | kFsORdwr, 0x2000); // file "f"

	EXPECT_EQ(mkdir_status(k, mem, 0x1000), kCellOk);
	EXPECT_EQ(rmdir_status(k, mem, 0x1000), kCellOk);
	EXPECT_EQ(k.fs_dir_path_count(), 0u);
	EXPECT_EQ(rmdir_status(k, mem, 0x1000), kCellEnoent); // already gone
	EXPECT_EQ(rmdir_status(k, mem, 0x1004), kCellEnotdir);
	EXPECT_EQ(rmdir_status(k, mem, 0x1008), kCellEnoent);
	EXPECT_EQ(rmdir_status(k, mem, 0x1010), kCellEperm);

	// A directory holding a file is ENOTEMPTY until the file is unlinked.
	EXPECT_EQ(mkdir_status(k, mem, 0x1014), kCellOk);
	open_file(k, mem, 0x1018, kFsOCreat | kFsORdwr, 0x2004);
	EXPECT_EQ(rmdir_status(k, mem, 0x1014), kCellEnotempty);
	EXPECT_EQ(unlink_status(k, mem, 0x1018), kCellOk);
	EXPECT_EQ(rmdir_status(k, mem, 0x1014), kCellOk);

	{
		PpuState c{mem};
		c.gpr[3] = 0;
		setup_syscall(c, kSysFsRmdir);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, Unlink)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "u.txt");
	putstr(mem, 0x1020, "missing");
	putstr(mem, 0x1040, "dir");
	putstr(mem, 0x1060, "/");

	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x3000 + i] = "hello"[i];
	}
	write_at(k, mem, fd, 0x3000, 5, 0x2010);
	EXPECT_EQ(k.fs_file_count(), 1u);

	EXPECT_EQ(unlink_status(k, mem, 0x1000), kCellOk);
	EXPECT_EQ(k.fs_file_count(), 0u);
	stat_expect(k, mem, 0x1000, 0x2100, kCellEnoent);

	// The tombstone keeps already-open descriptors readable (fstat size = 5).
	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0x2100;
		setup_syscall(c, kSysFsFstat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(stat_at(mem, 0x2100).size, 5u);
	}

	// Missing name, directories and root are rejected.
	EXPECT_EQ(unlink_status(k, mem, 0x1020), kCellEnoent);
	EXPECT_EQ(mkdir_status(k, mem, 0x1040), kCellOk);
	EXPECT_EQ(unlink_status(k, mem, 0x1040), kCellEisdir);
	EXPECT_EQ(unlink_status(k, mem, 0x1060), kCellEisdir);
	putstr(mem, 0x1080, "dir/x");
	EXPECT_EQ(unlink_status(k, mem, 0x1080), kCellEnoent); // never created

	// The name is free for reuse.
	const std::uint32_t fd2 = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2004);
	EXPECT_EQ(k.fs_file_count(), 1u);
	ftruncate_expect(k, mem, fd2, 0, kCellOk);
}

TEST(DispatchFs, Rename)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "src.txt");
	putstr(mem, 0x1020, "dst.txt");
	putstr(mem, 0x1040, "other");
	putstr(mem, 0x1060, "missing");
	putstr(mem, 0x1080, "nope/x");
	putstr(mem, 0x10a0, "/");
	putstr(mem, 0x10c0, "d");
	putstr(mem, 0x10e0, "e");
	putstr(mem, 0x1100, "d/a");
	putstr(mem, 0x1120, "e/inner");
	putstr(mem, 0x1140, "file");

	open_file(k, mem, 0x1140, kFsOCreat | kFsORdwr, 0x2000); // file "file"
	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2004);
	for (std::size_t i = 0; i < 2; i++)
	{
		mem.raw()[0x3000 + i] = "hi"[i];
	}
	write_at(k, mem, fd, 0x3000, 2, 0x2010);
	open_file(k, mem, 0x1040, kFsOCreat | kFsORdwr, 0x2008); // file "other"

	// Plain file rename carries content; the source name disappears.
	EXPECT_EQ(rename_status(k, mem, 0x1000, 0x1020), kCellOk);
	stat_expect(k, mem, 0x1000, 0x2100, kCellEnoent);
	stat_expect(k, mem, 0x1020, 0x2100, kCellOk);
	EXPECT_EQ(stat_at(mem, 0x2100).size, 2u);

	// Existing destination, missing source, bad parent, root.
	EXPECT_EQ(rename_status(k, mem, 0x1020, 0x1040), kCellEexist);
	EXPECT_EQ(rename_status(k, mem, 0x1060, 0x1020), kCellEnoent);
	EXPECT_EQ(rename_status(k, mem, 0x1020, 0x1080), kCellEnoent);
	putstr(mem, 0x1160, "file/y");
	EXPECT_EQ(rename_status(k, mem, 0x1020, 0x1160), kCellEnotdir);
	EXPECT_EQ(rename_status(k, mem, 0x10a0, 0x1020), kCellEperm);

	// Directory rename moves the subtree; moving into itself is EINVAL.
	EXPECT_EQ(mkdir_status(k, mem, 0x10c0), kCellOk);
	open_file(k, mem, 0x1100, kFsOCreat | kFsORdwr, 0x200c); // d/a
	EXPECT_EQ(rename_status(k, mem, 0x10c0, 0x10e0), kCellOk);
	stat_expect(k, mem, 0x10c0, 0x2100, kCellEnoent);
	stat_expect(k, mem, 0x10e0, 0x2100, kCellOk);
	EXPECT_EQ(stat_at(mem, 0x2100).mode, static_cast<std::uint32_t>(kFsSIfdir | 0777));
	stat_expect(k, mem, 0x1100, 0x2100, kCellEnoent); // d/a moved with the dir
	putstr(mem, 0x1180, "e/a");
	stat_expect(k, mem, 0x1180, 0x2100, kCellOk);
	EXPECT_EQ(rename_status(k, mem, 0x10e0, 0x1120), kCellEinval);

	// link is an RPCS3 no-op that always succeeds.
	const std::size_t files = k.fs_file_count();
	EXPECT_EQ(link_status(k, mem, 0x1020, 0x1040), kCellOk);
	EXPECT_EQ(k.fs_file_count(), files);
}

TEST(SyncRunFsMutate, RenameThenStat)
{
	MemorySpace mem;
	putstr(mem, 0x1000, "r");
	putstr(mem, 0x1004, "s");
	putstr(mem, 0x1008, "abcd");

	program(mem, 0x100, {
		// open("r", O_CREAT|O_RDWR, &0x2000), write(fd, "abcd", 4, &0x2010)
		li(3, 0x1000), li(4, kFsOCreat | kFsORdwr), li(5, 0x2000),
		li(11, kSysFsOpen), sc_inst(), std_inst(3, 0, 0x2030),
		lwz(3, 0, 0x2000), li(4, 0x1008), li(5, 4), li(6, 0x2010),
		li(11, kSysFsWrite), sc_inst(), std_inst(3, 0, 0x2038),
		// close(fd)
		lwz(3, 0, 0x2000), li(11, kSysFsClose), sc_inst(), std_inst(3, 0, 0x2040),
		// rename("r", "s")
		li(3, 0x1000), li(4, 0x1004),
		li(11, kSysFsRename), sc_inst(), std_inst(3, 0, 0x2048),
		// stat("s", &0x2100)
		li(3, 0x1004), li(4, 0x2100),
		li(11, kSysFsStat), sc_inst(), std_inst(3, 0, 0x2050),
		// exit with the low word of the reported size (4)
		lwz(3, 0, 0x2128), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 4);
	EXPECT_EQ(r.steps, 30u);

	EXPECT_EQ(rdu64(mem.raw() + 0x2030), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2010), 4ull);
	EXPECT_EQ(rdu64(mem.raw() + 0x2048), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(stat_at(mem, 0x2100).size, 4u);
	EXPECT_EQ(k.fs_file_count(), 1u);
}

// ---------------------------------------------------------------------------
// Slice R: access, utime and block-size queries
// ---------------------------------------------------------------------------

TEST(DispatchFs, Access)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "anything");

	// sys_fs_access is a pure no-op: even a null path returns CELL_OK.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = 0;
		setup_syscall(c, kSysFsAccess);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 6; // W_OK
		setup_syscall(c, kSysFsAccess);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
}

TEST(DispatchFs, Utime)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "u.txt");
	putstr(mem, 0x1020, "missing");
	putstr(mem, 0x1040, "/");
	putstr(mem, 0x1060, "dir");
	putstr(mem, 0x1080, "file");
	putstr(mem, 0x10a0, "file/y");

	open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	EXPECT_EQ(mkdir_status(k, mem, 0x1060), kCellOk);
	open_file(k, mem, 0x1080, kFsOCreat | kFsORdwr, 0x2004);

	auto utime = [&](std::uint32_t path_ea) {
		PpuState c{mem};
		c.gpr[3] = path_ea;
		c.gpr[4] = 0x3000; // valid 16-byte CellFsUtimbuf (zeroed)
		setup_syscall(c, kSysFsUtime);
		EXPECT_TRUE(k.dispatch(c).handled);
		return static_cast<std::uint32_t>(c.gpr[3]);
	};

	EXPECT_EQ(utime(0x1000), kCellOk);      // existing file
	EXPECT_EQ(utime(0x1060), kCellOk);      // existing directory
	EXPECT_EQ(utime(0x1020), kCellEnoent);
	EXPECT_EQ(utime(0x1040), kCellEisdir);  // root
	EXPECT_EQ(utime(0x10a0), kCellEnotdir); // parent "file" is a regular file

	// Faults: null timep and a null path.
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = 0;
		setup_syscall(c, kSysFsUtime);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0x3000;
		setup_syscall(c, kSysFsUtime);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, GetBlockSize)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "b.txt");
	putstr(mem, 0x1020, "dir");
	putstr(mem, 0x1040, "/");
	putstr(mem, 0x1060, "missing");

	open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);

	auto getbs = [&](std::uint32_t path_ea) {
		PpuState c{mem};
		c.gpr[3] = path_ea;
		c.gpr[4] = 0x2100;
		c.gpr[5] = 0x2108;
		c.gpr[6] = 0x2110;
		setup_syscall(c, kSysFsGetBlockSize);
		EXPECT_TRUE(k.dispatch(c).handled);
		return static_cast<std::uint32_t>(c.gpr[3]);
	};

	EXPECT_EQ(getbs(0x1000), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), kFsSectorSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x2108), kFsBlockSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x2110), kFsSectorSize);

	EXPECT_EQ(mkdir_status(k, mem, 0x1020), kCellOk);
	EXPECT_EQ(getbs(0x1020), kCellEisdir);
	EXPECT_EQ(getbs(0x1040), kCellEisdir);
	EXPECT_EQ(getbs(0x1060), kCellEnoent);

	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = 0;
		c.gpr[5] = 0x2108;
		c.gpr[6] = 0x2110;
		setup_syscall(c, kSysFsGetBlockSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchFs, FgetBlockSize)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "b.txt");
	putstr(mem, 0x1020, "dir");
	putstr(mem, 0x1040, "dir/x");

	const std::int32_t flags = kFsOCreat | kFsORdwr;
	const std::uint32_t fd = open_file(k, mem, 0x1000, flags, 0x2000);
	open_file(k, mem, 0x1040, kFsOCreat | kFsORdwr, 0x2004);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1020, 0x2008);

	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0x2100;
		c.gpr[5] = 0x2108;
		c.gpr[6] = 0x2110;
		c.gpr[7] = 0x2118;
		setup_syscall(c, kSysFsFgetBlockSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), kFsSectorSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x2108), kFsBlockSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x2110), kFsSectorSize);
	EXPECT_EQ(rd32(mem.raw() + 0x2118), static_cast<std::uint32_t>(flags));

	// Unknown and directory descriptors are EBADF.
	for (const std::uint32_t bad : {99u, dir_fd})
	{
		PpuState c{mem};
		c.gpr[3] = bad;
		c.gpr[4] = 0x2100;
		c.gpr[5] = 0x2108;
		c.gpr[6] = 0x2110;
		c.gpr[7] = 0x2118;
		setup_syscall(c, kSysFsFgetBlockSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
	}

	// A null out-param is EFAULT.
	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0;
		c.gpr[5] = 0x2108;
		c.gpr[6] = 0x2110;
		c.gpr[7] = 0x2118;
		setup_syscall(c, kSysFsFgetBlockSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(SyncRunFsBlock, GetBlockSize)
{
	MemorySpace mem;
	putstr(mem, 0x1000, "b");

	program(mem, 0x100, {
		// open("b", O_CREAT|O_RDWR, &0x2000)
		li(3, 0x1000), li(4, kFsOCreat | kFsORdwr), li(5, 0x2000),
		li(11, kSysFsOpen), sc_inst(), std_inst(3, 0, 0x2030),
		// get_block_size("b", &0x2100, &0x2108, &0x2110)
		li(3, 0x1000), li(4, 0x2100), li(5, 0x2108), li(6, 0x2110),
		li(11, kSysFsGetBlockSize), sc_inst(), std_inst(3, 0, 0x2038),
		// exit with the low word of sector size (512)
		lwz(3, 0, 0x2104), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 512);
	EXPECT_EQ(r.steps, 16u);

	EXPECT_EQ(rdu64(mem.raw() + 0x2030), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2038), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2100), kFsSectorSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x2108), kFsBlockSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x2110), kFsSectorSize);
}

// ---------------------------------------------------------------------------
// Slice S: sys_fs_test, fsync/fdatasync and fcntl
// ---------------------------------------------------------------------------

TEST(DispatchFs, Test)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "t.txt");
	putstr(mem, 0x1020, "d");

	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	EXPECT_EQ(mkdir_status(k, mem, 0x1020), kCellOk);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1020, 0x2004);
	put32(mem.raw() + 0x2010, fd);

	auto test = [&](std::uint32_t arg3_ea, std::uint32_t buf_ea, std::uint32_t buf_size) {
		PpuState c{mem};
		c.gpr[3] = 6;
		c.gpr[4] = 0;
		c.gpr[5] = arg3_ea;
		c.gpr[6] = 4;
		c.gpr[7] = buf_ea;
		c.gpr[8] = buf_size;
		setup_syscall(c, kSysFsTest);
		EXPECT_TRUE(k.dispatch(c).handled);
		return static_cast<std::uint32_t>(c.gpr[3]);
	};

	EXPECT_EQ(test(0x2010, 0x2100, 32), kCellOk);
	EXPECT_STREQ(reinterpret_cast<const char*>(mem.raw() + 0x2100), "t.txt");

	// A buffer equal to the name length truncates the final character.
	EXPECT_EQ(test(0x2010, 0x2100, 5), kCellOk);
	EXPECT_STREQ(reinterpret_cast<const char*>(mem.raw() + 0x2100), "t.tx");

	// A buffer one byte larger holds the full name plus its terminator.
	EXPECT_EQ(test(0x2010, 0x2100, 6), kCellOk);
	EXPECT_STREQ(reinterpret_cast<const char*>(mem.raw() + 0x2100), "t.txt");

	// A shorter buffer still NUL-terminates inside the buffer.
	EXPECT_EQ(test(0x2010, 0x2100, 3), kCellOk);
	EXPECT_STREQ(reinterpret_cast<const char*>(mem.raw() + 0x2100), "t.");

	// Null/wild arg3 pointers are EFAULT.
	EXPECT_EQ(test(0, 0x2100, 32), kCellEfault);
	EXPECT_EQ(test(0x7ffffff0, 0x2100, 32), kCellEfault);

	// Unknown and directory descriptors are EBADF.
	put32(mem.raw() + 0x2014, 99u);
	EXPECT_EQ(test(0x2014, 0x2100, 32), kCellEbadf);
	put32(mem.raw() + 0x2018, dir_fd);
	EXPECT_EQ(test(0x2018, 0x2100, 32), kCellEbadf);

	// A zero-sized buffer with a null buffer pointer is a harmless no-op.
	EXPECT_EQ(test(0x2010, 0, 0), kCellOk);
}

TEST(DispatchFs, Fsync)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "rw.txt");
	putstr(mem, 0x1020, "ro.txt");
	putstr(mem, 0x1040, "wo.txt");
	putstr(mem, 0x1060, "d");

	const std::uint32_t rw_fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	const std::uint32_t ro_fd = open_file(k, mem, 0x1020, kFsOCreat | kFsORdonly, 0x2004);
	const std::uint32_t wo_fd = open_file(k, mem, 0x1040, kFsOCreat | kFsOWronly, 0x2008);
	EXPECT_EQ(mkdir_status(k, mem, 0x1060), kCellOk);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1060, 0x200c);

	for (const std::uint32_t id : {kSysFsFsync, kSysFsFdatasync})
	{
		auto sync = [&](std::uint32_t fd) {
			PpuState c{mem};
			c.gpr[3] = fd;
			setup_syscall(c, id);
			EXPECT_TRUE(k.dispatch(c).handled);
			return static_cast<std::uint32_t>(c.gpr[3]);
		};

		EXPECT_EQ(sync(rw_fd), kCellOk);
		EXPECT_EQ(sync(wo_fd), kCellOk);
		EXPECT_EQ(sync(ro_fd), kCellEbadf); // accmode CELL_FS_O_RDONLY
		EXPECT_EQ(sync(99u), kCellEbadf);
		EXPECT_EQ(sync(dir_fd), kCellEbadf);
	}
}

TEST(DispatchFs, Fcntl)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "f.txt");
	putstr(mem, 0x1020, "w.txt");

	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	const std::uint32_t ro_fd = open_file(k, mem, 0x1000, kFsORdonly, 0x2004);
	const std::uint32_t wo_fd = open_file(k, mem, 0x1020, kFsOCreat | kFsOWronly, 0x2008);
	const std::uint32_t append_fd = open_file(k, mem, 0x1000, kFsOCreat | kFsOWronly | kFsOAppend, 0x200c);

	auto fcntl = [&](std::uint32_t fd_, std::uint32_t op, std::uint32_t arg, std::uint32_t size) {
		PpuState c{mem};
		c.gpr[3] = fd_;
		c.gpr[4] = op;
		c.gpr[5] = arg;
		c.gpr[6] = size;
		setup_syscall(c, kSysFsFcntl);
		EXPECT_TRUE(k.dispatch(c).handled);
		return static_cast<std::uint32_t>(c.gpr[3]);
	};

	constexpr std::uint32_t opbuf = 0x2100;
	auto build_rw = [&](std::uint32_t buf_ea, std::uint64_t offset, std::uint64_t count) {
		put32(mem.raw() + opbuf + kFsFCntlRwBufOff, buf_ea);
		put64(mem.raw() + opbuf + kFsFCntlRwOffsetOff, offset);
		put64(mem.raw() + opbuf + kFsFCntlRwSizeOff, count);
	};

	// write-with-offset: offset 2 leaves a two-byte zero gap then "hello".
	std::memcpy(mem.raw() + 0x2200, "hello", 5);
	build_rw(0x2200, 2, 5);
	EXPECT_EQ(fcntl(fd, kFsFCntlWriteWithOff, opbuf, kFsFCntlRwOpSize), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + opbuf + kFsFCntlRwOutCodeOff), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + opbuf + kFsFCntlRwOutSizeOff), 5u);

	{
		PpuState c{mem};
		c.gpr[3] = fd;
		c.gpr[4] = 0x2300;
		c.gpr[5] = 7;
		c.gpr[6] = 0x2310;
		setup_syscall(c, kSysFsRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	EXPECT_EQ(rdu64(mem.raw() + 0x2310), 7u);
	EXPECT_EQ(mem.raw()[0x2300], 0);
	EXPECT_EQ(mem.raw()[0x2301], 0);
	EXPECT_EQ(std::memcmp(mem.raw() + 0x2302, "hello", 5), 0);

	// read-with-offset reads without moving the descriptor position.
	build_rw(0x2400, 2, 3);
	EXPECT_EQ(fcntl(fd, kFsFCntlReadWithOff, opbuf, kFsFCntlRwOpSize), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + opbuf + kFsFCntlRwOutCodeOff), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + opbuf + kFsFCntlRwOutSizeOff), 3u);
	EXPECT_EQ(std::memcmp(mem.raw() + 0x2400, "hel", 3), 0);

	// Reading past EOF yields zero bytes.
	build_rw(0x2400, 100, 3);
	EXPECT_EQ(fcntl(fd, kFsFCntlReadWithOff, opbuf, kFsFCntlRwOpSize), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + opbuf + kFsFCntlRwOutSizeOff), 0u);

	// Access-mode enforcement.
	build_rw(0x2400, 0, 1);
	EXPECT_EQ(fcntl(ro_fd, kFsFCntlWriteWithOff, opbuf, kFsFCntlRwOpSize), kCellEbadf);
	EXPECT_EQ(fcntl(append_fd, kFsFCntlWriteWithOff, opbuf, kFsFCntlRwOpSize), kCellEbadf);
	EXPECT_EQ(fcntl(wo_fd, kFsFCntlReadWithOff, opbuf, kFsFCntlRwOpSize), kCellEbadf);
	EXPECT_EQ(fcntl(99u, kFsFCntlReadWithOff, opbuf, kFsFCntlRwOpSize), kCellEbadf);

	// A too-small op struct is EINVAL.
	EXPECT_EQ(fcntl(fd, kFsFCntlReadWithOff, opbuf, kFsFCntlRwOpSize - 1), kCellEinval);

	// 0x80000004 writes a zero dword and rejects sizes over 4.
	put32(mem.raw() + opbuf, 0xdeadbeefu);
	EXPECT_EQ(fcntl(fd, kFsFCntlQuery04, opbuf, 4), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + opbuf), 0u);
	EXPECT_EQ(fcntl(fd, kFsFCntlQuery04, opbuf, 8), kCellEinval);
	EXPECT_EQ(fcntl(fd, kFsFCntlQuery04, 0, 4), kCellEfault);

	// Allocation/size hints are accepted no-ops.
	EXPECT_EQ(fcntl(fd, kFsFCntlAllocInit, 0, 0), kCellOk);
	EXPECT_EQ(fcntl(fd, kFsFCntlAllocNoZero, 0, 0), kCellOk);
	EXPECT_EQ(fcntl(fd, kFsFCntlChangeSize, 0, 0), kCellOk);
	EXPECT_EQ(fcntl(fd, kFsFCntlSetFakeSize, 0, 0), kCellOk);
	EXPECT_EQ(fcntl(fd, kFsFCntlGetFakeSize, 0, 0), kCellOk);

	// cellFsGetFreeSize reports the uniform 512-byte block size and 40 GiB / block.
	EXPECT_EQ(fcntl(fd, kFsFCntlGetFreeSize, opbuf, kFsFCntlFreeSizeSize), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + opbuf + 0x1c), static_cast<std::uint32_t>(kFsBlockSize));
	EXPECT_EQ(rdu64(mem.raw() + opbuf + 0x20), (kFsHddCapacity - 1) / kFsBlockSize);
	EXPECT_EQ(fcntl(fd, kFsFCntlGetFreeSize, 0, kFsFCntlFreeSizeSize), kCellEfault);

	// Unhandled operations fall through to CELL_OK like RPCS3.
	EXPECT_EQ(fcntl(fd, 0x12345678u, 0, 0), kCellOk);
}