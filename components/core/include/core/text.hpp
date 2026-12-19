#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace core {

// Lowercases ASCII, folds accented Latin letters to ASCII ("Beyoncé" → "beyonce", "Straße" →
// "strasse"), turns punctuation into spaces and collapses whitespace. Other scripts are kept as-is.
std::string normalize(std::string_view s);

// A title split into its base and its version markers, e.g.
// "Song (2011 Remaster) [feat. X]" -> base "song", markers {"2011", "remaster"}.
struct TitleParts {
    std::string base;
    std::vector<std::string> markers;  // sorted, unique
};

// `version` is MA's separate version field; it counts as one more decoration.
TitleParts split_title(std::string_view title, std::string_view version = {});

// Whether firmware `published` is newer than the running `current`. Both are git-describe style
// ("v1.2.0", "1.2.0-3-gabc1234[-dirty]"); when either has no x.y.z, any difference counts as newer.
bool version_newer(std::string_view published, std::string_view current);

// Song lyrics: one entry per line. Synced lyrics (LRC "[mm:ss.xx] text") carry each line's start;
// plain ones have at_ms 0 everywhere.
struct LyricLine {
    uint32_t at_ms = 0;
    std::string text;
};
struct Lyrics {
    bool synced = false;
    std::vector<LyricLine> lines;
};
// LRC when `lrc` has timed lines, else `plain` split into lines; empty when neither has text.
Lyrics parse_lyrics(std::string_view plain, std::string_view lrc);
// The line playing at `elapsed_ms` (-1 before the first); always -1 for unsynced lyrics.
int lyric_line_at(const Lyrics& l, uint32_t elapsed_ms);

}  // namespace core
