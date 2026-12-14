#pragma once
// ============================================================================
//  Mendoza | GTA VI — Shared Scarlett / RDNA2 Texture Layout Calculator
//  Single source of truth for xg_xs.dll (IXGTextureAddressComputer) and
//  ID3D12DeviceX::GetResourceAllocationInfo / GetResourceAllocationInfo1.
// ============================================================================

#include <d3d12.h>
#include <algorithm>
#include <cstdint>

namespace mendoza::gpu {

struct ScarlettFormatInfo {
    uint32_t bytes_per_element = 4;
    uint32_t block_dim = 1;
};

inline ScarlettFormatInfo get_scarlett_format_info(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_UINT:
        case DXGI_FORMAT_R32G32B32A32_SINT:
            return {16, 1};

        case DXGI_FORMAT_R32G32B32_TYPELESS:
        case DXGI_FORMAT_R32G32B32_FLOAT:
        case DXGI_FORMAT_R32G32B32_UINT:
        case DXGI_FORMAT_R32G32B32_SINT:
            return {12, 1};

        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_SNORM:
        case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R32G32_TYPELESS:
        case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R32G32_UINT:
        case DXGI_FORMAT_R32G32_SINT:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
            return {8, 1};

        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R16_UINT:
        case DXGI_FORMAT_R16_SNORM:
        case DXGI_FORMAT_R16_SINT:
        case DXGI_FORMAT_R8G8_TYPELESS:
        case DXGI_FORMAT_R8G8_UNORM:
        case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SNORM:
        case DXGI_FORMAT_R8G8_SINT:
        case DXGI_FORMAT_B5G6R5_UNORM:
        case DXGI_FORMAT_B5G5R5A1_UNORM:
        case DXGI_FORMAT_B4G4R4A4_UNORM:
            return {2, 1};

        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_UINT:
        case DXGI_FORMAT_R8_SNORM:
        case DXGI_FORMAT_R8_SINT:
        case DXGI_FORMAT_A8_UNORM:
            return {1, 1};

        // Block-compressed 4x4 formats: 8 bytes per block (4 bpp)
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC4_SNORM:
            return {8, 4};

        // Block-compressed 4x4 formats: 16 bytes per block (8 bpp)
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_TYPELESS:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return {16, 4};

        default:
            return {4, 1};
    }
}

struct ScarlettMipInfo {
    uint64_t size_bytes = 0;
    uint64_t offset_bytes = 0;
    uint64_t slice_2d_size_bytes = 0;
    uint32_t pitch_pixels = 0;
    uint32_t pitch_bytes = 0;
    uint32_t alignment_bytes = 65536;
    uint32_t padded_width_elems = 1;
    uint32_t padded_height_elems = 1;
    uint32_t padded_depth_or_array = 1;
    uint32_t width_elems = 1;
    uint32_t height_elems = 1;
    uint32_t depth_or_array = 1;
    uint32_t sample_count = 1;
    uint32_t tile_mode = 0;
    uint32_t width_in_tiles = 0;
    uint32_t height_in_tiles = 0;
    uint32_t depth_in_tiles = 0;
    uint32_t start_tile_index = 0xFFFFFFFFu;
    bool in_mip_tail = false;
};

struct ScarlettTextureLayout {
    static constexpr uint32_t kMaxMips = 15;
    uint64_t size_bytes = 65536;
    uint64_t slice_size_bytes = 65536;
    uint64_t base_alignment_bytes = 65536;
    uint32_t bytes_per_element = 4;
    uint32_t block_dim = 1;
    uint32_t mip_levels = 1;
    uint32_t array_size = 1;
    uint32_t tile_width_elems = 0;
    uint32_t tile_height_elems = 0;
    uint32_t tile_depth_elems = 1;
    uint32_t num_standard_mips = 0;
    uint32_t num_packed_mips = 0;
    uint32_t num_tiles_for_packed_mips = 0;
    uint32_t start_tile_index_for_packed_mips = 0;
    uint32_t tiles_per_slice = 1;
    uint32_t total_tiles = 1;
    ScarlettMipInfo mips[kMaxMips]{};
};

