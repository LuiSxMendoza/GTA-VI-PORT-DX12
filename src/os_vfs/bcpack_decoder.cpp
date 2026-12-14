// ============================================================================
//  Mendoza | GTA VI — Xbox Series BCPack (MDU rANS) Texture Decompressor
//  Ported from bcpack-rs (https://github.com/Ahmet-Dedeler/bcpack-rs, MIT/Apache-2.0)
//  and microsoft/silicon-rans (mdu_minirans.v, MIT License).
// ============================================================================

#include "bcpack_decoder.h"
#include "bcpack_tables.inc"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <vector>

namespace mendoza::os {

namespace {

constexpr uint32_t kRansL = 1u << 24;
constexpr size_t kFeedWindow = 8;
constexpr size_t kMaxLanes = 16;

constexpr uint8_t kLaneIdle  = 0;
constexpr uint8_t kLaneHdr0  = 1;
constexpr uint8_t kLaneHdr1  = 2;
constexpr uint8_t kLaneHdr2  = 3;
constexpr uint8_t kLaneProc  = 4;
constexpr uint8_t kLaneDrain = 5;

inline bool is_legal_end_state(uint32_t x) {
    return x == kRansL || x == (kRansL >> 8) || x == (kRansL >> 16);
}

struct RansDecodeTable {
    std::array<uint8_t, 65536> sym_lo{};
    std::array<uint32_t, 512> params{};
    uint32_t bit8_thr = 0x10000u;

    static uint16_t inverse_exact(uint8_t eab, uint8_t q, uint16_t cf16) {
        const uint32_t cf = cf16;
        const auto& base = kRansBaseTable[eab][q];
        const auto& rf = kRansRfTable[eab][q];
        const auto& rs = kRansRsTable[eab][q];
        const auto& rn = kRansRnTable[eab][q];
        const size_t nseg = static_cast<size_t>(eab) + 2;

        size_t seg = 0;
        for (size_t k = nseg - 1; k > 0; --k) {
            if (cf >= base[k]) {
                seg = k;
                break;
            }
        }
        const uint32_t base_x = (seg == 0) ? 0u : (1u << (seg - 1));
        const uint32_t dist = ((cf - base[seg]) + rn[seg]) & 0xFFFFu;
        const uint32_t add_mul = dist * rf[seg];
        const uint32_t steps = ((add_mul >> 15) >> rs[seg]) & 0x1FFu;
        return static_cast<uint16_t>((base_x + steps) & 0x1FFu);
    }

    static std::pair<uint32_t, uint32_t> forward(uint8_t eab, uint8_t q, uint16_t sym) {
        const uint32_t s = sym;
        const size_t seg = (s == 0u) ? 0u : static_cast<size_t>(32 - std::countl_zero(s));
        const uint32_t st = (seg == 0) ? 0u : (1u << (seg - 1));
        const uint32_t fa = kRansFreqTable[eab][q][seg];
        const uint32_t cfa = (kRansBaseTable[eab][q][seg] + fa * (s - st)) & 0xFFFFu;
        if (cfa == 0u) {
            return {(fa - 1u) & 0xFFFFu, 1u};
        }
        return {fa, cfa};
    }

    void build(uint8_t eab, uint8_t q) {
        const uint32_t num_syms = 1u << (eab + 1u);
        for (uint32_t s = 0; s < num_syms; ++s) {
            const auto [f, cf] = forward(eab, q, static_cast<uint16_t>(s));
            params[s] = (f << 16) | cf;
            const uint32_t end = (std::min)(cf + f, 65536u);
            if (cf < end) {
                std::fill(sym_lo.begin() + cf, sym_lo.begin() + end, static_cast<uint8_t>(s));
            }
        }
        sym_lo[0] = static_cast<uint8_t>(inverse_exact(eab, q, 0));
        bit8_thr = (eab == 8) ? static_cast<uint32_t>(kRansBaseTable[eab][q][9]) : 0x10000u;
    }

    inline uint16_t inverse(uint16_t cf) const {
        const uint16_t lo = sym_lo[cf];
        return lo | static_cast<uint16_t>(static_cast<uint16_t>(cf >= bit8_thr) << 8);
    }

    inline uint32_t advance(uint32_t x, uint16_t sym) const {
        const uint32_t fc = params[sym];
        const uint32_t f = fc >> 16;
        const uint32_t cf = fc & 0xFFFFu;
        return f * (x >> 16) + (x & 0xFFFFu) - cf;
    }
};

const RansDecodeTable* get_decode_table(uint8_t eab, uint8_t q) {
    static std::array<RansDecodeTable, 144> tables;
    static std::array<std::once_flag, 144> flags;
    const size_t idx = static_cast<size_t>(eab) * 16u + static_cast<size_t>(q);
    std::call_once(flags[idx], [idx, eab, q]() {
        tables[idx].build(eab, q);
    });
    return &tables[idx];
}

struct LaneState {
    uint8_t ab = 0;
    uint32_t target = 0;
    uint8_t state = kLaneIdle;
    uint8_t ib = 0;
    bool ib_full = false;
    uint16_t sym = 0;
    bool sym_full = false;
    uint32_t in_rem = 0;
    uint32_t out_rem = 0;
    uint32_t p0 = 0;
    uint32_t p1 = 0;
    bool hdr3 = false;
    bool flush = false;
    uint8_t q = 0;
    uint8_t eab = 0;
    const RansDecodeTable* table = nullptr;
    bool done = false;
    bool go = true;
    bool stall = false;
    uint32_t nsyms = 0;
    uint32_t final_state = 0;

