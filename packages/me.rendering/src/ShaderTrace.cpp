// A small interpreter for the SPIR-V slangc makes of shader graphs' fragment stages (me/rendering/ShaderTrace.h).
//
// A value is its components one after another, 32 bits each (booleans 0 / 1). A pointer is two words: where to (Space) and
// an offset - words into the shader's variables, bytes into a buffer. An image is one word: its set and binding. Every
// access is checked against the end of what it reads: a broken file gives a wrong answer, never a crash.
#include "me/rendering/ShaderTrace.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace me {

namespace {

constexpr uint32_t kMagic = 0x07230203u;
constexpr uint32_t kMaxWords = 1u << 22;   // of values and variables: far beyond any shader graph
constexpr uint32_t kMaxSteps = 2'000'000;  // instructions of one run: a loop that does not end gives up

enum Space : uint32_t { kVariables = 0, kFrame = 1, kMaterial = 2, kZeros = 3, kImages = 4 };

// The instructions used here (SPIR-V 1.3, "3.32 Instructions").
enum Op : uint32_t {
    OpNop = 0, OpUndef = 1, OpLine = 8, OpExtInstImport = 11, OpExtInst = 12, OpEntryPoint = 15, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21,
    OpTypeFloat = 22, OpTypeVector = 23, OpTypeMatrix = 24, OpTypeImage = 25, OpTypeSampler = 26, OpTypeSampledImage = 27, OpTypeArray = 28,
    OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpConstantTrue = 41, OpConstantFalse = 42, OpConstant = 43,
    OpConstantComposite = 44, OpConstantNull = 46, OpSpecConstantTrue = 48, OpSpecConstantFalse = 49, OpSpecConstant = 50,
    OpSpecConstantComposite = 51, OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61,
    OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpVectorExtractDynamic = 77,
    OpVectorInsertDynamic = 78, OpVectorShuffle = 79, OpCompositeConstruct = 80, OpCompositeExtract = 81, OpCompositeInsert = 82, OpCopyObject = 83,
    OpTranspose = 84, OpSampledImage = 86, OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88, OpImageSampleDrefImplicitLod = 89,
    OpImageSampleDrefExplicitLod = 90, OpImageFetch = 95, OpImageGather = 96, OpImageDrefGather = 97, OpImageRead = 98, OpImage = 100,
    OpImageQuerySizeLod = 103, OpImageQuerySize = 104, OpImageQueryLod = 105, OpImageQueryLevels = 106, OpImageQuerySamples = 107, OpConvertFToU = 109,
    OpConvertFToS = 110, OpConvertSToF = 111, OpConvertUToF = 112, OpUConvert = 113, OpSConvert = 114, OpFConvert = 115, OpBitcast = 124,
    OpSNegate = 126, OpFNegate = 127, OpIAdd = 128, OpFAdd = 129, OpISub = 130, OpFSub = 131, OpIMul = 132, OpFMul = 133, OpUDiv = 134, OpSDiv = 135,
    OpFDiv = 136, OpUMod = 137, OpSRem = 138, OpSMod = 139, OpFRem = 140, OpFMod = 141, OpVectorTimesScalar = 142, OpMatrixTimesScalar = 143,
    OpVectorTimesMatrix = 144, OpMatrixTimesVector = 145, OpMatrixTimesMatrix = 146, OpOuterProduct = 147, OpDot = 148, OpAny = 154, OpAll = 155,
    OpIsNan = 156, OpIsInf = 157, OpLogicalEqual = 164, OpLogicalNotEqual = 165, OpLogicalOr = 166, OpLogicalAnd = 167, OpLogicalNot = 168,
    OpSelect = 169, OpIEqual = 170, OpINotEqual = 171, OpUGreaterThan = 172, OpSGreaterThan = 173, OpUGreaterThanEqual = 174, OpSGreaterThanEqual = 175,
    OpULessThan = 176, OpSLessThan = 177, OpULessThanEqual = 178, OpSLessThanEqual = 179, OpFOrdEqual = 180, OpFUnordEqual = 181, OpFOrdNotEqual = 182,
    OpFUnordNotEqual = 183, OpFOrdLessThan = 184, OpFUnordLessThan = 185, OpFOrdGreaterThan = 186, OpFUnordGreaterThan = 187, OpFOrdLessThanEqual = 188,
    OpFUnordLessThanEqual = 189, OpFOrdGreaterThanEqual = 190, OpFUnordGreaterThanEqual = 191, OpShiftRightLogical = 194, OpShiftRightArithmetic = 195,
    OpShiftLeftLogical = 196, OpBitwiseOr = 197, OpBitwiseXor = 198, OpBitwiseAnd = 199, OpNot = 200, OpBitFieldSExtract = 202, OpBitFieldUExtract = 203,
    OpBitReverse = 204, OpBitCount = 205, OpDPdx = 207, OpFwidthCoarse = 215, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248,
    OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251, OpReturn = 253, OpReturnValue = 254, OpNoLine = 317, OpCopyLogical = 400,
};
constexpr uint32_t kDecorationArrayStride = 6, kDecorationBuiltIn = 11, kDecorationLocation = 30, kDecorationBinding = 33, kDecorationSet = 34,
                   kDecorationOffset = 35;
constexpr int32_t kBuiltInFragCoord = 15, kBuiltInFrontFacing = 17;
constexpr uint32_t kFragmentStage = 4;

uint32_t bits(float v) { return std::bit_cast<uint32_t>(v); }
float number(uint32_t v) { return std::bit_cast<float>(v); }

int32_t toInt(float v) { return v >= 2147483648.0f ? INT32_MAX : v <= -2147483648.0f ? INT32_MIN : std::isnan(v) ? 0 : static_cast<int32_t>(v); }
uint32_t toUint(float v) { return v >= 4294967296.0f ? UINT32_MAX : v > 0.0f ? static_cast<uint32_t>(v) : 0u; }

// Keeps what is not a number: a UV made of something unknown must not come out as a border of the clamp.
float clamped(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

}  // namespace

std::shared_ptr<const ShaderTrace> ShaderTrace::make(std::span<const uint32_t> spirv, std::string* error) {
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        return nullptr;
    };
    if (spirv.size() < 5 || spirv[0] != kMagic) return fail("not SPIR-V");
    const uint32_t bound = spirv[3];
    if (bound == 0 || bound > kMaxWords) return fail("a damaged shader");
    std::shared_ptr<ShaderTrace> t(new ShaderTrace);
    t->code_.assign(spirv.begin(), spirv.end());
    t->code_.resize(spirv.size() + 8, 0u);  // (operands of a cut-off instruction are still words of ours)
    t->types_.resize(bound);
    t->typeOf_.assign(bound, 0);
    t->place_.assign(bound, UINT32_MAX);
    t->labels_.assign(bound, 0);
    struct Decorations {
        int32_t location = -1, builtin = -1;
        uint32_t set = 0, binding = UINT32_MAX, stride = 0;
    };
    std::unordered_map<uint32_t, Decorations> decorations;
    std::unordered_map<uint64_t, uint32_t> memberOffsets;  // struct id, member
    size_t entries = 0;
    const std::vector<uint32_t>& code = t->code_;

