#pragma once

#include "../memory/memory_space.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cellforge::ppu {
struct PpuState;
}

namespace cellforge::kernel {
class PpuKernel;
}

namespace cellforge::device {

// The call ABI passes up to eight integer/pointer arguments in r3..r10, so a
// handler sees a fixed-width slot per position rather than a signature.
inline constexpr std::uint32_t kMaxCallArgs = 8;

// Floating-point arguments use a separate register file: f1..f13, indexed from
// 0 here. They are independent of the integer slots, so `cellAudioAddData` has
// port/src/samples in arg 0..2 and its volume in float arg 0. FPRs hold doubles
// in the PPU state; a single-precision argument is converted from that value.
inline constexpr std::uint32_t kMaxFloatArgs = 13;

// Guest arguments of one module call, indexed from r3.
class CallArgs
{
public:
	// Records an argument. Positions past kMaxCallArgs are ignored rather than
	// wrapping, so a malformed call cannot alias onto a real one.
	bool set(std::uint32_t index, std::uint64_t value)
	{
		if (index >= kMaxCallArgs)
		{
			return false;
		}
		gpr_[index] = value;
		if (index >= count_)
		{
			count_ = index + 1;
		}
		return true;
	}

	// Records a floating-point argument, indexed from f1.
	bool set_float(std::uint32_t index, double value)
	{
		if (index >= kMaxFloatArgs)
		{
			return false;
		}
		fpr_[index] = value;
		if (index >= float_count_)
		{
			float_count_ = index + 1;
		}
		return true;
	}

	std::uint64_t raw(std::uint32_t index) const { return index < kMaxCallArgs ? gpr_[index] : 0; }
	double f64_at(std::uint32_t index) const { return index < kMaxFloatArgs ? fpr_[index] : 0.0; }
	float f32_at(std::uint32_t index) const { return static_cast<float>(f64_at(index)); }

	// The usual shapes. Guest integers are 32-bit in practice even though the
	// register is 64, so the narrow reads drop the high half deliberately.
	std::uint32_t u32_at(std::uint32_t index) const { return static_cast<std::uint32_t>(raw(index)); }
	std::int32_t s32_at(std::uint32_t index) const { return static_cast<std::int32_t>(u32_at(index)); }
	std::uint64_t address_at(std::uint32_t index) const { return raw(index); }

	std::uint32_t count() const { return count_; }
	std::uint32_t float_count() const { return float_count_; }

private:
	std::uint64_t gpr_[kMaxCallArgs] = {};
	double fpr_[kMaxFloatArgs] = {};
	std::uint32_t count_ = 0;
	std::uint32_t float_count_ = 0;
};

// What a handler is allowed to reach outside its own arguments.
struct CallContext
{
	// Guest memory. Null is allowed: a handler that only returns scalars must
	// still work, and a handler that needs memory should fault rather than
	// write through a null pointer.
	memory::MemorySpace* memory = nullptr;

	// Monotonic milliseconds, supplied by whoever is driving the loop. Exports
	// whose behaviour is time-dependent (cellPadGetData's sensor resend window)
	// take the clock this way rather than reading one themselves, so a caller
	// stays in control and tests stay deterministic.
	std::uint64_t now_ms = 0;

	// The guest register state the call is running on. Null when a caller only
	// exercises a handler in isolation. Exports that must see or mutate
	// architectural state (TLS setup changing r13, thread-id lookups) read it
	// here rather than through a second dispatch mechanism.
	ppu::PpuState* cpu = nullptr;

