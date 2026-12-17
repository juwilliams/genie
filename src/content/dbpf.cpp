#include "content/dbpf.h"

#include "content/binary_reader.h"
#include "content/file_pool.h"
#include "content/refpack.h"

#include <format>

namespace genie {
namespace {
constexpr size_t kHeaderSize = 96;
}

DbpfPackage::DbpfPackage(DbpfPackage&& o) noexcept
    : m_path(std::move(o.m_path))
    , m_memory(std::move(o.m_memory))
    , m_file_size(o.m_file_size)
    , m_major(o.m_major)
    , m_minor(o.m_minor)
    , m_index_minor(o.m_index_minor)
    , m_entries(std::move(o.m_entries))
    , m_lookup(std::move(o.m_lookup))
{
}

std::optional<DbpfPackage> DbpfPackage::open(const std::filesystem::path& path, std::string& error)
{
    DbpfPackage pkg;
    pkg.m_path = path;
    std::error_code ec;
    pkg.m_file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "cannot stat " + path.string();
        return std::nullopt;
    }
    if (!pkg.parse(error)) {
        error = path.filename().string() + ": " + error;
        return std::nullopt;
    }
    return pkg;
}

std::optional<DbpfPackage> DbpfPackage::from_memory(std::vector<uint8_t> bytes, std::string& error)
{
    DbpfPackage pkg;
    pkg.m_path = "<memory>";
    pkg.m_file_size = bytes.size();
    pkg.m_memory = std::move(bytes);
    if (!pkg.parse(error)) {
        return std::nullopt;
    }
    return pkg;
}

bool DbpfPackage::read_bytes(uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string& error) const
{
    if (offset > m_file_size || size > m_file_size - offset) {
        error = std::format("range {}+{} is outside the file ({} bytes)", offset, size, m_file_size);
        return false;
    }
    out.resize(size);
    if (!m_memory.empty()) {
        std::copy_n(m_memory.data() + offset, size, out.data());
        return true;
    }
    return file_pool::read(m_path, offset, size, out, error);
}

bool DbpfPackage::parse(std::string& error)
{
    std::vector<uint8_t> header;
    if (m_file_size < kHeaderSize || !read_bytes(0, kHeaderSize, header, error)) {
        error = "file is too small to be a DBPF package";
        return false;
    }

    BinaryReader r(header);
    if (r.fixed_string(4) != "DBPF") {
        error = "not a DBPF package (bad magic)";
        return false;
    }
    m_major = r.u32();
    m_minor = r.u32();
    if (m_major != 1) {
        error = std::format("unsupported DBPF version {}.{}", m_major, m_minor);
        return false;
    }
    r.seek(0x20);
    const uint32_t index_major = r.u32();
    const uint32_t index_count = r.u32();
    const uint32_t index_offset = r.u32();
    const uint32_t index_size = r.u32();
    r.seek(0x3C);
    m_index_minor = (m_minor >= 1) ? r.u32() : 0;

    if (index_major != 7) {
        error = std::format("unsupported index version {}", index_major);
        return false;
    }
    // Index 7.2 (stored as minor 2) adds an instance-high field to each entry.
    const bool has_instance_high = m_index_minor >= 2;
    const size_t entry_size = has_instance_high ? 24 : 20;
    if (static_cast<uint64_t>(index_count) * entry_size > index_size) {
        error = std::format("index of {} entries does not fit in {} bytes", index_count, index_size);
        return false;
    }

    std::vector<uint8_t> index;
    if (!read_bytes(index_offset, static_cast<uint32_t>(index_count * entry_size), index, error)) {
        error = "index: " + error;
        return false;
    }

    BinaryReader ir(index);
    m_entries.reserve(index_count);
    for (uint32_t i = 0; i < index_count; ++i) {
        DbpfEntry e;
        e.key.type = ir.u32();
        e.key.group = ir.u32();
        e.key.instance = ir.u32();
        e.key.instance_high = has_instance_high ? ir.u32() : 0;
        e.offset = ir.u32();
        e.stored_size = ir.u32();
        if (static_cast<uint64_t>(e.offset) + e.stored_size > m_file_size) {
            error = std::format("entry {} ({}) points outside the file", i, e.key);
            return false;
        }
        m_lookup.try_emplace(e.key, m_entries.size());
        m_entries.push_back(e);
    }

    // The DIR resource lists which entries are RefPack-compressed.
    // It is matched by type alone; group/instance vary between tools that wrote the package.
    const DbpfEntry* dir_entry = nullptr;
    for (const auto& e : m_entries) {
        if (e.key.type == type_ids::Directory) {
            dir_entry = &e;
            break;
        }
    }
    if (dir_entry) {
        std::vector<uint8_t> dir;
        if (!read_bytes(dir_entry->offset, dir_entry->stored_size, dir, error)) {
            error = "DIR: " + error;
            return false;
        }
        BinaryReader dr(dir);
        const size_t record = has_instance_high ? 20 : 16;
        while (dr.remaining() >= record) {
            ResourceKey k;
            k.type = dr.u32();
            k.group = dr.u32();
            k.instance = dr.u32();
            k.instance_high = has_instance_high ? dr.u32() : 0;
            const uint32_t size = dr.u32();
            if (auto e = m_lookup.find(k); e != m_lookup.end()) {
                m_entries[e->second].compressed = true;
                m_entries[e->second].uncompressed_size = size;
            }
        }
    }
    return true;
}

const DbpfEntry* DbpfPackage::find(const ResourceKey& key) const
{
    auto it = m_lookup.find(key);
    return it == m_lookup.end() ? nullptr : &m_entries[it->second];
}

std::optional<std::vector<uint8_t>> DbpfPackage::read_raw(const DbpfEntry& entry, std::string& error) const
{
    std::vector<uint8_t> data;
    if (!read_bytes(entry.offset, entry.stored_size, data, error)) {
        return std::nullopt;
    }
    return data;
}

std::optional<std::vector<uint8_t>> DbpfPackage::read(const DbpfEntry& entry, std::string& error) const
{
    auto data = read_raw(entry, error);
    if (!data || !entry.compressed) {
        return data;
    }
    // Compressed entries: u32 compressed size, then the RefPack stream.
    if (data->size() < 9) {
        error = std::format("{}: compressed entry too small", entry.key);
        return std::nullopt;
    }
    std::span<const uint8_t> stream(data->data() + 4, data->size() - 4);
    if (!refpack::has_header(stream)) {
        // Some DIR records list entries that are stored uncompressed; use them as-is.
        return data;
    }
    auto out = refpack::decompress(stream, error);
    if (!out) {
        error = std::format("{}: {}", entry.key, error);
        return std::nullopt;
    }
    if (entry.uncompressed_size && out->size() != entry.uncompressed_size) {
        error = std::format("{}: decompressed to {} bytes, DIR says {}", entry.key, out->size(), entry.uncompressed_size);
        return std::nullopt;
    }
    return out;
}

} // namespace genie
