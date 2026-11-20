#include "vfs.h"

#include <cctype>
#include <utility>

namespace cellforge::kernel {

bool VirtualStorage::canonicalize(std::string_view path, std::string& out, std::string& error)
{
	out.clear();
	error.clear();
	if (path.empty())
	{
		return true;
	}

	const bool absolute = path.front() == '/';
	std::vector<std::string_view> parts;
	std::size_t pos = 0;
	while (pos <= path.size())
	{
		const std::size_t slash = path.find('/', pos);
		const std::size_t end = slash == std::string_view::npos ? path.size() : slash;
		const std::string_view part = path.substr(pos, end - pos);
		if (!part.empty() && part != ".")
		{
			if (part == "..")
			{
				if (parts.empty())
				{
					error = "path escapes its root";
					return false;
				}
				parts.pop_back();
			}
			else
			{
				parts.push_back(part);
			}
		}
		if (slash == std::string_view::npos)
		{
			break;
		}
		pos = slash + 1;
	}

	if (absolute)
	{
		out.push_back('/');
	}
	for (std::size_t i = 0; i < parts.size(); i++)
	{
		if (i != 0)
		{
			out.push_back('/');
		}
		out.append(parts[i]);
	}
	return true;
}

bool VirtualStorage::under_root(std::string_view path, std::string_view root)
{
	if (root == "/")
	{
		return !path.empty() && path.front() == '/';
	}
	return path == root ||
	       (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
	        path[root.size()] == '/');
}

bool VirtualStorage::mount(std::string guest_root, std::string source_root, bool read_only)
{
	std::string guest;
	std::string source;
	std::string error;
	if (!canonicalize(guest_root, guest, error) || !canonicalize(source_root, source, error) ||
	    guest.empty() || guest.front() != '/' || guest == "/" || source.empty() ||
	    source.front() != '/')
	{
		return false;
	}
	if (source != guest && under_root(source, guest))
	{
		return false;
	}

	for (StorageMount& existing : mounts_)
	{
		if (existing.guest_root == guest)
		{
			existing.source_root = std::move(source);
			existing.read_only = read_only;
			return true;
		}
	}
	mounts_.push_back(StorageMount{std::move(guest), std::move(source), read_only});
	return true;
}

void VirtualStorage::clear()
{
	mounts_.clear();
}

std::size_t VirtualStorage::mount_count() const
{
	return mounts_.size();
}

const StorageMount& VirtualStorage::mount_at(std::size_t i) const
{
	return mounts_[i];
}

bool VirtualStorage::source_read_only(std::string_view path) const
{
	const StorageMount* best = nullptr;
	for (const StorageMount& mount : mounts_)
	{
		if (under_root(path, mount.guest_root) &&
		    (best == nullptr || mount.guest_root.size() > best->guest_root.size()))
		{
			best = &mount;
		}
	}
	return best != nullptr && best->read_only;
}

ResolvedStoragePath VirtualStorage::resolve(std::string_view guest_path) const
{
	ResolvedStoragePath result;
	if (guest_path.find('\\') != std::string_view::npos ||
	    (guest_path.size() >= 2 &&
	     std::isalpha(static_cast<unsigned char>(guest_path[0])) && guest_path[1] == ':'))
	{
		result.error = "host paths are not allowed";
		return result;
	}
	std::string_view input = guest_path;
	std::string expanded;
	if (input.size() >= 5)
	{
		bool disc_prefix = true;
		for (std::size_t i = 0; i < 5; ++i)
		{
			if (std::tolower(static_cast<unsigned char>(input[i])) != "disc:"[i])
			{
				disc_prefix = false;
				break;
			}
		}
		if (disc_prefix)
		{
			input.remove_prefix(5);
			while (!input.empty() && input.front() == '/')
			{
				input.remove_prefix(1);
			}
			expanded = "/dev_bdvd/PS3_GAME/USRDIR/";
			expanded.append(input);
			input = expanded;
		}
	}

	std::string canonical;
	if (!canonicalize(input, canonical, result.error))
	{
		return result;
	}
	result.valid = true;
	result.path = canonical;
	if (canonical.empty() || canonical.front() != '/')
	{
		return result;
	}

	const StorageMount* best = nullptr;
	for (const StorageMount& mount : mounts_)
	{
		if (under_root(canonical, mount.guest_root) &&
		    (best == nullptr || mount.guest_root.size() > best->guest_root.size()))
		{
			best = &mount;
		}
	}
	if (best == nullptr)
	{
		return result;
	}

	result.mounted = true;
	result.mount_root = best->guest_root;
	result.path = best->source_root;
	result.path.append(canonical.substr(best->guest_root.size()));
	result.read_only = best->read_only || source_read_only(result.path);
	return result;
}

} // namespace cellforge::kernel