    // a place for the value of a result: once, and of a type that is there (its size does not change later)
    bool damaged = false;
    const auto place = [&](uint32_t type, uint32_t id) {
        damaged |= id == 0 || t->place_[id] != UINT32_MAX || t->types_[type].kind == Type::None;
        t->typeOf_[id] = type;
        t->place_[id] = static_cast<uint32_t>(t->start_.size());
        t->start_.resize(t->start_.size() + std::max(t->types_[type].words, 1u), 0u);
        return t->place_[id];
    };
    for (size_t at = 5; at < spirv.size();) {
        const uint32_t op = code[at] & 0xFFFFu, count = code[at] >> 16;
        if (count == 0 || at + count > spirv.size()) return fail("a damaged shader");
        const uint32_t* w = &code[at];
        const auto id = [&](uint32_t k) { return k < count && w[k] < bound ? w[k] : 0u; };  // (0 is never an id)
        const auto newType = [&](Type::Kind kind, uint32_t words) -> Type& {
            Type& type = t->types_[id(1)];
            type.kind = kind;
            type.words = words;
            return type;
        };
        const auto literal = [&](uint32_t k) { return k < count ? w[k] : 0u; };
        // types are made of earlier ones (so none contains itself)
        if (op >= OpTypeVoid && op <= OpTypePointer && (id(1) == 0 || t->types_[id(1)].kind != Type::None)) return fail("a damaged shader");
        const auto known = [&](uint32_t k) { return t->types_[id(k)].kind != Type::None; };
        switch (op) {
            case OpExtInstImport: t->glsl_ = id(1); break;
            case OpEntryPoint:
                if (literal(1) == kFragmentStage && ++entries == 1) t->entry_ = id(2);
                break;
            case OpDecorate: {
                Decorations& d = decorations[literal(1)];
                switch (literal(2)) {
                    case kDecorationLocation: d.location = static_cast<int32_t>(literal(3)); break;
                    case kDecorationBuiltIn: d.builtin = static_cast<int32_t>(literal(3)); break;
                    case kDecorationSet: d.set = literal(3); break;
                    case kDecorationBinding: d.binding = literal(3); break;
                    case kDecorationArrayStride: d.stride = literal(3); break;
                    default: break;
                }
                break;
            }
            case OpMemberDecorate:
                if (literal(3) == kDecorationOffset) memberOffsets[(uint64_t{literal(1)} << 32) | literal(2)] = literal(4);
                break;
            case OpTypeVoid: newType(Type::Void, 0); break;
            case OpTypeBool: newType(Type::Bool, 1); break;
            case OpTypeInt:
                if (literal(2) != 32) return fail("numbers that are not 32 bits");
                newType(Type::Int, 1);
                break;
            case OpTypeFloat:
                if (literal(2) != 32) return fail("numbers that are not 32 bits");
                newType(Type::Float, 1);
                break;
            case OpTypeImage:
            case OpTypeSampler:
            case OpTypeSampledImage: newType(Type::Image, 1); break;
            case OpTypeVector:
            case OpTypeMatrix:
            case OpTypeArray: {
                if (!known(2)) return fail("a damaged shader");
                uint32_t n = literal(3);
                if (op == OpTypeArray) n = id(3) && t->place_[id(3)] < t->start_.size() ? t->start_[t->place_[id(3)]] : 0;
                const uint64_t words = uint64_t{t->types_[id(2)].words} * n;
                if (words > kMaxWords) return fail("arrays too large");
                Type& type = newType(op == OpTypeVector ? Type::Vector : op == OpTypeMatrix ? Type::Matrix : Type::Array, static_cast<uint32_t>(words));
                type.element = id(2);
                type.count = n;
                type.stride = decorations[id(1)].stride;
                break;
            }
            case OpTypeRuntimeArray: {
                if (!known(2)) return fail("a damaged shader");
                Type& type = newType(Type::RuntimeArray, 0);
                type.element = id(2);
                type.count = UINT32_MAX;
                type.stride = decorations[id(1)].stride;
                break;
            }
            case OpTypeStruct: {
                uint64_t words = 0;
                std::vector<uint32_t> members, offsets;
                for (uint32_t k = 2; k < count; ++k) {
                    if (!known(k)) return fail("a damaged shader");
                    members.push_back(id(k));
                    const auto offset = memberOffsets.find((uint64_t{w[1]} << 32) | (k - 2));
                    offsets.push_back(offset != memberOffsets.end() ? offset->second : 0u);
                    words += t->types_[id(k)].words;
                }
                if (words > kMaxWords) return fail("a structure too large");
                Type& type = newType(Type::Struct, static_cast<uint32_t>(words));
                type.members = std::move(members);
                type.offsets = std::move(offsets);
                break;
            }
            case OpTypePointer: newType(Type::Pointer, 2).element = id(3); break;
            case OpConstantTrue:
            case OpSpecConstantTrue: t->start_[place(id(1), id(2))] = 1; break;
            case OpConstantFalse:
            case OpSpecConstantFalse:
            case OpConstantNull:
            case OpUndef: place(id(1), id(2)); break;
            case OpConstant:
            case OpSpecConstant: t->start_[place(id(1), id(2))] = literal(3); break;
            case OpConstantComposite:
            case OpSpecConstantComposite: {
                uint32_t to = place(id(1), id(2));
                const uint32_t end = static_cast<uint32_t>(t->start_.size());
                for (uint32_t k = 3; k < count; ++k)
                    for (uint32_t i = 0; i < t->types_[t->typeOf_[id(k)]].words && to < end && t->place_[id(k)] != UINT32_MAX; ++i)
                        t->start_[to++] = t->start_[t->place_[id(k)] + i];
                break;
            }
            case OpVariable: {
                if (t->types_[id(1)].kind != Type::Pointer) return fail("a damaged shader");
                const uint32_t to = place(id(1), id(2)), type = t->types_[id(1)].element;
                const auto found = decorations.find(id(2));
                const Decorations d = found != decorations.end() ? found->second : Decorations{};
                if (t->types_[type].kind == Type::Image) {
                    t->start_[to] = kImages;
                    t->start_[to + 1] = (d.set << 16) | (d.binding & 0xFFFFu);
                } else if (d.binding != UINT32_MAX) {
                    t->start_[to] = d.set == 0 && d.binding == 0 ? kFrame : d.set == 0 && d.binding == 1 ? kMaterial : kZeros;
                } else {
                    t->start_[to + 1] = t->memory_;
                    if (d.location >= 0 || d.builtin >= 0) t->inputs_.push_back({t->memory_, t->types_[type].words, d.location, d.builtin});
                    t->memory_ += t->types_[type].words;
                    if (t->memory_ > kMaxWords) return fail("variables too large");
                }
                break;
            }
            case OpFunction:
                t->labels_[id(2)] = static_cast<uint32_t>(at);
                place(id(1), id(2));
                break;
            case OpLabel: t->labels_[id(1)] = static_cast<uint32_t>(at); break;
            // instructions without a result
            case OpStore:
            case OpNop:
            case OpLine:
            case OpNoLine:
            case OpFunctionEnd:
            case OpLoopMerge:
            case OpSelectionMerge:
            case OpBranch:
            case OpBranchConditional:
            case OpSwitch:
            case OpReturn:
            case OpReturnValue: break;
            default:
                // the others that matter have a type and a result; of the rest (names, capabilities, modes) the words are
                // no type and a result at once, and what is unknown stops a run that comes to it
                if (count >= 3 && id(1) && id(2) && t->types_[id(1)].kind != Type::None && t->types_[id(1)].kind != Type::Void &&
                    t->types_[id(2)].kind == Type::None && t->place_[id(2)] == UINT32_MAX && op >= OpExtInst)
                    place(id(1), id(2));
                else if (op == OpFunctionCall && id(2)) t->typeOf_[id(2)] = id(1);
                break;
        }
        if (damaged) return fail("a damaged shader");
        if (t->start_.size() > kMaxWords) return fail("too many values");
        at += count;
    }
    if (entries != 1 || !t->entry_ || !t->labels_[t->entry_]) return fail(entries > 1 ? "several fragment stages" : "no fragment stage");
    return t;
}

