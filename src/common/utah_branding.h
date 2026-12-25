// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

// Arizona Coyotes -> Utah Mammoth rewriting for the strings NHL 24 hands its UI through the
// UI-insert function (see Hook_UIInsert in memory_patcher.cpp). Kept free of emulator types so the
// same code runs unchanged in a standalone test.
namespace UtahBranding {

inline char Lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline char Upper(char c) {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
}

inline bool IsAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

inline bool IsWordChar(char c) {
    return IsAlpha(c) || (c >= '0' && c <= '9');
}

inline bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (Lower(a[i]) != Lower(b[i])) {
            return false;
        }
    }
    return true;
}

inline bool EqualsIgnoreCase(const char* a, std::string_view b) {
    return a != nullptr && EqualsIgnoreCase(std::string_view{a}, b);
}

// The game shows some team strings in capitals (scorebug, banners, arena boards). A replacement
// follows the letter case of the text it replaces: all capitals, all lower case, or as written.
inline std::string MatchCase(std::string_view source, std::string_view replacement) {
    bool any_upper = false;
    bool any_lower = false;
    for (char c : source) {
        any_upper |= (c >= 'A' && c <= 'Z');
        any_lower |= (c >= 'a' && c <= 'z');
    }
    std::string out{replacement};
    if (any_upper && !any_lower) {
        for (char& c : out) {
            c = Upper(c);
        }
    } else if (any_lower && !any_upper) {
        for (char& c : out) {
            c = Lower(c);
        }
    }
    return out;
}

// Rewritten strings must outlive the call: the game may keep the pointer. Each distinct result is
// stored once and never freed. The set is capped so a string that changes every frame (a clock, a
// score) cannot grow it without bound; past the cap the original text is left alone.
inline const char* Intern(std::string&& s) {
    static std::mutex mutex;
    static std::unordered_set<std::string> pool;
    constexpr size_t kMaxStrings = 8192;
    std::scoped_lock lk{mutex};
    if (const auto it = pool.find(s); it != pool.end()) {
        return it->c_str();
    }
    if (pool.size() >= kMaxStrings) {
        return nullptr;
    }
    return pool.insert(std::move(s)).first->c_str();
}

inline const char* InternMatchingCase(std::string_view source, std::string_view replacement) {
    return Intern(MatchCase(source, replacement));
}

struct Phrase {
    std::string_view from;
    std::string_view to;
};

// Whole-word phrases replaced anywhere inside a longer string (news, headlines, recaps, menus).
// Longer phrases come first so "Arizona Coyotes" is not left as "Arizona Mammoth". A bare
// "Arizona" is not in this list: inside free text it can be a player's home state.
inline constexpr Phrase kPhrases[] = {
    {"Arizona Coyotes", "Utah Mammoth"},
    {"Arizona Arena", "Delta Center"},
    {"Tempe, AZ", "Salt Lake City, UT"},
    {"Coyotes", "Mammoth"},
};

inline const Phrase* PhraseAt(std::string_view text, size_t pos) {
    if (pos > 0 && IsWordChar(text[pos - 1])) {
        return nullptr;
    }
    for (const auto& p : kPhrases) {
        if (text.size() - pos < p.from.size()) {
            continue;
        }
        if (!EqualsIgnoreCase(text.substr(pos, p.from.size()), p.from)) {
            continue;
        }
        // The Phoenix Coyotes are history and keep their name.
        if (p.from == "Coyotes" && pos >= 8 && EqualsIgnoreCase(text.substr(pos - 8, 8), "Phoenix ")) {
            continue;
        }
        const size_t end = pos + p.from.size();
        if (end < text.size() && IsWordChar(text[end])) {
            continue;
        }
        return &p;
    }
    return nullptr;
}

// Replaces every whole-word phrase in `text`. Returns an empty string when nothing matched.
inline std::string ReplacePhrases(std::string_view text) {
    std::string out;
    bool changed = false;
    size_t copied = 0;
    for (size_t i = 0; i < text.size();) {
        const Phrase* p = PhraseAt(text, i);
        if (p == nullptr) {
            ++i;
            continue;
        }
        out.append(text.substr(copied, i - copied));
        const std::string_view matched = text.substr(i, p->from.size());
        std::string repl = MatchCase(matched, p->to);
        i += p->from.size();
        // "Coyotes'" (plural possessive) reads "Mammoth's".
        if (p->from == "Coyotes" && i < text.size() && text[i] == '\'' &&
            (i + 1 == text.size() || !IsAlpha(text[i + 1]))) {
            repl += MatchCase(matched, "'s");
            ++i;
        }
        out += repl;
        copied = i;
        changed = true;
    }
    if (!changed) {
        return {};
    }
    out.append(text.substr(copied));
    return out;
}

// Cheap test that skips the phrase scan for the vast majority of strings.
inline bool MayContainPhrase(std::string_view text) {
    for (size_t i = 0; i + 4 < text.size(); ++i) {
        const char a = Lower(text[i]);
        const char b = Lower(text[i + 1]);
        if ((a == 'o' && b == 'y') || (a == 'r' && b == 'i') || (a == 'e' && b == 'm')) {
            return true;
        }
    }
    return false;
}

// Capitals only: "Ari" is also a first name.
inline bool IsArizonaAbbreviation(const char* val) {
    const std::string_view text{val != nullptr ? val : ""};
    return text == "PHX" || text == "ARZ" || text == "ARI";
}

