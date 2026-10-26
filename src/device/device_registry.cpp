#include "device_registry.h"

#include "fnid.h"

#include <algorithm>

namespace cellforge::device {

bool Module::add(std::string_view export_name, ExportHandler handler, ExportFlags flags)
{
	return add_as(export_name, generate_fnid(export_name), std::move(handler), flags);
}

bool Module::add_as(std::string_view export_name, std::uint32_t fnid, ExportHandler handler,
                    ExportFlags flags)
{
	if (find(fnid) != nullptr)
	{
		return false;
	}

	Export e;
	e.name = std::string(export_name);
	e.fnid = fnid;
	e.flags = flags;
	e.handler = std::move(handler);

	const auto at = std::lower_bound(
	    exports_.begin(), exports_.end(), fnid,
	    [](const Export& lhs, std::uint32_t rhs) { return lhs.fnid < rhs; });
	exports_.insert(at, std::move(e));
	return true;
}

const Export* Module::find(std::uint32_t fnid) const
{
	const auto at = std::lower_bound(
	    exports_.begin(), exports_.end(), fnid,
	    [](const Export& lhs, std::uint32_t rhs) { return lhs.fnid < rhs; });
	if (at == exports_.end() || at->fnid != fnid)
	{
		return nullptr;
	}
	return &*at;
}

const Export* Module::find(std::string_view export_name) const
{
	// Names are not unique identities, so this resolves to the same export a
	// by-name registration in RPCS3 would reach.
	return find(generate_fnid(export_name));
}

bool DeviceRegistry::register_module(std::unique_ptr<Module> module)
{
	if (module == nullptr)
	{
		return false;
	}
	// `emplace` semantics on purpose: see the header.
	return modules_.emplace(module->name(), std::move(module)).second;
}

const Module* DeviceRegistry::find_module(std::string_view module_name) const
{
	const auto at = modules_.find(std::string(module_name));
	return at == modules_.end() ? nullptr : at->second.get();
}

const Export* DeviceRegistry::find_export(std::string_view module_name, std::uint32_t fnid) const
{
	const Module* module = find_module(module_name);
	return module != nullptr ? module->find(fnid) : nullptr;
}

const Export* DeviceRegistry::find_export(std::string_view module_name,
                                          std::string_view export_name) const
{
	const Module* module = find_module(module_name);
	return module != nullptr ? module->find(export_name) : nullptr;
}

bool DeviceRegistry::call(std::string_view module_name, std::uint32_t fnid, const CallArgs& args,
                          const CallContext& context, std::uint64_t& result) const
{
	const Export* e = find_export(module_name, fnid);
	if (e == nullptr || !e->handler)
	{
		return false;
	}
	result = e->handler(context, args);
	return true;
}

bool DeviceRegistry::call(std::string_view module_name, std::string_view export_name,
                          const CallArgs& args, const CallContext& context,
                          std::uint64_t& result) const
{
	const Export* e = find_export(module_name, export_name);
	if (e == nullptr || !e->handler)
	{
		return false;
	}
	result = e->handler(context, args);
	return true;
}

} // namespace cellforge::device