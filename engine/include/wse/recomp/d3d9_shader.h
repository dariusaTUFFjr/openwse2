// D3D9 shader bytecode (vs/ps 2.0, 2.x, 3.0) to Vulkan GLSL 450, for Phase 5 R5a step 2
// (`docs/RECOMP_PLAN.md` "R5 — Graphics"). The R5 device compiles the text to SPIR-V with the
// app's glslang (`wse/asset/shader_compiler.h`) and caches it. Header-only.
//
// Scope: the 35 instructions the user's effects use (local census, 2026-11-22) plus their close
// relatives: mov add sub mul mad dp3 dp4 dp2add rcp rsq exp log pow min max slt sge frc lrp cmp
// nrm sincos mova abs crs sgn dsx dsy tex/texldp/texldb texldl texldd texkill if ifc else endif
// loop endloop rep endrep break breakc dcl def defi defb nop. Anything else (call, label, setp,
// predication, shader model 1) fails with its name.
//
// The interface the R5 device builds against:
//   constants   one std140 block per stage: `vec4 posfix; vec4 c[256]; ivec4 i[16]; ivec4 b[16];`
//               (`posfix` is placed first for compact dynamic UBO packing; because the on-disk
//               SPIR-V cache is keyed by GLSL text, moving `posfix` causes a one-time shader
//               recompile in the first battle after upgrading, cached on disk afterward).
//               vertex shader set 0 binding 0, pixel shader set 0 binding 1. `def`/`defi`/`defb`
//               values are compiled in and win over the block for direct reads (relative reads
//               of a `def` register read the block; none of the game's shaders do that).
//   samplers    set 1, binding = sampler register (sampler2D / samplerCube / sampler3D by dcl).
//   vertex in   location = input register; `Shader::inputs` lists each register's usage/index
//               so the device maps the vertex declaration onto it.
//   varyings    linked by semantic (`link_location`) as in D3D9, but packed: the pixel shader's
//               `varying_pack` goes to the vertex shader's specialization constants wse_packN.
//   pixel out   oC0..3 at locations 0..3, oDepth to gl_FragDepth.
//   position    the vertex shader flips y (D3D9 clip space has y up, Vulkan y down) and adds
//               `posfix.xy * w` (the device sets it for D3D9's half-pixel offset); depth 0..1 is
//               already Vulkan's. vPos is gl_FragCoord.xy - 0.5 (D3D9 pixel centres are integer).
//
// D3D9 rules kept: rcp/rsq/nrm/log/pow guard zero/subnormal inputs (FLT_MIN / FLT_MAX) so
// flattened branches (`0 * rsq(0)`, `nrm(0)`, `log2(0)` in gamma) stay finite instead of producing
// NaN or undefined GLSL values; mova rounds to nearest; cmp selects on >= 0; texkill tests `.xyz`;
// saturate clamps to [0, 1]. Precision hints (_pp, centroid) are ignored.

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace wse::recomp::d3d9sh {

// D3DDECLUSAGE values.
enum Usage : std::uint32_t {
    kPosition = 0, kBlendWeight = 1, kBlendIndices = 2, kNormal = 3, kPSize = 4, kTexCoord = 5, kTangent = 6,
    kBinormal = 7, kTessFactor = 8, kPositionT = 9, kColor = 10, kFog = 11, kDepth = 12, kSample = 13,
};

struct Semantic {
    std::uint32_t reg = 0;
    std::uint32_t usage = 0;
    std::uint32_t index = 0;
};

// A pixel shader `cmp` whose condition is one component of one float constant (optionally
// negated): its result is the same for every pixel of a draw, so the backend picks it per draw.
struct CmpCond {
    std::uint16_t reg = 0;
    std::uint8_t comp = 0;
    bool neg = false;
};
inline constexpr std::uint32_t kMaxCmpConds = 8U;

// Varyings are packed: Mali stores every location a pixel shader reads as a whole vec4 per vertex,
// and the soldiers' shaders read 27 components in 9 of them (7 are enough). A component is named by
// its `link_location` * 4 + its index; four names are one uint. A pixel shader says which component
// it wants where (`varying_pack`), and the vertex shader puts them there (wse_pack0..).
inline constexpr std::uint32_t kMaxVaryingSlots = 11U;  // 10 pixel shader inputs, and the fog factor
inline constexpr std::uint32_t kNoVarying = 92U;        // reads as 0

struct Shader {
    bool pixel = false;
    int major = 0;
    int minor = 0;
    std::vector<Semantic> inputs;   // vertex shader inputs (by register) / pixel shader varyings
    std::vector<Semantic> outputs;  // vertex shader varyings
    std::array<int, 16> samplers{};  // 0 none, 2 2D, 3 cube, 4 volume
    std::uint32_t max_c_reg = 0U;    // highest accessed float constant register + 1 (0..256)
    bool uses_rel_c = false;         // true if relative indexing into c[] is used
    // Highest register + 1 named in the code: a direct access, or the base of a relative one.
    std::uint32_t max_c_reg_named = 0U;
    // The registers of the constant array a relative access reads (a skinned shader's bones), from
    // the CTAB: [rel_lo, rel_hi), empty when unknown. `rel_base_min`: lowest base register of one.
    std::uint32_t rel_lo = 0U, rel_hi = 0U, rel_base_min = 256U;
    bool uses_int_c = false;         // true if any u.i[] register is read
    bool uses_bool_c = false;        // true if any u.b[] register is read
    // Specialization constants the backend sets per draw (see `emit`):
    // wse_bool_mask, bit N = b#N != 0, for the b# registers in `bool_regs`;
    // wse_cmp_spec, for cmp_conds[k]: bit k = known, bit 8+k = condition >= 0.
    std::uint16_t bool_regs = 0U;
    // Input: 2D samplers bound to a depth texture (D3DUSAGE_DEPTHSTENCIL). D3D9 drivers sample those
    // as a shadow map: every component is the depth test of the coordinate's z (texldp: z/w) against
    // the stored depth, filtered (PCF). They become sampler2DShadow.
    std::uint16_t shadow_samplers = 0U;
    std::array<CmpCond, kMaxCmpConds> cmp_conds{};
    std::uint32_t cmp_count = 0U;
    // Pixel shader: the vec4s it reads. The fog factor, when fog is on, is alone in the next one.
    std::array<std::uint32_t, kMaxVaryingSlots> varying_pack{};
    std::uint32_t varying_slots = 0U;
    std::string glsl;
    std::string error;  // why translation failed
};

// The number a varying has in both stages (D3D9 links by usage and index).
[[nodiscard]] inline int link_location(std::uint32_t usage, std::uint32_t index) noexcept {
    switch (usage) {
    case kTexCoord: return index < 10 ? static_cast<int>(index) : -1;
    case kColor: return index < 2 ? 10 + static_cast<int>(index) : -1;
    case kFog: return 12;
    case kNormal: return index < 2 ? 13 + static_cast<int>(index) : -1;
    case kTangent: return 15;
    case kBinormal: return 16;
    case kPosition: return index >= 1 && index < 3 ? 16 + static_cast<int>(index) : -1;  // 17, 18
    case kBlendWeight: return 19;
    case kBlendIndices: return 20;
    case kDepth: return 21;
    case kPSize: return 22;
    default: return -1;
    }
}

namespace detail {

// Register types (bits 28..30 and 11..12 of a parameter token).
enum RegType : std::uint32_t {
    kTemp = 0, kInput = 1, kConst = 2, kAddrOrTexture = 3, kRastOut = 4, kAttrOut = 5, kOutput = 6, kConstInt = 7,
    kColorOut = 8, kDepthOut = 9, kSampler = 10, kConst2 = 11, kConst3 = 12, kConst4 = 13, kConstBool = 14,
    kLoop = 15, kTempFloat16 = 16, kMisc = 17, kLabel = 18, kPredicate = 19,
};

struct Param {
    std::uint32_t token = 0;
    std::uint32_t type = 0;
    std::uint32_t num = 0;
    bool relative = false;
    std::uint32_t rel_type = kAddrOrTexture;  // a0 (vs) when the token does not say
    std::uint32_t rel_num = 0;
    std::uint32_t rel_comp = 0;
};

inline Param param(std::uint32_t t) {
    Param p;
    p.token = t;
    p.type = ((t >> 28) & 7U) | ((t >> 8) & 0x18U);
    p.num = t & 0x7FFU;
    p.relative = (t & (1U << 13)) != 0;
    return p;
}

inline const char* kComp = "xyzw";

struct Op {
    std::uint32_t opcode = 0;
    std::uint32_t controls = 0;
    std::vector<std::uint32_t> words;  // the instruction's tokens after the opcode token
};

inline bool has_dst(std::uint32_t op) {
    switch (op) {
    case 0: case 25: case 26: case 27: case 28: case 29: case 30: case 38: case 39: case 40: case 41: case 42: case 43: case 44: case 45:
        return false;  // nop call callnz loop ret endloop label rep endrep if ifc else endif break breakc
    default:
        return true;
    }
}

class Translator {
public:
    explicit Translator(Shader& out) : s_(out) {}

    bool run(std::span<const std::uint32_t> words) {
        if (words.empty()) return fail("empty shader");
        const std::uint32_t v = words[0];
        if ((v & 0xFFFE0000U) != 0xFFFE0000U) return fail("no version token");
        s_.pixel = (v >> 16) == 0xFFFFU;
        s_.major = static_cast<int>((v >> 8) & 0xFF);
        s_.minor = static_cast<int>(v & 0xFF);
        if (s_.major < 2 || s_.major > 3) return fail("only shader model 2 and 3");
        if (!decode(words)) return false;
        if (!declare()) return false;
        return emit();
    }

private:
    Shader& s_;
    std::vector<Op> ops_;
    std::string body_;
    int indent_ = 1;
    int loop_depth_ = 0;
    std::vector<int> block_kinds_;  // 0 if/else, 1 rep, 2 loop
    std::set<std::uint32_t> temps_, consts_rel_;
    std::array<std::string, 256> defs_{};       // def'd float constants (GLSL vec4 literal)
    std::array<std::string, 16> defi_{}, defb_{};
    std::set<std::uint32_t> written_out_;  // output register keys written
    std::map<std::uint32_t, std::uint32_t> input_reads_;  // pixel shader input (v#, 100 + t#) -> components read
    std::vector<std::pair<std::uint32_t, Semantic>> out_decl_;  // vs3 o# / ps inputs: by register

    bool fail(std::string why) {
        s_.error = std::move(why);
        return false;
    }

    // --- decoding ------------------------------------------------------------------------
    bool decode(std::span<const std::uint32_t> w) {
        std::size_t i = 1;
        while (i < w.size()) {
            const std::uint32_t t = w[i];
            const std::uint32_t op = t & 0xFFFFU;
            if (op == 0xFFFFU) return true;  // end
            if (op == 0xFFFEU) {             // comment
                i += 1 + ((t >> 16) & 0x7FFFU);
                continue;
            }
            const std::uint32_t len = (t >> 24) & 0xFU;
            if ((t & (1U << 28)) != 0) return fail("predicated instruction");
            if (i + 1 + len > w.size()) return fail("truncated instruction");
            Op o;
            o.opcode = op;
            o.controls = (t >> 16) & 0xFFU;
            o.words.assign(w.begin() + static_cast<std::ptrdiff_t>(i + 1), w.begin() + static_cast<std::ptrdiff_t>(i + 1 + len));
            ops_.push_back(std::move(o));
            i += 1 + len;
        }
        return fail("no end token");
    }

    // Splits an instruction's words into its dst (if any) and sources, with relative tokens.
    bool operands(const Op& o, bool dst, Param& d, std::vector<Param>& src) const {
        std::size_t k = 0;
        if (dst) {
            if (o.words.empty()) return false;
            d = param(o.words[k++]);
            if (d.relative && k < o.words.size()) ++k;  // relative destination (vs_3_0 o#): not used
        }
        while (k < o.words.size()) {
            Param p = param(o.words[k++]);
            if (p.relative) {
                if (k >= o.words.size()) return false;
                const Param r = param(o.words[k++]);
                p.rel_type = r.type;
                p.rel_num = r.num;
                p.rel_comp = (r.token >> 16) & 3U;
            }
            src.push_back(p);
        }
        return true;
    }

    // --- declarations ----------------------------------------------------------------------
    static std::string flt(std::uint32_t bits) {
        float f = 0;
        std::memcpy(&f, &bits, 4);
        char buf[48];
        if (f != f) return "(0.0/0.0)";
        if (f > 3.4e38F) return "(1.0/0.0)";
        if (f < -3.4e38F) return "(-1.0/0.0)";
        std::snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(f));
        std::string s(buf);
        if (s.find_first_of(".eE") == std::string::npos) s += ".0";
        return s;
    }

    bool declare() {
        for (const Op& o : ops_) {
            if (o.opcode == 31) {  // dcl: usage token, then the register
                if (o.words.size() < 2) return fail("bad dcl");
                const std::uint32_t u = o.words[0];
                const Param r = param(o.words[1]);
                if (r.type == kSampler) {
                    if (r.num >= 16) return fail("sampler out of range");
                    s_.samplers[r.num] = static_cast<int>((u >> 27) & 0xFU);
                } else {
                    Semantic sem{r.num, u & 0x1FU, (u >> 16) & 0xFU};
                    if (!s_.pixel && r.type == kInput) s_.inputs.push_back(sem);
                    else if (!s_.pixel && r.type == kOutput) s_.outputs.push_back(sem);
                    else if (s_.pixel && r.type == kInput && s_.major >= 3) s_.inputs.push_back(sem);
                    else if (s_.pixel && r.type == kInput) s_.inputs.push_back(Semantic{r.num, kColor, r.num});
                    else if (s_.pixel && r.type == kAddrOrTexture) s_.inputs.push_back(Semantic{r.num + 100U, kTexCoord, r.num});
                }
            } else if (o.opcode == 81) {  // def c#, 4 floats
                if (o.words.size() < 5) return fail("bad def");
                const Param r = param(o.words[0]);
                if (r.num >= 256) return fail("def out of range");
                defs_[r.num] = "vec4(" + flt(o.words[1]) + ", " + flt(o.words[2]) + ", " + flt(o.words[3]) + ", " + flt(o.words[4]) + ")";
            } else if (o.opcode == 48) {  // defi i#, 4 ints
                if (o.words.size() < 5) return fail("bad defi");
                const Param r = param(o.words[0]);
                if (r.num >= 16) return fail("defi out of range");
                defi_[r.num] = "ivec4(" + std::to_string(static_cast<std::int32_t>(o.words[1])) + ", " +
                               std::to_string(static_cast<std::int32_t>(o.words[2])) + ", " +
                               std::to_string(static_cast<std::int32_t>(o.words[3])) + ", " +
                               std::to_string(static_cast<std::int32_t>(o.words[4])) + ")";
            } else if (o.opcode == 47) {  // defb b#, 1 bool
                if (o.words.size() < 2) return fail("bad defb");
                const Param r = param(o.words[0]);
                if (r.num >= 16) return fail("defb out of range");
                defb_[r.num] = o.words[1] != 0 ? "true" : "false";
            }
        }
        return true;
    }

    // --- operand text ------------------------------------------------------------------------
    std::string reg_name(const Param& p, bool for_write) {
        const std::string n = std::to_string(p.num);
        switch (p.type) {
        case kTemp:
        case kTempFloat16:
            temps_.insert(p.num);
            return "r" + n;
        case kInput:
            if (!s_.pixel && !for_write) return "vin" + n;
            return "v" + n;
        case kConst:
        case kConst2:
        case kConst3:
        case kConst4: {
            const std::uint32_t base = p.type == kConst ? 0 : p.type == kConst2 ? 2048 : p.type == kConst3 ? 4096 : 6144;
            if (p.relative) {
                s_.uses_rel_c = true;
                s_.max_c_reg = 256U;
                s_.rel_base_min = std::min<std::uint32_t>(s_.rel_base_min, base + p.num);
                s_.max_c_reg_named = std::max(s_.max_c_reg_named, std::min<std::uint32_t>(256U, base + p.num + 1U));
                const std::string idx = p.rel_type == kLoop ? loop_name() : "a0." + std::string(1, kComp[p.rel_comp]);
                return "u.c[clamp(" + idx + " + " + std::to_string(base + p.num) + ", 0, 255)]";
            }
            if (base + p.num < 256 && !defs_[base + p.num].empty()) return defs_[base + p.num];
            if (base + p.num < 256) {
                const std::uint32_t reg_end = std::min<std::uint32_t>(256U, base + p.num + 1U);
                s_.max_c_reg = std::max(s_.max_c_reg, reg_end);
                s_.max_c_reg_named = std::max(s_.max_c_reg_named, reg_end);
            }
            return "u.c[" + std::to_string(base + p.num) + "]";
        }
        case kAddrOrTexture:
            if (s_.pixel) return "t" + n;
            return for_write ? "a0" : "vec4(a0)";
        case kRastOut:
            written_out_.insert((kRastOut << 8) | p.num);
            return p.num == 0 ? "oPos" : p.num == 1 ? "oFog" : "oPts";
        case kAttrOut:
            written_out_.insert((kAttrOut << 8) | p.num);
            return "oD" + n;
        case kOutput:
            written_out_.insert((kOutput << 8) | p.num);
            return (s_.major >= 3 ? "o" : "oT") + n;
        case kColorOut:
            written_out_.insert((kColorOut << 8) | p.num);
            return "oC" + n;
        case kDepthOut:
            written_out_.insert(kDepthOut << 8);
            return "oDepth";
        case kConstInt:
            if (!defi_[p.num % 16].empty()) return defi_[p.num % 16];
            s_.uses_int_c = true;
            return "u.i[" + n + "]";
        case kConstBool:
            if (!defb_[p.num % 16].empty()) return defb_[p.num % 16];
            // A bool constant is the same for the whole draw: a specialization constant, so the
            // branch not taken is compiled out.
            s_.bool_regs = static_cast<std::uint16_t>(s_.bool_regs | (1U << (p.num % 16)));
            return "((wse_bool_mask & " + std::to_string(1U << (p.num % 16)) + "u) != 0u)";
        case kLoop:
            return loop_name();
        case kMisc:
            return p.num == 0 ? "vPos" : "vFace";
        default:
            return "";
        }
    }

    std::string loop_name() const { return "aL" + std::to_string(loop_depth_ > 0 ? loop_depth_ - 1 : 0); }

    // The wse_cmp_spec slot for a pixel shader cmp condition that is one float constant
    // component (c#.xxxx, or its negation) the game sets, or -1.
    int cmp_cond_slot(const Param& p) {
        if (!s_.pixel || p.type != kConst || p.relative || p.num >= 256U || !defs_[p.num].empty()) return -1;
        const std::uint32_t sw = (p.token >> 16) & 0xFFU;
        const std::uint32_t comp = sw & 3U;
        if (sw != comp * 0x55U) return -1;  // not replicated
        const std::uint32_t mod = (p.token >> 24) & 0xFU;
        if (mod > 1U) return -1;  // only none and negate
        const CmpCond c{static_cast<std::uint16_t>(p.num), static_cast<std::uint8_t>(comp), mod == 1U};
        for (std::uint32_t k = 0; k < s_.cmp_count; ++k) {
            const CmpCond& o = s_.cmp_conds[k];
            if (o.reg == c.reg && o.comp == c.comp && o.neg == c.neg) return static_cast<int>(k);
        }
        if (s_.cmp_count >= kMaxCmpConds) return -1;
        s_.cmp_conds[s_.cmp_count] = c;
        return static_cast<int>(s_.cmp_count++);
    }

    // A source as a vec4 expression (swizzle and modifier applied).
    std::string src(const Param& p) {
        std::string base = reg_name(p, false);
        if (p.type == kConstInt) base = "vec4(" + base + ")";
        const std::uint32_t sw = (p.token >> 16) & 0xFFU;
        std::string swz = ".";
        for (int c = 0; c < 4; ++c) swz += kComp[(sw >> (2 * c)) & 3U];
        std::string e = "(" + base + ")" + (swz == ".xyzw" ? "" : swz);
        switch ((p.token >> 24) & 0xFU) {
        case 0: return e;
        case 1: return "(-" + e + ")";
        case 2: return "(" + e + " - 0.5)";
        case 3: return "(0.5 - " + e + ")";
        case 4: return "(2.0 * " + e + " - 1.0)";
        case 5: return "(1.0 - 2.0 * " + e + ")";
        case 6: return "(1.0 - " + e + ")";
        case 7: return "(2.0 * " + e + ")";
        case 8: return "(-2.0 * " + e + ")";
        case 9: return "(" + e + " / " + e + ".zzzz)";
        case 10: return "(" + e + " / " + e + ".wwww)";
        case 11: return "abs" + e;
        case 12: return "(-abs" + e + ")";
        default: return e;
        }
    }
    std::string scalar(const Param& p) { return src(p) + ".x"; }

    void line(const std::string& text) {
        body_.append(static_cast<std::size_t>(indent_) * 4, ' ');
        body_ += text;
        body_ += '\n';
    }

    // dst.mask = saturate?(value).mask
    void write(const Param& d, const std::string& vec4_value) {
        const std::uint32_t mask = (d.token >> 16) & 0xFU;
        std::string m;
        for (int c = 0; c < 4; ++c) {
            if ((mask >> c) & 1U) m += kComp[c];
        }
        if (m.empty()) m = "xyzw";
        std::string v = vec4_value;
        if (((d.token >> 20) & 1U) != 0) v = "clamp(" + v + ", 0.0, 1.0)";
        const std::string name = reg_name(d, true);
        if (!s_.pixel && d.type == kAddrOrTexture) {
            line(name + "." + m + " = ivec4(floor(" + v + " + 0.5))." + m + ";");  // mova rounds to nearest
        } else {
            line(name + "." + m + " = (" + v + ")." + m + ";");
        }
    }

    static const char* cmp_op(std::uint32_t c) {
        switch (c & 7U) {
        case 1: return ">";
        case 2: return "==";
        case 3: return ">=";
        case 4: return "<";
        case 5: return "!=";
        case 6: return "<=";
        default: return nullptr;
        }
    }

    std::string sample(const Param& coord, const Param& sampler, std::uint32_t controls, int kind, const std::vector<Param>& rest) {
        if (sampler.num >= 16) return "";
        int dim = s_.samplers[sampler.num];
        if (dim == 0) dim = 2;  // undeclared (ps_2_0 implies 2D)
        const std::string sname = "s" + std::to_string(sampler.num);
        const std::string c = src(coord);
        if (dim == 2 && ((s_.shadow_samplers >> sampler.num) & 1U) != 0U) {
            if (kind == 1) return "vec4(textureLod(" + sname + ", " + c + ".xyz, " + c + ".w))";
            if (kind == 2 && rest.size() >= 2) {
                return "vec4(textureGrad(" + sname + ", " + c + ".xyz, " + src(rest[0]) + ".xy, " + src(rest[1]) + ".xy))";
            }
            if ((controls & 1U) != 0) return "vec4(textureProj(" + sname + ", " + c + "))";
            if ((controls & 2U) != 0) return "vec4(texture(" + sname + ", " + c + ".xyz, " + c + ".w))";
            if (!s_.pixel) return "vec4(textureLod(" + sname + ", " + c + ".xyz, 0.0))";
            return "vec4(texture(" + sname + ", " + c + ".xyz))";
        }
        const std::string uv = dim == 2 ? c + ".xy" : c + ".xyz";
        if (kind == 1) return "textureLod(" + sname + ", " + uv + ", " + c + ".w)";
        if (kind == 2 && rest.size() >= 2) {
            const std::string g = dim == 2 ? ".xy" : ".xyz";
            return "textureGrad(" + sname + ", " + uv + ", " + src(rest[0]) + g + ", " + src(rest[1]) + g + ")";
        }
        if ((controls & 1U) != 0) {  // texldp
            if (dim == 2) return "textureProj(" + sname + ", " + c + ")";
            return "texture(" + sname + ", " + c + ".xyz / " + c + ".w)";
        }
        if ((controls & 2U) != 0) return "texture(" + sname + ", " + uv + ", " + c + ".w)";  // texldb
        if (!s_.pixel) return "textureLod(" + sname + ", " + uv + ", 0.0)";
        return "texture(" + sname + ", " + uv + ")";
    }

    // The components (before the swizzle) of source `n` that `instruction` uses.
    std::uint32_t lanes_read(const Op& o, std::size_t n, std::uint32_t written, const std::vector<Param>& sv) const {
        switch (o.opcode) {
        case 1: case 2: case 3: case 4: case 5: case 10: case 11: case 12: case 13: case 18: case 19: case 34:
        case 35: case 88: case 91: case 92:
            return written;
        case 6: case 7: case 14: case 15: case 32: case 37: case 41: case 45: case 78: case 79: return 0x1U;
        case 8: case 33: return 0x7U;
        case 16: return 0xBU;
        case 36: return 0x7U | written;
        case 90: return n < 2 ? 0x3U : 0x1U;
        case 66: case 95: case 93: {
            const std::uint32_t s = sv.size() > 1 ? sv[1].num % 16U : 0U;
            const bool flat = (s_.samplers[s] == 0 || s_.samplers[s] == 2) && ((s_.shadow_samplers >> s) & 1U) == 0U;
            const bool w = o.opcode == 95 || (o.opcode == 66 && (o.controls & 3U) != 0U);
            return (flat ? 0x3U : 0x7U) | (n == 0 && w ? 0x8U : 0U);
        }
        default: return 0xFU;
        }
    }
    void note_input_reads(const Op& o, const Param& d, const std::vector<Param>& sv) {
        const auto note = [this](const Param& p, std::uint32_t lanes) {
            if (p.type != kInput && p.type != kAddrOrTexture) return;
            const std::uint32_t modifier = (p.token >> 24) & 0xFU;
            if (modifier == 9U) lanes |= 0x4U;   // _dz
            if (modifier == 10U) lanes |= 0x8U;  // _dw
            std::uint32_t& reads = input_reads_[p.type == kInput ? p.num : 100U + p.num];
            for (std::uint32_t c = 0; c < 4U; ++c) {
                if (((lanes >> c) & 1U) != 0U) reads |= 1U << ((p.token >> (16U + 2U * c)) & 3U);
            }
        };
        const std::uint32_t mask = (d.token >> 16) & 0xFU;
        if (o.opcode == 65) {  // texkill reads its destination, unswizzled
            if (d.type == kInput || d.type == kAddrOrTexture) input_reads_[d.type == kInput ? d.num : 100U + d.num] |= 0x7U;
            return;
        }
        for (std::size_t n = 0; n < sv.size(); ++n) note(sv[n], lanes_read(o, n, mask != 0U ? mask : 0xFU, sv));
    }

    // Fills `varying_pack`. Four components of one input keep a slot of their own, three leave its w
    // to others, and of the rest pairs stay together where they can. Returns where each component
    // of each input is, as GLSL.
    std::map<std::uint32_t, std::array<std::string, 4>> pack_inputs() {
        std::map<std::uint32_t, std::array<std::string, 4>> where;
        std::vector<std::array<std::uint32_t, 4>> slots;
        const auto place = [&](const Semantic& in, std::uint32_t c, std::size_t slot, std::uint32_t at) {
            if (slot >= slots.size()) slots.resize(slot + 1U, {kNoVarying, kNoVarying, kNoVarying, kNoVarying});
            slots[slot][at] = static_cast<std::uint32_t>(link_location(in.usage, in.index)) * 4U + c;
            where[in.reg][c] = "wse_in" + std::to_string(slot) + "." + kComp[at];
        };
        struct Loose {
            const Semantic* in;
            std::uint32_t c;
        };
        std::vector<std::pair<const Semantic*, std::uint32_t>> small;  // inputs with one or two components read
        std::size_t loose = 0, free_w = 0;
        for (const Semantic& in : s_.inputs) {
            for (std::string& s : where[in.reg]) s = "0.0";
            const std::uint32_t reads = input_reads_[in.reg];
            const int n = std::popcount(reads);
            if (n >= 3) {
                const std::size_t slot = slots.size();
                for (std::uint32_t c = 0, at = 0; c < 4U; ++c) {
                    if (((reads >> c) & 1U) != 0U) place(in, c, slot, at++);
                }
                free_w += n == 3 ? 1U : 0U;
            } else if (n > 0) {
                small.emplace_back(&in, reads);
                loose += static_cast<std::size_t>(n);
            }
        }
        const std::size_t big = slots.size();
        const std::size_t more = loose > free_w ? (loose - free_w + 3U) / 4U : 0U;
        std::vector<Loose> single;
        std::size_t pairs = 0;
        for (const auto& [in, reads] : small) {
            const bool whole = std::popcount(reads) == 2 && pairs < 2U * more;
            std::uint32_t at = static_cast<std::uint32_t>(pairs % 2U) * 2U;
            for (std::uint32_t c = 0; c < 4U; ++c) {
                if (((reads >> c) & 1U) == 0U) continue;
                if (whole) place(*in, c, big + pairs / 2U, at++);
                else single.push_back({in, c});
            }
            pairs += whole ? 1U : 0U;
        }
        for (std::size_t slot = 0; slot < big + more; ++slot) {
            for (std::uint32_t at = 0; at < 4U && !single.empty(); ++at) {
                if (slot < slots.size() && slots[slot][at] != kNoVarying) continue;
                place(*single.front().in, single.front().c, slot, at);
                single.erase(single.begin());
            }
        }
        s_.varying_slots = static_cast<std::uint32_t>(slots.size());
        for (std::size_t slot = 0; slot < slots.size() && slot < kMaxVaryingSlots; ++slot) {
            for (std::uint32_t at = 0; at < 4U; ++at) s_.varying_pack[slot] |= slots[slot][at] << (8U * at);
        }
        return where;
    }

    bool instruction(const Op& o) {
        Param d;
        std::vector<Param> sv;
        const bool dst = has_dst(o.opcode);
        if (o.opcode == 31 || o.opcode == 81 || o.opcode == 48 || o.opcode == 47 || o.opcode == 0) return true;
        if (!operands(o, dst, d, sv)) return fail("bad operands");
        if (s_.pixel) note_input_reads(o, d, sv);
        auto need = [&](std::size_t n) { return sv.size() >= n; };
        auto bin = [&](const char* f) { return std::string(f) + "(" + src(sv[0]) + ", " + src(sv[1]) + ")"; };
        switch (o.opcode) {
        case 1: if (!need(1)) break; write(d, src(sv[0])); return true;                                     // mov
        case 46: if (!need(1)) break; write(d, src(sv[0])); return true;                                    // mova
        case 2: if (!need(2)) break; write(d, src(sv[0]) + " + " + src(sv[1])); return true;                 // add
        case 3: if (!need(2)) break; write(d, src(sv[0]) + " - " + src(sv[1])); return true;                 // sub
        case 4: if (!need(3)) break; write(d, src(sv[0]) + " * " + src(sv[1]) + " + " + src(sv[2])); return true;  // mad
        case 5: if (!need(2)) break; write(d, src(sv[0]) + " * " + src(sv[1])); return true;                 // mul
        case 6: {                                                                                              // rcp
            if (!need(1)) break;
            const std::string a = scalar(sv[0]);
            write(d, "vec4((abs(" + a + ") < 1.17549435e-38) ? ((" + a + " < 0.0) ? -3.402823466e38 : 3.402823466e38) : (1.0 / " + a + "))");
            return true;
        }
        case 7: if (!need(1)) break; write(d, "vec4(inversesqrt(max(abs(" + scalar(sv[0]) + "), 1.17549435e-38)))"); return true;  // rsq
        case 8: if (!need(2)) break; write(d, "vec4(dot(" + src(sv[0]) + ".xyz, " + src(sv[1]) + ".xyz))"); return true;  // dp3
        case 9: if (!need(2)) break; write(d, "vec4(dot(" + src(sv[0]) + ", " + src(sv[1]) + "))"); return true;  // dp4
        case 10: if (!need(2)) break; write(d, bin("min")); return true;
        case 11: if (!need(2)) break; write(d, bin("max")); return true;
        case 12: if (!need(2)) break; write(d, "vec4(lessThan(" + src(sv[0]) + ", " + src(sv[1]) + "))"); return true;  // slt
        case 13: if (!need(2)) break; write(d, "vec4(greaterThanEqual(" + src(sv[0]) + ", " + src(sv[1]) + "))"); return true;  // sge
        case 14: if (!need(1)) break; write(d, "vec4(exp2(" + scalar(sv[0]) + "))"); return true;            // exp
        case 15: if (!need(1)) break; write(d, "vec4(log2(max(abs(" + scalar(sv[0]) + "), 1.17549435e-38)))"); return true;  // log
        case 16: {                                                                                             // lit
            if (!need(1)) break;
            const std::string a = src(sv[0]);
            write(d, "vec4(1.0, max(" + a + ".x, 0.0), (" + a + ".x > 0.0 && " + a + ".y > 0.0) ? pow(" + a + ".y, clamp(" + a +
                         ".w, -127.9961, 127.9961)) : 0.0, 1.0)");
            return true;
        }
        // Older mods' shaders use the partial-precision forms; shader model 2 defines them as exp and log.
        case 78: if (!need(1)) break; write(d, "vec4(exp2(" + scalar(sv[0]) + "))"); return true;            // expp
        case 79: if (!need(1)) break; write(d, "vec4(log2(max(abs(" + scalar(sv[0]) + "), 1.17549435e-38)))"); return true;  // logp
        case 18: if (!need(3)) break; write(d, "mix(" + src(sv[2]) + ", " + src(sv[1]) + ", " + src(sv[0]) + ")"); return true;  // lrp
        case 19: if (!need(1)) break; write(d, "fract(" + src(sv[0]) + ")"); return true;                    // frc
        case 32: if (!need(2)) break; write(d, "vec4(exp2(" + scalar(sv[1]) + " * log2(max(abs(" + scalar(sv[0]) + "), 1.17549435e-38))))"); return true;  // pow
        case 33: if (!need(2)) break; write(d, "vec4(cross(" + src(sv[0]) + ".xyz, " + src(sv[1]) + ".xyz), 0.0)"); return true;  // crs
        case 34: if (!need(1)) break; write(d, "sign(" + src(sv[0]) + ")"); return true;                     // sgn
        case 35: if (!need(1)) break; write(d, "abs(" + src(sv[0]) + ")"); return true;                      // abs
        case 36: if (!need(1)) break; write(d, src(sv[0]) + " * inversesqrt(max(dot(" + src(sv[0]) + ".xyz, " + src(sv[0]) + ".xyz), 1.17549435e-38))"); return true;  // nrm
        case 37: {                                                                                             // sincos
            if (!need(1)) break;
            const std::string a = scalar(sv[0]);
            write(d, "vec4(cos(" + a + "), sin(" + a + "), 0.0, 0.0)");
            return true;
        }
        case 88: {                                                                                             // cmp
            if (!need(3)) break;
            const std::string runtime = "mix(" + src(sv[2]) + ", " + src(sv[1]) + ", greaterThanEqual(" + src(sv[0]) + ", vec4(0.0)))";
            const int k = cmp_cond_slot(sv[0]);
            if (k < 0) {
                write(d, runtime);
            } else {
                // Picked per draw through wse_cmp_spec where the backend knows the constant;
                // the same select as `runtime`, which stays for the draws it does not know.
                const std::string kb = std::to_string(1U << k) + "u";
                const std::string vb = std::to_string(1U << (8 + k)) + "u";
                write(d, "(((wse_cmp_spec & " + kb + ") != 0u) ? (((wse_cmp_spec & " + vb + ") != 0u) ? " + src(sv[1]) +
                             " : " + src(sv[2]) + ") : " + runtime + ")");
            }
            return true;
        }
        case 90: if (!need(3)) break; write(d, "vec4(dot(" + src(sv[0]) + ".xy, " + src(sv[1]) + ".xy) + " + scalar(sv[2]) + ")"); return true;  // dp2add
        case 91: if (!need(1)) break; write(d, "dFdx(" + src(sv[0]) + ")"); return true;                     // dsx
        case 92: if (!need(1)) break; write(d, "dFdy(" + src(sv[0]) + ")"); return true;                     // dsy
        case 66: {                                                                                             // texld (texldp, texldb)
            if (!need(2)) break;
            const std::string e = sample(sv[0], sv[1], o.controls, 0, {});
            if (e.empty()) return fail("bad sampler");
            write(d, e);
            return true;
        }
        case 95: {                                                                                    // texldl
            if (!need(2)) break;
            const std::string e = sample(sv[0], sv[1], 0, 1, {});
            if (e.empty()) return fail("bad sampler");
            write(d, e);
            return true;
        }
        case 93: {                                                                                    // texldd
            if (!need(4)) break;
            const std::string e = sample(sv[0], sv[1], 0, 2, {sv[2], sv[3]});
            if (e.empty()) return fail("bad sampler");
            write(d, e);
            return true;
        }
        case 65: {                                                                                             // texkill (D3D9: .xyz only)
            const std::uint32_t mask = (d.token >> 16) & 0x7U;
            std::string m;
            for (int c = 0; c < 3; ++c) {
                if ((mask >> c) & 1U) m += kComp[c];
            }
            if (m.empty()) m = "xyz";
            const std::string r = reg_name(d, false);
            line(m.size() == 1 ? "if (" + r + "." + m + " < 0.0) discard;"
                               : "if (any(lessThan(" + r + "." + m + ", vec" + std::to_string(m.size()) + "(0.0)))) discard;");
            return true;
        }
        case 40: {                                                                                             // if b#
            if (!need(1)) break;
            // Modifier 13 is NOT (`if !b#`): a shader's "else if" (issue 22, the snow on far hills).
            line(std::string(((sv[0].token >> 24) & 0xFU) == 13U ? "if (!" : "if (") + reg_name(sv[0], false) + ") {");
            ++indent_;
            block_kinds_.push_back(0);
            return true;
        }
        case 41: {                                                                                             // ifc
            if (!need(2) || cmp_op(o.controls) == nullptr) break;
            line("if (" + scalar(sv[0]) + " " + cmp_op(o.controls) + " " + scalar(sv[1]) + ") {");
            ++indent_;
            block_kinds_.push_back(0);
            return true;
        }
        case 42:                                                                                               // else
            if (block_kinds_.empty() || block_kinds_.back() != 0) return fail("else outside if");
            --indent_;
            line("} else {");
            ++indent_;
            return true;
        case 43:                                                                                               // endif
            if (block_kinds_.empty() || block_kinds_.back() != 0) return fail("endif outside if");
            block_kinds_.pop_back();
            --indent_;
            line("}");
            return true;
        case 38: {                                                                                             // rep i#
            if (!need(1)) break;
            const std::string k = "rep" + std::to_string(block_kinds_.size());
            line("for (int " + k + " = 0; " + k + " < " + reg_name(sv[0], false) + ".x; ++" + k + ") {");
            ++indent_;
            block_kinds_.push_back(1);
            return true;
        }
        case 39:                                                                                               // endrep
            if (block_kinds_.empty() || block_kinds_.back() != 1) return fail("endrep outside rep");
            block_kinds_.pop_back();
            --indent_;
            line("}");
            return true;
        case 27: {                                                                                             // loop aL, i#
            if (!need(2)) break;
            const std::string iv = reg_name(sv[1], false);
            ++loop_depth_;
            loops_max_ = std::max(loops_max_, loop_depth_);
            const std::string al = loop_name();
            const std::string k = "lp" + std::to_string(loop_depth_);
            line(al + " = " + iv + ".y;");
            line("for (int " + k + " = 0; " + k + " < " + iv + ".x; ++" + k + ") {");
            ++indent_;
            block_kinds_.push_back(2);
            loop_steps_.push_back(iv + ".z");
            return true;
        }
        case 29: {                                                                                             // endloop
            if (block_kinds_.empty() || block_kinds_.back() != 2) return fail("endloop outside loop");
            line(loop_name() + " += " + loop_steps_.back() + ";");
            loop_steps_.pop_back();
            block_kinds_.pop_back();
            --indent_;
            line("}");
            --loop_depth_;
            return true;
        }
        case 44: line("break;"); return true;                                                                  // break
        case 45: {                                                                                             // breakc
            if (!need(2) || cmp_op(o.controls) == nullptr) break;
            line("if (" + scalar(sv[0]) + " " + cmp_op(o.controls) + " " + scalar(sv[1]) + ") break;");
            return true;
        }
        default:
            return fail("unsupported instruction " + std::to_string(o.opcode));
        }
        return fail("missing operands for instruction " + std::to_string(o.opcode));
    }
    int loops_max_ = 0;
    std::vector<std::string> loop_steps_;

    // --- the whole shader --------------------------------------------------------------------
    bool emit() {
        for (const Op& o : ops_) {
            if (!instruction(o)) return false;
        }
        if (!block_kinds_.empty()) return fail("unclosed block");
        std::string g = "#version 450\n";
        const char* binding = s_.pixel ? "1" : "0";
        g += std::string("layout(std140, set = 0, binding = ") + binding +
             ") uniform Constants { vec4 posfix; vec4 c[256]; ivec4 i[16]; ivec4 b[16]; } u;\n";
        for (std::size_t n = 0; n < 16; ++n) {
            if (s_.samplers[n] == 0 && !uses_sampler(static_cast<std::uint32_t>(n))) continue;
            const int dim = s_.samplers[n] == 0 ? 2 : s_.samplers[n];
            const char* type = dim == 3   ? "samplerCube"
                               : dim == 4 ? "sampler3D"
                               : ((s_.shadow_samplers >> n) & 1U) != 0U ? "sampler2DShadow"
                                                                      : "sampler2D";
            g += "layout(set = 1, binding = " + std::to_string(n) + ") uniform " + type + " s" + std::to_string(n) + ";\n";
        }
        std::string prologue;
        std::string epilogue;
        if (!s_.pixel) {
            // Inputs the device cannot fetch in their own format (d3d9_vulkan.cpp, VertexFix): a
            // BGRA color fetched as RGBA, UBYTE4 fetched as UNORM (x 255), SHORT2/4 as SNORM
            // (x 32767; -32768 reads as -32767). Spec constants, so the unused branches fold away.
            g += "layout(constant_id = 0) const uint wse_bgra_mask = 0u;\n";
            g += "layout(constant_id = 1) const uint wse_u8_mask = 0u;\n";
            g += "layout(constant_id = 2) const uint wse_s16_mask = 0u;\n";
            g += "layout(constant_id = 3) const uint wse_s16_2_mask = 0u;\n";
            g += "layout(constant_id = 4) const uint wse_bool_mask = 0u;\n";
            // Bit = varying slot the pixel shader reads: the others are not written.
            g += "layout(constant_id = 5) const uint wse_out_mask = 0xFFFFFFFFu;\n";
            for (std::uint32_t n = 0; n < kMaxVaryingSlots; ++n) {  // what goes in each (`varying_pack`)
                g += "layout(constant_id = " + std::to_string(6U + n) + ") const uint wse_pack" + std::to_string(n) + " = 0u;\n";
                g += "layout(location = " + std::to_string(n) + ") out vec4 wse_out" + std::to_string(n) + ";\n";
            }
            std::array<std::string, kNoVarying / 4U + 1U> all;  // by link location
            all.fill("vec4(0.0)");
            for (const Semantic& in : s_.inputs) {
                const std::string rn = std::to_string(in.reg);
                g += "layout(location = " + rn + ") in vec4 v" + rn + ";\n";
                if (in.reg < 32U) {
                    const std::string bit = std::to_string(static_cast<std::uint32_t>(1U) << in.reg) + "u";
                    prologue += "    vec4 vin" + rn + " = ((wse_bgra_mask & " + bit + ") != 0u) ? v" + rn +
                                ".bgra : v" + rn + ";\n";
                    prologue += "    if ((wse_u8_mask & " + bit + ") != 0u) vin" + rn + " = round(vin" + rn +
                                " * 255.0);\n";
                    prologue += "    if ((wse_s16_mask & " + bit + ") != 0u) vin" + rn + " = round(vin" + rn +
                                " * 32767.0);\n";
                    prologue += "    if ((wse_s16_2_mask & " + bit + ") != 0u) vin" + rn + ".xy = round(vin" + rn +
                                ".xy * 32767.0);\n";
                } else {
                    prologue += "    vec4 vin" + rn + " = v" + rn + ";\n";
                }
            }
            prologue += "    ivec4 a0 = ivec4(0);\n";
            if (s_.major >= 3) {
                for (const Semantic& o : s_.outputs) {
                    const std::string name = "o" + std::to_string(o.reg);
                    prologue += "    vec4 " + name + " = vec4(0.0);\n";
                    if (o.usage == kPosition && o.index == 0) {
                        epilogue += "    gl_Position = " + name + ";\n";
                    } else if (o.usage == kPSize) {
                        epilogue += "    gl_PointSize = " + name + ".x;\n";
                    } else {
                        const int loc = link_location(o.usage, o.index);
                        if (loc < 0) return fail("vertex output with no link location");
                        all[static_cast<std::size_t>(loc)] = name;
                    }
                }
            } else {
                prologue += "    vec4 oPos = vec4(0.0); vec4 oFog = vec4(0.0); vec4 oPts = vec4(0.0);\n";
                epilogue += "    gl_Position = oPos;\n";
                for (int n = 0; n < 2; ++n) {
                    prologue += "    vec4 oD" + std::to_string(n) + " = vec4(0.0);\n";
                    if (written_out_.count((kAttrOut << 8) | static_cast<std::uint32_t>(n)) != 0) {
                        // D3D9 clamps the vs_1_x/2_x colour outputs to [0, 1] (vs_3_0 outputs are not
                        // clamped). World of Vasnar's map shaders write oD0.w = 2 with no _sat; unclamped,
                        // that alpha blended the ground into the HDR target as 2*src - dst.
                        all[10U + static_cast<std::size_t>(n)] = "clamp(oD" + std::to_string(n) + ", 0.0, 1.0)";
                        s_.outputs.push_back(Semantic{static_cast<std::uint32_t>(n), kColor, static_cast<std::uint32_t>(n)});
                    }
                }
                for (int n = 0; n < 8; ++n) {
                    prologue += "    vec4 oT" + std::to_string(n) + " = vec4(0.0);\n";
                    if (written_out_.count((kOutput << 8) | static_cast<std::uint32_t>(n)) != 0) {
                        all[static_cast<std::size_t>(n)] = "oT" + std::to_string(n);
                        s_.outputs.push_back(Semantic{static_cast<std::uint32_t>(n), kTexCoord, static_cast<std::uint32_t>(n)});
                    }
                }
                // oFog, clamped to [0, 1] as in D3D9, feeds the fog that D3D9 applies after a ps_1_x/2_x
                // pixel shader; the backend turns fog on only for a vertex shader that writes it.
                if (written_out_.count((kRastOut << 8) | 1U) != 0) {
                    all[12] = "clamp(oFog, 0.0, 1.0)";
                    s_.outputs.push_back(Semantic{1, kFog, 0});
                }
                if (written_out_.count((kRastOut << 8) | 2U) != 0) epilogue += "    gl_PointSize = oPts.x;\n";
            }
            epilogue += "    vec4 wse_all[" + std::to_string(all.size()) + "] = vec4[](";
            for (std::size_t n = 0; n < all.size(); ++n) epilogue += (n != 0 ? ", " : "") + all[n];
            epilogue += ");\n";
            for (std::uint32_t n = 0; n < kMaxVaryingSlots; ++n) {
                const std::string sn = std::to_string(n);
                epilogue += "    if ((wse_out_mask & " + std::to_string(1U << n) + "u) != 0u) wse_out" + sn + " = vec4(";
                for (std::uint32_t c = 0; c < 4U; ++c) {
                    epilogue += std::string(c != 0U ? ", " : "") + "wse_all[(wse_pack" + sn + " >> " + std::to_string(8U * c + 2U) +
                                "u) & 63u][(wse_pack" + sn + " >> " + std::to_string(8U * c) + "u) & 3u]";
                }
                epilogue += ");\n";
            }
            // D3D9 clip space has y up; Vulkan's has y down. posfix: the half-pixel offset.
            epilogue += "    gl_Position.y = -gl_Position.y;\n";
            epilogue += "    gl_Position.xy += u.posfix.xy * gl_Position.w;\n";
        } else {
            g += "layout(constant_id = 0) const int wse_alpha_func = 0;\n";
            g += "layout(constant_id = 1) const uint wse_bool_mask = 0u;\n";
            g += "layout(constant_id = 2) const uint wse_cmp_spec = 0u;\n";
            // D3D9 fog after a ps_1_x/2_x pixel shader (D3DRS_FOGENABLE, vertex fog): `wse_fog` 1 =
            // on; the colour is D3DRS_FOGCOLOR in u.posfix.xzw, the factor the vertex shader's oFog.
            // ps_3_0 shaders do their own fog.
            // `wse_sat` 1: the render target is a UNORM format held in a float image, so the
            // colour outputs are clamped to [0,1] as D3D9 stores them.
            g += "layout(constant_id = 4) const uint wse_sat = 0u;\n";
            for (const Semantic& in : s_.inputs) {
                if (link_location(in.usage, in.index) < 0) return fail("pixel input with no link location");
            }
            const auto where = pack_inputs();
            if (s_.varying_slots >= kMaxVaryingSlots) return fail("too many pixel inputs");
            for (std::uint32_t n = 0; n < s_.varying_slots; ++n) {
                g += "layout(location = " + std::to_string(n) + ") in vec4 wse_in" + std::to_string(n) + ";\n";
            }
            if (s_.major < 3) {
                g += "layout(constant_id = 3) const uint wse_fog = 0u;\n";
                g += "layout(location = " + std::to_string(s_.varying_slots) + ") in vec4 wse_vfog;\n";
            }
            for (const auto& [reg, from] : where) {
                prologue += "    vec4 " + (reg >= 100U ? "t" + std::to_string(reg - 100U) : "v" + std::to_string(reg)) + " = vec4(" +
                            from[0] + ", " + from[1] + ", " + from[2] + ", " + from[3] + ");\n";
            }
            for (int n = 0; n < 4; ++n) {
                prologue += "    vec4 oC" + std::to_string(n) + " = vec4(0.0);\n";
                if (written_out_.count((kColorOut << 8) | static_cast<std::uint32_t>(n)) != 0) {
                    g += "layout(location = " + std::to_string(n) + ") out vec4 out_oC" + std::to_string(n) + ";\n";
                    if (n == 0) {
                        // D3D9 alpha test (D3DRS_ALPHATESTENABLE / ALPHAFUNC / ALPHAREF): specialization constant
                        // `wse_alpha_func` is D3DCMPFUNC 1..7 (0 = disabled or ALWAYS), `u.posfix.y` is the 8-bit reference 0..255.
                        epilogue +=
                            "    if (wse_alpha_func != 0) { float a8 = floor(clamp(oC0.a, 0.0, 1.0) * 255.0 + 0.5); "
                            "float ar = u.posfix.y; bool ok = true; if (wse_alpha_func == 1) ok = false; else if (wse_alpha_func == 2) ok = a8 < ar; "
                            "else if (wse_alpha_func == 3) ok = a8 == ar; else if (wse_alpha_func == 4) ok = a8 <= ar; else if (wse_alpha_func == 5) ok = a8 > ar; "
                            "else if (wse_alpha_func == 6) ok = a8 != ar; else if (wse_alpha_func == 7) ok = a8 >= ar; if (!ok) discard; }\n";
                        if (s_.major < 3) {
                            epilogue += "    if (wse_fog != 0u) oC0.rgb = mix(u.posfix.xzw, oC0.rgb, clamp(wse_vfog.x, 0.0, 1.0));\n";
                        }
                    }
                    epilogue += "    out_oC" + std::to_string(n) + " = wse_sat != 0u ? clamp(oC" + std::to_string(n) +
                                ", 0.0, 1.0) : oC" + std::to_string(n) + ";\n";
                }
            }
            if (written_out_.count(kDepthOut << 8) != 0) {
                prologue += "    vec4 oDepth = vec4(0.0);\n";
                epilogue += "    gl_FragDepth = oDepth.x;\n";
            }
            prologue += "    vec4 vPos = vec4(gl_FragCoord.xy - 0.5, 0.0, 0.0);\n";
            prologue += "    vec4 vFace = vec4(gl_FrontFacing ? 1.0 : -1.0);\n";
        }
        for (std::uint32_t t : temps_) prologue += "    vec4 r" + std::to_string(t) + " = vec4(0.0);\n";
        for (int l = 0; l < std::max(1, loops_max_); ++l) prologue += "    int aL" + std::to_string(l) + " = 0;\n";
        g += "void main() {\n" + prologue + body_ + epilogue + "}\n";
        s_.glsl = std::move(g);
        return true;
    }

    bool uses_sampler(std::uint32_t n) const {
        for (const Op& o : ops_) {
            if (o.opcode != 66 && o.opcode != 79 && o.opcode != 95 && o.opcode != 77 && o.opcode != 93) continue;
            for (std::uint32_t w : o.words) {
                const Param p = param(w);
                if (p.type == kSampler && p.num == n) return true;
            }
        }
        return false;
    }
};

}  // namespace detail

