#pragma once
// ============================================================================
//  Mendoza | GTA VI — Xbox Series BCPack (MDU rANS) Texture Decompressor
//  Supports BC1 (mode 1), BC3 (mode 3), BC4 (mode 4), BC5 (mode 5), BC7 (mode 7).
//  Ported from bcpack-rs (https://github.com/Ahmet-Dedeler/bcpack-rs, MIT/Apache-2.0)
//  and microsoft/silicon-rans (mdu_minirans.v, MIT License).
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <string>

namespace mendoza::os {

/// Decompress a BCPack stream matching Xbox DSTORAGE_BCPACK_MODE (1=BC1, 3=BC3, 4=BC4, 5=BC5, 7=BC7).
/// `dst_size` must be the exact uncompressed byte size (a multiple of the mode's block size: 8 or 16).
bool decode_bcpack(
    uint32_t bcpack_mode,
    const uint8_t* src,
    size_t src_size,
    uint8_t* dst,
    size_t dst_size,
    std::string* err_out = nullptr);

} // namespace mendoza::os
