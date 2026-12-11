#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace oe {
using Bytes = std::vector<std::uint8_t>;
enum class Game { OE1, OE2 };

struct Inputs {
    std::filesystem::path game;
    std::filesystem::path ftexels;
    std::filesystem::path bar;
    std::filesystem::path jad;
    std::filesystem::path output;
};

std::map<std::string, Bytes> ReadArchive(const Bytes& data);
Bytes RewriteArchive(const Bytes& source, const std::string& rendererName,
                     const Bytes& renderer, const Bytes& overlay, const Bytes& planes);
Bytes InflateGzip(const Bytes& data, std::size_t limit);

std::string FindRenderer(Game game, const std::map<std::string, Bytes>& entries);
Bytes PatchRenderer(Game game, const Bytes& original);

Bytes MakePlanes(Game game, const std::map<std::string, Bytes>& entries,
                 const std::optional<Bytes>& ftexels, const std::optional<Bytes>& bar);

std::filesystem::path SiblingJad(const std::filesystem::path& game);
Game DetectGame(const std::filesystem::path& jar);
bool IsMatchingBar(Game game, const std::filesystem::path& bar);
std::filesystem::path PatchGame(Game game, const Inputs& inputs, const Bytes& overlay);
}