// Translates one shader (its tokens, from the version token to the end token). False with
// `out.error` when the shader uses something outside the scope above.
// `shadow_samplers`: see `Shader::shadow_samplers`.
inline bool translate(std::span<const std::uint32_t> tokens, Shader& out, std::uint16_t shadow_samplers = 0U) {
    out = Shader{};
    out.shadow_samplers = shadow_samplers;
    detail::Translator t(out);
    return t.run(tokens);
}

struct Ctab;
inline bool parse_ctab(std::span<const std::uint8_t> bytecode, Ctab& out);

// The float registers a relative access can reach: the arrays the compiler placed, as the shader's
// constant table (CTAB) lists them. Without a table, all 256.
inline void bound_relative_constants(std::span<const std::uint8_t> bytes, Shader& out);

inline bool translate(std::span<const std::uint8_t> bytes, Shader& out, std::uint16_t shadow_samplers = 0U) {
    std::vector<std::uint32_t> words(bytes.size() / 4);
    if (!words.empty()) std::memcpy(words.data(), bytes.data(), words.size() * 4);
    const bool ok = translate(std::span<const std::uint32_t>(words), out, shadow_samplers);
    if (ok && out.uses_rel_c) bound_relative_constants(bytes, out);
    return ok;
}

// --- D3D9 CTAB constant table & PRES/FXLC preshader evaluator (R5a step 4) -------------------

