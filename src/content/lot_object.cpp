#include "content/lot_object.h"

#include "content/binary_reader.h"

#include <format>

namespace genie {

std::optional<LotObject> LotObject::parse(std::span<const uint8_t> data, std::string& error)
{
    BinaryReader r(data);
    r.skip(64); // object header
    LotObject obj;

    // Animated objects and Sims wrap a plain cObject; the outermost name says what it is.
    for (int depth = 0; depth < 4; ++depth) {
        r.u32(); // type id
        const uint32_t version = r.u32();
        const std::string block = r.var_string();
        if (!r.ok()) break;
        if (obj.kind.empty()) obj.kind = block;
        if (block != "cObject") {
            if (block == "cAnimatable" || block == "cLocomotable" || block == "cPerson") continue;
            error = std::format("unknown lot object block '{}'", block);
            return std::nullopt;
        }

        obj.resource = r.var_string();
        const int32_t skins = r.i32();
        if (skins < 0 || static_cast<size_t>(skins) > r.remaining()) break;
        for (int32_t i = 0; i < skins && r.ok(); ++i) {
            r.var_string();
            if (version > 16) r.u32();
            const int32_t overrides = r.i32();
            if (overrides < 0 || static_cast<size_t>(overrides) > r.remaining()) {
                r.skip(r.remaining() + 1);
                break;
            }
            for (int32_t j = 0; j < overrides && r.ok(); ++j) {
                std::string material = r.var_string();
                std::string part = r.var_string();
                if (!part.empty()) obj.materials.emplace_back(std::move(part), std::move(material));
            }
        }
        for (float& v : obj.position) v = r.f32();
        for (float& v : obj.rotation) v = r.f32();
        if (!r.ok()) break;
        // Its model's nodes, the object's own first, as they were posed.
        const uint32_t nodes = r.u32();
        for (uint32_t i = 0; i < nodes && r.ok(); ++i) {
            LotObject::Bone bone;
            bone.name = r.var_string();
            for (float& v : bone.position) v = r.f32();
            for (float& v : bone.rotation) v = r.f32();
            if (r.ok() && (bone.name == "root_trans" || bone.name == "root_rot")) obj.roots.push_back(std::move(bone));
        }
        return obj;
    }
    if (error.empty()) error = "lot object truncated";
    return std::nullopt;
}

} // namespace genie