inline uint64_t align_up_u64(uint64_t v, uint64_t a) {
    return (v + (a - 1ULL)) & ~(a - 1ULL);
}

inline uint32_t align_up_u32(uint32_t v, uint32_t a) {
    return (v + (a - 1u)) & ~(a - 1u);
}

inline ScarlettTextureLayout compute_scarlett_texture_layout(const D3D12_RESOURCE_DESC& d) {
    ScarlettTextureLayout out{};
    if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        const uint64_t sz = align_up_u64((std::max<uint64_t>)(d.Width, 65536ULL), 65536ULL);
        out.size_bytes = sz;
        out.slice_size_bytes = sz;
        out.base_alignment_bytes = 65536ULL;
        out.bytes_per_element = 1;
        out.block_dim = 1;
        out.mip_levels = 1;
        out.array_size = 1;
        out.mips[0].size_bytes = sz;
        out.mips[0].slice_2d_size_bytes = sz;
        out.mips[0].pitch_bytes = static_cast<uint32_t>((std::min<uint64_t>)(sz, 0xFFFFFFFFULL));
        return out;
    }

    const uint64_t w = (std::max<uint64_t>)(d.Width, 1ULL);
    const uint32_t h = (std::max<uint32_t>)(d.Height, 1u);
    const bool is_3d = (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D);
    const uint32_t depth = is_3d ? (std::max<uint32_t>)(d.DepthOrArraySize, 1u) : 1u;
    const uint32_t array_size = is_3d ? 1u : (std::max<uint32_t>)(d.DepthOrArraySize, 1u);
    const uint32_t samples = (std::max<uint32_t>)(d.SampleDesc.Count, 1u);

    uint32_t mip_levels = d.MipLevels;
    if (mip_levels == 0) {
        uint64_t max_dim = (std::max<uint64_t>)(w, (std::max<uint64_t>)(h, depth));
        mip_levels = 1;
        while (max_dim > 1ULL && mip_levels < ScarlettTextureLayout::kMaxMips) {
            max_dim >>= 1ULL;
            ++mip_levels;
        }
    }
    mip_levels = (std::min<uint32_t>)((std::max<uint32_t>)(mip_levels, 1u), ScarlettTextureLayout::kMaxMips);

    const ScarlettFormatInfo fi = get_scarlett_format_info(d.Format);
    out.bytes_per_element = fi.bytes_per_element;
    out.block_dim = fi.block_dim;
    out.mip_levels = mip_levels;
    out.array_size = array_size;

    const bool is_linear = (d.Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR ||
                            static_cast<uint32_t>(d.Layout) == 0x100u);
    const bool want_small_4k = (d.Alignment == 4096ULL && samples == 1u &&
                                (static_cast<uint32_t>(d.Flags) &
                                 (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) == 0);

    auto compute_with_granularity = [&](uint64_t page_bytes) -> ScarlettTextureLayout {
        ScarlettTextureLayout res{};
        res.bytes_per_element = fi.bytes_per_element;
        res.block_dim = fi.block_dim;
        res.mip_levels = mip_levels;
        res.array_size = array_size;
        res.base_alignment_bytes = page_bytes;

        uint32_t tile_w = 0;
        uint32_t tile_h = 0;
        uint32_t tile_d = 1;
        if (!is_linear) {
            if (is_3d) {
                if (page_bytes == 4096ULL) {
                    switch (fi.bytes_per_element) {
                        case 1:  tile_w = 16; tile_h = 16; tile_d = 16; break;
                        case 2:  tile_w = 16; tile_h = 16; tile_d = 8;  break;
                        case 4:  tile_w = 16; tile_h = 8;  tile_d = 8;  break;
                        case 8:  tile_w = 8;  tile_h = 8;  tile_d = 8;  break;
                        case 16: tile_w = 8;  tile_h = 8;  tile_d = 4;  break;
                        default: tile_w = 0;  tile_h = 0;  tile_d = 1;  break;
                    }
                } else {
                    switch (fi.bytes_per_element) {
                        case 1:  tile_w = 64; tile_h = 32; tile_d = 32; break;
                        case 2:  tile_w = 64; tile_h = 32; tile_d = 16; break;
                        case 4:  tile_w = 32; tile_h = 32; tile_d = 16; break;
                        case 8:  tile_w = 32; tile_h = 16; tile_d = 16; break;
                        case 16: tile_w = 16; tile_h = 16; tile_d = 16; break;
                        default: tile_w = 0;  tile_h = 0;  tile_d = 1;  break;
                    }
                }
            } else if (page_bytes == 4096ULL) {
                switch (fi.bytes_per_element) {
                    case 1:  tile_w = 64; tile_h = 64; break;
                    case 2:  tile_w = 64; tile_h = 32; break;
                    case 4:  tile_w = 32; tile_h = 32; break;
                    case 8:  tile_w = 32; tile_h = 16; break;
                    case 16: tile_w = 16; tile_h = 16; break;
                    default: tile_w = 0;  tile_h = 0;  break;
                }
            } else {
                switch (fi.bytes_per_element) {
                    case 1:  tile_w = 256; tile_h = 256; break;
                    case 2:  tile_w = 256; tile_h = 128; break;
                    case 4:  tile_w = 128; tile_h = 128; break;
                    case 8:  tile_w = 128; tile_h = 64;  break;
                    case 16: tile_w = 64;  tile_h = 64;  break;
                    default: tile_w = 0;   tile_h = 0;   break;
                }
            }
        }

        uint64_t slice_offset = 0;
        bool in_mip_tail = false;
        uint64_t tail_start_offset = 0;
        uint64_t tail_accum_bytes = 0;

        for (uint32_t m = 0; m < mip_levels; ++m) {
            const uint64_t mw = (std::max<uint64_t>)(w >> m, 1ULL);
            const uint32_t mh = (std::max<uint32_t>)(h >> m, 1u);
            const uint32_t md = is_3d ? (std::max<uint32_t>)(depth >> m, 1u) : 1u;

            const uint32_t w_elems = static_cast<uint32_t>((mw + fi.block_dim - 1ULL) / fi.block_dim);
            const uint32_t h_elems = (mh + fi.block_dim - 1u) / fi.block_dim;

            auto& mi = res.mips[m];
            mi.width_elems = w_elems;
            mi.height_elems = h_elems;
            mi.depth_or_array = is_3d ? md : array_size;
            mi.padded_depth_or_array = mi.depth_or_array;
            mi.sample_count = samples;
            mi.tile_mode = static_cast<uint32_t>(d.Layout);

            if (is_linear) {
                const uint32_t pitch_b = align_up_u32(w_elems * samples * fi.bytes_per_element, 256u);
                const uint32_t ph = h_elems;
                const uint64_t slice_2d = align_up_u64(
                    (std::max<uint64_t>)(static_cast<uint64_t>(pitch_b) * ph, 256ULL), 256ULL);
                const uint64_t mip_sz = slice_2d * md;

                mi.offset_bytes = slice_offset;
                mi.size_bytes = mip_sz;
                mi.slice_2d_size_bytes = slice_2d;
                mi.padded_width_elems = (std::max<uint32_t>)(w_elems, pitch_b / (std::max<uint32_t>)(fi.bytes_per_element * samples, 1u));
                mi.padded_height_elems = ph;
                mi.pitch_pixels = mi.padded_width_elems * fi.block_dim;
                mi.pitch_bytes = pitch_b;
                mi.alignment_bytes = static_cast<uint32_t>(page_bytes);
                mi.in_mip_tail = true;
                mi.start_tile_index = 0xFFFFFFFFu;
                ++res.num_packed_mips;

                slice_offset += mip_sz;
                continue;
            }

            // RDNA2 / Gfx10 mip-tail entry: the largest mip-tail slot inside a tile has
            // dimensions (tile_w / 2) x tile_h (since tile_w >= tile_h for all formats,
            // Gfx10 splits X first; a tile_w x (tile_h / 2) mip still occupies a full tile).
            const bool fits_in_mip_tail = is_3d
                ? (tile_w > 0 && tile_h > 0 && tile_d > 0 &&
                   w_elems <= (tile_w >> 1) && h_elems <= tile_h && md <= tile_d)
                : (tile_w > 0 && tile_h > 0 &&
                   w_elems <= (tile_w >> 1) && h_elems <= tile_h);
            const bool is_full_tile = (!in_mip_tail && tile_w > 0 && tile_h > 0 && !fits_in_mip_tail);

            if (is_full_tile) {
                const uint32_t pw = align_up_u32(w_elems, tile_w);
                const uint32_t ph = align_up_u32(h_elems, tile_h);
                const uint32_t pd = is_3d ? align_up_u32(md, tile_d) : 1u;
                const uint32_t pitch_b = pw * samples * fi.bytes_per_element;
                const uint64_t slice_2d = is_3d
                    ? (static_cast<uint64_t>(pitch_b) * ph)
                    : align_up_u64(static_cast<uint64_t>(pitch_b) * ph, page_bytes);
                const uint64_t mip_sz = is_3d
                    ? align_up_u64(slice_2d * pd, page_bytes)
                    : slice_2d;

                mi.offset_bytes = slice_offset;
                mi.size_bytes = mip_sz;
                mi.slice_2d_size_bytes = slice_2d;
                mi.padded_width_elems = pw;
                mi.padded_height_elems = ph;
                if (is_3d) mi.padded_depth_or_array = pd;
                mi.pitch_pixels = pw * fi.block_dim;
                mi.pitch_bytes = pitch_b;
                mi.alignment_bytes = static_cast<uint32_t>(page_bytes);
                mi.in_mip_tail = false;
                mi.width_in_tiles = (tile_w > 0) ? (pw / tile_w) : 1u;
                mi.height_in_tiles = (tile_h > 0) ? (ph / tile_h) : 1u;
                mi.depth_in_tiles = (is_3d && tile_d > 0) ? (pd / tile_d) : 1u;
                mi.start_tile_index = static_cast<uint32_t>(slice_offset / page_bytes);
                ++res.num_standard_mips;

                slice_offset += mip_sz;
            } else {
                if (!in_mip_tail) {
                    in_mip_tail = true;
                    tail_start_offset = slice_offset;
                    tail_accum_bytes = 0;
                }
                const uint32_t pitch_b = (std::max<uint32_t>)(w_elems * samples * fi.bytes_per_element, 1u);
                const uint32_t ph = h_elems;
                const uint64_t slice_2d = static_cast<uint64_t>(pitch_b) * ph;
                const uint64_t mip_sz = slice_2d * md;

                mi.offset_bytes = tail_start_offset + tail_accum_bytes;
                mi.size_bytes = mip_sz;
                mi.slice_2d_size_bytes = slice_2d;
                mi.padded_width_elems = w_elems;
                mi.padded_height_elems = ph;
                mi.pitch_pixels = w_elems * fi.block_dim;
                mi.pitch_bytes = pitch_b;
                mi.alignment_bytes = static_cast<uint32_t>(page_bytes);
                mi.in_mip_tail = true;
                mi.width_in_tiles = 0;
                mi.height_in_tiles = 0;
                mi.depth_in_tiles = 0;
                mi.start_tile_index = 0xFFFFFFFFu;
                ++res.num_packed_mips;

                tail_accum_bytes += mip_sz;
            }
        }

        if (!is_linear) {
            const uint64_t tail_padded_bytes = in_mip_tail
                ? align_up_u64((std::max<uint64_t>)(tail_accum_bytes, page_bytes), page_bytes)
                : 0ULL;
            // RDNA2 / Xbox Scarlett tiled resources order tiles bottom-up within each slice:
            // packed mip tail at tile 0 (assumed at 0 by game_scarlett_master.exe 0x140344375),
            // followed by standard mips from smallest (num_standard_mips - 1) to largest (mip 0).
            uint64_t cur_offset = 0;
            if (in_mip_tail) {
                res.start_tile_index_for_packed_mips = 0;
                res.num_tiles_for_packed_mips = static_cast<uint32_t>(tail_padded_bytes / page_bytes);
                for (uint32_t m = res.num_standard_mips; m < mip_levels; ++m) {
                    res.mips[m].offset_bytes -= tail_start_offset;
                }
                cur_offset = tail_padded_bytes;
            } else {
                res.start_tile_index_for_packed_mips = 0;
                res.num_tiles_for_packed_mips = 0;
            }
            for (uint32_t i = res.num_standard_mips; i > 0; --i) {
                auto& mi = res.mips[i - 1];
                mi.offset_bytes = cur_offset;
                mi.start_tile_index = static_cast<uint32_t>(cur_offset / page_bytes);
                cur_offset += mi.size_bytes;
            }
            slice_offset = cur_offset;
        }

        const uint64_t per_slice_bytes = align_up_u64((std::max<uint64_t>)(slice_offset, page_bytes), page_bytes);
        res.slice_size_bytes = per_slice_bytes;
        res.size_bytes = is_3d ? per_slice_bytes : (per_slice_bytes * array_size);
        res.tile_width_elems = tile_w;
        res.tile_height_elems = tile_h;
        res.tile_depth_elems = tile_d;
        res.tiles_per_slice = static_cast<uint32_t>(per_slice_bytes / page_bytes);
        res.total_tiles = static_cast<uint32_t>(res.size_bytes / page_bytes);
        if (is_linear) {
            res.start_tile_index_for_packed_mips = 0;
            res.num_tiles_for_packed_mips = res.tiles_per_slice;
        }
        return res;
    };

    if (want_small_4k) {
        // D3D12 / Scarlett small-resource (4 KB) eligibility: mip 0 aligned to 4 KB tiles
        // across all array slices must fit in <= 64 KB (verified in game_scarlett_master.exe
        // 0x14034410A: <= 0x80007 bits) and total size must stay <= 64 KB (0x10000).
        // Returning sizes in (0x10000, 0x18000] with 4 KB alignment causes a mismatch between
        // buddy alloc (size >> 16 == 1 page) and grcTexture destroy (align_up_64k == 2 pages).
        const uint32_t w0_elems = static_cast<uint32_t>((w + fi.block_dim - 1ULL) / fi.block_dim);
        const uint32_t h0_elems = (h + fi.block_dim - 1u) / fi.block_dim;
        uint32_t tw4 = 1, th4 = 1, td4 = 1;
        if (!is_linear) {
            if (is_3d) {
                switch (fi.bytes_per_element) {
                    case 1:  tw4 = 16; th4 = 16; td4 = 16; break;
                    case 2:  tw4 = 16; th4 = 16; td4 = 8;  break;
                    case 4:  tw4 = 16; th4 = 8;  td4 = 8;  break;
                    case 8:  tw4 = 8;  th4 = 8;  td4 = 8;  break;
                    case 16: tw4 = 8;  th4 = 8;  td4 = 4;  break;
                    default: break;
                }
            } else {
                switch (fi.bytes_per_element) {
                    case 1:  tw4 = 64; th4 = 64; break;
                    case 2:  tw4 = 64; th4 = 32; break;
                    case 4:  tw4 = 32; th4 = 32; break;
                    case 8:  tw4 = 32; th4 = 16; break;
                    case 16: tw4 = 16; th4 = 16; break;
                    default: break;
                }
            }
        }
        const uint64_t mip0_4k_bytes = is_linear
            ? (static_cast<uint64_t>(align_up_u32(w0_elems * samples * fi.bytes_per_element, 256u)) * h0_elems * depth * array_size)
            : (static_cast<uint64_t>(align_up_u32(w0_elems, tw4)) * align_up_u32(h0_elems, th4) *
               (is_3d ? static_cast<uint64_t>(align_up_u32(depth, td4)) : static_cast<uint64_t>(array_size)) *
               samples * fi.bytes_per_element);
        if (mip0_4k_bytes <= 65536ULL) {
            ScarlettTextureLayout small_res = compute_with_granularity(4096ULL);
            if (small_res.size_bytes <= 0x10000ULL) {
                return small_res;
            }
        }
    }
    return compute_with_granularity(65536ULL);
}

} // namespace mendoza::gpu
