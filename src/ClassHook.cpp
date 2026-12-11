#include "Core.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace oe {
namespace {

using Fields = std::array<std::string_view, 15>;

struct Hook {
    std::string_view entry;
    std::string_view method;
    Fields fields;
};

// Argument order is the image buffer, viewport, clip, camera, trig, plane
// heights, plane colors and stage. Both overlays use the same draw descriptor.
constexpr std::string_view Draw = "([III[I[IIIIIIIIIII)V";
constexpr Fields FieldTypes{"[I", "I", "I", "[I", "[I", "I", "I", "I", "I", "I", "S", "S", "I", "I", "I"};
constexpr Fields Oe1Late{"k", "a", "b", "", "", "aB", "aC", "aD", "ay", "az", "c", "d", "h", "g", "L"};
constexpr Fields Oe2Main{"m", "b", "c", "n", "o", "aE", "aF", "aG", "aI", "aJ", "c", "d", "R", "Q", "aw"};
constexpr Fields Oe2Shifted{"m", "a", "b", "n", "o", "aD", "aE", "aF", "aH", "aI", "c", "d", "Q", "P", "av"};

constexpr Hook Oe1O{"o.class", "h", {"k", "a", "b", "", "", "aD", "aE", "aF", "aA", "aB", "c", "d", "h", "g", "av"}};
constexpr Hook Oe1Q{"q.class", "j", Oe1Late};
constexpr Hook Oe1R{"r.class", "j", Oe1Late};
constexpr Hook Oe2K{"k.class", "j", Oe2Main};
constexpr Hook Oe2KShifted{"k.class", "j", Oe2Shifted};
constexpr Hook Oe2KShiftedArrays{"k.class", "j", {"n", "a", "b", "o", "p", "aD", "aE", "aF", "aH", "aI", "c", "d", "Q", "P", "av"}};
constexpr Hook Oe2O{"o.class", "i", Oe2Main};
constexpr Hook Oe2OShifted{"o.class", "j", Oe2Shifted};

struct Profile {
    Game game;
    std::string_view digest;
    const Hook& hook;
};

// These hashes identify the exact renderers verified for each injection site.
constexpr Profile Profiles[]{
    {Game::OE1, "5b547165f31fdb8c071e0496bafd52d6c943abcd23c1ce79bda8dbfcb31f18c6", Oe1O},
    {Game::OE1, "ebf4b358b106f3dfbac0d3135bc561fbd3bb8823c1309c4a5e707aa9be1ea846", Oe1Q},
    {Game::OE1, "018cf09fe95a61f1f0d6e3fd72cccdfc38d05e418115f9c7118f477e25b7675e", Oe1Q},
    {Game::OE1, "8c610f4a69703f82b73d23e7b44f4983628eb10eab8a4e8b4a872a91dbe01c61", Oe1Q},
    {Game::OE1, "f3f377924b882e5543ca4b2690a9d44f3f5ea2e77820a554dd0c8aa981ba2f67", Oe1Q},
    {Game::OE1, "f76e3adf4f7b366a5b92081a545d3e1b930d635c5a4cd3e70f1d157cc3db91c8", Oe1R},
    {Game::OE1, "9e3cbc04491769be20cce41e88f28c2c16fb1d2c346c43be6046366729edb127", Oe1R},
    {Game::OE1, "744d51819dd194db622d7fed106045f171b90d85af8456b1dad50fa73e94f0c8", Oe1R},
    {Game::OE1, "bbab481c8cdd49691ca3ea3a0a7d5620c69a0de47f4ec77c6b232f2afc838a65", Oe1R},
    {Game::OE1, "a5675982c83216dc023ee73ebb43c5b1c8425d951434b4313d67175d993d06d9", Oe1R},
    {Game::OE1, "4e774fa4fdeb118a17ce06b1746de789f61aac75fbd03d76acad50e981508e07", Oe1R},
    {Game::OE2, "3a87cc8f56dda4b70d5b9d0405c23bd918ac072eb25d1e2f9d7b8fb713954d07", Oe2K},
    {Game::OE2, "1a05b3774c6f4d7def6d095102b1a9c4ca7bdce789b51f1b9e84a26d43a6a930", Oe2K},
    {Game::OE2, "5990fd85c51ebe667b2405e7bf8912be440de4b3fdf2b30706f6723783d4789a", Oe2K},
    {Game::OE2, "af5d810735313e65ba0c573c76f6b713054e106c6b97a509ea50d86f4bc97f57", Oe2K},
    {Game::OE2, "639a116d0b27008bb130ddcadc4f4d9d782feb829b610bf87460dfd1954b5cac", Oe2KShifted},
    {Game::OE2, "caee3e82d8a6608fec2969c2a83895bd0c8c6d52648336e8f8e9ff731a569d99", Oe2KShifted},
    {Game::OE2, "d73f133bdd035373c0386087a0e34c652149fd5e5fa5406b4dfe671abbf4f412", Oe2KShiftedArrays},
    {Game::OE2, "30e3c3534a6cf8bb5687d9c882baeee7e8474ed02ba1a641f6b1107ebf4bdb54", Oe2O},
    {Game::OE2, "505c63f3fbaf22e261af067aa7bd3f701b94cc4ab997f5e334d5ea6ca6b9ef65", Oe2OShifted},
};

void CheckHashStatus(NTSTATUS status) {
    if (status < 0) {
        throw std::runtime_error("Failed to check the renderer's SHA-256 fingerprint.");
    }
}

std::string HashClass(const Bytes& data) {
    struct Algorithm {
        BCRYPT_ALG_HANDLE handle = nullptr;
        ~Algorithm() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); }
    } algorithm;
    CheckHashStatus(BCryptOpenAlgorithmProvider(&algorithm.handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0));

    ULONG contextSize = 0;
    ULONG sizeWritten = 0;
    CheckHashStatus(BCryptGetProperty(algorithm.handle, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&contextSize), sizeof(contextSize), &sizeWritten, 0));
    Bytes context(contextSize);
    struct Hash {
        BCRYPT_HASH_HANDLE handle = nullptr;
        ~Hash() { if (handle) BCryptDestroyHash(handle); }
    } hash;
    CheckHashStatus(BCryptCreateHash(algorithm.handle, &hash.handle, context.data(), contextSize, nullptr, 0, 0));
    CheckHashStatus(BCryptHashData(hash.handle, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), 0));
    std::array<UCHAR, 32> digest{};
    CheckHashStatus(BCryptFinishHash(hash.handle, digest.data(), static_cast<ULONG>(digest.size()), 0));

    constexpr char hex[] = "0123456789abcdef";
    std::string text;
    text.reserve(digest.size() * 2);
    for (UCHAR byte : digest) {
        text.push_back(hex[byte >> 4]);
        text.push_back(hex[byte & 15]);
    }
    return text;
}

