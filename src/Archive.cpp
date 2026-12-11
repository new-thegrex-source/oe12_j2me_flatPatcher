#include "Core.h"

#define MINIZ_NO_STDIO
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_MALLOC
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4334)
#endif
#include <miniz.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>

namespace oe {
namespace {

constexpr std::uint32_t LocalMagic = 0x04034b50;
constexpr std::uint32_t CentralMagic = 0x02014b50;
constexpr std::uint32_t EndMagic = 0x06054b50;
constexpr std::uint32_t DescriptorMagic = 0x08074b50;
constexpr std::size_t LocalSize = 30;
constexpr std::size_t CentralSize = 46;
constexpr std::size_t EndSize = 22;
constexpr std::uint16_t Stored = 0;
constexpr std::uint16_t Deflated = 8;
constexpr std::uint16_t DescriptorFlag = 8;
constexpr std::uint16_t SupportedFlags = 0x080e;
constexpr std::size_t ExpandedLimit = 64 * 1024 * 1024;
constexpr std::string_view OverlayName = "OeTexturedFlats.class";
constexpr std::string_view PlanesName = "oe-flats.bin";

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void RequireRange(std::size_t start, std::size_t size, std::size_t end) {
    Require(start <= end && size <= end - start, "Truncated ZIP or gzip data.");
}

std::uint16_t U16(const Bytes& data, std::size_t start) {
    return std::uint16_t(data[start]) | (std::uint16_t(data[start + 1]) << 8);
}

std::uint32_t U32(const Bytes& data, std::size_t start) {
    return U16(data, start) | (std::uint32_t(U16(data, start + 2)) << 16);
}

void Append16(Bytes& data, std::uint16_t value) {
    data.push_back(static_cast<std::uint8_t>(value));
    data.push_back(static_cast<std::uint8_t>(value >> 8));
}

void Append32(Bytes& data, std::uint32_t value) {
    Append16(data, static_cast<std::uint16_t>(value));
    Append16(data, static_cast<std::uint16_t>(value >> 16));
}

void Write32(Bytes& data, std::size_t start, std::uint32_t value) {
    for (unsigned byte = 0; byte != 4; ++byte) {
        data[start + byte] = static_cast<std::uint8_t>(value >> (byte * 8));
    }
}

std::uint32_t Zip32(std::size_t value) {
    Require(value < (std::numeric_limits<std::uint32_t>::max)(), "The JAR exceeds ZIP32 limits.");
    return static_cast<std::uint32_t>(value);
}

void AppendRange(Bytes& output, const Bytes& source, std::size_t start, std::size_t end) {
    output.insert(output.end(), source.begin() + start, source.begin() + end);
}

std::uint32_t Crc(const std::uint8_t* data, std::size_t size) {
    return static_cast<std::uint32_t>(mz_crc32(MZ_CRC32_INIT, data, size));
}

struct Sizes {
    std::uint32_t crc;
    std::uint32_t packed;
    std::uint32_t unpacked;

