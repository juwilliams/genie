#include "content/file_pool.h"

#include <fstream>
#include <list>
#include <mutex>
#include <unordered_map>

namespace genie::file_pool {
namespace {

struct Pool {
    std::mutex mutex;
    // Front = most recently used.
    std::list<std::pair<std::filesystem::path, std::ifstream>> lru;
    std::unordered_map<std::string, decltype(lru)::iterator> lookup;
};

Pool& pool()
{
    static Pool p;
    return p;
}

} // namespace

bool read(const std::filesystem::path& path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out, std::string& error)
{
    Pool& p = pool();
    std::lock_guard lock(p.mutex);

    const std::string key = path.string();
    auto it = p.lookup.find(key);
    if (it != p.lookup.end()) {
        p.lru.splice(p.lru.begin(), p.lru, it->second);
    } else {
        if (p.lru.size() >= kMaxOpenFiles) {
            p.lookup.erase(p.lru.back().first.string());
            p.lru.pop_back();
        }
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            error = "cannot open " + key;
            return false;
        }
        p.lru.emplace_front(path, std::move(f));
        p.lookup[key] = p.lru.begin();
    }

    std::ifstream& f = p.lru.front().second;
    out.resize(size);
    f.clear();
    f.seekg(static_cast<std::streamoff>(offset));
    f.read(reinterpret_cast<char*>(out.data()), size);
    if (!f) {
        error = "read failed in " + key;
        return false;
    }
    return true;
}

void close_all()
{
    Pool& p = pool();
    std::lock_guard lock(p.mutex);
    p.lookup.clear();
    p.lru.clear();
}

size_t open_count()
{
    Pool& p = pool();
    std::lock_guard lock(p.mutex);
    return p.lru.size();
}

} // namespace genie::file_pool
