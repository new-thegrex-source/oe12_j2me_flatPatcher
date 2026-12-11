#include "Core.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace oe {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t ArchiveLimit = 64 * 1024 * 1024;
constexpr std::size_t JadLimit = 1024 * 1024;

Bytes ReadFileBytes(const fs::path& path, std::size_t limit) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Cannot open " + path.filename().u8string() + '.');
    const auto length = static_cast<std::streamoff>(input.tellg());
    if (length < 0 || static_cast<std::uint64_t>(length) > limit)
        throw std::runtime_error("Invalid size for " + path.filename().u8string() + '.');
    Bytes bytes(static_cast<std::size_t>(length));
    input.seekg(0);
    if (length && !input.read(reinterpret_cast<char*>(bytes.data()), length))
        throw std::runtime_error("Cannot read " + path.filename().u8string() + '.');
    return bytes;
}

std::optional<Bytes> ReadOptional(const fs::path& path, std::size_t limit) {
    return path.empty() ? std::nullopt : std::optional<Bytes>(ReadFileBytes(path, limit));
}

std::string LowerAscii(std::string_view text) {
    std::string result(text);
    for (char& byte : result)
        if (byte >= 'A' && byte <= 'Z') byte = static_cast<char>(byte + ('a' - 'A'));
    return result;
}

bool BeginsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

std::string_view Trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\f\v");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\f\v") - first + 1);
}

struct Attribute {
    std::string key;
    std::string name;
    std::string value;
};
using Descriptor = std::vector<Attribute>;

template<class Values>
auto FindAttribute(Values& fields, std::string_view key) {
    return std::find_if(fields.begin(), fields.end(), [key](const Attribute& field) { return field.key == key; });
}

Descriptor ParseDescriptor(const Bytes& data, bool manifest) {
    const std::string document(data.begin(), data.end());
    std::string_view remaining(document);
    std::vector<std::string> lines;
    while (!remaining.empty()) {
        const auto end = remaining.find_first_of("\r\n");
        const auto line = remaining.substr(0, end);
        if (manifest && line.empty()) break;
        if (!line.empty() && line.front() == ' ' && !lines.empty()) lines.back().append(line.substr(1));
        else if (!Trim(line).empty()) lines.emplace_back(line);
        if (end == std::string_view::npos) break;
        const std::size_t separator = remaining.substr(end, 2) == "\r\n" ? 2 : 1;
        remaining.remove_prefix(end + separator);
    }

    Descriptor fields;
    for (const auto& line : lines) {
        const auto colon = line.find(':');
        const auto name = Trim(std::string_view(line).substr(0, colon));
        if (colon == std::string::npos || name.empty() || line.find('\0') != std::string::npos ||
            !std::all_of(name.begin(), name.end(), [](unsigned char ch) { return ch > 32 && ch < 127; }))
            throw std::runtime_error("Invalid line in the MIDlet descriptor or manifest.");
        auto key = LowerAscii(name);
        if (FindAttribute(fields, key) != fields.end()) throw std::runtime_error("Duplicate MIDlet attribute: " + std::string(name));
        if (BeginsWith(key, "midlet-certificate-") || BeginsWith(key, "midlet-jar-rsa-"))
            throw std::runtime_error("Signed MIDlet suites are unsupported.");
        fields.push_back({std::move(key), std::string(name), std::string(Trim(std::string_view(line).substr(colon + 1)))});
    }
    return fields;
}

Descriptor MergeDescriptors(const Bytes& manifest, const std::optional<Bytes>& jad) {
    constexpr std::array required = {"midlet-name", "midlet-vendor", "midlet-version", "midlet-1",
                                     "microedition-configuration", "microedition-profile"};
    auto fields = ParseDescriptor(manifest, true);
    fields.erase(std::remove_if(fields.begin(), fields.end(), [](const Attribute& field) {
        return !BeginsWith(field.key, "midlet-") && !BeginsWith(field.key, "microedition-") &&
               !BeginsWith(field.key, "nokia-midlet-");
    }), fields.end());
    if (jad) for (auto& field : ParseDescriptor(*jad, false)) {
        const auto stock = FindAttribute(fields, field.key);
        if (stock == fields.end()) fields.push_back(std::move(field));
        else {
            if (std::find(required.begin(), required.begin() + 3, field.key) != required.begin() + 3 && stock->value != field.value)
                throw std::runtime_error("The original JAD does not match the JAR (" + field.name + ").");
            *stock = std::move(field);
        }
    }
    for (const char* key : required) {
        const auto field = FindAttribute(fields, key);
        if (field == fields.end() || field->value.empty()) throw std::runtime_error(std::string("Missing MIDlet attribute: ") + key);
    }
    return fields;
}

std::string QuoteName(const fs::path& filename) {
    constexpr std::string_view digits = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char ch : filename.u8string()) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~') result += static_cast<char>(ch);
        else { result += '%'; result += digits[ch >> 4]; result += digits[ch & 15]; }
    }
    return result;
}

Bytes BuildJad(Descriptor fields, const fs::path& output, std::size_t size) {
    for (auto& value : {Attribute{"midlet-jar-url", "MIDlet-Jar-URL", QuoteName(output.filename())},
                        Attribute{"midlet-jar-size", "MIDlet-Jar-Size", std::to_string(size)}}) {
        const auto item = FindAttribute(fields, value.key);
        if (item == fields.end()) fields.push_back(value);
        else *item = value;
    }
    std::string normalized;
    for (const auto& value : fields) normalized += value.name + ": " + value.value + "\r\n";
    return Bytes(normalized.begin(), normalized.end());
}

