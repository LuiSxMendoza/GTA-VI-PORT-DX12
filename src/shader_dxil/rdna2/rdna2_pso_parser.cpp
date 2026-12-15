// ============================================================================
//  Mendoza | GTA VI — Xbox Scarlett CreatePSO RDNA2 Descriptor Parser
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include "rdna2_pso_parser.h"
#include "rdna2_decoder.h"
#include "../../os_vfs/mem_query_cache.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace mendoza::gpu::rdna2 {

namespace {

bool is_readable_bytes(const void* ptr, size_t need) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < 0x10000ULL || addr > 0x00007FFFFFFFFFFFULL || need == 0) return false;
    return mendoza::mem_cache::is_range_readable(ptr, need);
}

uint32_t read_u32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

bool looks_like_rdna2_shader(const void* ptr, size_t sz) {
    if (!ptr || sz < 8 || sz > (1024u * 1024u) || (sz % 4u) != 0) return false;
    if (!is_readable_bytes(ptr, sz)) return false;
    const auto* b = static_cast<const uint8_t*>(ptr);
    if (detect_xbox_shader_prologue(b, sz) != 0u) {
        return true;
    }
    // Fallback: raw RDNA2 without 36-byte prologue must contain S_ENDPGM (0xBF81xxxx)
    const size_t nwords = sz / 4u;
    for (size_t i = 0; i < nwords; ++i) {
        if ((read_u32(b + i * 4u) & 0xFFFF0000u) == 0xBF810000u) {
            return true;
        }
    }
    return false;
}

ShaderStage classify_rdna2_stage(const uint8_t* code, size_t sz, uint32_t prologue, bool is_compute_hint) {
    XboxShaderStageInfo tmp{};
    tmp.stage          = ShaderStage::Unknown;
    tmp.code_ptr       = code;
    tmp.code_size      = sz;
    tmp.prologue_bytes = prologue;
    Rdna2DecodedProgram prog{};
    if (!decode_rdna2_shader(tmp, prog)) {
        return is_compute_hint ? ShaderStage::Compute : ShaderStage::Unknown;
    }
    bool has_vintrp = false;
    for (const auto& inst : prog.instructions) {
        if (inst.encoding == Rdna2Encoding::VINTRP) {
            has_vintrp = true;
            break;
        }
    }
    if (prog.mrt_export_mask != 0 || has_vintrp) return ShaderStage::Pixel;
    if (prog.exports_prim || prog.has_gs_alloc_req) return ShaderStage::Mesh;
    if (prog.exports_pos0) return ShaderStage::Vertex;
    return is_compute_hint ? ShaderStage::Compute : ShaderStage::Unknown;
}

} // namespace

uint32_t detect_xbox_shader_prologue(const uint8_t* code, size_t size_bytes) {
    if (!code || size_bytes < 28) return 0;
    const uint32_t w0 = read_u32(code + 0x00);
    const uint32_t w3 = read_u32(code + 0x0C);
    if (size_bytes >= 40) {
        const uint32_t w6 = read_u32(code + 0x18);
        const uint32_t w7 = read_u32(code + 0x1C);
        // Observed consistently across all RAGE Xbox Scarlett PS/VS/CS shaders:
        // 3 x 12-byte prologue markers: D580xxxx 03FExxxx yyyyyyyy, ending at 0x24 with D5800000 03FE0100 ...
        if (((w0 >> 16) == 0xD580u) && ((w3 >> 16) == 0xD580u) &&
            (w6 == 0xD5800000u) && (w7 == 0x03FE0100u)) {
            return 36u;
        }
    }
    if (((w0 >> 16) == 0xD580u) && ((w3 >> 16) == 0xD580u)) {
        return 24u;
    }
    return 0;
}