    bool need_byte() const {
        if (ib_full) return false;
        switch (state) {
            case kLaneHdr0:
            case kLaneHdr1:
            case kLaneHdr2:
                return true;
            case kLaneProc:
                return in_rem > 0;
            default:
                return false;
        }
    }
};

bool phase1_step(size_t lane_idx, LaneState& ln, std::string* err_out) {
    switch (ln.state) {
        case kLaneIdle:
            if (ln.go) {
                ln.go = false;
                ln.state = kLaneHdr0;
                ln.out_rem = ln.target;
                ln.p0 = 0;
                ln.p1 = 0;
            }
            break;
        case kLaneHdr0:
            if (ln.ib_full) {
                const uint8_t b = ln.ib;
                ln.ib_full = false;
                ln.in_rem = 0;
                ln.state = kLaneHdr1;
                ln.q = b & 15u;
                ln.hdr3 = (b & 0x20u) != 0;
                ln.flush = (b & 0x10u) != 0;
                const int e = (static_cast<int>(ln.ab) - static_cast<int>(b >> 6)) & 15;
                ln.eab = (e < 10) ? static_cast<uint8_t>(e) : 9u;
                if (ln.eab > 8u) {
                    if (err_out) {
                        *err_out = "BCPack rANS bad fragment header (lane=" +
                                   std::to_string(lane_idx) + ", eab=" + std::to_string(ln.eab) + ")";
                    }
                    return false;
                }
            }
            break;
        case kLaneHdr1:
            if (ln.ib_full) {
                ln.ib_full = false;
                ln.table = get_decode_table(ln.eab, ln.q);
                if (ln.hdr3) {
                    ln.in_rem = ln.ib;
                    ln.state = kLaneHdr2;
                } else {
                    ln.in_rem = static_cast<uint32_t>(ln.ib) + 1u;
                    ln.state = kLaneProc;
                }
            }
            break;
        case kLaneHdr2:
            if (ln.ib_full) {
                ln.ib_full = false;
                ln.in_rem = ((static_cast<uint32_t>(ln.ib) << 8) | (ln.in_rem & 0xFFu)) + 257u;
                ln.state = kLaneProc;
            }
            break;
        default: { // kLaneProc or kLaneDrain
            const bool will = (ln.state == kLaneProc) && (ln.p0 < kRansL) && (ln.in_rem > 0) && ln.ib_full;
            const uint32_t x = will ? (((ln.p0 & 0xFFFFFFu) << 8) | ln.ib) : ln.p0;
            const bool nsf = (x > kRansL) && (ln.out_rem > 0);
            if (nsf) {
                ln.out_rem -= 1;
                ln.sym = ln.table->inverse(static_cast<uint16_t>(x));
            }
            const uint32_t new_out = ln.out_rem;
            ln.p1 = x;
            ln.sym_full = nsf;
            if (ln.state == kLaneProc) {
                if (will) {
                    ln.in_rem -= 1;
                    ln.ib_full = false;
                }
                if (ln.in_rem == 0) {
                    if (new_out > 0) {
                        if (x == kRansL) {
                            ln.state = kLaneHdr0;
                            if (ln.flush) ln.p1 = 0;
                        } else {
                            ln.state = kLaneDrain;
                        }
                    } else {
                        ln.done = true;
                        ln.state = kLaneIdle;
                        ln.final_state = nsf ? ln.table->advance(x, ln.sym) : x;
                    }
                }
            } else if (x <= kRansL) {
                if (new_out > 0) {
                    ln.state = kLaneHdr0;
                    if (ln.flush) {
                        ln.p0 = 0;
                        ln.p1 = 0;
                    }
                } else {
                    ln.state = kLaneIdle;
                    ln.done = true;
                    ln.final_state = nsf ? ln.table->advance(x, ln.sym) : x;
                }
            }
            break;
        }
    }
    return true;
}

bool decode_rans_lanes(
    const uint8_t* data,
    size_t data_len,
    const uint8_t* alphabet_bits,
    size_t num_lanes,
    size_t target,
    std::vector<uint16_t>& out_symbols,
    std::string* err_out) {
    if (!data || data_len == 0 || num_lanes == 0 || num_lanes > kMaxLanes || target == 0) {
        if (err_out) *err_out = "BCPack rANS invalid parameters";
        return false;
    }

    out_symbols.assign(num_lanes * target, 0);
    const RansDecodeTable* t0 = get_decode_table(0, 0);
    std::array<LaneState, kMaxLanes> lanes{};
    for (size_t i = 0; i < num_lanes; ++i) {
        lanes[i].ab = alphabet_bits[i];
        lanes[i].target = static_cast<uint32_t>(target);
        lanes[i].table = t0;
        lanes[i].go = true;
    }

    uint32_t slots = 0;
    size_t pos = 0;
    uint32_t exhausted_mask = 0;
    uint64_t cycle = 0;
    const uint64_t max_cycles =
        64ULL * (static_cast<uint64_t>(num_lanes) * static_cast<uint64_t>(target) + static_cast<uint64_t>(data_len)) +
        1000ULL;

    uint64_t total_syms = 0;
    size_t last_pos = ~size_t(0);
    uint64_t last_syms = ~uint64_t(0);
    uint32_t last_ssum = ~uint32_t(0);
    uint64_t last_change = 0;

    while (cycle < max_cycles) {
        // Phase 0: forward update, feed up to 8 bytes in lane order, symbol hand-off
        size_t served = 0;
        for (size_t i = 0; i < num_lanes; ++i) {
            auto& ln = lanes[i];
            const uint32_t bit = 1u << i;
            const bool blocked_out = ln.sym_full && ((slots & bit) != 0);
            const bool need = ln.need_byte();
            bool valid = false;
            uint8_t byte = 0;
            if (need && !blocked_out && served < kFeedWindow && ((exhausted_mask & bit) == 0)) {
                if (pos < data_len) {
                    valid = true;
                    byte = data[pos++];
                } else {
                    exhausted_mask |= bit;
                }
            }
            ln.stall = (need && !valid) || blocked_out;
            if (ln.stall) continue;

            if (ln.state == kLaneProc || ln.state == kLaneDrain) {
                ln.p0 = ln.sym_full ? ln.table->advance(ln.p1, ln.sym) : ln.p1;
            }
            if (valid) {
                ln.ib = byte;
                ln.ib_full = true;
                ++served;
            }
            if (ln.sym_full) {
                slots |= bit;
                out_symbols[i * target + ln.nsyms] = ln.sym;
                ++ln.nsyms;
                ++total_syms;
                ln.sym_full = false;
            }
        }

        // Phase 1: header FSM, renormalization, decode
        uint32_t active = 0;
        bool finished = true;
        uint32_t state_sum = 0;
        for (size_t i = 0; i < num_lanes; ++i) {
            auto& ln = lanes[i];
            if (!ln.stall) {
                if (!phase1_step(i, ln, err_out)) {
                    return false;
                }
            }
            const uint32_t bit = 1u << i;
            if (!(ln.done && !ln.sym_full && ((slots & bit) == 0))) {
                active |= bit;
            }
            finished = finished && ln.done && !ln.sym_full;
            state_sum += ln.state;
        }

        // Lockstep symbol release
        if (slots != 0 && (slots & active) == active) {
            slots = 0;
        }
        ++cycle;

        if (finished) {
            for (size_t i = 0; i < num_lanes; ++i) {
                if (!is_legal_end_state(lanes[i].final_state)) {
                    if (err_out) {
                        *err_out = "BCPack rANS illegal end state on lane " + std::to_string(i) +
                                   " (state=0x" + std::to_string(lanes[i].final_state) + ")";
                    }
                    return false;
                }
            }
            for (size_t k = pos; k < data_len; ++k) {
                if (data[k] != 0) {
                    if (err_out) {
                        *err_out = "BCPack rANS non-zero trailing data after consumed=" +
                                   std::to_string(pos) + "/" + std::to_string(data_len);
                    }
                    return false;
                }
            }
            return true;
        }

        if (pos != last_pos || total_syms != last_syms || state_sum != last_ssum) {
            last_pos = pos;
            last_syms = total_syms;
            last_ssum = state_sum;
            last_change = cycle;
        } else if (cycle - last_change > 64) {
            if (err_out) {
                *err_out = "BCPack rANS no progress after consumed=" + std::to_string(pos) +
                           "/" + std::to_string(data_len);
            }
            return false;
        }
    }

    if (err_out) *err_out = "BCPack rANS cycle limit reached";
    return false;
}

// ── Shared format helpers ───────────────────────────────────────────────────
inline uint8_t interleave_nibbles(uint16_t even, uint16_t odd) {
    uint8_t out = 0;
    for (int k = 0; k < 4; ++k) {
        out |= static_cast<uint8_t>(((even >> k) & 1u) << (2 * k));
        out |= static_cast<uint8_t>(((odd >> k) & 1u) << (2 * k + 1));
    }
    return out;
}

inline std::pair<uint16_t, uint16_t> deinterleave_byte(uint8_t b) {
    uint16_t even = 0;
    uint16_t odd = 0;
    for (int k = 0; k < 4; ++k) {
        even |= static_cast<uint16_t>(((b >> (2 * k)) & 1u) << k);
        odd  |= static_cast<uint16_t>(((b >> (2 * k + 1)) & 1u) << k);
    }
    return {even, odd};
}

inline int32_t unzigzag(uint16_t v16) {
    const int32_t v = v16;
    return (v & 1) ? -((v + 1) >> 1) : (v >> 1);
}

inline uint8_t residual_mod(uint16_t v, uint32_t bits) {
    return static_cast<uint8_t>(unzigzag(v) & ((1 << bits) - 1));
}

inline std::pair<size_t, size_t> decode_references(uint8_t d, uint8_t x) {
    const int32_t delta = unzigzag(d);
    return {static_cast<size_t>((static_cast<int32_t>(x) + delta) & 0xFF), static_cast<size_t>(x)};
}

// ── BC1 reconstruction ──────────────────────────────────────────────────────
bool decode_bc1_blocks(const std::vector<uint16_t>& syms, size_t n, uint8_t* out) {
    static constexpr uint32_t kEpWidths[6] = {5, 6, 5, 5, 6, 5};
    static constexpr uint32_t kCodeToLine[4] = {0, 3, 1, 2};
    static constexpr uint32_t kLineToCode[4] = {0, 2, 3, 1};
    static constexpr uint32_t kQuadOrigin[4][2] = {{0, 0}, {2, 0}, {0, 2}, {2, 2}};
    static constexpr uint32_t kGroupPixel[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};

    std::array<std::array<uint32_t, 256>, 4> quad_masks{};
    for (size_t q = 0; q < 4; ++q) {
        const uint32_t ox = kQuadOrigin[q][0];
        const uint32_t oy = kQuadOrigin[q][1];
        for (size_t s = 0; s < 256; ++s) {
            uint32_t w = 0;
            for (size_t k = 0; k < 4; ++k) {
                const uint32_t x = ox + kGroupPixel[k][0];
                const uint32_t y = oy + kGroupPixel[k][1];
                w |= static_cast<uint32_t>(kBc1QuadCodes[s][k] & 3u) << (2u * (4u * y + x));
            }
            quad_masks[q][s] = w;
        }
    }

    auto lane = [&](size_t l) { return syms.data() + l * n; };
    const uint16_t* l0 = lane(0);
    const uint16_t* l1 = lane(1);

    std::array<std::array<uint8_t, 6>, 256> fields{};
    std::array<uint32_t, 256> lines{};

    for (size_t i = 0; i < n; ++i) {
        const auto [d, x] = decode_references(static_cast<uint8_t>(l0[i]), static_cast<uint8_t>(l1[i]));
        std::array<uint8_t, 6> pred{};
        if (d != 0) {
            if (d <= i) {
                pred = fields[(i - d) & 255u];
            } else {
                const ptrdiff_t diff = static_cast<ptrdiff_t>(i) - static_cast<ptrdiff_t>(d);
                const size_t slot = static_cast<size_t>(((diff % 256) + 256) % 256);
                std::memcpy(pred.data(), kBc1WindowSlots[slot], 6);
            }
        }
        std::array<uint8_t, 6> e{};
        for (size_t k = 0; k < 6; ++k) {
            const int32_t m = (1 << kEpWidths[k]) - 1;
            e[k] = static_cast<uint8_t>((static_cast<int32_t>(pred[k]) + unzigzag(lane(2 + k)[i])) & m);
        }
        fields[i & 255u] = e;

        const uint16_t c0 = static_cast<uint16_t>((e[0] << 11) | (e[1] << 5) | e[2]);
        const uint16_t c1 = static_cast<uint16_t>((e[3] << 11) | (e[4] << 5) | e[5]);

        const uint32_t res_w =
            quad_masks[0][lane(8)[i] & 0xFFu] |
            quad_masks[1][lane(9)[i] & 0xFFu] |
            quad_masks[2][lane(10)[i] & 0xFFu] |
            quad_masks[3][lane(11)[i] & 0xFFu];

        uint32_t res_line = 0;
        for (uint32_t p = 0; p < 16; ++p) {
            res_line |= kCodeToLine[(res_w >> (2u * p)) & 3u] << (2u * p);
        }
        const uint32_t ref_line = (x != 0 && x <= i) ? lines[(i - x) & 255u] : 0u;
        uint32_t line = 0;
        for (uint32_t p = 0; p < 16; ++p) {
            const uint32_t sum = ((res_line >> (2u * p)) + (ref_line >> (2u * p))) & 3u;
            line |= sum << (2u * p);
        }
        lines[i & 255u] = line;

        uint32_t w = 0;
        for (uint32_t p = 0; p < 16; ++p) {
            w |= kLineToCode[(line >> (2u * p)) & 3u] << (2u * p);
        }

        uint8_t* o = out + i * 8;
        o[0] = static_cast<uint8_t>(c0 & 0xFFu);
        o[1] = static_cast<uint8_t>(c0 >> 8);
        o[2] = static_cast<uint8_t>(c1 & 0xFFu);
        o[3] = static_cast<uint8_t>(c1 >> 8);
        std::memcpy(o + 4, &w, 4);
    }
    return true;
}

// ── BC3 / BC4 / BC5 reconstruction ──────────────────────────────────────────
void pack_bcn_alpha(uint8_t e0, uint8_t e1, const uint8_t* ix, uint8_t* out) {
    static constexpr uint8_t kAlphaCode[8] = {0, 2, 3, 4, 5, 6, 7, 1};
    uint64_t v = static_cast<uint64_t>(e0 ^ 0x80u) | (static_cast<uint64_t>(e1 ^ 0x80u) << 8);
    for (uint32_t p = 0; p < 16; ++p) {
        v |= static_cast<uint64_t>(kAlphaCode[ix[p] & 7u]) << (16u + 3u * p);
    }
    std::memcpy(out, &v, 8);
}

void pack_bcn_colour(const uint8_t* ep, const uint8_t* ix, uint8_t* out) {
    static constexpr uint8_t kColourCode[4] = {0, 2, 3, 1};
    const uint16_t c0 = static_cast<uint16_t>((ep[0] << 11) | (ep[1] << 5) | ep[2]);
    const uint16_t c1 = static_cast<uint16_t>((ep[3] << 11) | (ep[4] << 5) | ep[5]);
    uint32_t w = 0;
    for (uint32_t p = 0; p < 16; ++p) {
        w |= static_cast<uint32_t>(kColourCode[ix[p] & 3u]) << (2u * p);
    }
    out[0] = static_cast<uint8_t>(c0 & 0xFFu);
    out[1] = static_cast<uint8_t>(c0 >> 8);
    out[2] = static_cast<uint8_t>(c1 & 0xFFu);
    out[3] = static_cast<uint8_t>(c1 >> 8);
    std::memcpy(out + 4, &w, 4);
}

bool decode_bcn_blocks(
    uint32_t bcpack_mode,
    const std::vector<uint16_t>& syms,
    size_t target,
    uint8_t* out) {
    const size_t per = (bcpack_mode == 4) ? 1u : 2u;
    const size_t bb  = (bcpack_mode == 4) ? 8u : 16u;
    const size_t n   = target / per;

    const uint8_t (*pairs)[2] = nullptr;
    const uint8_t (*quads)[4] = nullptr;
    const BcnDictEntry* dict = nullptr;
    std::array<uint8_t, 8> ep_bits{};
    size_t ne = 0;
    size_t alpha_ix = 0;
    size_t colour_ix = 0;

    if (bcpack_mode == 3) {
        pairs = kBc3Pairs;
        quads = kBc3Quads;
        dict  = kBc3Dict;
        ep_bits = {8, 8, 5, 6, 5, 5, 6, 5};
        ne = 8;
        alpha_ix = 16;
        colour_ix = 16;
    } else if (bcpack_mode == 4) {
        pairs = kBc4Pairs;
        dict  = kBc4Dict;
        ep_bits = {8, 8, 0, 0, 0, 0, 0, 0};
        ne = 2;
        alpha_ix = 16;
        colour_ix = 0;
    } else {
        pairs = kBc5Pairs;
        dict  = kBc5Dict;
        ep_bits = {8, 8, 8, 8, 0, 0, 0, 0};
        ne = 4;
        alpha_ix = 32;
        colour_ix = 0;
    }

    std::array<uint8_t, 8> ep_mask{};
    for (size_t k = 0; k < ne; ++k) {
        ep_mask[k] = static_cast<uint8_t>((1u << ep_bits[k]) - 1u);
    }
    const size_t ni = alpha_ix + colour_ix;

    auto lane = [&](size_t l) { return syms.data() + l * target; };
    auto eo = [&](size_t l, size_t i) -> std::pair<uint16_t, uint16_t> {
        const uint16_t* p = lane(l);
        return {p[2 * i], p[2 * i + 1]};
    };

    std::vector<BcnDictEntry> hist(256);
    const BcnDictEntry zero_entry{};
    auto pick = [&](size_t i, size_t r) -> const BcnDictEntry& {
        if (r == 0) return zero_entry;
        if (r <= i) return hist[(i - r) & 255u];
        return dict[r - i - 1u];
    };

    for (size_t i = 0; i < n; ++i) {
        size_t er = 0, xr = 0;
        BcnDictEntry st{};

        if (bcpack_mode == 4) {
            const auto refs = decode_references(static_cast<uint8_t>(lane(0)[i]), static_cast<uint8_t>(lane(1)[i]));
            er = refs.first;
            xr = refs.second;
            st.ep[0] = residual_mod(lane(2)[i], 8);
            st.ep[1] = residual_mod(lane(3)[i], 8);
            for (size_t k = 0; k < 8; ++k) {
                const size_t s = lane(4 + k)[i] & 63u;
                st.ix[2 * k] = pairs[s][0];
                st.ix[2 * k + 1] = pairs[s][1];
            }
        } else {
            const auto [d0, d1] = eo(0, i);
            const auto [x0, x1] = eo(1, i);
            const auto refs = decode_references(interleave_nibbles(d0, d1), interleave_nibbles(x0, x1));
            er = refs.first;
            xr = refs.second;
            if (bcpack_mode == 5) {
                for (size_t c = 0; c < 2; ++c) {
                    const auto [a, b] = eo(2 + c, i);
                    st.ep[2 * c] = residual_mod(a, 8);
                    st.ep[2 * c + 1] = residual_mod(b, 8);
                    for (size_t l = 0; l < 4; ++l) {
                        const auto [pa, pb] = eo(4 + 4 * c + l, i);
                        const size_t sa = pa & 63u;
                        const size_t sb = pb & 63u;
                        st.ix[16 * c + 4 * l + 0] = pairs[sa][0];
                        st.ix[16 * c + 4 * l + 1] = pairs[sa][1];
                        st.ix[16 * c + 4 * l + 2] = pairs[sb][0];
                        st.ix[16 * c + 4 * l + 3] = pairs[sb][1];
                    }
                }
            } else { // BC3
                const auto [a, b] = eo(2, i);
                st.ep[0] = residual_mod(a, 8);
                st.ep[1] = residual_mod(b, 8);
                for (size_t l = 0; l < 4; ++l) {
                    const auto [pa, pb] = eo(3 + l, i);
                    const size_t sa = pa & 63u;
                    const size_t sb = pb & 63u;
                    st.ix[4 * l + 0] = pairs[sa][0];
                    st.ix[4 * l + 1] = pairs[sa][1];
                    st.ix[4 * l + 2] = pairs[sb][0];
                    st.ix[4 * l + 3] = pairs[sb][1];
                }
                for (size_t c = 0; c < 3; ++c) {
                    const auto [ca, cb] = eo(7 + c, i);
                    st.ep[2 + c] = residual_mod(ca, ep_bits[2 + c]);
                    st.ep[5 + c] = residual_mod(cb, ep_bits[5 + c]);
                }
                const auto [tl, tr] = eo(10, i);
                const auto [bl, br] = eo(11, i);
                const uint16_t qsyms[4] = {tl, tr, bl, br};
                for (size_t q = 0; q < 4; ++q) {
                    const size_t s = qsyms[q] & 255u;
                    const size_t ox = (q & 1u) * 2u;
                    const size_t oy = (q >> 1u) * 2u;
                    for (size_t k = 0; k < 4; ++k) {
                        const size_t dx = k & 1u;
                        const size_t dy = k >> 1u;
                        const size_t p = 16u + 4u * (oy + dy) + ox + dx;
                        st.ix[p] = quads[s][k];
                    }
                }
            }
        }

        const BcnDictEntry& e_ref = pick(i, er);
        for (size_t k = 0; k < ne; ++k) {
            st.ep[k] = static_cast<uint8_t>((st.ep[k] + e_ref.ep[k]) & ep_mask[k]);
        }
        const BcnDictEntry& x_ref = pick(i, xr);
        for (size_t p = 0; p < ni; ++p) {
            const uint8_t m = (p < alpha_ix) ? 7u : 3u;
            st.ix[p] = static_cast<uint8_t>((st.ix[p] + x_ref.ix[p]) & m);
        }

        uint8_t* dst = out + i * bb;
        if (bcpack_mode == 4) {
            pack_bcn_alpha(st.ep[0], st.ep[1], st.ix, dst);
        } else if (bcpack_mode == 5) {
            pack_bcn_alpha(st.ep[0], st.ep[1], st.ix, dst);
            pack_bcn_alpha(st.ep[2], st.ep[3], st.ix + 16, dst + 8);
        } else {
            pack_bcn_alpha(st.ep[0], st.ep[1], st.ix, dst);
            pack_bcn_colour(st.ep + 2, st.ix + 16, dst + 8);
        }
        hist[i & 255u] = st;
    }
    return true;
}

// ── BC7 reconstruction ──────────────────────────────────────────────────────
constexpr uint8_t kBc7Subsets[8] = {3, 2, 3, 2, 1, 1, 1, 2};
constexpr uint8_t kBc7ChannelBits[8][4] = {
    {4, 4, 4, 0},
    {6, 6, 6, 0},
    {5, 5, 5, 0},
    {7, 7, 7, 0},
    {5, 5, 5, 6},
    {7, 7, 7, 8},
    {7, 7, 7, 7},
    {5, 5, 5, 5},
};
constexpr uint8_t kBc7IndexBits[8][2] = {
    {3, 0},
    {3, 0},
    {2, 0},
    {2, 0},
    {3, 2},
    {2, 2},
    {4, 0},
    {2, 0},
};
constexpr uint8_t kBc7PartitionBits[8] = {4, 6, 6, 6, 0, 0, 0, 6};

constexpr uint8_t kBc7Anchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15,  2,  8,  2,  2,  8,  8, 15,  2,  8,  2,  2,  8,  8,  2,  2,
    15, 15,  6,  8,  2,  8, 15, 15,  2,  8,  2,  2,  2, 15, 15,  6,
     6,  2,  6,  8, 15, 15,  2,  2, 15, 15, 15, 15, 15,  2,  2, 15,
};
constexpr uint8_t kBc7Anchor3A[64] = {
     3,  3, 15, 15,  8,  3, 15, 15,  8,  8,  6,  6,  6,  5,  3,  3,
     3,  3,  8, 15,  3,  3,  6, 10,  5,  8,  8,  6,  8,  5, 15, 15,
     8, 15,  3,  5,  6, 10,  8, 15, 15,  3, 15,  5, 15, 15, 15, 15,
     3, 15,  5,  5,  5,  8,  5, 10,  5, 10,  8, 13, 15, 12,  3,  3,
};
constexpr uint8_t kBc7Anchor3B[64] = {
    15,  8,  8,  3, 15, 15,  3,  8, 15, 15, 15, 15, 15, 15, 15,  8,
    15,  8, 15,  3, 15,  8, 15,  8,  3, 15,  6, 10, 15, 15, 10,  8,
    15,  3, 15, 10, 10,  8,  9, 10,  6, 15,  8, 15,  3,  6,  6,  8,
    15,  3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,  3, 15, 15,  8,
};

inline bool bc7_has_pbits(uint8_t mode) {
    return mode == 0 || mode == 1 || mode == 3 || mode == 6 || mode == 7;
}

inline std::array<uint8_t, 4> bc7_precision(Bc7Control c) {
    std::array<uint8_t, 4> p = {
        kBc7ChannelBits[c.mode][0],
        kBc7ChannelBits[c.mode][1],
        kBc7ChannelBits[c.mode][2],
        kBc7ChannelBits[c.mode][3],
    };
    if (c.rotation != 0) {
        std::swap(p[3], p[c.rotation - 1]);
    } else if (bc7_has_pbits(c.mode)) {
        p[0] += 1;
    }
    return p;
}

inline std::array<size_t, 4> bc7_channel_order(uint8_t rotation) {
    std::array<size_t, 4> o = {0, 1, 2, 3};
    if (rotation != 0) {
        std::swap(o[3], o[rotation - 1]);
    }
    return o;
}

inline uint16_t bc7_anchors(Bc7Control c) {
    const size_t part = c.partition & 63u;
    const uint8_t subsets = kBc7Subsets[c.mode];
    if (subsets == 2) return static_cast<uint16_t>(1u | (1u << kBc7Anchor2[part]));
    if (subsets == 3) return static_cast<uint16_t>(1u | (1u << kBc7Anchor3A[part]) | (1u << kBc7Anchor3B[part]));
    return 1u;
}

inline int bc7_endpoint_lane(size_t subsets, size_t row, size_t ch) {
    if ((row == 0 || row == 1) && ch == 3 && subsets == 3) return -1;
    if (row == 0) return static_cast<int>(2 + ch);
    if (row == 1) return static_cast<int>(6 + ch);
    if (row == 2 && ch == 0) return 10;
    if (row == 2 && ch == 1 && subsets == 3) return 5;
    if (row == 2 && ch == 2 && subsets == 3) return 9;
    return -1;
}

struct Bits128 {
    uint64_t lo = 0;
    uint64_t hi = 0;
    uint32_t at = 0;