// One run of the shader.
class ShaderTrace::Run {
public:
    Run(const ShaderTrace& t, const ShaderTraceInput& in, uint32_t slots) : t_(t), in_(in), slots_(slots), values_(t.start_), memory_(t.memory_, 0u) {}

    bool go(float uv[2], uint32_t* slot);

private:
    // ---- values
    uint32_t typeId(uint32_t id) const { return id < t_.typeOf_.size() ? t_.typeOf_[id] : 0; }
    uint32_t words(uint32_t id) const { return t_.types_[typeId(id)].words; }
    uint32_t u(uint32_t id, uint32_t k = 0) const {
        const size_t at = id < t_.place_.size() ? size_t{t_.place_[id]} + k : SIZE_MAX;
        return at < values_.size() ? values_[at] : 0u;
    }
    float f(uint32_t id, uint32_t k = 0) const { return number(u(id, k)); }
    int32_t s(uint32_t id, uint32_t k = 0) const { return static_cast<int32_t>(u(id, k)); }
    void set(uint32_t id, uint32_t k, uint32_t v) {
        const size_t at = id < t_.place_.size() ? size_t{t_.place_[id]} + k : SIZE_MAX;
        if (at < values_.size()) values_[at] = v;
    }
    void set(uint32_t id, uint32_t k, float v) { set(id, k, bits(v)); }