	// The kernel service layer owning that thread, if any. Borrowed and valid
	// for the duration of the call; handlers that need process state (TLS
	// allocation, the virtual clock, the current thread id) use it.
	kernel::PpuKernel* kernel = nullptr;
};

// Returns the guest-visible result. Cell errors are u32 values, but a few
// exports return a full u64 (sys_time_get_system_time, sys_ppu_thread_get_id),
// so the handler result is left wide and narrowed only by callers that know
// their export returns a u32.
using ExportHandler = std::function<std::uint64_t(const CallContext&, const CallArgs&)>;

// Mirrors RPCS3's `ppu_static_module_flags`. Only the first two have behaviour
// attached to them there; hidden is listed for completeness.
enum class ExportFlags : std::uint32_t
{
	none = 0,
	forced_hle = 1u << 0, // MFF_FORCED_HLE: call the HLE body even if LLE exists
	perfect = 1u << 1,    // MFF_PERFECT: complete enough to stand in for LLE
	hidden = 1u << 2,     // MFF_HIDDEN: not a guest-visible export
};

inline constexpr ExportFlags operator|(ExportFlags a, ExportFlags b) noexcept
{
	return static_cast<ExportFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

// One guest-visible entry point.
struct Export
{
	// Diagnostics only. Dispatch is by fnid, so two exports sharing a name are
	// still distinguishable and, more importantly, two exports sharing an fnid
	// collide regardless of their names.
	std::string name;
	std::uint32_t fnid = 0;
	ExportFlags flags = ExportFlags::none;
	ExportHandler handler;
};

// A named group of exports: the guest-visible "library" the module is reached
// as. `cellPad` is one.
class Module
{
public:
	explicit Module(std::string name) : name_(std::move(name)) {}

	const std::string& name() const { return name_; }

	// Adds an export, deriving its fnid from `export_name`.
	//
	// Mirrors `ppu_module_manager::access_static_function` (PPUModule.cpp:118):
	// an fnid already taken inside this module is an error, which upstream
	// raises. A false return is that same collision -- it means two C++ symbols
	// hashed onto one id, which is a registration bug rather than a condition
	// any caller can handle at run time.
	bool add(std::string_view export_name, ExportHandler handler, ExportFlags flags = ExportFlags::none);

	// Adds an export under an id that is *not* derived from `export_name`.
	//
	// RPCS3's `REG_FNID` takes this shape so a symbol can be exported under a
	// different name than its C++ definition (PPUModule.h:96, via
	// `ppu_select_name`). `export_name` is then the guest-visible name.
	bool add_as(std::string_view export_name, std::uint32_t fnid, ExportHandler handler,
	            ExportFlags flags = ExportFlags::none);

	const Export* find(std::uint32_t fnid) const;
	const Export* find(std::string_view export_name) const;

	std::size_t export_count() const { return exports_.size(); }

private:
	// Kept sorted by fnid so iteration order is stable and a caller can binary
	// search. RPCS3 uses an unordered_map, but it also scans modules during
	// initialisation, and a deterministic order makes that reproducible.
	std::vector<Export> exports_;

	std::string name_;
};

// The set of modules an emulator instance exposes to the guest.
//
// The registry owns its modules. Taking ownership is not a style preference: a
// registry that stored a bare pointer to a caller-owned object is one easy
// scope-exit away from dangling, and `register_pad_exports` did exactly that
// until it was caught -- every subsequent lookup dereferenced a destroyed stack
// frame.
class DeviceRegistry
{
public:
	// Takes ownership of `module` on success. On failure (the name is already
	// taken) the module is destroyed and nothing is stored.
	//
	// Mirrors `ppu_module_manager::register_module` (PPUModule.cpp:113), which
	// registers with `map::emplace`: the first module to claim a name keeps it and
	// a later registration of the same name is silently discarded rather than
	// replacing or merging. Returns whether `module` was the one that took it.
	bool register_module(std::unique_ptr<Module> module);

	const Module* find_module(std::string_view module_name) const;
	const Export* find_export(std::string_view module_name, std::uint32_t fnid) const;
	const Export* find_export(std::string_view module_name, std::string_view export_name) const;

	// Resolves and invokes. Returns false, leaving `result` alone, when the
	// module or the export is unknown -- an unresolved module call is not
	// something a handler should have to report.
	bool call(std::string_view module_name, std::uint32_t fnid, const CallArgs& args,
	          const CallContext& context, std::uint64_t& result) const;
	bool call(std::string_view module_name, std::string_view export_name, const CallArgs& args,
	          const CallContext& context, std::uint64_t& result) const;

	// Narrow convenience overloads for the Cell-error ABI used by most
	// modules. They keep existing call sites (and tests) unchanged while the
	// dispatcher itself carries a full-width result.
	bool call(std::string_view module_name, std::uint32_t fnid, const CallArgs& args,
	          const CallContext& context, std::uint32_t& result) const
	{
		std::uint64_t wide = 0;
		if (!call(module_name, fnid, args, context, wide))
		{
			return false;
		}
		result = static_cast<std::uint32_t>(wide);
		return true;
	}

	bool call(std::string_view module_name, std::string_view export_name, const CallArgs& args,
	          const CallContext& context, std::uint32_t& result) const
	{
		std::uint64_t wide = 0;
		if (!call(module_name, export_name, args, context, wide))
		{
			return false;
		}
		result = static_cast<std::uint32_t>(wide);
		return true;
	}

	std::size_t module_count() const { return modules_.size(); }

private:
	std::unordered_map<std::string, std::unique_ptr<Module>> modules_;
};

} // namespace cellforge::device