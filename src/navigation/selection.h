#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace selection {
enum class cell_state : std::uint8_t { pending, observed_complete, deferred };

struct position {
    int x = 0, y = 0, z = 0;
    bool operator==(const position&) const = default;
};

struct bounds {
    position min, max;
    static constexpr std::uint64_t max_volume = 32768;

    static bounds between(position a, position b) {
        return {{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
                {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}};
    }

    std::size_t width() const { return std::size_t(std::int64_t(max.x) - min.x + 1); }
    std::size_t depth() const { return std::size_t(std::int64_t(max.z) - min.z + 1); }
    std::size_t layer_size() const { return width() * depth(); }

    std::uint64_t volume() const {
        const auto height = std::uint64_t(std::int64_t(max.y) - min.y + 1);
        return std::uint64_t(width()) * depth() * height;
    }

    bool valid() const {
        return min.y >= -64 && max.y <= 319 &&
            min.x >= -30000000 && max.x <= 30000000 &&
            min.z >= -30000000 && max.z <= 30000000 &&
            std::int64_t(max.x) - min.x < 256 &&
            std::int64_t(max.z) - min.z < 256 && volume() <= max_volume;
    }

    position at(std::size_t index, bool top_down) const {
        const auto layer = index / layer_size();
        const auto x = index % width();
        const auto z = (index / width()) % depth();
        return {min.x + int(x),
                top_down ? max.y - int(layer) : min.y + int(layer),
                min.z + int(z)};
    }
};

inline std::vector<std::size_t> layer_order(const bounds& box, float player_x, float player_z) {
    const auto width = box.width();
    const auto depth = box.depth();
    const bool from_east = std::abs(player_x - box.max.x) < std::abs(player_x - box.min.x);
    const bool from_south = std::abs(player_z - box.max.z) < std::abs(player_z - box.min.z);

    std::vector<std::size_t> order;
    order.reserve(std::size_t(box.volume()));
    for (int layer = 0; layer <= box.max.y - box.min.y; ++layer) {
        for (std::size_t row = 0; row < depth; ++row) {
            const auto z = from_south ? depth - 1 - row : row;
            const bool backwards = from_east != ((row + layer) % 2 == 1);
            const auto first = (layer * depth + z) * width;
            for (std::size_t col = 0; col < width; ++col) {
                const auto x = backwards ? width - 1 - col : col;
                order.push_back(first + x);
            }
        }
    }
    return order;
}

inline std::string lower(std::string s) {
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return s;
}

inline std::string block_name(std::string s) {
    s = lower(std::move(s));
    if (s.starts_with("minecraft:")) s.erase(0, 10);
    return s;
}

inline void translate_old_shortcuts(std::vector<std::string>& tokens) {
    // keep old commands working while help and messages use english
    if (tokens.empty()) return;
    auto& command = tokens.front();
    if (command == "ruta") command = "route";
    if (tokens.size() < 2) return;

    auto& option = tokens[1];
    if (command == "goto") {
        if (option == "estado") option = "status";
        else if (option == "ajustes") option = "settings";
        else if (option == "radio") option = "radius";
        else if (option == "agua") option = "swim";
        else if (option == "saltoagua") option = "waterdrop";
    } else if (command == "checkpoint") {
        if (option == "ir") option = "go";
        else if (option == "ver") option = "show";
        else if (option == "borrar") option = "clear";
    } else if (command == "route") {
        if (option == "flechas") option = "arrows";
        else if (option == "brillo") option = "glow";
    } else if (command == "follow" && option == "camera" &&
               tokens.size() == 3 && tokens[2] == "estado") {
        tokens[2] = "status";
    }
}

inline std::vector<std::string> words(const std::string& message) {
    // normalize once so #Render OFF and render off go through the same command
    std::istringstream stream(message);
    stream >> std::ws;
    if (stream.peek() == '#') stream.get();
    std::vector<std::string> tokens;
    std::string word;
    while (stream >> word) tokens.push_back(lower(word));
    translate_old_shortcuts(tokens);
    return tokens;
}

inline bool integer(std::string_view text, int& value) {
    if (text.empty()) return false;
    if (text.front() == '+') {
        text.remove_prefix(1);
        if (text.empty() || text.front() < '0' || text.front() > '9') return false;
    }
    const char* last = text.data() + text.size();
    const auto [end, error] = std::from_chars(text.data(), last, value);
    return error == std::errc{} && end == last;
}

inline std::optional<position> coordinates(const std::vector<std::string>& words, std::size_t start) {
    if (start > words.size() || words.size() - start != 3) return {};
    position pos;
    if (!integer(words[start], pos.x) || !integer(words[start + 1], pos.y) ||
        !integer(words[start + 2], pos.z)) return {};
    if (!bounds::between(pos, pos).valid()) return {};
    return pos;
}

inline bool recognized(const std::string& message) {
    const auto w = words(message);
    if (w.empty()) return false;
    return w[0] == "sel" || w[0] == "cleararea" || w[0] == "goto" || w[0] == "syntropy" ||
           w[0] == "checkpoint" || w[0] == "route" || w[0] == "render" || w[0] == "cancel" ||
           (w[0] == "follow" && w.size() >= 2 && w[1] == "camera");
}

enum class visit_order { layers, nearest, random };
struct clear_options {
    visit_order order = visit_order::layers;
    bounds box;
};

inline std::optional<clear_options> parse_clear_options(const std::vector<std::string>& w, bounds box) {
    clear_options opt{visit_order::layers, box};
    if (w.empty()) return {};
    if (w.size() == 1) return opt;
    if (w[1] == "nearest" || w[1] == "random") {
        if (w.size() != 2) return {};
        opt.order = w[1] == "nearest" ? visit_order::nearest : visit_order::random;
        return opt;
    }
    if (w[1] != "layers" || w.size() > 4) return {};
    if (w.size() == 2) return opt;
    int top, bottom;
    if (!integer(w[2], top)) return {};
    bottom = top;
    if (w.size() == 4 && !integer(w[3], bottom)) return {};
    if (top < bottom || top > box.max.y || bottom < box.min.y) return {};
    opt.box.min.y = bottom;
    opt.box.max.y = top;
    return opt;
}
}
