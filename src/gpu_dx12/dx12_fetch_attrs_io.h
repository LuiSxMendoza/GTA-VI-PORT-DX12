#pragma once
// ============================================================================
//  Mendoza | GTA VI — Sidecar I/O for RDNA2 Vertex Fetch Attributes (Ronda 3b)
//  Persists Rdna2FetchAttr vectors alongside isa_<stage>_<hash16>.bin as
//  isa_<stage>_<hash16>.fattr so mendoza_shader_precompile.exe and runtime
//  DxilTranslator compute identical VS / promoted-CS hashes without modifying
//  src/shader_dxil/.
// ============================================================================

#include "shader_dxil/isa_cache.h"
#include "shader_dxil/rdna2/rdna2_types.h"

#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace mendoza::gpu {

constexpr uint32_t kFetchAttrsSidecarMagic   = 0x3141464Du; // "MFA1"
constexpr uint32_t kFetchAttrsSidecarVersion = 1u;
constexpr uint32_t kMaxFetchAttrsPerStage    = 64u;
constexpr uint16_t kMaxFetchAttrNameLen      = 128u;

inline std::filesystem::path make_fetch_attrs_sidecar_path(
    const std::filesystem::path& isa_dir,
    mendoza::shader::IsaStageKind stage,
    uint64_t hash) {
    char fname[64]{};
    std::snprintf(fname, sizeof(fname), "isa_%s_%016llx.fattr",
                  mendoza::shader::isa_stage_prefix(stage),
                  static_cast<unsigned long long>(hash));
    return isa_dir / fname;
}

inline std::filesystem::path fetch_attrs_sidecar_from_blob_path(
    const std::filesystem::path& blob_path) {
    std::filesystem::path p = blob_path;
    p.replace_extension(".fattr");
    return p;
}

inline bool save_fetch_attrs_sidecar(
    const std::filesystem::path& isa_dir,
    mendoza::shader::IsaStageKind stage,
    uint64_t hash,
    const std::vector<mendoza::gpu::rdna2::Rdna2FetchAttr>& attrs) {
    if (isa_dir.empty() || hash == 0u || attrs.empty()) return false;
    const auto path = make_fetch_attrs_sidecar_path(isa_dir, stage, hash);
    std::error_code ec;
    if (std::filesystem::exists(path, ec) && !ec) return true;

    const uint32_t count = static_cast<uint32_t>(
        attrs.size() > kMaxFetchAttrsPerStage ? kMaxFetchAttrsPerStage : attrs.size());

    std::vector<uint8_t> buf;
    buf.reserve(12u + count * 32u);
    auto append_raw = [&](const void* ptr, size_t n) {
        const auto* b = static_cast<const uint8_t*>(ptr);
        buf.insert(buf.end(), b, b + n);
    };
    const uint32_t magic = kFetchAttrsSidecarMagic;
    const uint32_t ver   = kFetchAttrsSidecarVersion;
    append_raw(&magic, sizeof(magic));
    append_raw(&ver, sizeof(ver));
    append_raw(&count, sizeof(count));

    for (uint32_t i = 0; i < count; ++i) {
        const auto& a = attrs[i];
        append_raw(&a.dst_vgpr, sizeof(a.dst_vgpr));
        append_raw(&a.comp_count, sizeof(a.comp_count));
        append_raw(&a.is_unorm8, sizeof(a.is_unorm8));
        append_raw(&a.is_bgra, sizeof(a.is_bgra));
        append_raw(&a.byte_offset, sizeof(a.byte_offset));
        append_raw(&a.semantic_index, sizeof(a.semantic_index));
        const uint16_t nlen = static_cast<uint16_t>(
            a.semantic_name.size() > kMaxFetchAttrNameLen ? kMaxFetchAttrNameLen : a.semantic_name.size());
        append_raw(&nlen, sizeof(nlen));
        if (nlen > 0u) {
            append_raw(a.semantic_name.data(), nlen);
        }
    }

    std::filesystem::create_directories(isa_dir, ec);
    const std::filesystem::path tmp =
        path.string() + ".tmp." + std::to_string(GetCurrentThreadId());
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        ofs.write(reinterpret_cast<const char*>(buf.data()),
                  static_cast<std::streamsize>(buf.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        if (std::filesystem::exists(path, ec) && !ec) {
            std::filesystem::remove(tmp, ec);
            return true;
        }
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

inline bool load_fetch_attrs_sidecar(
    const std::filesystem::path& sidecar_path,
    std::vector<mendoza::gpu::rdna2::Rdna2FetchAttr>& out_attrs) {
    out_attrs.clear();
    std::error_code ec;
    if (!std::filesystem::exists(sidecar_path, ec) || ec) return false;

    std::ifstream ifs(sidecar_path, std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(0, std::ios::end);
    const auto sz = ifs.tellg();
    if (sz < 12 || sz > 65536) return false;
    ifs.seekg(0, std::ios::beg);

    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) return false;

    size_t pos = 0;
    auto read_raw = [&](void* dst, size_t n) -> bool {
        if (pos + n > buf.size()) return false;
        std::memcpy(dst, buf.data() + pos, n);
        pos += n;
        return true;
    };

    uint32_t magic = 0, ver = 0, count = 0;
    if (!read_raw(&magic, sizeof(magic)) || !read_raw(&ver, sizeof(ver)) ||
        !read_raw(&count, sizeof(count))) {
        return false;
    }
    if (magic != kFetchAttrsSidecarMagic || ver != kFetchAttrsSidecarVersion ||
        count > kMaxFetchAttrsPerStage) {
        return false;
    }

    out_attrs.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        mendoza::gpu::rdna2::Rdna2FetchAttr a{};
        uint16_t nlen = 0;
        if (!read_raw(&a.dst_vgpr, sizeof(a.dst_vgpr)) ||
            !read_raw(&a.comp_count, sizeof(a.comp_count)) ||
            !read_raw(&a.is_unorm8, sizeof(a.is_unorm8)) ||
            !read_raw(&a.is_bgra, sizeof(a.is_bgra)) ||
            !read_raw(&a.byte_offset, sizeof(a.byte_offset)) ||
            !read_raw(&a.semantic_index, sizeof(a.semantic_index)) ||
            !read_raw(&nlen, sizeof(nlen))) {
            out_attrs.clear();
            return false;
        }
        if (nlen > kMaxFetchAttrNameLen || pos + nlen > buf.size()) {
            out_attrs.clear();
            return false;
        }
        if (nlen > 0u) {
            a.semantic_name.assign(reinterpret_cast<const char*>(buf.data() + pos), nlen);
            pos += nlen;
        }
        out_attrs.push_back(std::move(a));
    }
    return true;
}

} // namespace mendoza::gpu