    const Type& type(uint32_t id) const { return t_.types_[id < t_.types_.size() ? id : 0]; }
    std::span<const uint8_t> buffer(uint32_t space) const {
        return space == kFrame ? in_.frame : space == kMaterial ? in_.material : std::span<const uint8_t>{};
    }
    // A value of a buffer, laid out by its decorations.
    void read(uint32_t space, uint32_t offset, uint32_t of, uint32_t result, uint32_t& to) {
        const Type& ty = type(of);
        switch (ty.kind) {
            case Type::Struct:
                for (size_t i = 0; i < ty.members.size(); ++i) read(space, offset + ty.offsets[i], ty.members[i], result, to);
                break;
            case Type::Vector:
            case Type::Array:
                for (uint32_t i = 0; i < ty.count; ++i) read(space, offset + i * (ty.kind == Type::Vector ? 4u : ty.stride), ty.element, result, to);
                break;
            case Type::Matrix: failed_ = true; break;  // (the shader library keeps its matrices as columns)
            default: {
                const std::span<const uint8_t> bytes = buffer(space);
                uint32_t v = 0;
                if (size_t{offset} + 4 <= bytes.size()) std::copy_n(bytes.data() + offset, 4, reinterpret_cast<uint8_t*>(&v));
                set(result, to++, v);
                break;
            }
        }
    }
    void load(uint32_t result, uint32_t pointer) {
        const uint32_t space = u(pointer), offset = u(pointer, 1);
        if (space == kImages) {
            set(result, 0, offset);
        } else if (space == kVariables) {
            for (uint32_t k = 0; k < words(result); ++k) set(result, k, size_t{offset} + k < memory_.size() ? memory_[offset + k] : 0u);
        } else {
            uint32_t to = 0;
            read(space, offset, typeId(result), result, to);
        }
    }
    void store(uint32_t pointer, uint32_t value) {
        if (u(pointer) != kVariables) return;
        const uint32_t offset = u(pointer, 1);
        for (uint32_t k = 0; k < words(value) && size_t{offset} + k < memory_.size(); ++k) memory_[offset + k] = u(value, k);
    }
    void chain(const uint32_t* w, uint32_t count) {
        const uint32_t space = u(w[3]);
        uint32_t offset = u(w[3], 1);
        if (space == kImages) failed_ = true;  // (arrays of textures: not in the Compat tier)
        uint32_t at = type(typeId(w[3])).element;
        for (uint32_t k = 4; k < count; ++k) {
            const Type& ty = type(at);
            const uint32_t index = u(w[k]);
            if (ty.kind == Type::Struct) {
                if (index >= ty.members.size()) return void(failed_ = true);
                if (space == kVariables)
                    for (uint32_t i = 0; i < index; ++i) offset += type(ty.members[i]).words;
                else offset += ty.offsets[index];
                at = ty.members[index];
                continue;
            }
            if (ty.count == 0) return void(failed_ = true);
            const uint32_t i = std::min(index, ty.count - 1);
            offset += i * (space == kVariables ? type(ty.element).words : ty.kind == Type::Vector ? 4u : ty.stride);
            at = ty.element;
        }
        set(w[2], 0, space);
        set(w[2], 1, offset);
    }
    // The first word of a member of a composite, by constant indices; `at` becomes its type.
    uint32_t member(uint32_t& at, const uint32_t* indices, uint32_t count) {
        uint32_t offset = 0;
        for (uint32_t k = 0; k < count; ++k) {
            const Type& ty = type(at);
            if (ty.kind == Type::Struct && indices[k] < ty.members.size()) {
                for (uint32_t i = 0; i < indices[k]; ++i) offset += type(ty.members[i]).words;
                at = ty.members[indices[k]];
            } else if (ty.element && indices[k] < ty.count) {
                offset += indices[k] * type(ty.element).words;
                at = ty.element;
            } else {
                failed_ = true;
                return 0;
            }
        }
        return offset;
    }

    void fillInputs() {
        for (const Input& i : t_.inputs_) {
            for (uint32_t k = 0; k < std::min(i.words, 4u); ++k) {
                float v = 0.0f;
                if (i.location >= 0 && static_cast<size_t>(i.location) < ShaderTraceInput::kLocations) v = in_.varyings[static_cast<size_t>(i.location)][k];
                else if (i.builtin == kBuiltInFragCoord) v = in_.fragCoord[k];
                memory_[i.at + k] = i.builtin == kBuiltInFrontFacing ? (in_.frontFace ? 1u : 0u) : bits(v);
            }
        }
    }
    bool sample(const uint32_t* w, uint32_t op, float uv[2], uint32_t* slot);
    void extended(const uint32_t* w, uint32_t count);
    void enter(uint32_t label, uint32_t from);

    const ShaderTrace& t_;
    const ShaderTraceInput& in_;
    uint32_t slots_;
    std::vector<uint32_t> values_, memory_;
    std::vector<uint32_t> phis_;
    size_t at_ = 0;
    bool failed_ = false;
};

// Goes on at a block, coming from another: its phis take their values at once.
void ShaderTrace::Run::enter(uint32_t label, uint32_t from) {
    const size_t start = label < t_.labels_.size() ? t_.labels_[label] : 0;
    if (!start) return void(failed_ = true);
    at_ = start;
    phis_.clear();
    size_t next = start + (t_.code_[start] >> 16);
    const size_t first = next;
    const auto isPhi = [&](size_t i) { return i < t_.code_.size() && ((t_.code_[i] & 0xFFFFu) == OpPhi || (t_.code_[i] & 0xFFFFu) == OpLine); };
    for (; isPhi(next); next += t_.code_[next] >> 16) {
        const uint32_t* w = &t_.code_[next];
        if ((w[0] & 0xFFFFu) != OpPhi) continue;
        uint32_t value = 0;
        for (uint32_t k = 3; k + 1 < w[0] >> 16; k += 2)
            if (w[k + 1] == from) value = w[k];
        for (uint32_t k = 0; k < words(w[2]); ++k) phis_.push_back(u(value, k));
    }
    size_t taken = 0;
    for (size_t i = first; i < next; i += t_.code_[i] >> 16) {
        const uint32_t* w = &t_.code_[i];
        if ((w[0] & 0xFFFFu) != OpPhi) continue;
        for (uint32_t k = 0; k < words(w[2]); ++k) set(w[2], k, phis_[taken++]);
    }
    at_ = next;
}

// True when it is the sample asked for.
bool ShaderTrace::Run::sample(const uint32_t* w, uint32_t op, float uv[2], uint32_t* slot) {
    const uint32_t image = u(w[3]), set = image >> 16, binding = image & 0xFFFFu;
    if (set == 1 && binding < 32 && (slots_ >> binding & 1u) && op != OpImageFetch && op != OpImageRead) {
        uv[0] = f(w[4], 0);
        uv[1] = f(w[4], 1);
        if (slot) *slot = binding;
        return true;
    }
    // other textures of the material: what the caller takes for them; the renderer's own (shadows, the sky): not known
    const bool numbers = type(typeId(w[2])).kind == Type::Float || type(type(typeId(w[2])).element).kind == Type::Float;
    for (uint32_t k = 0; k < words(w[2]); ++k) {
        float v = std::numeric_limits<float>::quiet_NaN();
        if (set == 1) v = binding < in_.textures.size() ? in_.textures[binding][k & 3u] : 0.5f;
        this->set(w[2], k, numbers ? bits(v) : 0u);
    }
    return false;
}