struct CtabEntry {
    std::string name;
    std::uint16_t reg_set = 0;    // 0 bool, 1 int4, 2 float4, 3 sampler
    std::uint16_t reg_index = 0;
    std::uint16_t reg_count = 0;
    std::uint16_t cls = 0;        // 0 scalar, 1 vector, 2 matrix_rows, 3 matrix_columns, 4 object, 5 struct
    std::uint16_t type = 0;       // 1 bool, 2 int, 3 float, 10..14 sampler
    std::uint16_t rows = 0;
    std::uint16_t cols = 0;
    std::uint16_t elements = 0;
    std::vector<std::uint8_t> default_value;
};

struct Ctab {
    std::vector<CtabEntry> entries;
};

// Parses the body of a CTAB comment chunk (starting right after the 4-byte "CTAB" FourCC).
inline bool parse_ctab_payload(std::span<const std::uint8_t> payload, Ctab& out) {
    out.entries.clear();
    if (payload.size() < 28) return false;
    auto u32 = [&](std::size_t off, std::uint32_t& v) -> bool {
        if (off > payload.size() || payload.size() - off < 4) return false;
        std::memcpy(&v, payload.data() + off, 4);
        return true;
    };
    auto u16 = [&](std::size_t off, std::uint16_t& v) -> bool {
        if (off > payload.size() || payload.size() - off < 2) return false;
        std::memcpy(&v, payload.data() + off, 2);
        return true;
    };
    std::uint32_t hdr_size = 0, nconst = 0, cinfo_off = 0;
    if (!u32(0, hdr_size) || hdr_size < 28 || !u32(12, nconst) || !u32(16, cinfo_off)) return false;
    if (nconst > 4096U || cinfo_off > payload.size() || static_cast<std::size_t>(nconst) * 20U > payload.size() - cinfo_off) {
        return false;
    }
    out.entries.reserve(nconst);
    for (std::uint32_t i = 0; i < nconst; ++i) {
        const std::size_t base = static_cast<std::size_t>(cinfo_off) + static_cast<std::size_t>(i) * 20U;
        std::uint32_t name_off = 0, type_off = 0, def_off = 0;
        CtabEntry e;
        if (!u32(base, name_off) || !u16(base + 4, e.reg_set) || !u16(base + 6, e.reg_index) ||
            !u16(base + 8, e.reg_count) || !u32(base + 12, type_off) || !u32(base + 16, def_off)) {
            return false;
        }
        if (name_off >= payload.size()) return false;
        std::size_t end = name_off;
        while (end < payload.size() && payload[end] != 0) ++end;
        e.name.assign(reinterpret_cast<const char*>(payload.data() + name_off), end - name_off);
        if (!u16(type_off, e.cls) || !u16(type_off + 2, e.type) || !u16(type_off + 4, e.rows) ||
            !u16(type_off + 6, e.cols) || !u16(type_off + 8, e.elements)) {
            return false;
        }
        if (def_off != 0 && def_off < payload.size()) {
            const std::size_t want = static_cast<std::size_t>(e.reg_count) * 16U;
            const std::size_t avail = std::min(want, payload.size() - def_off);
            e.default_value.assign(payload.begin() + static_cast<std::ptrdiff_t>(def_off),
                                   payload.begin() + static_cast<std::ptrdiff_t>(def_off + avail));
        }
        out.entries.push_back(std::move(e));
    }
    return true;
}