const Hook* FindProfile(Game game, const Bytes& data) {
    if (data.size() < 10 || data.size() > 64 * 1024) return nullptr;
    const auto digest = HashClass(data);
    for (const auto& profile : Profiles) {
        if (profile.game == game && profile.digest == digest) return &profile.hook;
    }
    return nullptr;
}

std::size_t EndOf(const Bytes& data, std::size_t offset, std::size_t length) {
    if (offset > data.size() || length > data.size() - offset) {
        throw std::runtime_error("Truncated Java class.");
    }
    return offset + length;
}

std::uint16_t U2(const Bytes& data, std::size_t offset) {
    EndOf(data, offset, 2);
    return static_cast<std::uint16_t>((data[offset] << 8) | data[offset + 1]);
}

std::uint32_t U4(const Bytes& data, std::size_t offset) {
    return (static_cast<std::uint32_t>(U2(data, offset)) << 16) | U2(data, offset + 2);
}

void PutU2(Bytes& data, std::uint16_t value) {
    data.push_back(static_cast<std::uint8_t>(value >> 8));
    data.push_back(static_cast<std::uint8_t>(value));
}

void PutU4(Bytes& data, std::uint32_t value) {
    PutU2(data, static_cast<std::uint16_t>(value >> 16));
    PutU2(data, static_cast<std::uint16_t>(value));
}

