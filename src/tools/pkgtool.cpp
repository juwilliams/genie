// genie-pkg: inspect DBPF packages from a Sims 2 install.
//
//   genie-pkg list <file.package>            list every resource
//   genie-pkg verify <file-or-folder>         parse and decompress everything, report failures
//   genie-pkg types <file-or-folder>          resource counts per type
//   genie-pkg strings <file.package>          summarize STR# tables (counts only)
//   genie-pkg images <file.package>           decode raw image resources, report formats

#include "content/dbpf.h"
#include "content/image.h"
#include "content/resource_index.h"
#include "content/string_table.h"

#include <chrono>
#include <cstdio>
#include <format>
#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace genie;

namespace {
template <typename... Args>
void println(std::format_string<Args...> fmt, Args&&... args) { std::puts(std::format(fmt, std::forward<Args>(args)...).c_str()); }
template <typename... Args>
void println(FILE* f, std::format_string<Args...> fmt, Args&&... args) { std::fputs((std::format(fmt, std::forward<Args>(args)...) + "\n").c_str(), f); }
} // namespace

namespace {

int usage()
{
    println(stderr, "usage: genie-pkg <list|verify|types|strings|images> <path>");
    return 2;
}

std::vector<std::unique_ptr<DbpfPackage>> load(const std::filesystem::path& p, std::vector<std::string>& failures)
{
    std::vector<std::unique_ptr<DbpfPackage>> out;
    std::vector<std::filesystem::path> files;
    if (std::filesystem::is_directory(p)) {
        for (auto& e : std::filesystem::recursive_directory_iterator(p)) {
            if (e.is_regular_file() && e.path().extension() == ".package") files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
    } else {
        files.push_back(p);
    }
    for (auto& f : files) {
        std::string err;
        auto pkg = DbpfPackage::open(f, err);
        if (pkg) out.push_back(std::make_unique<DbpfPackage>(std::move(*pkg)));
        else failures.push_back(err);
    }
    return out;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) return usage();
    const std::string cmd = argv[1];
    const std::filesystem::path path = argv[2];

    std::vector<std::string> failures;
    const auto t0 = std::chrono::steady_clock::now();
    auto pkgs = load(path, failures);

    if (cmd == "list") {
        for (auto& p : pkgs) {
            println("{} (DBPF {}.{}, index minor {}, {} entries)", p->path().string(), p->major_version(), p->minor_version(), p->index_minor_version(), p->entries().size());
            for (auto& e : p->entries()) {
                println("  {}  {:>9} bytes{}", e.key, e.stored_size, e.compressed ? std::format("  (compressed, {} raw)", e.uncompressed_size) : "");
            }
        }
    } else if (cmd == "verify") {
        size_t resources = 0, compressed = 0, bytes_out = 0;
        for (auto& p : pkgs) {
            for (auto& e : p->entries()) {
                std::string err;
                auto data = p->read(e, err);
                if (!data) {
                    failures.push_back(std::format("{}: {}", p->path().filename().string(), err));
                    continue;
                }
                ++resources;
                compressed += e.compressed;
                bytes_out += data->size();
            }
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        println("{} packages, {} resources ({} compressed), {:.1f} MB decoded in {} ms",
            pkgs.size(), resources, compressed, bytes_out / 1e6, ms);
    } else if (cmd == "types") {
        std::map<uint32_t, size_t> counts;
        for (auto& p : pkgs) for (auto& e : p->entries()) ++counts[e.key.type];
        for (auto& [t, n] : counts) println("  {:08X}  {}", t, n);
    } else if (cmd == "strings") {
        size_t tables = 0, strings = 0;
        for (auto& p : pkgs) {
            for (auto& e : p->entries()) {
                if (e.key.type != type_ids::TextList) continue;
                std::string err;
                auto data = p->read(e, err);
                auto t = data ? StringTable::parse(*data, err) : std::nullopt;
                if (!t) { failures.push_back(std::format("{}: {}", e.key, err)); continue; }
                ++tables;
                strings += t->count(1);
            }
        }
        println("{} STR# tables parsed, {} US English strings", tables, strings);
    } else if (cmd == "images") {
        std::map<std::string, size_t> formats;
        size_t decoded = 0;
        for (auto& p : pkgs) {
            for (auto& e : p->entries()) {
                if (e.key.type != type_ids::Image) continue;
                std::string err;
                auto data = p->read(e, err);
                if (!data) { failures.push_back(err); continue; }
                ++formats[image_format_name(detect_image_format(*data))];
                if (decode_image(*data, err)) ++decoded;
                else failures.push_back(std::format("{}: {}", e.key, err));
            }
        }
        for (auto& [f, n] : formats) println("  {:<8} {}", f, n);
        println("{} images decoded", decoded);
    } else {
        return usage();
    }

    if (!failures.empty()) {
        println("{} failures:", failures.size());
        for (size_t i = 0; i < failures.size() && i < 25; ++i) println("  {}", failures[i]);
        return 1;
    }
    return 0;
}