bool parse_xbox_pso(const uint64_t* raw_qwords, uint32_t qword_count, XboxPsoInfo& out) {
    out = XboxPsoInfo{};
    if (!raw_qwords || qword_count < 6) return false;

    // Guard against existing COM wrappers passed into a clone/variant slot (e.g. 'MENDOZA1' at +0x20)
    constexpr uint64_t kComMagic = 0x4D454E444F5A4131ULL;
    if (qword_count >= 5 && raw_qwords[4] == kComMagic) {
        return false;
    }

    out.root_signature = raw_qwords[0];

    struct RawCandidate {
        uint32_t idx;
        const void* hdr_ptr;
        size_t      hdr_sz;
        const void* code_ptr;
        size_t      code_sz;
        uint32_t    prologue;
        ShaderStage stage;
    };
    std::vector<RawCandidate> cands;

    auto scan_pairs = [&](const uint32_t* words, uint32_t count32, uint32_t step32) {
        for (uint32_t wi = 2; wi + 3 < count32; wi += step32) {
            uint64_t ptr = 0;
            uint64_t sz_raw = 0;
            std::memcpy(&ptr, &words[wi], sizeof(ptr));
            if (ptr < 0x10000ULL || ptr > 0x00007FFFFFFFFFFFULL || (ptr & 3ULL) != 0) continue;
            std::memcpy(&sz_raw, &words[wi + 2], sizeof(sz_raw));
            uint64_t sz = (sz_raw <= (1024ULL * 1024ULL)) ? sz_raw : (sz_raw & 0xFFFFFFFFULL);
            if (sz < 8 || sz > (1024ULL * 1024ULL) || (sz % 4ULL) != 0) continue;
            if (!looks_like_rdna2_shader(reinterpret_cast<const void*>(ptr), static_cast<size_t>(sz))) continue;

            RawCandidate c{};
            c.idx      = wi / 2u;
            c.code_ptr = reinterpret_cast<const void*>(ptr);
            c.code_sz  = static_cast<size_t>(sz);
            c.prologue = detect_xbox_shader_prologue(static_cast<const uint8_t*>(c.code_ptr), c.code_sz);
            if (wi >= 4) {
                uint64_t hptr = 0, hsz = 0;
                std::memcpy(&hptr, &words[wi - 4], sizeof(hptr));
                std::memcpy(&hsz, &words[wi - 2], sizeof(hsz));
                if (hptr >= 0x10000ULL && hsz >= 16 && hsz <= 4096) {
                    c.hdr_ptr = reinterpret_cast<const void*>(hptr);
                    c.hdr_sz  = static_cast<size_t>(hsz);
                }
            }
            c.stage = classify_rdna2_stage(static_cast<const uint8_t*>(c.code_ptr), c.code_sz, c.prologue, false);
            cands.push_back(c);
        }
    };

    const auto* dwords = reinterpret_cast<const uint32_t*>(raw_qwords);
    const uint32_t dword_count = qword_count * 2u;
    scan_pairs(dwords, dword_count, 2u);
    if (cands.empty()) {
        scan_pairs(dwords, dword_count, 1u);
    }
    if (cands.empty()) {
        // 1-level pointer indirection fallback for Xbox descriptor wrappers pointing to { code_ptr, code_sz }
        for (uint32_t i = 1; i < qword_count && cands.size() < 2; ++i) {
            const uint64_t sub_ptr = raw_qwords[i];
            if (sub_ptr < 0x10000ULL || sub_ptr > 0x00007FFFFFFFFFFFULL || (sub_ptr & 7ULL) != 0) continue;
            if (!is_readable_bytes(reinterpret_cast<const void*>(sub_ptr), 32)) continue;
            uint32_t sub_words[16]{};
            std::memcpy(sub_words, reinterpret_cast<const void*>(sub_ptr), sizeof(sub_words));
            scan_pairs(sub_words, 16u, 2u);
        }
    }

    if (cands.empty()) return false;

    out.is_xbox_native = true;
    // A tiny early "Unknown" stage (e.g. a 2-instruction S_INST_PREFETCH; S_ENDPGM stub)
    // carries no graphics exports and must not mask a real Mesh shader that lives in the
    // documented q[13] slot. Only a non-stub early candidate keeps the legacy CS-only rule.
    auto is_empty_stub = [](const RawCandidate& c) -> bool {
        if (c.stage != ShaderStage::Unknown) return false;
        XboxShaderStageInfo tmp{};
        tmp.stage = ShaderStage::Unknown;
        tmp.code_ptr = c.code_ptr;
        tmp.code_size = c.code_sz;
        tmp.prologue_bytes = c.prologue;
        Rdna2DecodedProgram prog{};
        if (!decode_rdna2_shader(tmp, prog)) return true;
        return prog.instructions.size() <= 4u &&
               !prog.exports_pos0 && !prog.exports_prim && !prog.has_gs_alloc_req &&
               prog.mrt_export_mask == 0u && prog.param_export_mask == 0u;
    };
    const bool early_cs_only =
        !cands.empty() && cands[0].stage == ShaderStage::Unknown && cands[0].idx <= 12u &&
        !is_empty_stub(cands[0]) &&
        std::none_of(cands.begin(), cands.end(), [](const RawCandidate& c) {
            return c.idx < 13u &&
                   (c.stage == ShaderStage::Vertex || c.stage == ShaderStage::Pixel || c.stage == ShaderStage::Mesh);
        });
    const bool has_gfx_exports = !early_cs_only && [&]() {
        for (const auto& c : cands) {
            if (c.stage == ShaderStage::Vertex || c.stage == ShaderStage::Pixel || c.stage == ShaderStage::Mesh) return true;
        }
        return false;
    }();

    // Xbox Scarlett graphics PSO descriptor layout, verified on 2026-12-08 with live
    // descriptors of real post-FX pipelines (dump archived in .agent_bridge/p2a_dump.log):
    //   q[0]      = root signature
    //   q[1/3/7/11/15] = DXBC containers (signatures / DXIL metadata)
    //   q[5/6]    = RDNA2 Pixel Shader code ptr/size
    //   q[9/10]   = RDNA2 Vertex Shader code ptr/size
    //   q[13/14]  = RDNA2 Mesh Shader code ptr/size (mesh pipelines only)
    // The capture copies 1024 bytes from a descriptor that is only 136 bytes long, so
    // q[17..127] is stale stack left by a previous CreatePSO (it still holds real RDNA2
    // pointers/sizes). Scanning that tail fabricated a phantom Mesh stage at idx=49/57/
    // 93/97/101, which set is_mesh=true on plain VS+PS pipelines and made
    // draw dispatch drop their DrawInstanced (`is_mesh != for_mesh`).
    // Graphics stages can only live inside the real descriptor window; Compute keeps the
    // legacy scan because compute descriptors use a different layout.
    constexpr uint32_t kMaxGraphicsStageIdx = 16u;

    for (const auto& c : cands) {
        if (early_cs_only && c.idx >= 13u) continue;
        // A real Mesh shader at q[13] (or any documented slot) must be accepted even if
        // the early q[5] slot held an empty stub that classified as Unknown/CS.
        if (c.stage != ShaderStage::Unknown && c.stage != ShaderStage::Mesh && c.idx > kMaxGraphicsStageIdx) continue;
        if (c.stage == ShaderStage::Mesh && c.idx > 16u) continue;
        XboxShaderStageInfo st{};
        st.header_ptr     = c.hdr_ptr;
        st.header_size    = c.hdr_sz;
        st.code_ptr       = c.code_ptr;
        st.code_size      = c.code_sz;
        st.prologue_bytes = c.prologue;

        if (c.stage == ShaderStage::Pixel && !out.ps.code_ptr) {
            st.stage = ShaderStage::Pixel;
            out.ps = st;
        } else if (c.stage == ShaderStage::Mesh && !out.ms.code_ptr) {
            st.stage = ShaderStage::Mesh;
            out.ms = st;
            out.is_mesh = true;
        } else if (c.stage == ShaderStage::Vertex && !out.vs.code_ptr) {
            st.stage = ShaderStage::Vertex;
            out.vs = st;
        } else if (c.stage == ShaderStage::Unknown && !out.cs.code_ptr) {
            st.stage = ShaderStage::Compute;
            out.cs = st;
            if (!has_gfx_exports) {
                out.is_compute = true;
            }
        }
    }

    // Structural RECTLIST detection (no hash hardcoding): an Xbox graphics PSO whose VS
    // synthesizes a fullscreen rect from SV_VertexID (3 vertices TL/BL/TR) with zero vertex
    // buffer / SMEM / image inputs, zero param exports and a single EXP_POS0. Such pipelines
    // are authored for VGT RECTLIST semantics even when the guest stream calls
    // IASetPrimitiveTopology(TRIANGLELIST), so the draw executor must bind the "G3R2" GS.
    if (!out.is_mesh && out.vs.code_ptr && out.vs.code_size > 0) {
        XboxShaderStageInfo vs_info{};
        vs_info.stage = ShaderStage::Vertex;
        vs_info.code_ptr = out.vs.code_ptr;
        vs_info.code_size = out.vs.code_size;
        vs_info.prologue_bytes = out.vs.prologue_bytes;
        Rdna2DecodedProgram vprog{};
        if (decode_rdna2_shader(vs_info, vprog) && vprog.exports_pos0 &&
            !vprog.exports_prim && !vprog.has_gs_alloc_req &&
            vprog.param_export_mask == 0u && vprog.mrt_export_mask == 0u &&
            vprog.vbuf_loads == 0u && vprog.smem_loads == 0u && vprog.image_samples == 0u &&
            vprog.max_vgpr <= 8u) {
            uint32_t pos_exports = 0;
            bool reads_vtx_id = false;
            bool has_pos0 = false;
            for (const auto& inst : vprog.instructions) {
                if (inst.encoding == Rdna2Encoding::EXP && inst.opcode == 12u) {
                    ++pos_exports;
                    has_pos0 = true;
                }
                if (inst.encoding == Rdna2Encoding::VOP1 || inst.encoding == Rdna2Encoding::VOP2 ||
                    inst.encoding == Rdna2Encoding::VOP3) {
                    for (uint32_t si = 0u; si < inst.src_count; ++si) {
                        if (inst.src[si].kind == Rdna2Operand::Kind::VGPR &&
                            inst.src[si].reg == 0u) {
                            reads_vtx_id = true;
                        }
                    }
                }
            }
            if (has_pos0 && pos_exports == 1u && reads_vtx_id) {
                out.is_rectlist_vs = true;
            }
        }
    }

    return out.vs.code_ptr != nullptr || out.ms.code_ptr != nullptr || out.ps.code_ptr != nullptr || out.cs.code_ptr != nullptr;
}