void Append(Bytes& target, const Bytes& source, std::size_t start, std::size_t end) {
    target.insert(target.end(), source.begin() + static_cast<std::ptrdiff_t>(start),
        source.begin() + static_cast<std::ptrdiff_t>(end));
}

struct Attribute {
    std::size_t start;
    std::size_t body;
    std::size_t end;
};

class ClassFile {
public:
    explicit ClassFile(const Bytes& data) : data_(data) {
        constexpr std::array<std::uint8_t, 8> version{0xca, 0xfe, 0xba, 0xbe, 0, 3, 0, 45};
        if (data.size() < 10 || !std::equal(version.begin(), version.end(), data.begin())) {
            throw std::runtime_error("Expected a Java 1.1 class file (45.3).");
        }

        const auto count = U2(data, 8);
        pool_.resize(count);
        std::size_t offset = 10;
        for (std::size_t index = 1; index < count; ++index) {
            const auto start = offset;
            offset = EndOf(data, offset, 1);
            const auto tag = data[start];
            switch (tag) {
                case 1: offset = EndOf(data, offset, 2 + U2(data, offset)); break;
                case 7: case 8: offset = EndOf(data, offset, 2); break;
                case 3: case 4: case 9: case 10: case 11: case 12:
                    offset = EndOf(data, offset, 4); break;
                case 5: case 6: offset = EndOf(data, offset, 8); break;
                default: throw std::runtime_error("Unsupported Java class constant.");
            }
            Append(pool_[index], data, start, offset);
            indexes_[pool_[index]] = static_cast<std::uint16_t>(index);
            if (tag == 5 || tag == 6) ++index;
        }
        poolEnd_ = offset;
        const auto& classInfo = Constant(U2(data, offset + 2), 7);
        name_ = Utf8(U2(classInfo, 1));
    }

    std::string_view Name() const { return name_; }

    Bytes Insert(const Hook& hook, Game game) {
        const auto code = Background(hook.method);
        const auto start = EndOf(data_, code.body, 8);
        const auto length = U4(data_, code.body + 4);
        const auto end = EndOf(data_, start, length);
        if (length == 0 || data_[end - 1] != 0xb1 || EndOf(data_, end, 2) > code.end || U2(data_, end) != 0) {
            throw std::runtime_error("Unexpected bytecode in the renderer's background method.");
        }

        Bytes instructions;
        for (std::size_t i = 0; i < hook.fields.size(); ++i) {
            const auto field = hook.fields[i];
            if (field.empty()) {
                instructions.push_back(0x01); // aconst_null: OE1 paints the full viewport.
                continue;
            }
            const bool planeColorArray = game == Game::OE1 && (i == 12 || i == 13);
            instructions.push_back(0xb2); // getstatic
            PutU2(instructions, Reference(9, name_, field, planeColorArray ? "[I" : FieldTypes[i]));
            if (planeColorArray) {
                instructions.push_back(0x03); // iconst_0
                instructions.push_back(0x2e); // iaload
            }
        }
        instructions.push_back(0xb8); // invokestatic
        PutU2(instructions, Reference(10, "OeTexturedFlats", "draw", Draw));

        Bytes patched;
        patched.reserve(data_.size() + additions_.size() + instructions.size());
        Append(patched, data_, 0, 8);
        PutU2(patched, static_cast<std::uint16_t>(pool_.size()));
        Append(patched, data_, 10, poolEnd_);
        Append(patched, additions_, 0, additions_.size());
        Append(patched, data_, poolEnd_, code.start + 2);
        PutU4(patched, static_cast<std::uint32_t>(code.end - code.body + instructions.size()));
        PutU2(patched, (std::max)(U2(data_, code.body), static_cast<std::uint16_t>(FieldTypes.size())));
        PutU2(patched, U2(data_, code.body + 2));
        PutU4(patched, length + static_cast<std::uint32_t>(instructions.size()));
        // Extending the final return keeps all old branch targets and CLDC StackMap offsets.
        Append(patched, data_, start, end - 1);
        Append(patched, instructions, 0, instructions.size());
        Append(patched, data_, end - 1, data_.size());
        return patched;
    }

private:
    const Bytes& Constant(std::uint16_t index, std::uint8_t tag) const {
        if (index >= pool_.size() || pool_[index].empty() || pool_[index][0] != tag) {
            throw std::runtime_error("Invalid Java constant pool reference.");
        }
        return pool_[index];
    }