// Scans a D3D9 shader bytecode stream for its top-level CTAB comment chunk.
inline bool parse_ctab(std::span<const std::uint8_t> bytecode, Ctab& out) {
    out.entries.clear();
    if (bytecode.size() < 8) return false;
    std::size_t p = 4;
    while (p + 4 <= bytecode.size()) {
        std::uint32_t tok = 0;
        std::memcpy(&tok, bytecode.data() + p, 4);
        p += 4;
        const std::uint32_t op = tok & 0xFFFFU;
        if (op == 0xFFFFU) break;
        if (op == 0xFFFEU) {
            const std::size_t bytes = static_cast<std::size_t>((tok >> 16) & 0x7FFFU) * 4U;
            if (bytes > bytecode.size() - p) return false;
            if (bytes >= 32 && std::memcmp(bytecode.data() + p, "CTAB", 4) == 0) {
                return parse_ctab_payload(bytecode.subspan(p + 4, bytes - 4), out);
            }
            p += bytes;
        } else {
            const std::size_t len = static_cast<std::size_t>((tok >> 24) & 0xFU) * 4U;
            if (len > bytecode.size() - p) return false;
            p += len;
        }
    }
    return false;
}

inline void bound_relative_constants(std::span<const std::uint8_t> bytes, Shader& out) {
    Ctab ctab;
    if (!parse_ctab(bytes, ctab) || ctab.entries.empty()) return;
    std::uint32_t end = out.max_c_reg_named;
    for (const CtabEntry& e : ctab.entries) {
        if (e.reg_set != 2U) continue;
        const std::uint32_t lo = e.reg_index, hi = std::uint32_t{e.reg_index} + e.reg_count;
        end = std::max<std::uint32_t>(end, hi);
        if (out.rel_base_min >= lo && out.rel_base_min < hi) {
            out.rel_lo = lo;
            out.rel_hi = std::min<std::uint32_t>(256U, hi);
        }
    }
    out.max_c_reg = std::min<std::uint32_t>(256U, end);
    // Only `max_c_reg` registers are uploaded: a relative index past them must stay inside, not
    // read what an earlier draw left in the ring (D3D9 would read the device's register there).
    if (out.max_c_reg == 0U || out.max_c_reg >= 256U) return;
    const std::string from = ", 0, 255)]";
    const std::string to = ", 0, " + std::to_string(out.max_c_reg - 1U) + ")]";
    for (std::size_t at = out.glsl.find(from); at != std::string::npos; at = out.glsl.find(from, at + to.size())) {
        out.glsl.replace(at, from.size(), to);
    }
}