namespace {

struct HuffTable {
    std::array<int32_t, 16> count{};
    std::array<uint16_t, 320> symbols{};
    bool build(const uint8_t* lengths, uint32_t num_syms) {
        count.fill(0);
        std::array<int32_t, 16> offs{};
        for (uint32_t i = 0; i < num_syms; ++i) {
            if (lengths[i] > 15u) return false;
            count[lengths[i]]++;
        }
        if (count[0] == static_cast<int32_t>(num_syms)) return true;
        for (uint32_t len = 1; len < 15u; ++len) {
            offs[len + 1] = offs[len] + count[len];
        }
        for (uint32_t sym = 0; sym < num_syms; ++sym) {
            const uint8_t l = lengths[sym];
            if (l != 0) {
                symbols[static_cast<size_t>(offs[l]++)] = static_cast<uint16_t>(sym);
            }
        }
        return true;
    }
    template <typename ReadBitFn>
    bool decode(ReadBitFn&& read_bit, uint32_t& out_sym) const {
        int32_t code = 0;
        int32_t first = 0;
        int32_t index = 0;
        for (uint32_t len = 1; len <= 15u; ++len) {
            uint32_t b = 0;
            if (!read_bit(b)) return false;
            code |= static_cast<int32_t>(b);
            const int32_t c = count[len];
            if (code - c < first) {
                out_sym = symbols[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return false;
    }
};

bool zlib_inflate(const uint8_t* src, size_t src_len, size_t expected_out_len, std::vector<uint8_t>& out) {
    out.clear();
    if (!src || src_len < 6) return false;
    const uint8_t cmf = src[0];
    const uint8_t flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (((static_cast<uint32_t>(cmf) << 8) | flg) % 31u) != 0) {
        return false;
    }
    size_t pos = 2;
    if (flg & 0x20u) {
        if (src_len < 10) return false;
        pos += 4;
    }

    uint32_t bitbuf = 0;
    uint32_t bitcnt = 0;
    auto read_bits = [&](uint32_t n, uint32_t& val) -> bool {
        while (bitcnt < n) {
            if (pos >= src_len) return false;
            bitbuf |= static_cast<uint32_t>(src[pos++]) << bitcnt;
            bitcnt += 8u;
        }
        val = bitbuf & ((1u << n) - 1u);
        bitbuf >>= n;
        bitcnt -= n;
        return true;
    };

    auto read_one_bit = [&](uint32_t& b) -> bool { return read_bits(1, b); };

    if (expected_out_len > 0 && expected_out_len <= (16u * 1024u * 1024u)) {
        out.reserve(expected_out_len);
    }

    constexpr uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    constexpr uint8_t kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    constexpr uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    constexpr uint8_t kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    constexpr uint8_t kCodeOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!read_bits(1, bfinal) || !read_bits(2, btype)) return false;

        if (btype == 0u) {
            const uint32_t drop = bitcnt & 7u;
            bitbuf >>= drop;
            bitcnt -= drop;
            pos -= static_cast<size_t>(bitcnt / 8u);
            bitbuf = 0;
            bitcnt = 0;
            if (pos + 4u > src_len) return false;
            const uint16_t len  = static_cast<uint16_t>(src[pos] | (src[pos + 1] << 8));
            const uint16_t nlen = static_cast<uint16_t>(src[pos + 2] | (src[pos + 3] << 8));
            pos += 4u;
            if ((len ^ 0xFFFFu) != nlen || pos + len > src_len) return false;
            out.insert(out.end(), src + pos, src + pos + len);
            pos += len;
        } else if (btype == 1u || btype == 2u) {
            HuffTable litlen_tab{}, dist_tab{};
            if (btype == 1u) {
                std::array<uint8_t, 288> ll{};
                std::array<uint8_t, 32> dl{};
                for (uint32_t i = 0; i <= 143; ++i) ll[i] = 8;
                for (uint32_t i = 144; i <= 255; ++i) ll[i] = 9;
                for (uint32_t i = 256; i <= 279; ++i) ll[i] = 7;
                for (uint32_t i = 280; i <= 287; ++i) ll[i] = 8;
                dl.fill(5);
                if (!litlen_tab.build(ll.data(), 288) || !dist_tab.build(dl.data(), 32)) return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!read_bits(5, hlit) || !read_bits(5, hdist) || !read_bits(4, hclen)) return false;
                hlit += 257u;
                hdist += 1u;
                hclen += 4u;
                if (hlit > 286u || hdist > 30u || hclen > 19u) return false;
                std::array<uint8_t, 19> cl_lens{};
                for (uint32_t i = 0; i < hclen; ++i) {
                    uint32_t v = 0;
                    if (!read_bits(3, v)) return false;
                    cl_lens[kCodeOrder[i]] = static_cast<uint8_t>(v);
                }
                HuffTable cl_tab{};
                if (!cl_tab.build(cl_lens.data(), 19)) return false;
                std::vector<uint8_t> lengths(hlit + hdist, 0);
                uint32_t idx = 0;
                while (idx < hlit + hdist) {
                    uint32_t sym = 0;
                    if (!cl_tab.decode(read_one_bit, sym)) return false;
                    if (sym < 16u) {
                        lengths[idx++] = static_cast<uint8_t>(sym);
                    } else {
                        uint32_t rep = 0, extra = 0;
                        uint8_t fill = 0;
                        if (sym == 16u) {
                            if (idx == 0 || !read_bits(2, extra)) return false;
                            rep = 3u + extra;
                            fill = lengths[idx - 1];
                        } else if (sym == 17u) {
                            if (!read_bits(3, extra)) return false;
                            rep = 3u + extra;
                        } else if (sym == 18u) {
                            if (!read_bits(7, extra)) return false;
                            rep = 11u + extra;
                        } else {
                            return false;
                        }
                        if (idx + rep > hlit + hdist) return false;
                        for (uint32_t r = 0; r < rep; ++r) lengths[idx++] = fill;
                    }
                }
                if (!litlen_tab.build(lengths.data(), hlit) ||
                    !dist_tab.build(lengths.data() + hlit, hdist)) {
                    return false;
                }
            }

            while (true) {
                uint32_t sym = 0;
                if (!litlen_tab.decode(read_one_bit, sym)) return false;
                if (sym < 256u) {
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256u) {
                    break;
                } else {
                    const uint32_t li = sym - 257u;
                    if (li >= 29u) return false;
                    uint32_t lex = 0;
                    if (kLenExtra[li] > 0 && !read_bits(kLenExtra[li], lex)) return false;
                    const uint32_t copy_len = kLenBase[li] + lex;

                    uint32_t dsym = 0;
                    if (!dist_tab.decode(read_one_bit, dsym) || dsym >= 30u) return false;
                    uint32_t dex = 0;
                    if (kDistExtra[dsym] > 0 && !read_bits(kDistExtra[dsym], dex)) return false;
                    const uint32_t dist = kDistBase[dsym] + dex;
                    if (dist == 0 || dist > out.size()) return false;
                    for (uint32_t k = 0; k < copy_len; ++k) {
                        out.push_back(out[out.size() - dist]);
                    }
                }
                if (out.size() > (16u * 1024u * 1024u)) return false;
            }
        } else {
            return false;
        }
    } while (!bfinal);
    return true;
}

} // namespace