// GLSL.std.450
void ShaderTrace::Run::extended(const uint32_t* w, uint32_t count) {
    if (w[3] != t_.glsl_ || count < 6) return void(failed_ = true);
    const uint32_t r = w[2], a = w[5], b = count > 6 ? w[6] : 0, c = count > 7 ? w[7] : 0, n = words(r);
    const auto each = [&](auto&& fn) {
        for (uint32_t k = 0; k < n; ++k) set(r, k, fn(k));
    };
    const auto dot = [&](uint32_t x, uint32_t y) {
        float sum = 0.0f;
        for (uint32_t k = 0; k < words(x); ++k) sum += f(x, k) * f(y, k);
        return sum;
    };
    constexpr float kPi = 3.14159265358979f;
    switch (w[4]) {
        case 1: each([&](uint32_t k) { return std::nearbyint(f(a, k)); }); break;  // Round (either way at .5)
        case 2: each([&](uint32_t k) { return std::nearbyint(f(a, k)); }); break;
        case 3: each([&](uint32_t k) { return std::trunc(f(a, k)); }); break;
        case 4: each([&](uint32_t k) { return std::fabs(f(a, k)); }); break;
        case 5: each([&](uint32_t k) { return s(a, k) < 0 ? 0u - u(a, k) : u(a, k); }); break;
        case 6: each([&](uint32_t k) { return f(a, k) > 0.0f ? 1.0f : f(a, k) < 0.0f ? -1.0f : f(a, k) == 0.0f ? 0.0f : f(a, k); }); break;
        case 7: each([&](uint32_t k) { return s(a, k) > 0 ? 1u : s(a, k) < 0 ? UINT32_MAX : 0u; }); break;
        case 8: each([&](uint32_t k) { return std::floor(f(a, k)); }); break;
        case 9: each([&](uint32_t k) { return std::ceil(f(a, k)); }); break;
        case 10: each([&](uint32_t k) { return f(a, k) - std::floor(f(a, k)); }); break;
        case 11: each([&](uint32_t k) { return f(a, k) * (kPi / 180.0f); }); break;
        case 12: each([&](uint32_t k) { return f(a, k) * (180.0f / kPi); }); break;
        case 13: each([&](uint32_t k) { return std::sin(f(a, k)); }); break;
        case 14: each([&](uint32_t k) { return std::cos(f(a, k)); }); break;
        case 15: each([&](uint32_t k) { return std::tan(f(a, k)); }); break;
        case 16: each([&](uint32_t k) { return std::asin(f(a, k)); }); break;
        case 17: each([&](uint32_t k) { return std::acos(f(a, k)); }); break;
        case 18: each([&](uint32_t k) { return std::atan(f(a, k)); }); break;
        case 19: each([&](uint32_t k) { return std::sinh(f(a, k)); }); break;
        case 20: each([&](uint32_t k) { return std::cosh(f(a, k)); }); break;
        case 21: each([&](uint32_t k) { return std::tanh(f(a, k)); }); break;
        case 22: each([&](uint32_t k) { return std::asinh(f(a, k)); }); break;
        case 23: each([&](uint32_t k) { return std::acosh(f(a, k)); }); break;
        case 24: each([&](uint32_t k) { return std::atanh(f(a, k)); }); break;
        case 25: each([&](uint32_t k) { return std::atan2(f(a, k), f(b, k)); }); break;
        case 26: each([&](uint32_t k) { return std::pow(f(a, k), f(b, k)); }); break;
        case 27: each([&](uint32_t k) { return std::exp(f(a, k)); }); break;
        case 28: each([&](uint32_t k) { return std::log(f(a, k)); }); break;
        case 29: each([&](uint32_t k) { return std::exp2(f(a, k)); }); break;
        case 30: each([&](uint32_t k) { return std::log2(f(a, k)); }); break;
        case 31: each([&](uint32_t k) { return std::sqrt(f(a, k)); }); break;
        case 32: each([&](uint32_t k) { return 1.0f / std::sqrt(f(a, k)); }); break;
        case 37:
        case 79: each([&](uint32_t k) { return std::fmin(f(a, k), f(b, k)); }); break;
        case 38: each([&](uint32_t k) { return std::min(u(a, k), u(b, k)); }); break;
        case 39: each([&](uint32_t k) { return s(a, k) < s(b, k) ? u(a, k) : u(b, k); }); break;
        case 40:
        case 80: each([&](uint32_t k) { return std::fmax(f(a, k), f(b, k)); }); break;
        case 41: each([&](uint32_t k) { return std::max(u(a, k), u(b, k)); }); break;
        case 42: each([&](uint32_t k) { return s(a, k) > s(b, k) ? u(a, k) : u(b, k); }); break;
        case 43:
        case 81: each([&](uint32_t k) { return clamped(f(a, k), f(b, k), f(c, k)); }); break;
        case 44: each([&](uint32_t k) { return std::min(std::max(u(a, k), u(b, k)), u(c, k)); }); break;
        case 45: each([&](uint32_t k) { return static_cast<uint32_t>(std::min(std::max(s(a, k), s(b, k)), s(c, k))); }); break;
        case 46: each([&](uint32_t k) { return f(a, k) * (1.0f - f(c, k)) + f(b, k) * f(c, k); }); break;
        case 48: each([&](uint32_t k) { return f(b, k) < f(a, k) ? 0.0f : 1.0f; }); break;
        case 49:
            each([&](uint32_t k) {
                const float x = clamped((f(c, k) - f(a, k)) / (f(b, k) - f(a, k)), 0.0f, 1.0f);
                return x * x * (3.0f - 2.0f * x);
            });
            break;
        case 50: each([&](uint32_t k) { return f(a, k) * f(b, k) + f(c, k); }); break;
        case 66: set(r, 0, std::sqrt(dot(a, a))); break;
        case 67: {
            float sum = 0.0f;
            for (uint32_t k = 0; k < words(a); ++k) sum += (f(a, k) - f(b, k)) * (f(a, k) - f(b, k));
            set(r, 0, std::sqrt(sum));
            break;
        }
        case 68: each([&](uint32_t k) { return f(a, (k + 1) % 3) * f(b, (k + 2) % 3) - f(a, (k + 2) % 3) * f(b, (k + 1) % 3); }); break;
        case 69: {
            const float length = std::sqrt(dot(a, a));
            each([&](uint32_t k) { return f(a, k) / length; });
            break;
        }
        case 70: {
            const bool front = dot(c, b) < 0.0f;
            each([&](uint32_t k) { return front ? f(a, k) : -f(a, k); });
            break;
        }
        case 71: {
            const float along = 2.0f * dot(b, a);
            each([&](uint32_t k) { return f(a, k) - along * f(b, k); });
            break;
        }
        case 72: {
            const float d = dot(b, a), eta = f(c), under = 1.0f - eta * eta * (1.0f - d * d);
            each([&](uint32_t k) { return under < 0.0f ? 0.0f : eta * f(a, k) - (eta * d + std::sqrt(under)) * f(b, k); });
            break;
        }
        default: failed_ = true; break;
    }
}