struct PreshaderOperand {
    bool indexed = false;
    std::uint32_t idx_type = 0;
    std::uint32_t idx_num = 0;
    std::uint32_t reg_type = 0;  // 1 CLIT, 2 INPUT c[], 4 OUT_F c[], 5 OUT_B b[], 6 OUT_I i[], 7 TEMP r[]
    std::uint32_t reg_num = 0;   // scalar index (vec4_reg * 4 + component)
};

struct PreshaderInsn {
    std::uint32_t op = 0;        // bit 31 = scalar broadcast src0; bits 20..30 = opcode; bits 0..7 = lane count
    std::uint32_t nsrc = 0;
    std::array<PreshaderOperand, 4> src{};
    PreshaderOperand dst{};
};

struct Preshader {
    Ctab ctab;
    std::vector<float> literals;
    std::vector<PreshaderInsn> insns;
    std::uint32_t max_temp = 1024U;  // upper bound on TEMP r[] float indices accessed (1024 = full)

    [[nodiscard]] bool empty() const noexcept { return insns.empty(); }
};

// Scans a D3D9 shader bytecode stream for its PRES comment chunk (CTAB + CLIT + FXLC).
inline bool parse_preshader(std::span<const std::uint8_t> bytecode, Preshader& out) {
    out = Preshader{};
    if (bytecode.size() < 8) return false;
    std::size_t p = 4;
    while (p + 4 <= bytecode.size()) {
        std::uint32_t tok = 0;
        std::memcpy(&tok, bytecode.data() + p, 4);
        p += 4;
        const std::uint32_t op = tok & 0xFFFFU;
        if (op == 0xFFFFU) break;
        if (op == 0xFFFEU) {
            const std::size_t bytes = static_cast<std::size_t>((tok >> 16) & 0x7FFFU) * 4U;
            if (bytes > bytecode.size() - p) return false;
            if (bytes >= 12 && std::memcmp(bytecode.data() + p, "PRES", 4) == 0) {
                const auto pres = bytecode.subspan(p + 4, bytes - 4);
                std::size_t q = 4;  // skip preshader version word
                while (q + 4 <= pres.size()) {
                    std::uint32_t ptok = 0;
                    std::memcpy(&ptok, pres.data() + q, 4);
                    q += 4;
                    const std::uint32_t pop = ptok & 0xFFFFU;
                    if (pop == 0xFFFFU) break;
                    if (pop == 0xFFFEU) {
                        const std::size_t cbytes = static_cast<std::size_t>((ptok >> 16) & 0x7FFFU) * 4U;
                        if (cbytes > pres.size() - q) return false;
                        const auto chunk = pres.subspan(q, cbytes);
                        q += cbytes;
                        if (cbytes >= 32 && std::memcmp(chunk.data(), "CTAB", 4) == 0) {
                            (void)parse_ctab_payload(chunk.subspan(4), out.ctab);
                        } else if (cbytes >= 8 && std::memcmp(chunk.data(), "CLIT", 4) == 0) {
                            // CLIT is a 32-bit count followed by that many doubles (every CLIT chunk in
                            // the retail mb_wse2_3_0.fxo has size 8 + 8 * count).
                            std::uint32_t count = 0;
                            std::memcpy(&count, chunk.data() + 4, 4);
                            if (count > (cbytes - 8) / 8) return false;
                            out.literals.resize(count);
                            for (std::uint32_t k = 0; k < count; ++k) {
                                double v = 0.0;
                                std::memcpy(&v, chunk.data() + 8 + static_cast<std::size_t>(k) * 8U, 8);
                                out.literals[k] = static_cast<float>(v);
                            }
                        } else if (cbytes >= 8 && std::memcmp(chunk.data(), "FXLC", 4) == 0) {
                            auto rd32 = [&](std::size_t& off, std::uint32_t& v) -> bool {
                                if (off > chunk.size() || chunk.size() - off < 4) return false;
                                std::memcpy(&v, chunk.data() + off, 4);
                                off += 4;
                                return true;
                            };
                            auto rd_opnd = [&](std::size_t& off, PreshaderOperand& opnd) -> bool {
                                std::uint32_t is_arr = 0;
                                if (!rd32(off, is_arr)) return false;
                                opnd.indexed = is_arr != 0;
                                if (opnd.indexed) {
                                    if (!rd32(off, opnd.idx_type) || !rd32(off, opnd.idx_num)) return false;
                                }
                                return rd32(off, opnd.reg_type) && rd32(off, opnd.reg_num);
                            };
                            std::size_t off = 4;
                            std::uint32_t nins = 0;
                            if (!rd32(off, nins) || nins > 4096U) return false;
                            out.insns.reserve(nins);
                            std::uint32_t max_t = 0U;
                            auto track_temp = [&](const PreshaderOperand& opnd, std::uint32_t lanes) {
                                if (opnd.indexed && opnd.idx_type == 7U) max_t = 1024U;
                                if (opnd.reg_type == 7U) {
                                    if (opnd.indexed) {
                                        max_t = 1024U;
                                    } else if (opnd.reg_num < 1024U) {
                                        max_t = std::min<std::uint32_t>(1024U, std::max(max_t, opnd.reg_num + lanes));
                                    }
                                }
                            };
                            for (std::uint32_t k = 0; k < nins; ++k) {
                                PreshaderInsn ins;
                                if (!rd32(off, ins.op) || !rd32(off, ins.nsrc) || ins.nsrc > 4U) return false;
                                const std::uint32_t lanes = std::max<std::uint32_t>(4U, ins.op & 0xFFU);
                                for (std::uint32_t s = 0; s < ins.nsrc; ++s) {
                                    if (!rd_opnd(off, ins.src[s])) return false;
                                    track_temp(ins.src[s], lanes);
                                }
                                if (!rd_opnd(off, ins.dst)) return false;
                                track_temp(ins.dst, lanes);
                                out.insns.push_back(ins);
                            }
                            out.max_temp = out.insns.size() == nins ? max_t : std::max(out.max_temp, max_t);
                        }
                    } else {
                        const std::size_t plen = static_cast<std::size_t>((ptok >> 24) & 0xFU) * 4U;
                        if (plen > pres.size() - q) return false;
                        q += plen;
                    }
                }
                return !out.insns.empty();
            }
            p += bytes;
        } else {
            const std::size_t len = static_cast<std::size_t>((tok >> 24) & 0xFU) * 4U;
            if (len > bytecode.size() - p) return false;
            p += len;
        }
    }
    return false;
}

