#include "core/text.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>

namespace core {

namespace {

// ASCII spelling of a Latin-1 or Latin Extended-A letter (U+00C0–U+017F), lowercase; "" for
// a symbol in that range (× ÷), nullptr outside it.
const char* fold(uint32_t cp) {
    // U+00C0–U+00FF, one entry per code point.
    static const char* const latin1[64] = {
        "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
        "d", "n", "o", "o", "o", "o", "o", "",  "o", "u", "u", "u", "u", "y", "th", "ss",
        "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
        "d", "n", "o", "o", "o", "o", "o", "",  "o", "u", "u", "u", "u", "y", "th", "y"};
    // U+0100–U+017F as ranges: [first, last] → letters.
    struct Range { uint16_t first, last; const char* ascii; };
    static const Range ext_a[] = {
        {0x100, 0x105, "a"}, {0x106, 0x10D, "c"}, {0x10E, 0x111, "d"}, {0x112, 0x11B, "e"}, {0x11C, 0x123, "g"},
        {0x124, 0x127, "h"}, {0x128, 0x131, "i"}, {0x132, 0x133, "ij"}, {0x134, 0x135, "j"}, {0x136, 0x138, "k"},
        {0x139, 0x142, "l"}, {0x143, 0x14B, "n"}, {0x14C, 0x151, "o"}, {0x152, 0x153, "oe"}, {0x154, 0x159, "r"},
        {0x15A, 0x161, "s"}, {0x162, 0x167, "t"}, {0x168, 0x173, "u"}, {0x174, 0x175, "w"}, {0x176, 0x178, "y"},
        {0x179, 0x17E, "z"}, {0x17F, 0x17F, "s"}};
    if (cp >= 0xC0 && cp <= 0xFF) return latin1[cp - 0xC0];
    for (const auto& r : ext_a)
        if (cp >= r.first && cp <= r.last) return r.ascii;
    return nullptr;
}

}  // namespace

std::string normalize(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    bool space = true;  // swallow leading spaces
    auto put = [&](std::string_view letters) {
        if (letters.empty()) {  // a symbol: acts as a separator
            if (!space) out += ' ';
            space = true;
            return;
        }
        out += letters;
        space = false;
    };
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) put(std::string(1, static_cast<char>(std::tolower(c))));
            else put("");
            continue;
        }
        // Two-byte UTF-8 (U+0080–U+07FF): fold accented Latin letters to ASCII.
        if ((c & 0xE0) == 0xC0 && i + 1 < s.size() && (static_cast<unsigned char>(s[i + 1]) & 0xC0) == 0x80) {
            uint32_t cp = (c & 0x1Fu) << 6 | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            if (const char* ascii = fold(cp)) {
                put(ascii);
                ++i;
                continue;
            }
        }
        // General Punctuation (U+2000–U+206F: dashes, curly quotes, "…"): a separator, like ASCII punctuation.
        if (c == 0xE2 && i + 2 < s.size() && (static_cast<unsigned char>(s[i + 1]) & 0xFE) == 0x80 &&
            (static_cast<unsigned char>(s[i + 2]) & 0xC0) == 0x80) {
            put("");
            i += 2;
            continue;
        }
        out += static_cast<char>(c);  // other scripts: kept byte for byte
        space = false;
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

namespace {

// Word stems that mark a different version of a recording.
constexpr std::string_view kMarkerStems[] = {
    "live",   "remaster", "acoustic", "edit",  "remix",    "mix",      "deluxe", "demo",
    "instrumental", "extended", "mono", "stereo", "karaoke", "unplugged", "cover", "orchestral",
};

bool is_featuring(std::string_view norm) {
    return norm.rfind("feat ", 0) == 0 || norm.rfind("ft ", 0) == 0 || norm.rfind("featuring ", 0) == 0 ||
           norm.rfind("with ", 0) == 0;
}

std::vector<std::string> words(const std::string& norm) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < norm.size()) {
        size_t j = norm.find(' ', i);
        if (j == std::string::npos) j = norm.size();
        out.emplace_back(norm.substr(i, j - i));
        i = j + 1;
    }
    return out;
}

// Adds the markers of one decoration ("2011 Remaster", "Live at Wembley", ...).
void add_markers(std::string_view decoration, std::vector<std::string>& markers) {
    std::string norm = normalize(decoration);
    if (norm.empty() || is_featuring(norm)) return;
    bool known = false;
    for (const auto& w : words(norm)) {
        if (w.size() == 4 && std::all_of(w.begin(), w.end(), ::isdigit)) {
            markers.push_back(w);  // years: "2011 remaster" != "2023 remaster"
            continue;
        }
        if (w.rfind("edition", 0) == 0) continue;  // "edit" stem must not match "Special Edition"
        for (auto stem : kMarkerStems) {
            if (w.rfind(stem, 0) == 0) {
                markers.emplace_back(stem);
                known = true;
                // A live recording is only the same live recording at the same venue.
                if (stem == "live") markers.push_back("=" + norm);
            }
        }
    }
    // Unknown decoration ("Taylor's Version"): keep it whole so it only matches itself.
    if (!known) markers.push_back("=" + norm);
}

}  // namespace