class StagedFile {
public:
    StagedFile(const fs::path& parent, const Bytes& contents) {
        GUID id;
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name))))
            throw std::runtime_error("Cannot generate a temporary filename.");
        path_ = parent / (std::wstring(L".oe-flats-") + name + L".tmp");
        HANDLE file = CreateFileW(path_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) Fail("Cannot create a temporary output file");
        try {
            for (std::size_t offset = 0; offset < contents.size();) {
                const auto count = static_cast<DWORD>(std::min<std::size_t>(contents.size() - offset, 1024 * 1024));
                DWORD written = 0;
                if (!WriteFile(file, contents.data() + offset, count, &written, nullptr)) Fail("Cannot write output");
                if (!written) throw std::runtime_error("Incomplete output write.");
                offset += written;
            }
            if (!FlushFileBuffers(file)) Fail("Cannot flush output");
        } catch (...) {
            CloseHandle(file);
            DeleteFileW(path_.c_str());
            throw;
        }
        CloseHandle(file);
    }

    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;
    ~StagedFile() { if (!path_.empty()) DeleteFileW(path_.c_str()); }

    void Publish(const fs::path& target) {
        if (!MoveFileExW(path_.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) Fail("Cannot publish output");
        path_.clear();
    }

private:
    [[noreturn]] static void Fail(const char* operation) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
    }
    fs::path path_;
};

void PublishPair(const fs::path& jar, const Bytes& jarBytes, const fs::path& jad, const Bytes& jadBytes) {
    StagedFile stagedJar(jar.parent_path(), jarBytes);
    StagedFile stagedJad(jad.parent_path(), jadBytes);
    stagedJar.Publish(jar);
    try { stagedJad.Publish(jad); }
    catch (...) {
        // Only roll back the file we just created, never an existing destination.
        try {
            if (ReadFileBytes(jar, jarBytes.size()) == jarBytes) DeleteFileW(jar.c_str());
        } catch (...) {}
        throw;
    }
}
}

std::filesystem::path SiblingJad(const std::filesystem::path& game) {
    if (game.empty()) return {};
    auto jad = game;
    jad.replace_extension(L".jad");
    std::error_code error;
    return std::filesystem::is_regular_file(jad, error) ? jad : std::filesystem::path();
}

Game DetectGame(const std::filesystem::path& jar) {
    const auto entries = ReadArchive(ReadFileBytes(jar, ArchiveLimit));
    if (entries.count("OeTexturedFlats.class") || entries.count("oe-flats.bin"))
        throw std::runtime_error("This JAR already has the textured floor and ceiling patch.");
    for (const auto edition : {Game::OE1, Game::OE2}) {
        try {
            FindRenderer(edition, entries);
            return edition;
        } catch (const std::runtime_error&) {}
    }
    throw std::runtime_error("No supported Orcs & Elves renderer class was found in the JAR.");
}

bool IsMatchingBar(Game game, const std::filesystem::path& bar) {
    try {
        MakePlanes(game, {}, std::nullopt, ReadFileBytes(bar, ArchiveLimit));
        return true;
    } catch (const std::runtime_error&) {
        return false;
    }
}

std::filesystem::path PatchGame(Game game, const Inputs& inputs, const Bytes& overlay) {
    if (inputs.game.empty() || inputs.output.empty()) throw std::runtime_error("Choose the original JAR and an output path.");
    if (inputs.ftexels.empty() && inputs.bar.empty())
        throw std::runtime_error("Choose a BREW BAR or ftexels.bin from the same game.");
    const auto output = fs::absolute(inputs.output);
    if (LowerAscii(output.extension().u8string()) != ".jar") throw std::runtime_error("The output filename must end in .jar.");
    auto jadOutput = output;
    jadOutput.replace_extension(L".jad");
    if (fs::exists(output) || fs::exists(jadOutput)) throw std::runtime_error("Choose a new name. The destination JAR or JAD already exists.");

    const auto source = ReadFileBytes(inputs.game, ArchiveLimit);
    const auto entries = ReadArchive(source);
    const auto manifest = entries.find("META-INF/MANIFEST.MF");
    if (manifest == entries.end()) throw std::runtime_error("The input JAR has no MIDlet manifest.");
    auto fields = MergeDescriptors(manifest->second, ReadOptional(inputs.jad.empty() ? SiblingJad(inputs.game) : inputs.jad, JadLimit));
    const auto renderer = FindRenderer(game, entries);
    const auto patched = PatchRenderer(game, entries.at(renderer));
    const auto planes = MakePlanes(game, entries, ReadOptional(inputs.ftexels, ArchiveLimit), ReadOptional(inputs.bar, ArchiveLimit));
    if (overlay.empty()) throw std::runtime_error("The embedded texture renderer is missing.");
    const auto result = RewriteArchive(source, renderer, patched, overlay, planes);
    const auto jad = BuildJad(std::move(fields), output, result.size());
    PublishPair(output, result, jadOutput, jad);
    return jadOutput;
}
}