    std::array<std::uint32_t, 3> Fields() const { return {crc, packed, unpacked}; }
};

struct Entry {
    std::string name;
    std::size_t central;
    std::size_t centralEnd;
    std::size_t local;
    std::size_t localEnd = 0;
    std::size_t data = 0;
    std::size_t descriptor = 0;
    std::uint16_t flags;
    std::uint16_t method;
    Sizes sizes;
};

struct Directory {
    std::size_t start;
    std::size_t end;
    std::vector<Entry> entries;
    std::vector<std::size_t> physical;
};

std::size_t FindEnd(const Bytes& source) {
    Require(source.size() >= EndSize, "The file is not a ZIP archive.");
    const auto last = source.size() - EndSize;
    const auto first = last > 65535 ? last - 65535 : 0;
    for (auto position = last;; --position) {
        if (U32(source, position) == EndMagic && U16(source, position + 20) == last - position) {
            const auto directory = U32(source, position + 16);
            if (directory <= position && U32(source, position + 12) == position - directory) {
                return position;
            }
        }
        if (position == first) break;
    }
    throw std::runtime_error("Missing or unsupported ZIP directory.");
}

bool MatchSizes(const Bytes& archive, std::size_t pos, const Sizes& sizes) {
    return U32(archive, pos) == sizes.crc && U32(archive, pos + 4) == sizes.packed &&
           U32(archive, pos + 8) == sizes.unpacked;
}

void ReadLocal(Entry& entry, const Bytes& archive) {
    const auto offset = entry.local;
    RequireRange(offset, LocalSize, entry.localEnd);
    Require(U32(archive, offset) == LocalMagic && U16(archive, offset + 6) == entry.flags &&
            U16(archive, offset + 8) == entry.method, "Unexpected local ZIP record.");
    const auto nameSize = U16(archive, offset + 26);
    const auto dataOffset = offset + LocalSize;
    const auto metadata = std::size_t(nameSize) + U16(archive, offset + 28);
    RequireRange(dataOffset, metadata, entry.localEnd);
    const std::string_view name(reinterpret_cast<const char*>(archive.data() + dataOffset), nameSize);
    Require(name == entry.name, "Mismatched ZIP entry names.");
    entry.data = dataOffset + metadata;
    RequireRange(entry.data, entry.sizes.packed, entry.localEnd);
    if (!(entry.flags & DescriptorFlag)) {
        Require(MatchSizes(archive, offset + 14, entry.sizes), "Mismatched ZIP entry sizes.");
        return;
    }
    const auto fields = entry.sizes.Fields();
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto value = U32(archive, offset + 14 + i * 4);
        Require(!value || value == fields[i], "Invalid local ZIP sizes.");
    }
    auto descriptor = entry.data + entry.sizes.packed;
    RequireRange(descriptor, 12, entry.localEnd);
    if (entry.localEnd - descriptor >= 16 && U32(archive, descriptor) == DescriptorMagic &&
        MatchSizes(archive, descriptor + 4, entry.sizes)) {
        descriptor += 4;
    }
    Require(MatchSizes(archive, descriptor, entry.sizes), "Invalid ZIP data descriptor.");
    entry.descriptor = descriptor;
}

Directory ReadDirectory(const Bytes& archive) {
    const auto end = FindEnd(archive);
    const auto start = U32(archive, end + 16);
    const auto count = U16(archive, end + 10);
    Require(U16(archive, end + 4) == 0 && U16(archive, end + 6) == 0 &&
            U16(archive, end + 8) == count && count != 65535,
            "The JAR must be a standard single-volume ZIP32 archive.");
    Require(count <= (end - start) / CentralSize, "Invalid ZIP entry count.");
    Directory result{start, end, {}, {}};
    result.entries.reserve(count);
    result.physical.reserve(count);
    std::set<std::string> names;
    std::size_t total = 0;
    std::size_t position = start;
    for (unsigned i = 0; i < count; ++i) {
        RequireRange(position, CentralSize, end);
        Require(U32(archive, position) == CentralMagic && U16(archive, position + 34) == 0,
                "Invalid ZIP directory entry.");
        const auto nameSize = U16(archive, position + 28);
        const auto metadata = std::size_t(nameSize) + U16(archive, position + 30) +
                              U16(archive, position + 32);
        const auto headerEnd = position + CentralSize;
        RequireRange(headerEnd, metadata, end);
        std::string name(reinterpret_cast<const char*>(archive.data() + headerEnd), nameSize);
        Require(!name.empty() && name.find('\0') == name.npos && names.insert(name).second,
                "Invalid or duplicate ZIP entry name.");
        const auto flags = U16(archive, position + 8);
        const auto method = U16(archive, position + 10);
        Require(!(flags & ~SupportedFlags) && (method == Stored || method == Deflated),
                "Unsupported ZIP compression or encryption.");
        const Sizes sizes{U32(archive, position + 16), U32(archive, position + 20),
                          U32(archive, position + 24)};
        Require(sizes.unpacked <= ExpandedLimit - total, "The decompressed JAR exceeds 64 MiB.");
        total += sizes.unpacked;
        result.physical.push_back(result.entries.size());
        result.entries.push_back({std::move(name), position, headerEnd + metadata,
                                  U32(archive, position + 42), 0, 0, 0, flags, method, sizes});
        position = headerEnd + metadata;
    }
    Require(position == end, "Invalid ZIP directory length.");
    std::sort(result.physical.begin(), result.physical.end(), [&](std::size_t a, std::size_t b) {
        return result.entries[a].local < result.entries[b].local;
    });
    for (std::size_t i = 0; i < result.physical.size(); ++i) {
        auto& entry = result.entries[result.physical[i]];
        entry.localEnd = i + 1 < result.physical.size() ? result.entries[result.physical[i + 1]].local : start;
        Require(entry.local < entry.localEnd && entry.localEnd <= start, "Overlapping ZIP entries.");
        ReadLocal(entry, archive);
    }
    return result;
}

Bytes DecodeEntry(const Bytes& archive, const Entry& entry) {
    const auto* source = archive.data() + entry.data;
    const auto& sizes = entry.sizes;
    Bytes output;
    if (entry.method == Stored) {
        Require(sizes.packed == sizes.unpacked, "Invalid stored ZIP entry size.");
        output.assign(source, source + sizes.packed);
    } else {
        output.resize((std::max)(std::size_t{1}, std::size_t(sizes.unpacked)));
        std::size_t input = sizes.packed;
        std::size_t written = sizes.unpacked;
        tinfl_decompressor inflater;
        tinfl_init(&inflater);
        const auto status = tinfl_decompress(&inflater, source, &input, output.data(),
                                             output.data(), &written, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        Require(status == TINFL_STATUS_DONE && written == sizes.unpacked && input == sizes.packed,
                "Invalid deflated ZIP entry.");
        output.resize(written);
    }
    Require(Crc(output.data(), output.size()) == sizes.crc, "Invalid ZIP entry CRC.");
    return output;
}

mz_bool PutDeflate(const void* data, int length, void* context) {
    auto& output = *static_cast<Bytes*>(context);
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    output.insert(output.end(), bytes, bytes + length);
    return MZ_TRUE;
}

Bytes Deflate(const Bytes& data, std::uint16_t flags) {
    constexpr int levels[]{6, 9, 3, 1};
    const auto compression = tdefl_create_comp_flags_from_zip_params(levels[(flags >> 1) & 3], -15, 0);
    Bytes output;
    auto compressor = std::make_unique<tdefl_compressor>();
    Require(tdefl_init(compressor.get(), PutDeflate, &output, compression) == TDEFL_STATUS_OKAY &&
            tdefl_compress_buffer(compressor.get(), data.data(), data.size(), TDEFL_FINISH) == TDEFL_STATUS_DONE,
            "Cannot compress the JAR overlay.");
    return output;
}

bool SignatureFile(std::string name) {
    for (auto& ch : name) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    if (name.compare(0, 9, "META-INF/") || name.find('/', 9) != name.npos) return false;
    if (!name.compare(9, 4, "SIG-")) return true;
    const auto dot = name.rfind('.');
    if (dot == name.npos) return false;
    const auto ext = name.substr(dot);
    return ext == ".SF" || ext == ".RSA" || ext == ".DSA" || ext == ".EC";
}

void AddEntry(Bytes& output, Bytes& directory, const Bytes& content, std::string_view name,
              std::uint16_t time, std::uint16_t date) {
    auto packed = Deflate(content, 0);
    const auto method = packed.size() < content.size() ? Deflated : Stored;
    const std::uint16_t version = method == Stored ? 10 : 20;
    const auto& payload = method == Stored ? content : packed;
    const auto offset = Zip32(output.size());
    Bytes fields;
    Append16(fields, version);
    Append16(fields, 0);
    Append16(fields, method);
    Append16(fields, time);
    Append16(fields, date);
    Append32(fields, Crc(content.data(), content.size()));
    Append32(fields, Zip32(payload.size()));
    Append32(fields, Zip32(content.size()));
    Append16(fields, static_cast<std::uint16_t>(name.size()));
    Append16(fields, 0);
    Append32(output, LocalMagic);
    AppendRange(output, fields, 0, fields.size());
    output.insert(output.end(), name.begin(), name.end());
    AppendRange(output, payload, 0, payload.size());

    Append32(directory, CentralMagic);
    Append16(directory, 20);
    AppendRange(directory, fields, 0, fields.size());
    Append16(directory, 0);
    Append16(directory, 0);
    Append16(directory, 0);
    Append32(directory, 0);
    Append32(directory, offset);
    directory.insert(directory.end(), name.begin(), name.end());
}

void InflateMember(const Bytes& gzip, std::size_t& position, Bytes& output, std::size_t limit) {
    tinfl_decompressor inflater;
    tinfl_init(&inflater);
    const auto memberStart = output.size();
    std::uint8_t emptyOutput = 0;
    for (;;) {
        const auto writtenBefore = output.size();
        auto written = (std::min)(limit - writtenBefore, std::size_t{32768});
        output.resize(writtenBefore + written);
        auto* destination = output.empty() ? &emptyOutput : output.data();
        auto input = gzip.size() - position;
        const auto status = tinfl_decompress(&inflater, gzip.data() + position, &input,
                destination + memberStart, destination + writtenBefore,
                &written, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        Require(status == TINFL_STATUS_DONE || status == TINFL_STATUS_HAS_MORE_OUTPUT, "Invalid gzip stream.");
        position += input;
        output.resize(writtenBefore + written);
        if (status == TINFL_STATUS_DONE) return;
        Require(output.size() < limit, "The decompressed resource exceeds its size limit.");
    }
}

void SkipGzipString(const Bytes& gzip, std::size_t& position) {
    const auto zero = std::find(gzip.begin() + position, gzip.end(), 0);
    Require(zero != gzip.end(), "Invalid gzip header.");
    position = static_cast<std::size_t>(zero - gzip.begin()) + 1;
}

} // namespace

std::map<std::string, Bytes> ReadArchive(const Bytes& data) {
    auto directory = ReadDirectory(data);
    std::map<std::string, Bytes> result;
    for (auto& entry : directory.entries) {
        auto value = DecodeEntry(data, entry);
        result.emplace(std::move(entry.name), std::move(value));
    }
    return result;
}

Bytes RewriteArchive(const Bytes& source, const std::string& rendererName, const Bytes& renderer,
                     const Bytes& overlay, const Bytes& planes) {
    auto directory = ReadDirectory(source);
    auto target = directory.entries.end();
    for (auto it = directory.entries.begin(); it != directory.entries.end(); ++it) {
        Require(it->name != OverlayName && it->name != PlanesName, "This JAR already includes the overlay.");
        Require(!SignatureFile(it->name), "Saving would invalidate the JAR signature.");
        if (it->name == rendererName) target = it;
    }
    Require(target != directory.entries.end(), "The renderer is missing from the JAR.");
    Require(directory.entries.size() < 65533, "The JAR has too many ZIP entries.");
    auto compressed = target->method == Deflated ? Deflate(renderer, target->flags) : Bytes{};
    const auto& payload = target->method == Deflated ? compressed : renderer;
    const Sizes sizes{Crc(renderer.data(), renderer.size()), Zip32(payload.size()), Zip32(renderer.size())};
    const auto fields = sizes.Fields();
    Bytes output;
    output.reserve(source.size());
    AppendRange(output, source, 0, directory.entries[directory.physical.front()].local);
    std::vector<std::uint32_t> offsets(directory.entries.size());
    for (const auto i : directory.physical) {
        const auto& entry = directory.entries[i];
        offsets[i] = Zip32(output.size());
        if (&entry != &*target) {
            AppendRange(output, source, entry.local, entry.localEnd);
            continue;
        }
        const auto local = output.size();
        AppendRange(output, source, entry.local, entry.data);
        for (std::size_t field = 0; field < fields.size(); ++field) {
            if (!entry.descriptor || U32(source, entry.local + 14 + field * 4)) {
                Write32(output, local + 14 + field * 4, fields[field]);
            }
        }
        AppendRange(output, payload, 0, payload.size());
        const auto trailer = output.size();
        const auto oldTrailer = entry.data + entry.sizes.packed;
        AppendRange(output, source, oldTrailer, entry.localEnd);
        if (entry.descriptor) {
            for (std::size_t field = 0; field < fields.size(); ++field) {
                Write32(output, trailer + entry.descriptor - oldTrailer + field * 4, fields[field]);
            }
        }
    }
    Bytes central;
    for (std::size_t i = 0; i < directory.entries.size(); ++i) {
        const auto& entry = directory.entries[i];
        const auto record = central.size();
        AppendRange(central, source, entry.central, entry.centralEnd);
        Write32(central, record + 42, offsets[i]);
        if (&entry == &*target) {
            for (std::size_t field = 0; field < fields.size(); ++field) {
                Write32(central, record + 16 + field * 4, fields[field]);
            }
        }
    }
    const auto time = U16(source, target->central + 12);
    const auto date = U16(source, target->central + 14);
    AddEntry(output, central, overlay, OverlayName, time, date);
    AddEntry(output, central, planes, PlanesName, time, date);
    const auto start = Zip32(output.size());
    AppendRange(output, central, 0, central.size());
    Append32(output, EndMagic);
    Append16(output, 0);
    Append16(output, 0);
    const auto count = static_cast<std::uint16_t>(directory.entries.size() + 2);
    Append16(output, count);
    Append16(output, count);
    Append32(output, Zip32(central.size()));
    Append32(output, start);
    AppendRange(output, source, directory.end + 20, source.size());

    for (const auto& entry : ReadDirectory(output).entries) {
        auto value = DecodeEntry(output, entry);
        Require((entry.name != rendererName || value == renderer) &&
                (entry.name != OverlayName || value == overlay) &&
                (entry.name != PlanesName || value == planes), "Invalid rewritten JAR.");
    }
    return output;
}

Bytes InflateGzip(const Bytes& data, std::size_t limit) {
    Require(data.size() <= limit, "The resource exceeds its size limit.");
    if (data.size() < 2 || U16(data, 0) != 0x8b1f) return data;
    Bytes result;
    std::size_t position = 0;
    while (position < data.size()) {
        RequireRange(position, 10, data.size());
        const auto header = position;
        const auto flags = data[position + 3];
        Require(U16(data, position) == 0x8b1f && data[position + 2] == 8 && !(flags & 0xe0),
                "Invalid gzip header.");
        position += 10;
        if (flags & 4) {
            RequireRange(position, 2, data.size());
            const auto extra = U16(data, position);
            position += 2;
            RequireRange(position, extra, data.size());
            position += extra;
        }
        if (flags & 8) SkipGzipString(data, position);
        if (flags & 16) SkipGzipString(data, position);
        if (flags & 2) {
            RequireRange(position, 2, data.size());
            Require(static_cast<std::uint16_t>(Crc(data.data() + header, position - header)) == U16(data, position),
                    "Invalid gzip header CRC.");
            position += 2;
        }
        const auto member = result.size();
        InflateMember(data, position, result, limit);
        RequireRange(position, 8, data.size());
        const auto size = result.size() - member;
        const auto crc = size ? Crc(result.data() + member, size) : 0;
        Require(crc == U32(data, position) && static_cast<std::uint32_t>(size) == U32(data, position + 4),
                "Invalid gzip checksum or length.");
        position += 8;
        while (position < data.size() && data[position] == 0) ++position;
    }
    return result;
}

} // namespace oe