TitleParts split_title(std::string_view title, std::string_view version) {
    std::string base;
    std::vector<std::string> markers;
    size_t i = 0;
    while (i < title.size()) {
        char c = title[i];
        if (c == '(' || c == '[') {
            char close = c == '(' ? ')' : ']';
            size_t end = title.find(close, i + 1);
            if (end == std::string_view::npos) end = title.size();
            add_markers(title.substr(i + 1, end - i - 1), markers);
            i = end + 1;
        } else if (title.compare(i, 3, " - ") == 0) {
            add_markers(title.substr(i + 3), markers);  // "Song - Remastered 2011"
            break;
        } else {
            base += c;
            ++i;
        }
    }
    add_markers(version, markers);
    std::sort(markers.begin(), markers.end());
    markers.erase(std::unique(markers.begin(), markers.end()), markers.end());
    return {normalize(base), std::move(markers)};
}

bool version_newer(std::string_view published, std::string_view current) {
    struct V { int part[3] = {}; bool ahead = false; };  // ahead: commits past the tag
    auto parse = [](std::string_view s, V& v) {
        if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.remove_prefix(1);
        size_t i = 0;
        for (int n = 0; n < 3; ++n) {
            if (n && (i >= s.size() || s[i++] != '.')) return false;
            if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
            for (; i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])); ++i)
                v.part[n] = v.part[n] * 10 + (s[i] - '0');
        }
        v.ahead = i < s.size() && s[i] == '-';
        return true;
    };
    V p, c;
    if (!parse(published, p) || !parse(current, c)) return published != current;
    for (int n = 0; n < 3; ++n)
        if (p.part[n] != c.part[n]) return p.part[n] > c.part[n];
    return false;  // same release, or a build made after it
}

Lyrics parse_lyrics(std::string_view plain, std::string_view lrc) {
    Lyrics out;
    auto each_line = [](std::string_view text, auto&& fn) {
        while (!text.empty()) {
            size_t nl = text.find('\n');
            std::string_view line = text.substr(0, nl);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            fn(line);
            if (nl == std::string_view::npos) break;
            text.remove_prefix(nl + 1);
        }
    };
    // "[mm:ss.xx]" (one or more stamps) then the text; tags like "[ar:Name]" have no digits and are skipped.
    each_line(lrc, [&](std::string_view line) {
        std::vector<uint32_t> stamps;
        while (line.size() > 2 && line[0] == '[') {
            size_t close = line.find(']');
            if (close == std::string_view::npos) break;
            std::string_view tag = line.substr(1, close - 1);
            size_t colon = tag.find(':');
            if (colon == std::string_view::npos || colon == 0 || !std::isdigit(static_cast<unsigned char>(tag[0]))) break;
            uint32_t min = 0, ms = 0, scale = 1000;
            bool ok = true, frac = false;
            for (size_t i = 0; i < colon; ++i) {
                if (!std::isdigit(static_cast<unsigned char>(tag[i]))) ok = false;
                else min = min * 10 + static_cast<uint32_t>(tag[i] - '0');
            }
            uint32_t sec = 0;
            for (size_t i = colon + 1; i < tag.size(); ++i) {
                char c = tag[i];
                if (c == '.' || c == ':') frac = true;
                else if (!std::isdigit(static_cast<unsigned char>(c))) ok = false;
                else if (!frac) sec = sec * 10 + static_cast<uint32_t>(c - '0');
                else if (scale > 1) ms += static_cast<uint32_t>(c - '0') * (scale /= 10);
            }
            if (!ok) break;
            stamps.push_back((min * 60 + sec) * 1000 + ms);
            line.remove_prefix(close + 1);
        }
        while (!line.empty() && line.front() == ' ') line.remove_prefix(1);
        for (uint32_t at : stamps) out.lines.push_back({at, std::string(line)});
    });
    if (!out.lines.empty()) {
        std::stable_sort(out.lines.begin(), out.lines.end(), [](const LyricLine& a, const LyricLine& b) { return a.at_ms < b.at_ms; });
        out.synced = true;
        return out;
    }
    each_line(plain, [&](std::string_view line) { out.lines.push_back({0, std::string(line)}); });
    // Trailing blank lines say nothing.
    while (!out.lines.empty() && out.lines.back().text.empty()) out.lines.pop_back();
    return out;
}

int lyric_line_at(const Lyrics& l, uint32_t elapsed_ms) {
    if (!l.synced) return -1;
    auto it = std::upper_bound(l.lines.begin(), l.lines.end(), elapsed_ms,
                               [](uint32_t t, const LyricLine& line) { return t < line.at_ms; });
    return static_cast<int>(it - l.lines.begin()) - 1;
}

}  // namespace core