bool ShaderTrace::Run::go(float uv[2], uint32_t* slot) {
    fillInputs();
    struct Call {
        size_t back = 0;
        uint32_t result = 0, block = 0;
    };
    std::vector<Call> calls;
    const std::vector<uint32_t>& code = t_.code_;
    at_ = t_.labels_[t_.entry_];
    uint32_t block = 0;
    for (uint32_t steps = 0; steps < kMaxSteps && !failed_ && at_ < code.size(); ++steps) {
        const uint32_t* w = &code[at_];
        const uint32_t op = w[0] & 0xFFFFu, count = w[0] >> 16;
        at_ += count;
        const uint32_t r = count > 2 ? w[2] : 0, a = count > 3 ? w[3] : 0, b = count > 4 ? w[4] : 0, n = words(r);
        const auto each = [&](auto&& fn) {
            for (uint32_t k = 0; k < n; ++k) set(r, k, fn(k));
        };
        const auto test = [&](auto&& fn) {
            for (uint32_t k = 0; k < n; ++k) set(r, k, fn(k) ? 1u : 0u);
        };
        const auto unordered = [&](uint32_t k) { return std::isnan(f(a, k)) || std::isnan(f(b, k)); };
        switch (op) {
            case OpNop:
            case OpLine:
            case OpNoLine:
            case OpUndef:
            case OpFunction:
            case OpFunctionParameter:
            case OpLoopMerge:
            case OpSelectionMerge: break;
            case OpLabel: block = w[1]; break;
            case OpVariable:
                if (count > 4) store(r, b);
                break;
            case OpLoad: load(r, a); break;
            case OpStore: store(w[1], r); break;
            case OpAccessChain:
            case OpInBoundsAccessChain: chain(w, count); break;

            // ---- the way through the blocks
            case OpBranch:
                enter(w[1], block);
                block = w[1];
                break;
            case OpBranchConditional: {
                const uint32_t next = u(w[1]) ? w[2] : w[3];
                enter(next, block);
                block = next;
                break;
            }
            case OpSwitch: {
                uint32_t next = w[2];
                for (uint32_t k = 3; k + 1 < count; k += 2)
                    if (w[k] == u(w[1])) next = w[k + 1];
                enter(next, block);
                block = next;
                break;
            }
            case OpFunctionCall: {
                size_t in = a < t_.labels_.size() ? t_.labels_[a] : 0;
                if (!in || calls.size() > 64) return false;
                calls.push_back({at_, r, block});
                in += code[in] >> 16;
                for (uint32_t k = 4; k < count && in < code.size() && code[in] != 0; in += code[in] >> 16) {
                    if ((code[in] & 0xFFFFu) != OpFunctionParameter) continue;
                    for (uint32_t i = 0; i < words(code[in + 2]); ++i) set(code[in + 2], i, u(w[k], i));
                    ++k;
                }
                at_ = in;
                break;
            }
            case OpReturn:
            case OpReturnValue:
                if (calls.empty()) return false;  // the end: it sampled none
                if (op == OpReturnValue)
                    for (uint32_t k = 0; k < words(w[1]); ++k) set(calls.back().result, k, u(w[1], k));
                at_ = calls.back().back;
                block = calls.back().block;
                calls.pop_back();
                break;

            // ---- composites
            case OpVectorExtractDynamic: set(r, 0, u(a, std::min(u(b), std::max(words(a), 1u) - 1))); break;
            case OpVectorInsertDynamic:
                each([&](uint32_t k) { return k == u(w[5]) ? u(b) : u(a, k); });
                break;
            case OpVectorShuffle:
                for (uint32_t k = 0; k + 5 < count; ++k) {
                    const uint32_t from = w[5 + k], first = words(a);
                    set(r, k, from < first ? u(a, from) : u(b, from - first));
                }
                break;
            case OpCompositeConstruct: {
                uint32_t to = 0;
                for (uint32_t k = 3; k < count; ++k)
                    for (uint32_t i = 0; i < words(w[k]) && to < n; ++i) set(r, to++, u(w[k], i));
                break;
            }
            case OpCompositeExtract: {
                uint32_t at = typeId(a);
                const uint32_t offset = member(at, w + 4, count - 4);
                each([&](uint32_t k) { return u(a, offset + k); });
                break;
            }
            case OpCompositeInsert: {
                each([&](uint32_t k) { return u(b, k); });
                uint32_t at = typeId(r);
                const uint32_t offset = member(at, w + 5, count - 5);
                for (uint32_t k = 0; k < words(a); ++k) set(r, offset + k, u(a, k));
                break;
            }
            case OpBitcast:
            case OpCopyObject:
            case OpCopyLogical:
            case OpSampledImage:
            case OpImage:
            case OpUConvert:
            case OpSConvert:
            case OpFConvert: each([&](uint32_t k) { return u(a, k); }); break;

            // ---- textures
            case OpImageSampleImplicitLod:
            case OpImageSampleExplicitLod:
            case OpImageSampleDrefImplicitLod:
            case OpImageSampleDrefExplicitLod:
            case OpImageGather:
            case OpImageDrefGather:
            case OpImageFetch:
            case OpImageRead:
                if (sample(w, op, uv, slot)) return std::isfinite(uv[0]) && std::isfinite(uv[1]);
                break;
            case OpImageQuerySizeLod:
            case OpImageQuerySize:
            case OpImageQueryLevels:
            case OpImageQuerySamples: each([](uint32_t) { return 1u; }); break;
            case OpImageQueryLod: each([](uint32_t) { return 0.0f; }); break;

            // ---- numbers
            case OpConvertFToU: each([&](uint32_t k) { return toUint(f(a, k)); }); break;
            case OpConvertFToS: each([&](uint32_t k) { return static_cast<uint32_t>(toInt(f(a, k))); }); break;
            case OpConvertSToF: each([&](uint32_t k) { return static_cast<float>(s(a, k)); }); break;
            case OpConvertUToF: each([&](uint32_t k) { return static_cast<float>(u(a, k)); }); break;
            case OpSNegate: each([&](uint32_t k) { return 0u - u(a, k); }); break;
            case OpFNegate: each([&](uint32_t k) { return -f(a, k); }); break;
            case OpIAdd: each([&](uint32_t k) { return u(a, k) + u(b, k); }); break;
            case OpFAdd: each([&](uint32_t k) { return f(a, k) + f(b, k); }); break;
            case OpISub: each([&](uint32_t k) { return u(a, k) - u(b, k); }); break;
            case OpFSub: each([&](uint32_t k) { return f(a, k) - f(b, k); }); break;
            case OpIMul: each([&](uint32_t k) { return u(a, k) * u(b, k); }); break;
            case OpFMul: each([&](uint32_t k) { return f(a, k) * f(b, k); }); break;
            case OpUDiv: each([&](uint32_t k) { return u(b, k) ? u(a, k) / u(b, k) : 0u; }); break;
            case OpUMod: each([&](uint32_t k) { return u(b, k) ? u(a, k) % u(b, k) : 0u; }); break;
            case OpSDiv:
            case OpSRem:
            case OpSMod:
                each([&](uint32_t k) {
                    const int64_t x = s(a, k), y = s(b, k);
                    if (y == 0) return 0u;
                    const int64_t rest = x % y;
                    return static_cast<uint32_t>(op == OpSDiv ? x / y : op == OpSMod && rest != 0 && (rest < 0) != (y < 0) ? rest + y : rest);
                });
                break;
            case OpFDiv: each([&](uint32_t k) { return f(a, k) / f(b, k); }); break;
            case OpFRem: each([&](uint32_t k) { return std::fmod(f(a, k), f(b, k)); }); break;
            case OpFMod: each([&](uint32_t k) { return f(a, k) - f(b, k) * std::floor(f(a, k) / f(b, k)); }); break;
            case OpVectorTimesScalar:
            case OpMatrixTimesScalar: each([&](uint32_t k) { return f(a, k) * f(b); }); break;
            // (a matrix is its columns)
            case OpVectorTimesMatrix: {
                const uint32_t rows = words(a);
                each([&](uint32_t k) {
                    float sum = 0.0f;
                    for (uint32_t i = 0; i < rows; ++i) sum += f(a, i) * f(b, k * rows + i);
                    return sum;
                });
                break;
            }
            case OpMatrixTimesVector:
                each([&](uint32_t k) {
                    float sum = 0.0f;
                    for (uint32_t i = 0; i < words(b); ++i) sum += f(a, i * n + k) * f(b, i);
                    return sum;
                });
                break;
            case OpMatrixTimesMatrix: {
                const uint32_t columns = std::max(type(typeId(r)).count, 1u), rows = n / columns, inner = words(b) / columns;
                each([&](uint32_t k) {
                    float sum = 0.0f;
                    for (uint32_t i = 0; i < inner; ++i) sum += f(a, i * rows + k % std::max(rows, 1u)) * f(b, k / std::max(rows, 1u) * inner + i);
                    return sum;
                });
                break;
            }
            case OpOuterProduct: each([&](uint32_t k) { return f(a, k % std::max(words(a), 1u)) * f(b, k / std::max(words(a), 1u)); }); break;
            case OpTranspose: {
                const uint32_t columns = std::max(type(typeId(r)).count, 1u), rows = std::max(n / columns, 1u);
                each([&](uint32_t k) { return u(a, k % rows * columns + k / rows); });
                break;
            }
            case OpDot: {
                float sum = 0.0f;
                for (uint32_t k = 0; k < words(a); ++k) sum += f(a, k) * f(b, k);
                set(r, 0, sum);
                break;
            }
            case OpExtInst: extended(w, count); break;

            // ---- questions
            case OpAny:
            case OpAll: {
                uint32_t set1 = 0;
                for (uint32_t k = 0; k < words(a); ++k) set1 += u(a, k) ? 1u : 0u;
                set(r, 0, op == OpAny ? (set1 ? 1u : 0u) : (set1 == words(a) ? 1u : 0u));
                break;
            }
            case OpIsNan: test([&](uint32_t k) { return std::isnan(f(a, k)); }); break;
            case OpIsInf: test([&](uint32_t k) { return std::isinf(f(a, k)); }); break;
            case OpLogicalEqual:
            case OpIEqual: test([&](uint32_t k) { return u(a, k) == u(b, k); }); break;
            case OpLogicalNotEqual:
            case OpINotEqual: test([&](uint32_t k) { return u(a, k) != u(b, k); }); break;
            case OpLogicalOr: test([&](uint32_t k) { return (u(a, k) | u(b, k)) != 0; }); break;
            case OpLogicalAnd: test([&](uint32_t k) { return u(a, k) && u(b, k); }); break;
            case OpLogicalNot: test([&](uint32_t k) { return u(a, k) == 0; }); break;
            case OpSelect: {
                const bool one = words(a) == 1;
                each([&](uint32_t k) { return u(a, one ? 0 : k) ? u(b, k) : u(w[5], k); });
                break;
            }
            case OpUGreaterThan: test([&](uint32_t k) { return u(a, k) > u(b, k); }); break;
            case OpSGreaterThan: test([&](uint32_t k) { return s(a, k) > s(b, k); }); break;
            case OpUGreaterThanEqual: test([&](uint32_t k) { return u(a, k) >= u(b, k); }); break;
            case OpSGreaterThanEqual: test([&](uint32_t k) { return s(a, k) >= s(b, k); }); break;
            case OpULessThan: test([&](uint32_t k) { return u(a, k) < u(b, k); }); break;
            case OpSLessThan: test([&](uint32_t k) { return s(a, k) < s(b, k); }); break;
            case OpULessThanEqual: test([&](uint32_t k) { return u(a, k) <= u(b, k); }); break;
            case OpSLessThanEqual: test([&](uint32_t k) { return s(a, k) <= s(b, k); }); break;
            case OpFOrdEqual: test([&](uint32_t k) { return f(a, k) == f(b, k); }); break;
            case OpFUnordEqual: test([&](uint32_t k) { return unordered(k) || f(a, k) == f(b, k); }); break;
            case OpFOrdNotEqual: test([&](uint32_t k) { return !unordered(k) && f(a, k) != f(b, k); }); break;
            case OpFUnordNotEqual: test([&](uint32_t k) { return f(a, k) != f(b, k); }); break;
            case OpFOrdLessThan: test([&](uint32_t k) { return f(a, k) < f(b, k); }); break;
            case OpFUnordLessThan: test([&](uint32_t k) { return unordered(k) || f(a, k) < f(b, k); }); break;
            case OpFOrdGreaterThan: test([&](uint32_t k) { return f(a, k) > f(b, k); }); break;
            case OpFUnordGreaterThan: test([&](uint32_t k) { return unordered(k) || f(a, k) > f(b, k); }); break;
            case OpFOrdLessThanEqual: test([&](uint32_t k) { return f(a, k) <= f(b, k); }); break;
            case OpFUnordLessThanEqual: test([&](uint32_t k) { return unordered(k) || f(a, k) <= f(b, k); }); break;
            case OpFOrdGreaterThanEqual: test([&](uint32_t k) { return f(a, k) >= f(b, k); }); break;
            case OpFUnordGreaterThanEqual: test([&](uint32_t k) { return unordered(k) || f(a, k) >= f(b, k); }); break;

            // ---- bits
            case OpShiftRightLogical: each([&](uint32_t k) { return u(a, k) >> (u(b, k) & 31u); }); break;
            case OpShiftRightArithmetic: each([&](uint32_t k) { return static_cast<uint32_t>(s(a, k) >> (u(b, k) & 31u)); }); break;
            case OpShiftLeftLogical: each([&](uint32_t k) { return u(a, k) << (u(b, k) & 31u); }); break;
            case OpBitwiseOr: each([&](uint32_t k) { return u(a, k) | u(b, k); }); break;
            case OpBitwiseXor: each([&](uint32_t k) { return u(a, k) ^ u(b, k); }); break;
            case OpBitwiseAnd: each([&](uint32_t k) { return u(a, k) & u(b, k); }); break;
            case OpNot: each([&](uint32_t k) { return ~u(a, k); }); break;
            case OpBitFieldSExtract:
            case OpBitFieldUExtract: {
                const uint32_t offset = u(b) & 31u, size = std::min(u(w[5]), 32u - offset);
                each([&](uint32_t k) {
                    if (size == 0) return 0u;
                    const uint32_t up = u(a, k) << (32u - offset - size);
                    return op == OpBitFieldUExtract ? up >> (32u - size) : static_cast<uint32_t>(static_cast<int32_t>(up) >> (32u - size));
                });
                break;
            }
            case OpBitReverse:
                each([&](uint32_t k) {
                    uint32_t v = u(a, k), out = 0;
                    for (int i = 0; i < 32; ++i, v >>= 1) out = (out << 1) | (v & 1u);
                    return out;
                });
                break;
            case OpBitCount: each([&](uint32_t k) { return static_cast<uint32_t>(std::popcount(u(a, k))); }); break;

            default:
                if (op < OpDPdx || op > OpFwidthCoarse) return false;  // a discarded point, or an instruction not known here
                each([](uint32_t) { return 0.0f; });                   // (no neighbors: the slope is flat)
                break;
        }
    }
    return false;
}