inline bool IsTeamIdentity(const char* val) {
    return EqualsIgnoreCase(val, "Arizona") || EqualsIgnoreCase(val, "Utah") ||
           EqualsIgnoreCase(val, "Coyotes") || EqualsIgnoreCase(val, "Mammoth") ||
           EqualsIgnoreCase(val, "Arizona Coyotes") || EqualsIgnoreCase(val, "Utah Mammoth") ||
           IsArizonaAbbreviation(val) || EqualsIgnoreCase(val, "UTA");
}

inline bool KeyIn(std::string_view key, std::initializer_list<std::string_view> names) {
    for (const auto name : names) {
        if (EqualsIgnoreCase(key, name)) {
            return true;
        }
    }
    return false;
}

// Per-thread state of the map being filled: the game fills one team's map with a run of inserts.
struct MapState {
    const void* map = nullptr;
    bool is_utah = false;
    // Set by a word only the team uses (Coyotes, Mammoth), never by "Arizona" or an abbreviation
    // alone.
    bool has_team_word = false;
};

inline bool IsTeamWord(const char* val) {
    return EqualsIgnoreCase(val, "Coyotes") || EqualsIgnoreCase(val, "Arizona Coyotes") ||
           EqualsIgnoreCase(val, "Mammoth") || EqualsIgnoreCase(val, "Utah Mammoth");
}

// Returns the value to insert for (key, val): `val` itself when nothing changes.
inline const char* Rewrite(MapState& state, const void* map, const char* key, const char* val) {
    if (map != state.map) {
        state.map = map;
        state.is_utah = false;
        state.has_team_word = false;
    }
    const bool team_word_before = state.has_team_word;
    if (IsTeamIdentity(val)) {
        state.is_utah = true;
    }
    if (IsTeamWord(val)) {
        state.has_team_word = true;
    }
    const bool allow_empty = state.is_utah && (val == nullptr || val[0] == '\0');
    const auto swap = [&](std::string_view to, bool marks_team = true) -> const char* {
        state.is_utah |= marks_team;
        if (val == nullptr || val[0] == '\0') {
            return to.data();
        }
        const char* out = InternMatchingCase(val, to);
        return out ? out : to.data();
    };

    // Measured once: it is compared against every name below.
    const std::string_view name{key};

    if (KeyIn(name,
              {"TeamCity", "CityName", "CategoryName", "FranchiseCategory", "City", "TeamCityName",
               "TeamNameLine1", "UserTeamNameLine1", "FranchiseTeamNameLine1",
               "OpponentTeamNameLine1", "NameLine1", "Line1Name", "Team_Line1Name", "Line1"})) {
        if (allow_empty || EqualsIgnoreCase(val, "Arizona")) {
            return swap("Utah");
        }
    } else if (KeyIn(name, {"TileName"})) {
        if (EqualsIgnoreCase(val, "Arizona")) {
            return swap("Utah");
        }
    } else if (KeyIn(name, {"TeamFullName", "FullName"})) {
        if (allow_empty || EqualsIgnoreCase(val, "Arizona Coyotes")) {
            return swap("Utah Mammoth");
        }
    } else if (KeyIn(name,
                     {"TeamName", "TeamNameLine2", "UserTeamNameLine2", "FranchiseTeamNameLine2",
                      "OpponentTeamNameLine2", "NameLine2", "Line2Name", "Team_Line2Name",
                      "teamLine2Name", "Line2", "TeamNickname", "NickName", "Nickname"})) {
        if (allow_empty || EqualsIgnoreCase(val, "Coyotes")) {
            return swap("Mammoth");
        }
    } else if (KeyIn(name, {"TeamAbbrName", "AbbrName", "TeamAbbreviation", "TeamAbbr",
                           "Abbreviation"})) {
        if (allow_empty || IsArizonaAbbreviation(val)) {
            return swap("UTA");
        }
    } else if (KeyIn(name, {"ArenaName", "StadiumName", "VenueName", "Arena", "Stadium", "Venue"})) {
        if (allow_empty || EqualsIgnoreCase(val, "Arizona Arena")) {
            return swap("Delta Center", false);
        }
    } else if (KeyIn(name, {"ArenaCity", "StadiumCity", "VenueCity", "ArenaLocation",
                           "StadiumLocation"})) {
        if (allow_empty || EqualsIgnoreCase(val, "Tempe, AZ")) {
            return swap("Salt Lake City, UT", false);
        }
        if (EqualsIgnoreCase(val, "Tempe")) {
            return swap("Salt Lake City", false);
        }
    }

    if (val == nullptr || val[0] == '\0') {
        return val;
    }
    // Keys the list above does not name: the team's own words are replaced wherever they appear.
    // The abbreviations are also short codes, so they are only replaced in a map that already
    // named the team. A plain "Arizona" under another key is left: it can be a birth state.
    if (team_word_before && IsArizonaAbbreviation(val)) {
        return swap("UTA");
    }
    const std::string_view text{val};
    if (text.size() > 512 || !MayContainPhrase(text)) {
        return val;
    }
    std::string replaced = ReplacePhrases(text);
    if (replaced.empty()) {
        return val;
    }
    const char* out = Intern(std::move(replaced));
    return out ? out : val;
}

} // namespace UtahBranding