bool parse_fssm_container(
    const uint8_t* fssm,
    size_t fssm_size,
    ShaderStage stage_hint,
    std::vector<uint8_t>& out_code,
    XboxShaderStageInfo& out_stage) {
    if (!fssm || fssm_size < 0x80u || std::memcmp(fssm, "FSSM", 4) != 0) return false;

    const uint32_t sec_off = (fssm_size >= 0xD0u) ? read_u32(fssm + 0xC0u) : 0u;
    const uint32_t sec_sz  = (fssm_size >= 0xD0u) ? read_u32(fssm + 0xC8u) : 0u;
    size_t slice_start = 0;
    size_t slice_end   = 0;
    if (sec_sz >= 0x30u && static_cast<size_t>(sec_off) + static_cast<size_t>(sec_sz) <= fssm_size) {
        slice_start = static_cast<size_t>(sec_off) + 0x10u;
        slice_end   = static_cast<size_t>(sec_off) + static_cast<size_t>(sec_sz);
    } else {
        for (size_t fp = 0x20u; fp + 28u <= fssm_size; fp += 4u) {
            if ((read_u32(fssm + fp) >> 16) == 0xD580u &&
                (read_u32(fssm + fp + 12u) >> 16) == 0xD580u) {
                slice_start = fp;
                slice_end   = fssm_size;
                for (size_t ep = fp + 24u; ep + 4u <= fssm_size; ep += 4u) {
                    if ((read_u32(fssm + ep) & 0xFFFF0000u) == 0xBF810000u) {
                        slice_end = ep + 4u;
                        break;
                    }
                }
                break;
            }
        }
    }
    if (slice_start == 0 || slice_start + 8u > slice_end) return false;

    out_code.assign(fssm + slice_start, fssm + slice_end);
    const uint32_t pw0 = (out_code.size() >= 24u) ? read_u32(out_code.data()) : 0u;
    const uint32_t pw3 = (out_code.size() >= 24u) ? read_u32(out_code.data() + 12u) : 0u;
    const uint32_t pro = (out_code.size() >= 24u && (pw0 >> 16) == 0xD580u && (pw3 >> 16) == 0xD580u) ? 24u : 0u;

    out_stage.code_ptr       = out_code.data();
    out_stage.code_size      = out_code.size();
    out_stage.prologue_bytes = pro;
    const bool allow_compute = (stage_hint == ShaderStage::Compute);
    out_stage.stage = (stage_hint != ShaderStage::Unknown)
        ? ((stage_hint == ShaderStage::Compute)
            ? classify_rdna2_stage(out_code.data(), out_code.size(), pro, true)
            : stage_hint)
        : classify_rdna2_stage(out_code.data(), out_code.size(), pro, allow_compute);
    return out_stage.stage != ShaderStage::Unknown;
}