bool ShaderTrace::sampledAt(uint32_t slots, const ShaderTraceInput& in, float uv[2], uint32_t* slot) const {
    float at[2] = {};
    if (!slots || !Run(*this, in, slots).go(at, slot)) return false;
    uv[0] = at[0];
    uv[1] = at[1];
    return true;
}

uint32_t texturesAtNamedLevels(std::span<const uint32_t> spirv) {
    constexpr uint32_t kMaterialSet = 1, kLodOperand = 2;
    std::unordered_map<uint32_t, uint32_t> sets, bindings, from;  // from: an image or a sampled image -> the variable it was loaded from
    uint32_t slots = 0;
    const auto named = [&](uint32_t image) {
        const auto it = from.find(image);
        if (it == from.end()) return;
        const auto set = sets.find(it->second), binding = bindings.find(it->second);
        if (set != sets.end() && set->second == kMaterialSet && binding != bindings.end() && binding->second < 32) slots |= 1u << binding->second;
    };
    for (size_t at = 5; at < spirv.size();) {
        const uint32_t* w = &spirv[at];
        const uint32_t op = w[0] & 0xFFFFu, count = w[0] >> 16;
        if (count == 0 || at + count > spirv.size()) break;
        switch (op) {
            case OpDecorate:
                if (count > 3 && w[2] == kDecorationSet) sets[w[1]] = w[3];
                if (count > 3 && w[2] == kDecorationBinding) bindings[w[1]] = w[3];
                break;
            case OpLoad:
                if (count > 3 && bindings.contains(w[3])) from[w[2]] = w[3];
                break;
            case OpImage:
            case OpSampledImage:
            case OpCopyObject:
                if (count > 3)
                    if (const auto it = from.find(w[3]); it != from.end()) from[w[2]] = uint32_t{it->second};
                break;
            case OpImageSampleExplicitLod:  // (with slopes instead of a level it asks as the hardware does)
                if (count > 5 && w[5] & kLodOperand) named(w[3]);
                break;
            case OpImageFetch:
            case OpImageQuerySizeLod:
            case OpImageQuerySize:
            case OpImageQueryLevels:
                if (count > 3) named(w[3]);
                break;
            default: break;
        }
        at += count;
    }
    return slots;
}

}  // namespace me
