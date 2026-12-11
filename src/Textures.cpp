#include "Core.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace oe {
namespace {

constexpr std::size_t ResourceLimit = 16 * 1024 * 1024;
constexpr std::size_t BarLimit = 64 * 1024 * 1024;
constexpr std::size_t SourceSide = 64;
constexpr std::size_t TextureSide = 32;
constexpr std::size_t CellsPerPlane = 32 * 32;
constexpr std::size_t MapSections = 25;
constexpr std::size_t MapBanks = 3;
constexpr unsigned NoBank = 255;
using Pixels = std::array<std::uint16_t, SourceSide * SourceSide>;
using Palette = std::array<std::uint16_t, 256>;
using Rgb = std::array<int, 3>;
using Textures = std::map<unsigned, Pixels>;

std::uint16_t Read16(const Bytes& data, std::size_t offset) {
    if (offset > data.size() || data.size() - offset < 2)
        throw std::runtime_error("Truncated resource data.");
    return static_cast<std::uint16_t>(data[offset] | (unsigned(data[offset + 1]) << 8));
}

std::uint32_t Read32(const Bytes& data, std::size_t offset) {
    return Read16(data, offset) | (std::uint32_t(Read16(data, offset + 2)) << 16);
}

Bytes Decode(const Bytes& data, const std::string& name) {
    if (data.size() > ResourceLimit)
        throw std::runtime_error(name + " exceeds the resource size limit.");
    if (data.size() < 2 || data[0] != 0x1f || data[1] != 0x8b) return data;
    try {
        return InflateGzip(data, ResourceLimit);
    } catch (const std::runtime_error& error) {
        throw std::runtime_error(name + ": " + error.what());
    }
}

std::vector<Bytes> ReadFlatPages(const Bytes& data) {
    const auto count = Read32(data, 0);
    if (!count || count > 512 || data.size() < 4 + 4 * count)
        throw std::runtime_error("Invalid ftexels.bin page table.");
    std::vector<std::size_t> offsets;
    for (unsigned index = 0; index < count; ++index) {
        const auto relative = Read32(data, 4 + 4 * index);
        if (relative < 4 * count || relative > data.size() - 4)
            throw std::runtime_error("Invalid ftexels.bin page offset.");
        const std::size_t offset = relative + 4;
        if (!offsets.empty() && offset <= offsets.back())
            throw std::runtime_error("Invalid ftexels.bin page order.");
        offsets.push_back(offset);
    }
    if (offsets.back() != data.size()) offsets.push_back(data.size());
    std::vector<Bytes> pages;
    for (std::size_t index = 1; index < offsets.size(); ++index)
        pages.emplace_back(data.begin() + offsets[index - 1], data.begin() + offsets[index]);
    if (pages.empty()) throw std::runtime_error("ftexels.bin has no texture pages.");
    return pages;
}

Pixels ReadPixels(Game game, const Bytes& page, const Palette& palette, bool exact) {
    if (page.empty() || ((!exact || game == Game::OE1) && page[0] != 4 && page[0] != 8))
        throw std::runtime_error("Expected a 4-bit or 8-bit flat texture page.");
    Pixels pixels{};
    const bool packed = page[0] == 4 || (page[0] != 8 && page.size() - 1 < pixels.size());
    const auto required = 1 + (packed ? pixels.size() / 2 : pixels.size());
    if (page.size() < required || (game == Game::OE1 && page.size() != required))
        throw std::runtime_error("Invalid 64 x 64 flat texture size.");
    for (std::size_t y = 0; y < SourceSide; ++y) {
        for (std::size_t x = 0; x < SourceSide; ++x) {
            const auto index = game == Game::OE1 ? y * SourceSide + x : x * SourceSide + y;
            const auto texel = packed ? (page[1 + index / 2] >> (4 * (index % 2))) & 15 : page[1 + index];
            pixels[y * SourceSide + x] = palette[texel];
        }
    }
    return pixels;
}

Bytes Pack(const Textures& textures, const std::vector<Bytes>& levels) {
    Bytes result{'O', 'E', 'F', '1', TextureSide, static_cast<std::uint8_t>(textures.size()),
                 static_cast<std::uint8_t>(levels.size()), 0};
    for (const auto& [id, pixels] : textures) {
        result.push_back(static_cast<std::uint8_t>(id));
        for (std::size_t y = 0; y < SourceSide; y += 2) {
            for (std::size_t x = 0; x < SourceSide; x += 2) {
                const auto offset = y * SourceSide + x;
                const std::array<std::uint16_t, 4> box{
                    pixels[offset], pixels[offset + 1],
                    pixels[offset + SourceSide], pixels[offset + SourceSide + 1]
                };
                unsigned red = 2, green = 2, blue = 2;
                for (const auto color : box) {
                    red += color >> 11;
                    green += (color >> 5) & 63;
                    blue += color & 31;
                }
                const auto color = (red / 4 << 11) | (green / 4 << 5) | (blue / 4);
                result.push_back(static_cast<std::uint8_t>(color));
                result.push_back(static_cast<std::uint8_t>(color >> 8));
            }
        }
    }
    for (const auto& level : levels) result.insert(result.end(), level.begin(), level.end());
    return result;
}

const Bytes& Entry(const std::map<std::string, Bytes>& entries, const std::string& name, std::size_t limit) {
    const auto found = entries.find(name);
    if (found == entries.end()) throw std::runtime_error("Missing JAR resource " + name + ".");
    if (found->second.size() > limit) throw std::runtime_error(name + " exceeds the retail map size limit.");
    return found->second;
}

std::vector<std::size_t> ReadMapOrder(Game game, const Bytes& tables, std::size_t count) {
    const auto relative = Read16(tables, game == Game::OE1 ? 34 : 30);
    const auto directorySizes = game == Game::OE1 ? std::vector<std::size_t>{48, 44} : std::vector<std::size_t>{42};
    for (const auto header : directorySizes) {
        const auto offset = header + relative;
        if (offset + 2 + count * 2 > tables.size() || Read16(tables, offset) != count) continue;
        std::vector<std::size_t> order;
        std::vector<bool> seen(count);
        for (std::size_t index = 0; index < count; ++index) {
            const auto row = Read16(tables, offset + 2 + 2 * index);
            if (row >= count || seen[row]) break;
            seen[row] = true;
            order.push_back(row);
        }
        if (order.size() == count) return order;
    }
    throw std::runtime_error("Invalid retail map section order.");
}

std::vector<Rgb> PlaneColors(Game game, const std::map<std::string, Bytes>& entries) {
    const bool oe1 = game == Game::OE1;
    const std::size_t levelCount = oe1 ? 8 : 7;
    const auto sections = levelCount * MapSections;
    const auto indexSize = 2 + (sections + MapBanks) * 3;
    const auto& index = Entry(entries, "maps.idx", indexSize);
    const auto& tables = Entry(entries, "tables.bin", (oe1 ? 48 : 42) + 65535);
    if (index.size() != indexSize || Read16(index, 0) != sections)
        throw std::runtime_error("Invalid retail map section index.");
    const auto order = ReadMapOrder(game, tables, sections);
    std::array<const Bytes*, MapBanks> banks{};
    for (std::size_t i = 0; i < banks.size(); ++i)
        banks[i] = &Entry(entries, "maps" + std::to_string(i) + ".bin", 65535);

    struct Range { unsigned bank; std::size_t start, finish; };
    std::vector<Range> ranges;
    for (std::size_t offset = 2; offset + 6 <= index.size(); offset += 3) {
        const auto bank = index[offset];
        if (bank == NoBank) continue;
        const auto nextBank = index[offset + 3];
        const auto start = Read16(index, offset + 1), finish = Read16(index, offset + 4);
        if (bank >= banks.size() || (nextBank != NoBank && nextBank != bank) ||
            start > finish || finish > banks[bank]->size() ||
            (nextBank == NoBank && finish != banks[bank]->size()))
            throw std::runtime_error("Invalid retail map section bounds.");
        ranges.push_back({bank, start, finish});
    }
    if (ranges.size() != sections || index[index.size() - 3] != NoBank)
        throw std::runtime_error("Incomplete retail map section index.");

    std::vector<Rgb> colors;
    for (std::size_t level = 0; level < levelCount; ++level) {
        const auto range = ranges[order[level * MapSections]];
        const auto& data = *banks[range.bank];
        if (range.finish - range.start != (oe1 ? 312 : 309) || data[range.start] != (oe1 ? 11 : 9))
            throw std::runtime_error("Unexpected header for retail level " + std::to_string(level + 1) + ".");
        const auto at = range.start + (oe1 ? 21 : 7);
        colors.push_back({data[at], data[at + 1], data[at + 2]});
        colors.push_back({data[at + 3], data[at + 4], data[at + 5]});
    }
    return colors;
}

struct Pattern { Pixels pixels; unsigned contrast; };

std::vector<Pattern> ReadPatterns(Game game, const std::vector<Bytes>& pages) {
    Palette indices{};
    for (std::size_t i = 0; i < indices.size(); ++i) indices[i] = static_cast<std::uint16_t>(i);
    std::vector<Pattern> patterns;
    for (const auto& page : pages) {
        auto pixels = ReadPixels(game, page, indices, false);
        auto sorted = pixels;
        std::sort(sorted.begin(), sorted.end());
        if (sorted.front() == sorted.back()) continue;
        int low = sorted[sorted.size() / 10], high = sorted[9 * sorted.size() / 10];
        if (low == high) {
            low = sorted.front();
            high = sorted.back();
        }
        for (auto& pixel : pixels)
            pixel = static_cast<std::uint16_t>(std::clamp((pixel - low) * 255 / (high - low), 0, 255));
        unsigned contrast = 0;
        for (std::size_t y = 0; y < SourceSide; ++y) {
            for (std::size_t x = 0; x < SourceSide; ++x) {
                const auto index = y * SourceSide + x;
                if (x != 0) contrast += std::abs(int(pixels[index]) - pixels[index - 1]);
                if (y != 0) contrast += std::abs(int(pixels[index]) - pixels[index - SourceSide]);
            }
        }
        patterns.push_back({std::move(pixels), contrast});
    }
    if (patterns.empty()) throw std::runtime_error("ftexels.bin has no non-uniform texture pages.");
    std::stable_sort(patterns.begin(), patterns.end(),
                     [](const Pattern& a, const Pattern& b) { return a.contrast < b.contrast; });
    return patterns;
}

int Shade(int channel, int intensity) {
    if (intensity < 128) return (channel * (160 + (96 * intensity + 64) / 128) + 128) / 256;
    const auto highlight = ((intensity - 128) * 80 + 63) / 127;
    return channel + ((255 - channel) * highlight + 128) / 256;
}

Pixels Tint(const Pixels& pattern, const Rgb& color) {
    Palette palette{};
    for (int i = 0; i < static_cast<int>(palette.size()); ++i) {
        const auto red = (Shade(color[0], i) * 31 + 127) / 255;
        const auto green = (Shade(color[1], i) * 63 + 127) / 255;
        const auto blue = (Shade(color[2], i) * 31 + 127) / 255;
        palette[i] = static_cast<std::uint16_t>((red << 11) | (green << 5) | blue);
    }
    Pixels pixels{};
    std::transform(pattern.begin(), pattern.end(), pixels.begin(),
                   [&palette](std::uint16_t intensity) { return palette[intensity]; });
    return pixels;
}

Bytes MakeTinted(Game game, const std::map<std::string, Bytes>& entries, const std::vector<Bytes>& pages) {
    const auto colors = PlaneColors(game, entries);
    const auto patterns = ReadPatterns(game, pages);
    const auto split = std::max<std::size_t>(1, patterns.size() / 2);
    const auto floorStart = patterns.size() == 1 ? 0 : split;
    std::vector<Bytes> levels;
    Textures textures;
    for (std::size_t level = 0; level < colors.size() / 2; ++level) {
        const auto floorId = static_cast<std::uint8_t>(level * 2), ceilingId = static_cast<std::uint8_t>(level * 2 + 1);
        textures.emplace(floorId, Tint(patterns[floorStart + level % (patterns.size() - floorStart)].pixels, colors[floorId]));
        textures.emplace(ceilingId, Tint(patterns[level % split].pixels, colors[ceilingId]));
        Bytes grid(CellsPerPlane, floorId);
        grid.insert(grid.end(), CellsPerPlane, ceilingId);
        levels.push_back(std::move(grid));
    }
    return Pack(textures, levels);
}

std::map<unsigned, Bytes> ReadBar(const Bytes& archive, const std::vector<unsigned>& requested) {
    if (archive.size() < 32 || archive.size() > BarLimit)
        throw std::runtime_error("Invalid or oversized BREW BAR.");
    const auto typeCount = Read16(archive, 6);
    const auto directory = Read32(archive, 8), table = Read32(archive, 16), tableEnd = Read32(archive, 24);
    if (directory < 32 || directory > table || table >= tableEnd || tableEnd > archive.size() ||
        typeCount > (table - directory) / 8 || (tableEnd - table) % 4 != 0)
        throw std::runtime_error("Invalid BREW BAR resource directory.");
    const auto count = (tableEnd - table) / 4;
    std::map<unsigned, Bytes> resources;
    for (unsigned type = 0; type < typeCount; ++type) {
        const auto at = directory + 8 * type;
        if (Read16(archive, at) != 6) continue;
        const unsigned first = Read16(archive, at + 2);
        const unsigned span = Read16(archive, at + 4), index = Read16(archive, at + 6);
        for (const auto id : requested) {
            if (id < first || id > first + span) continue;
            const auto name = "BREW BAR resource " + std::to_string(id);
            const auto row = index + id - first;
            if (row >= count || resources.count(id)) throw std::runtime_error("Invalid entry for " + name + ".");
            const auto start = Read32(archive, table + 4 * row);
            const auto end = row + 1 < count ? Read32(archive, table + 4 * (row + 1)) : archive.size();
            if (start < tableEnd || start > end || end > archive.size() || end - start < 2)
                throw std::runtime_error("Invalid bounds for " + name + ".");
            const auto header = Read16(archive, start);
            if (header < 2 || header >= end - start)
                throw std::runtime_error("Invalid MIME header for " + name + ".");
            if (end - (start + header) > ResourceLimit)
                throw std::runtime_error(name + " exceeds the resource size limit.");
            resources.emplace(id, Decode(Bytes(archive.begin() + start + header, archive.begin() + end), name));
        }
    }
    for (const auto id : requested)
        if (!resources.count(id)) throw std::runtime_error("BREW BAR is missing resource " + std::to_string(id) + ".");
    return resources;
}

Bytes ReadLevel(Game game, const Bytes& data) {
    const bool oe1 = game == Game::OE1;
    if (data.empty() || data[0] != (oe1 ? 7 : 10)) throw std::runtime_error("Unexpected BREW BSP version.");
    std::size_t offset = oe1 ? 39 : 25;
    offset += 2 + 10 * Read16(data, offset); // Nodes.
    offset += 2 + (oe1 ? 9 : 10) * Read16(data, offset); // Walls.
    const auto standing = Read16(data, offset), placed = Read16(data, offset + 2);
    offset += 4 + 5 * standing + 7 * placed;
    offset += 2 + (oe1 ? 4 : 6) * Read16(data, offset); // Events.
    offset += 2 + 9 * Read16(data, offset); // Commands.
    if (oe1) {
        const auto strings = Read16(data, offset);
        offset += 2;
        for (unsigned i = 0; i < strings; ++i) offset += 2 + Read16(data, offset);
    }
    offset += oe1 ? CellsPerPlane / 4 : CellsPerPlane / 2;
    if (offset > data.size() || data.size() - offset < 2 * CellsPerPlane ||
        (oe1 && data.size() - offset != 2 * CellsPerPlane))
        throw std::runtime_error("Incomplete BREW floor and ceiling grids.");
    return Bytes(data.begin() + offset, data.begin() + offset + 2 * CellsPerPlane);
}

std::vector<Palette> ReadPalettes(const Bytes& data) {
    const auto count = Read16(data, 0);
    if (!count || count > 512) throw std::runtime_error("Invalid BREW palette count.");
    std::vector<Palette> palettes(count);
    std::size_t offset = 2;
    for (auto& palette : palettes) {
        const auto size = Read16(data, offset);
        offset += 2;
        if (size > palette.size()) throw std::runtime_error("Invalid BREW palette length.");
        for (unsigned color = 0; color < size; ++color, offset += 2) palette[color] = Read16(data, offset);
    }
    return palettes;
}

Textures ReadMappedTextures(Game game, const Bytes& mappings, const std::vector<Palette>& palettes,
                            const std::vector<Bytes>& pages, const std::vector<Bytes>& levels) {
    const auto walls = Read32(mappings, 0), flats = Read32(mappings, 4), sprites = Read32(mappings, 8);
    const auto wallRemaps = Read32(mappings, 12), flatRemaps = Read32(mappings, 16);
    if (walls > mappings.size() / 8 || sprites > mappings.size() / 8 || wallRemaps > mappings.size() / 2 ||
        !flats || flats > 256 || !flatRemaps || flatRemaps > 256)
        throw std::runtime_error("Invalid BREW flat mapping table.");
    const auto records = 24 + 8 * walls;
    const auto remap = records + 8 * (flats + sprites) + 2 * wallRemaps;
    if (remap + 2 * flatRemaps > mappings.size()) throw std::runtime_error("Truncated BREW flat mapping table.");

    std::array<bool, 256> used{};
    for (const auto& grid : levels)
        for (const auto id : grid) used[id] = true;
    Textures textures;
    for (unsigned id = 0; id < used.size(); ++id) {
        if (!used[id]) continue;
        const auto record = id < flatRemaps ? Read16(mappings, remap + id * 2) : flats;
        if (record >= flats) throw std::runtime_error("Missing BREW remap for flat texture " + std::to_string(id) + ".");
        const auto page = Read32(mappings, records + record * 8);
        auto palette = Read32(mappings, records + record * 8 + 4);
        if (game == Game::OE2 && palette >= palettes.size()) palette >>= 8;
        if (page >= pages.size() || palette >= palettes.size())
            throw std::runtime_error("Invalid BREW page or palette for flat texture " + std::to_string(id) + ".");
        textures.emplace(id, ReadPixels(game, pages[page], palettes[palette], true));
    }
    if (textures.size() > 64) throw std::runtime_error("The maps use more than 64 flat textures.");
    return textures;
}

Bytes MakeExact(Game game, const Bytes& bar, const std::vector<Bytes>& inputPages) {
    const bool oe1 = game == Game::OE1;
    const unsigned paletteId = oe1 ? 5005 : 1003, mappingsId = oe1 ? 5007 : 1004;
    const auto levelIds = oe1 ? std::vector<unsigned>{6000, 6001, 6002, 6004, 6005, 6006, 6007, 6008}
                              : std::vector<unsigned>{2000, 2001, 2002, 2003, 2004, 2005, 2006};
    std::vector<unsigned> requested{paletteId, mappingsId};
    requested.insert(requested.end(), levelIds.begin(), levelIds.end());
    if (oe1)
        for (unsigned id = 7000; id < 7012; ++id) requested.push_back(id);
    if (!oe1 && inputPages.empty()) requested.push_back(1008);
    const auto resources = ReadBar(bar, requested);
    std::vector<Bytes> levels;
    for (const auto id : levelIds) {
        try {
            levels.push_back(ReadLevel(game, resources.at(id)));
        } catch (const std::runtime_error& error) {
            throw std::runtime_error("BREW BAR level " + std::to_string(id) + ": " + error.what());
        }
    }
    std::vector<Bytes> barPages;
    if (oe1) {
        for (unsigned id = 7000; id < 7012; ++id) barPages.push_back(resources.at(id));
        if (!inputPages.empty() && inputPages != barPages)
            throw std::runtime_error("ftexels.bin does not match the selected Orcs & Elves BAR. "
                                     "Use the BAR by itself, or choose a matching ftexels.bin.");
    } else if (inputPages.empty()) {
        barPages = ReadFlatPages(resources.at(1008));
    }
    const auto& pages = inputPages.empty() ? barPages : inputPages;
    const auto palettes = ReadPalettes(resources.at(paletteId));
    return Pack(ReadMappedTextures(game, resources.at(mappingsId), palettes, pages, levels), levels);
}

} // namespace

Bytes MakePlanes(Game game, const std::map<std::string, Bytes>& entries,
                 const std::optional<Bytes>& ftexels, const std::optional<Bytes>& bar) {
    if (!ftexels && !bar)
        throw std::runtime_error("Choose a BREW BAR or ftexels.bin.");
    const auto pages = ftexels ? ReadFlatPages(Decode(*ftexels, "ftexels.bin")) : std::vector<Bytes>{};
    if (bar) return MakeExact(game, *bar, pages);
    return MakeTinted(game, entries, pages);
}

} // namespace oe