    void put(uint32_t value, uint32_t n) {
        if (n > 0 && at < 128) {
            const uint64_t mask = (n >= 64) ? ~0ULL : ((1ULL << n) - 1ULL);
            const uint64_t v64 = static_cast<uint64_t>(value) & mask;
            if (at < 64) {
                lo |= (v64 << at);
                if (at + n > 64) {
                    hi |= (v64 >> (64 - at));
                }
            } else {
                hi |= (v64 << (at - 64));
            }
        }
        at += n;
    }

    void write_le(uint8_t* out) const {
        std::memcpy(out, &lo, 8);
        std::memcpy(out + 8, &hi, 8);
    }
};

void pack_bc7(Bc7Control c, const Bc7DictEntry& st, uint8_t* out) {
    const uint32_t mode = c.mode;
    const size_t subsets = kBc7Subsets[mode];
    const auto prec = bc7_precision(c);
    Bits128 w{};
    w.put(1u << mode, mode + 1u);
    w.put(c.partition, kBc7PartitionBits[mode]);
    if (mode == 4 || mode == 5) {
        w.put(c.rotation, 2);
    }
    if (mode == 4) {
        w.put(c.index_selection, 1);
    }

    auto field = [&](size_t row, size_t col, uint8_t p) -> uint32_t {
        return static_cast<uint32_t>(st.ep[row][col] >> (8u - p));
    };

    const bool has_p = bc7_has_pbits(c.mode);
    for (size_t ch : bc7_channel_order(c.rotation)) {
        const uint8_t p = prec[ch];
        if (p == 0) continue;
        const uint32_t drop = (ch == 0 && has_p) ? 1u : 0u;
        for (size_t e = 0; e < 2 * subsets; ++e) {
            w.put(field(e / 2, 2 * ch + (e % 2), p) >> drop, static_cast<uint32_t>(p) - drop);
        }
    }
    if (mode == 1) {
        for (size_t row = 0; row < subsets; ++row) {
            w.put(field(row, 0, prec[0]) & 1u, 1);
        }
    } else if (has_p) {
        for (size_t e = 0; e < 2 * subsets; ++e) {
            w.put(field(e / 2, e % 2, prec[0]) & 1u, 1);
        }
    }

    const uint16_t anchors = bc7_anchors(c);
    const uint8_t* bits = kBc7IndexBits[mode];
    auto write_set = [&](size_t s) {
        const uint32_t b = bits[s];
        for (size_t p = 0; p < 16; ++p) {
            const uint32_t n = b - ((anchors >> p) & 1u);
            w.put(static_cast<uint32_t>(st.ix[s][p] >> (4u - b)), n);
        }
    };
    if (mode == 4) {
        write_set(1);
        write_set(0);
    } else if (mode == 5) {
        write_set(0);
        write_set(1);
    } else {
        write_set(0);
    }
    w.write_le(out);
}

bool decode_bc7_blocks(
    const std::vector<uint16_t>& syms,
    size_t target,
    uint8_t* out,
    std::string* err_out) {
    static constexpr size_t kIndexLanes[2][4] = {
        {11, 12, 13, 14},
        {6, 7, 8, 10},
    };

    const size_t n = target / 2u;
    auto lane = [&](size_t l) { return syms.data() + l * target; };
    const uint16_t* l0  = lane(0);
    const uint16_t* l1  = lane(1);
    const uint16_t* l15 = lane(15);

    std::vector<Bc7DictEntry> hist(256);
    const Bc7DictEntry zero_entry{};
    auto pick = [&](size_t i, size_t r) -> const Bc7DictEntry& {
        if (r == 0) return zero_entry;
        if (r <= i) return hist[(i - r) & 255u];
        return kBc7Dict[r - i - 1u];
    };

    for (size_t i = 0; i < n; ++i) {
        const auto [er, xr] = decode_references(
            interleave_nibbles(l0[2 * i], l0[2 * i + 1]),
            interleave_nibbles(l1[2 * i], l1[2 * i + 1]));

        const size_t code = ((static_cast<size_t>(l15[2 * i + 1]) & 15u) << 5u) |
                            (static_cast<size_t>(l15[2 * i]) & 31u);
        const Bc7Control c = kBc7Control[code];
        if (!c.valid) {
            if (err_out) {
                *err_out = "BCPack BC7 unknown control code " + std::to_string(code) +
                           " at block " + std::to_string(i);
            }
            return false;
        }

        const Bc7DictEntry& e_ref = pick(i, er);
        const Bc7DictEntry& x_ref = pick(i, xr);

        const size_t subsets = kBc7Subsets[c.mode];
        const auto prec = bc7_precision(c);
        Bc7DictEntry st{};
        st.subsets = static_cast<uint8_t>(subsets);

        const size_t common = (std::min)(subsets, static_cast<size_t>(e_ref.subsets));
        for (size_t ch = 0; ch < 4; ++ch) {
            const uint8_t p = prec[ch];
            if (p == 0) continue;
            const uint8_t mask = static_cast<uint8_t>(0xFFu >> (8u - p));
            for (size_t row = 0; row < subsets; ++row) {
                const size_t from = (row < common) ? row : 0u;
                const int lidx = bc7_endpoint_lane(subsets, row, ch);
                for (size_t e = 0; e < 2; ++e) {
                    const size_t col = 2 * ch + e;
                    const uint8_t res = (lidx >= 0)
                        ? residual_mod(lane(static_cast<size_t>(lidx))[2 * i + e], p)
                        : 0u;
                    const uint8_t base = static_cast<uint8_t>(e_ref.ep[from][col] >> (8u - p));
                    st.ep[row][col] = static_cast<uint8_t>(((base + res) & mask) << (8u - p));
                }
            }
        }

        const uint8_t* bits = kBc7IndexBits[c.mode];
        for (size_t set = 0; set < 2; ++set) {
            const uint8_t b = bits[set];
            if (b == 0) continue;
            const uint8_t mask = static_cast<uint8_t>(0xFu >> (4u - b));
            for (size_t row = 0; row < 4; ++row) {
                const size_t lidx = kIndexLanes[set][row];
                for (size_t half = 0; half < 2; ++half) {
                    const auto [even, odd] = deinterleave_byte(static_cast<uint8_t>(lane(lidx)[2 * i + half]));
                    const uint16_t lr[2] = {
                        (row < 3) ? odd : even,
                        (row < 3) ? even : odd,
                    };
                    for (size_t h = 0; h < 2; ++h) {
                        const size_t p = 4 * row + 2 * half + h;
                        const uint8_t res = residual_mod(lr[h], b);
                        const uint8_t base = static_cast<uint8_t>(x_ref.ix[set][p] >> (4u - b));
                        st.ix[set][p] = static_cast<uint8_t>(((base + res) & mask) << (4u - b));
                    }
                }
            }
        }

        pack_bc7(c, st, out + i * 16u);
        hist[i & 255u] = st;
    }
    return true;
}

} // namespace