    std::string_view Utf8(std::uint16_t index) const {
        const auto& record = Constant(index, 1);
        return {reinterpret_cast<const char*>(record.data() + 3), record.size() - 3};
    }

    std::uint16_t Add(Bytes record) {
        const auto existing = indexes_.find(record);
        if (existing != indexes_.end()) return existing->second;
        if (pool_.size() >= (std::numeric_limits<std::uint16_t>::max)()) {
            throw std::runtime_error("Java constant pool is full.");
        }
        const auto index = static_cast<std::uint16_t>(pool_.size());
        indexes_.emplace(record, index);
        Append(additions_, record, 0, record.size());
        pool_.push_back(std::move(record));
        return index;
    }

    std::uint16_t AddUtf8(std::string_view text) {
        Bytes record{1};
        PutU2(record, static_cast<std::uint16_t>(text.size()));
        record.insert(record.end(), text.begin(), text.end());
        return Add(std::move(record));
    }

    std::uint16_t AddReference(std::uint8_t tag, std::initializer_list<std::uint16_t> indices) {
        Bytes record{tag};
        for (const auto index : indices) PutU2(record, index);
        return Add(std::move(record));
    }

    std::uint16_t Reference(std::uint8_t tag, std::string_view owner, std::string_view field, std::string_view descriptor) {
        const auto classIndex = AddReference(7, {AddUtf8(owner)});
        const auto memberIndex = AddReference(12, {AddUtf8(field), AddUtf8(descriptor)});
        return AddReference(tag, {classIndex, memberIndex});
    }

    Attribute Background(std::string_view method) const {
        auto offset = poolEnd_ + 8 + 2 * static_cast<std::size_t>(U2(data_, poolEnd_ + 6));
        for (bool readingMethods : {false, true}) {
            const auto members = U2(data_, offset);
            offset += 2;
            for (std::uint16_t i = 0; i < members; ++i) {
                const bool matches = readingMethods && (U2(data_, offset) & 0x000a) == 0x000a
                    && Utf8(U2(data_, offset + 2)) == method && Utf8(U2(data_, offset + 4)) == "()V";
                const auto attributes = U2(data_, offset + 6);
                offset += 8;
                for (std::uint16_t j = 0; j < attributes; ++j) {
                    const auto body = EndOf(data_, offset, 6);
                    const auto end = EndOf(data_, body, U4(data_, offset + 2));
                    if (matches && Utf8(U2(data_, offset)) == "Code") return {offset, body, end};
                    offset = end;
                }
            }
        }
        throw std::runtime_error("Missing the background method body in the Java renderer.");
    }

    const Bytes& data_;
    std::vector<Bytes> pool_;
    std::map<Bytes, std::uint16_t> indexes_;
    Bytes additions_;
    std::size_t poolEnd_ = 0;
    std::string name_;
};

} // namespace

std::string FindRenderer(Game game, const std::map<std::string, Bytes>& entries) {
    std::string match;
    for (const auto* name : {"k.class", "o.class", "q.class", "r.class"}) {
        const auto entry = entries.find(name);
        if (entry == entries.end()) continue;
        const auto* hook = FindProfile(game, entry->second);
        if (hook && hook->entry == name) {
            if (!match.empty()) {
                throw std::runtime_error("The JAR has more than one supported renderer.");
            }
            match = name;
        }
    }
    if (match.empty()) throw std::runtime_error("No supported renderer class was found in the JAR.");
    return match;
}

Bytes PatchRenderer(Game game, const Bytes& original) {
    const auto* hook = FindProfile(game, original);
    if (!hook) throw std::runtime_error("This renderer class is not supported.");
    ClassFile classFile(original);
    if (classFile.Name() != hook->entry.substr(0, hook->entry.size() - 6)) {
        throw std::runtime_error("Invalid name of the renderer class.");
    }
    return classFile.Insert(*hook, game);
}

} // namespace oe