namespace {

bool iequals_ascii(const std::string& a, const char* b) {
    size_t i = 0;
    for (; i < a.size() && b[i] != '\0'; ++i) {
        if (std::toupper(static_cast<unsigned char>(a[i])) !=
            std::toupper(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return i == a.size() && b[i] == '\0';
}

bool istarts_with_sv(const std::string& s) {
    return s.size() >= 3 &&
           std::toupper(static_cast<unsigned char>(s[0])) == 'S' &&
           std::toupper(static_cast<unsigned char>(s[1])) == 'V' &&
           s[2] == '_';
}

void populate_fssm_fetch_attrs(
    const uint8_t* dxbc,
    size_t dxbc_size,
    const uint8_t* fssm,
    size_t fssm_size,
    XboxShaderStageInfo& out_stage) {
    if (out_stage.stage != ShaderStage::Vertex) return;
    std::vector<DxbcSigSemantic> inputs;
    if (!extract_dxbc_non_sv_semantics(dxbc, dxbc_size, false, inputs) || inputs.empty()) return;

    // Parse optional FSSM VGPR assignment table at +0x138 (5-byte records: {0x06, reg, mask, dst_vgpr, flags})
    std::array<uint8_t, 32> reg_to_vgpr{};
    reg_to_vgpr.fill(0xFFu);
    if (fssm && fssm_size >= 0x1E0u) {
        const uint32_t fssm_cnt = read_u32(fssm + 0x1D8u);
        const uint32_t max_rec = (fssm_cnt > 0 && fssm_cnt <= 16u) ? fssm_cnt : static_cast<uint32_t>(inputs.size());
        for (uint32_t i = 0; i < max_rec; ++i) {
            const size_t roff = 0x138u + static_cast<size_t>(i) * 5u;
            if (roff + 5u > fssm_size) break;
            if (fssm[roff] == 0x06u && fssm[roff + 1] < 32u && fssm[roff + 3] < 128u) {
                reg_to_vgpr[fssm[roff + 1]] = fssm[roff + 3];
            }
        }
    }

    uint16_t cur_off = 0;
    out_stage.fetch_attrs.clear();
    out_stage.fetch_attrs.reserve(inputs.size());
    for (const auto& sem : inputs) {
        uint8_t comps = 0;
        for (uint8_t b = 0; b < 4u; ++b) {
            if (sem.mask & (1u << b)) comps = static_cast<uint8_t>(b + 1u);
        }
        if (comps == 0) comps = 4u;

        Rdna2FetchAttr attr{};
        attr.dst_vgpr = (sem.reg < 32u && reg_to_vgpr[sem.reg] != 0xFFu)
            ? reg_to_vgpr[sem.reg]
            : static_cast<uint8_t>(4u + sem.reg * 4u);
        attr.comp_count     = comps;
        attr.is_unorm8      = (comps == 4u && iequals_ascii(sem.name, "COLOR")) ? 1u : 0u;
        attr.is_bgra        = 0u;
        attr.byte_offset    = cur_off;
        attr.semantic_index = sem.index;
        attr.semantic_name  = sem.name;
        out_stage.fetch_attrs.push_back(std::move(attr));

        cur_off = static_cast<uint16_t>(cur_off + (attr.is_unorm8 ? 4u : static_cast<uint16_t>(comps * 4u)));
    }
}

} // namespace

bool extract_dxbc_non_sv_semantics(
    const uint8_t* dxbc,
    size_t dxbc_size,
    bool output_sig,
    std::vector<DxbcSigSemantic>& out) {
    out.clear();
    if (!dxbc || dxbc_size < 36u || read_u32(dxbc) != 0x43425844u) return false;
    const uint32_t num_chunks = (std::min<uint32_t>)(read_u32(dxbc + 28u), 32u);
    if (32u + num_chunks * 4u > dxbc_size) return false;

    const char* tag1 = output_sig ? "OSG1" : "ISG1";
    const char* tag0 = output_sig ? "OSGN" : "ISGN";

    for (uint32_t ci = 0; ci < num_chunks; ++ci) {
        const uint32_t off = read_u32(dxbc + 32u + ci * 4u);
        if (off + 16u > dxbc_size) continue;
        const bool is_v1 = (std::memcmp(dxbc + off, tag1, 4) == 0);
        const bool is_v0 = !is_v1 && (std::memcmp(dxbc + off, tag0, 4) == 0);
        if (!is_v1 && !is_v0) continue;

        const uint32_t chunk_sz = read_u32(dxbc + off + 4u);
        const size_t base = static_cast<size_t>(off) + 8u;
        const size_t chunk_end = (std::min)(dxbc_size, base + static_cast<size_t>(chunk_sz));
        if (base + 8u > chunk_end) return false;

        const uint32_t ecnt = read_u32(dxbc + base);
        const size_t stride = is_v1 ? 32u : 24u;
        const size_t field_shift = is_v1 ? 4u : 0u;
        if (ecnt > 64u || base + 8u + static_cast<size_t>(ecnt) * stride > chunk_end) return false;

        for (uint32_t e = 0; e < ecnt; ++e) {
            const size_t eoff = base + 8u + static_cast<size_t>(e) * stride + field_shift;
            const uint32_t name_off  = read_u32(dxbc + eoff + 0u);
            const uint32_t sem_idx   = read_u32(dxbc + eoff + 4u);
            const uint32_t sys_val   = read_u32(dxbc + eoff + 8u);
            const uint32_t comp_type = read_u32(dxbc + eoff + 12u);
            const uint32_t reg       = read_u32(dxbc + eoff + 16u);
            const uint8_t  mask      = dxbc[eoff + 20u];
            const uint8_t  rw_mask   = dxbc[eoff + 21u];

            if (base + name_off >= chunk_end) continue;
            size_t nend = base + name_off;
            while (nend < chunk_end && dxbc[nend] != 0) ++nend;
            std::string name(reinterpret_cast<const char*>(dxbc + base + name_off), nend - (base + name_off));
            if (sys_val != 0u || istarts_with_sv(name)) continue;

            out.push_back(DxbcSigSemantic{ std::move(name), sem_idx, sys_val, comp_type, reg, mask, rw_mask });
        }
        std::stable_sort(out.begin(), out.end(), [](const DxbcSigSemantic& a, const DxbcSigSemantic& b) {
            return a.reg < b.reg;
        });
        return true;
    }
    return false;
}

bool extract_fssm_rdna2_from_dxbc(
    const uint8_t* dxbc,
    size_t dxbc_size,
    ShaderStage stage_hint,
    std::vector<uint8_t>& out_code,
    XboxShaderStageInfo& out_stage) {
    out_code.clear();
    out_stage = XboxShaderStageInfo{};
    if (!dxbc || dxbc_size < 40) return false;
    if (std::memcmp(dxbc, "FSSM", 4) == 0) {
        return parse_fssm_container(dxbc, dxbc_size, stage_hint, out_code, out_stage);
    }
    if (read_u32(dxbc) != 0x43425844u) return false; // 'DXBC'

    const uint32_t num_chunks = (std::min<uint32_t>)(read_u32(dxbc + 28), 32u);
    if (32u + num_chunks * 4u > dxbc_size) return false;

    for (uint32_t ci = 0; ci < num_chunks; ++ci) {
        const uint32_t off = read_u32(dxbc + 32u + ci * 4u);
        if (off + 8u > dxbc_size) continue;
        const uint32_t chunk_sz = read_u32(dxbc + off + 4u);
        const size_t chunk_end = (std::min)(dxbc_size, static_cast<size_t>(off) + 8u + static_cast<size_t>(chunk_sz));

        // Detect DXIL/SHEX/SHDR program stage if present inside chunk header
        ShaderStage detected_dxil_stage = stage_hint;
        if (detected_dxil_stage == ShaderStage::Unknown &&
            off + 16u <= dxbc_size &&
            (std::memcmp(dxbc + off, "DXIL", 4) == 0 ||
             std::memcmp(dxbc + off, "SHEX", 4) == 0 ||
             std::memcmp(dxbc + off, "SHDR", 4) == 0)) {
            const uint32_t prog_ver = read_u32(dxbc + off + 8u);
            const uint32_t kind = (prog_ver >> 16) & 0xFFFFu;
            if (kind == 0u) detected_dxil_stage = ShaderStage::Pixel;
            else if (kind == 1u) detected_dxil_stage = ShaderStage::Vertex;
            else if (kind == 5u) detected_dxil_stage = ShaderStage::Compute;
            else if (kind == 13u) detected_dxil_stage = ShaderStage::Mesh;
        }

        // Scan chunk payload for embedded 'XBCH' container (DXIL / SHDR / SHEX)
        for (size_t p = static_cast<size_t>(off) + 8u; p + 28u <= chunk_end; p += 4u) {
            if (std::memcmp(dxbc + p, "XBCH", 4) != 0) continue;
            const uint32_t comp_sz   = read_u32(dxbc + p + 8u);
            const uint32_t uncomp_sz = read_u32(dxbc + p + 16u);
            const size_t stream_off  = p + 24u;
            if (comp_sz < 6u || stream_off + comp_sz > dxbc_size) continue;

            if (std::memcmp(dxbc + stream_off, "FSSM", 4) == 0) {
                if (parse_fssm_container(dxbc + stream_off, comp_sz, detected_dxil_stage, out_code, out_stage)) {
                    populate_fssm_fetch_attrs(dxbc, dxbc_size, dxbc + stream_off, comp_sz, out_stage);
                    return true;
                }
                continue;
            }
            std::vector<uint8_t> fssm;
            if (!zlib_inflate(dxbc + stream_off, comp_sz, uncomp_sz, fssm)) continue;
            if (parse_fssm_container(fssm.data(), fssm.size(), detected_dxil_stage, out_code, out_stage)) {
                populate_fssm_fetch_attrs(dxbc, dxbc_size, fssm.data(), fssm.size(), out_stage);
                return true;
            }
        }
    }
    return false;
}

} // namespace mendoza::gpu::rdna2