bool decode_bcpack(
    uint32_t bcpack_mode,
    const uint8_t* src,
    size_t src_size,
    uint8_t* dst,
    size_t dst_size,
    std::string* err_out) {
    if (!src || src_size == 0 || !dst || dst_size == 0) {
        if (err_out) *err_out = "BCPack null/empty buffer";
        return false;
    }

    static constexpr uint8_t kBc1Ab[12] = {7, 7, 4, 5, 4, 4, 5, 4, 7, 7, 7, 7};
    static constexpr uint8_t kBc3Ab[12] = {3, 3, 7, 5, 5, 5, 5, 4, 5, 4, 7, 7};
    static constexpr uint8_t kBc4Ab[12] = {7, 7, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5};
    static constexpr uint8_t kBc5Ab[12] = {3, 3, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5};
    static constexpr uint8_t kBc7Ab[16] = {3, 3, 7, 7, 7, 7, 7, 6, 6, 4, 5, 7, 7, 7, 7, 4};

    const uint8_t* ab = nullptr;
    size_t num_lanes = 0;
    size_t block_bytes = 0;

    switch (bcpack_mode) {
        case 1: ab = kBc1Ab; num_lanes = 12; block_bytes = 8;  break;
        case 3: ab = kBc3Ab; num_lanes = 12; block_bytes = 16; break;
        case 4: ab = kBc4Ab; num_lanes = 12; block_bytes = 8;  break;
        case 5: ab = kBc5Ab; num_lanes = 12; block_bytes = 16; break;
        case 7: ab = kBc7Ab; num_lanes = 16; block_bytes = 16; break;
        default:
            if (err_out) {
                *err_out = "BCPack unsupported mode " + std::to_string(bcpack_mode);
            }
            return false;
    }

    if ((dst_size % block_bytes) != 0) {
        if (err_out) {
            *err_out = "BCPack dst_size not aligned to block_bytes";
        }
        return false;
    }

    const size_t target = dst_size / 8u;
    std::vector<uint16_t> syms;
    if (!decode_rans_lanes(src, src_size, ab, num_lanes, target, syms, err_out)) {
        return false;
    }

    if (bcpack_mode == 1) {
        return decode_bc1_blocks(syms, target, dst);
    }
    if (bcpack_mode == 7) {
        return decode_bc7_blocks(syms, target, dst, err_out);
    }
    return decode_bcn_blocks(bcpack_mode, syms, target, dst);
}

} // namespace mendoza::os