// Evaluates a parsed FXLC preshader. `in_c` holds the preshader's own CTAB float inputs (256 vec4s
// = 1024 floats); results are written into the main shader's `out_c` (1024 floats), `out_i`
// (64 ints), and `out_b` (16 bool slots stored in `out_b[r * 4]`).
// Float to integer for preshader results and indices: NaN gives 0 and out-of-range values
// saturate (a plain cast is undefined behaviour for them; real hardware saturates too).
inline std::int64_t preshader_to_i64(float v) noexcept {
    if (!(v == v)) return 0;
    if (v >= 9.2e18F) return INT64_MAX;
    if (v <= -9.2e18F) return INT64_MIN;
    return static_cast<std::int64_t>(v);
}
inline std::int32_t preshader_to_i32(float v) noexcept {
    const std::int64_t w = preshader_to_i64(v);
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(w, INT32_MIN, INT32_MAX));
}

inline void eval_preshader(const Preshader& ps,
                           std::span<const float, 1024> in_c,
                           std::span<float, 1024> out_c,
                           std::span<std::int32_t, 64> out_i,
                           std::span<std::int32_t, 64> out_b) {
    if (ps.insns.empty()) return;
    std::array<float, 1024> temps;
    const std::uint32_t zero_n = std::min<std::uint32_t>(1024U, ps.max_temp);
    if (zero_n != 0U) std::memset(temps.data(), 0, static_cast<std::size_t>(zero_n) * sizeof(float));
    auto read_raw = [&](std::uint32_t rtype, std::uint32_t idx) -> float {
        switch (rtype) {
        case 1: return idx < ps.literals.size() ? ps.literals[idx] : 0.0F;
        case 2: return idx < in_c.size() ? in_c[idx] : 0.0F;
        case 4: return idx < out_c.size() ? out_c[idx] : 0.0F;
        case 5: return idx < out_b.size() ? static_cast<float>(out_b[idx]) : 0.0F;
        case 6: return idx < out_i.size() ? static_cast<float>(out_i[idx]) : 0.0F;
        case 7: return idx < temps.size() ? temps[idx] : 0.0F;
        default: return 0.0F;
        }
    };
    auto resolve_idx = [&](const PreshaderOperand& opnd, std::uint32_t lane) -> std::uint32_t {
        std::int64_t idx = static_cast<std::int64_t>(opnd.reg_num) + static_cast<std::int64_t>(lane);
        if (opnd.indexed) {
            idx += preshader_to_i32(read_raw(opnd.idx_type, opnd.idx_num));
        }
        return idx < 0 ? 0xFFFFFFFFU : static_cast<std::uint32_t>(idx);
    };
    auto rd = [&](const PreshaderOperand& opnd, std::uint32_t lane) -> float {
        const std::uint32_t idx = resolve_idx(opnd, lane);
        return read_raw(opnd.reg_type, idx);
    };
    auto wr = [&](const PreshaderOperand& opnd, std::uint32_t lane, float val) {
        const std::uint32_t idx = resolve_idx(opnd, lane);
        switch (opnd.reg_type) {
        case 4:
            if (idx < out_c.size()) out_c[idx] = val;
            break;
        case 5: {
            const std::uint32_t breg = idx / 4U;
            if (breg < 16U) out_b[breg * 4U] = (val != 0.0F) ? 1 : 0;
            break;
        }
        case 6:
            if (idx < out_i.size()) out_i[idx] = preshader_to_i32(val);
            break;
        case 7:
            if (idx < temps.size()) temps[idx] = val;
            break;
        default:
            break;
        }
    };
    for (const PreshaderInsn& ins : ps.insns) {
        const bool scalar0 = (ins.op & 0x80000000U) != 0U;
        const std::uint32_t code = (ins.op >> 20) & 0x7FFU;
        const std::uint32_t count = std::max<std::uint32_t>(1U, ins.op & 0xFFU);
        if (code == 0x500U) {  // dot
            float sum = 0.0F;
            for (std::uint32_t k = 0; k < count; ++k) {
                sum += rd(ins.src[0], scalar0 ? 0U : k) * rd(ins.src[1], k);
            }
            wr(ins.dst, 0U, sum);
            continue;
        }
        for (std::uint32_t lane = 0; lane < count; ++lane) {
            const float a = ins.nsrc >= 1 ? rd(ins.src[0], scalar0 ? 0U : lane) : 0.0F;
            const float b = ins.nsrc >= 2 ? rd(ins.src[1], lane) : 0.0F;
            const float c = ins.nsrc >= 3 ? rd(ins.src[2], lane) : 0.0F;
            float res = 0.0F;
            switch (code) {
            case 0x100U: res = a; break;                                           // mov
            case 0x101U: res = -a; break;                                          // neg
            case 0x102U: res = std::clamp(a, 0.0F, 1.0F); break;                   // sat
            case 0x103U: res = a == 0.0F ? 0.0F : 1.0F / a; break;                 // rcp
            case 0x104U: res = a - std::floor(a); break;                           // frc
            case 0x105U: res = std::exp2(a); break;                                // exp
            case 0x106U: res = a == 0.0F ? 0.0F : std::log2(std::fabs(a)); break;  // log
            case 0x107U: res = a == 0.0F ? 0.0F : 1.0F / std::sqrt(std::fabs(a)); break;  // rsq
            case 0x108U: res = std::sin(a); break;                                 // sin
            case 0x109U: res = std::cos(a); break;                                 // cos
            case 0x10AU: res = std::asin(std::clamp(a, -1.0F, 1.0F)); break;       // asin
            case 0x10BU: res = std::acos(std::clamp(a, -1.0F, 1.0F)); break;       // acos
            case 0x10CU: res = std::atan(a); break;                                // atan
            case 0x200U: res = std::min(a, b); break;                              // min
            case 0x201U: res = std::max(a, b); break;                              // max
            case 0x202U: res = (a < b) ? 1.0F : 0.0F; break;                       // lt
            case 0x203U: res = (a >= b) ? 1.0F : 0.0F; break;                      // ge
            case 0x204U: res = a + b; break;                                       // add
            case 0x205U: res = a * b; break;                                       // mul
            case 0x206U: res = std::atan2(a, b); break;                            // atan2
            case 0x208U: res = b == 0.0F ? 0.0F : a / b; break;                    // div
            case 0x300U: res = (a >= 0.0F) ? b : c; break;                         // cmp
            default: res = 0.0F; break;
            }
            wr(ins.dst, lane, res);
        }
    }
}

}  // namespace wse::recomp::d3d9sh
