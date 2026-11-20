#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge::kernel {

// One metadata record in a storage seed. `source_path` is the path handed to
// the seed's read callback; it lets a writable title directory point at bytes
// that still live on the read-only optical image. Empty means `path`.
struct StorageSeedEntry
{
	std::string path;
	std::string source_path;
	std::uint64_t size = 0;
	bool directory = false;
};

// Materialized bytes in a storage seed. Entries describe lazy metadata; these
// override the entry with the same path once the bytes are available.
struct StorageSeedFile
{
	std::string path;
	std::vector<std::uint8_t> data;
};

// A boot image's initial virtual-storage contents. The callback is optional:
// when present it materializes a lazy seeded file on first read.
struct StorageSeed
{
	std::vector<StorageSeedEntry> entries;
	std::vector<StorageSeedFile> files;
	std::map<std::string, std::string> params;
	std::function<bool(std::string_view, std::vector<std::uint8_t>&, std::string&)> read_file;
};

struct StorageMount
{
	std::string guest_root;
	std::string source_root;
	bool read_only = false;
};

struct ResolvedStoragePath
{
	bool valid = false;
	bool mounted = false;
	bool read_only = false;
	std::string path;
	std::string mount_root;
	std::string error;
};

class VirtualStorage
{
public:
	bool mount(std::string guest_root, std::string source_root, bool read_only);
	void clear();
	std::size_t mount_count() const;
	const StorageMount& mount_at(std::size_t i) const;
	ResolvedStoragePath resolve(std::string_view guest_path) const;

	static bool canonicalize(std::string_view path, std::string& out, std::string& error);

private:
	static bool under_root(std::string_view path, std::string_view root);
	bool source_read_only(std::string_view path) const;

	std::vector<StorageMount> mounts_;
};

} // namespace cellforge::kernel
