// SPDX-FileCopyrightText: Copyright 2026 bbport contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_trophy_data.h"

#include <algorithm>
#include <cstdlib>

namespace BbTrophy {
namespace {

std::uint64_t Be(std::span<const std::uint8_t> d, std::size_t at, int bytes) {
    std::uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) {
        v = v << 8 | d[at + i];
    }
    return v;
}

// An attribute's value in one start tag ("" when absent).
std::string_view Attribute(std::string_view tag, std::string_view name) {
    const std::string key = " " + std::string(name) + "=\"";
    const auto at = tag.find(key);
    if (at == std::string_view::npos) {
        return {};
    }
    const auto from = at + key.size();
    const auto to = tag.find('"', from);
    return to == std::string_view::npos ? std::string_view{} : tag.substr(from, to - from);
}

std::string Decode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '&') {
            out += text[i];
            continue;
        }
        const auto end = text.find(';', i);
        if (end == std::string_view::npos) {
            out += text[i];
            continue;
        }
        const std::string_view entity = text.substr(i + 1, end - i - 1);
        if (entity == "amp") out += '&';
        else if (entity == "lt") out += '<';
        else if (entity == "gt") out += '>';
        else if (entity == "quot") out += '"';
        else if (entity == "apos") out += '\'';
        else {
            out.append(text.substr(i, end - i + 1)); // numeric and others as they are
        }
        i = end;
    }
    return out;
}

// The text of <element>...</element> inside `body` ("" when absent).
std::string Element(std::string_view body, std::string_view element) {
    const std::string open = "<" + std::string(element) + ">", close = "</" + std::string(element) + ">";
    const auto from = body.find(open);
    if (from == std::string_view::npos) {
        return {};
    }
    const auto to = body.find(close, from + open.size());
    return to == std::string_view::npos ? std::string{}
                                        : Decode(body.substr(from + open.size(), to - from - open.size()));
}

int Number(std::string_view text, int fallback) {
    if (text.empty()) {
        return fallback;
    }
    const std::string s(text);
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    return end == s.c_str() ? fallback : int(v);
}

} // namespace

std::vector<TrpEntry> ReadTrpEntries(std::span<const std::uint8_t> trp) {
    // Header: magic DCA24D00, version, file size (8), entry count, entry size; entries from 0x60.
    if (trp.size() < 0x60 || Be(trp, 0, 4) != 0xDCA24D00u) {
        return {};
    }
    const std::uint64_t count = Be(trp, 16, 4), entry_size = Be(trp, 20, 4);
    if (entry_size < 48 || 0x60 + count * entry_size > trp.size()) {
        return {};
    }
    std::vector<TrpEntry> entries;
    for (std::uint64_t i = 0; i < count; ++i) {
        const std::size_t at = 0x60 + i * entry_size;
        TrpEntry e;
        for (std::size_t c = 0; c < 32 && trp[at + c]; ++c) {
            e.name += char(trp[at + c]);
        }
        // Reject empty names, absolute paths, drive prefixes, and directory components.
        if (e.name.empty() || e.name == "." || e.name == ".." ||
            e.name.find('/') != std::string::npos || e.name.find('\\') != std::string::npos ||
            e.name.find(':') != std::string::npos) {
            return {};
        }
        e.offset = Be(trp, at + 32, 8);
        e.size = Be(trp, at + 40, 8);
        if (e.offset > trp.size() || e.size > trp.size() - e.offset) {
            return {};
        }
        entries.push_back(std::move(e));
    }
    return entries;
}

std::optional<std::string> NpCommId(std::span<const std::uint8_t> npbind) {
    constexpr std::size_t At = 0x84, Length = 12;
    if (npbind.size() < At + Length) {
        return std::nullopt;
    }
    std::string id(reinterpret_cast<const char*>(npbind.data() + At), Length);
    if (id.rfind("NPWR", 0) != 0) {
        return std::nullopt;
    }
    return id;
}

std::string StripPadding(std::span<const std::uint8_t> plain) {
    std::size_t size = plain.size();
    if (size > 0) {
        const std::uint8_t pad = plain[size - 1];
        if (pad >= 1 && pad <= 16 && pad <= size &&
            std::all_of(plain.end() - pad, plain.end(), [pad](std::uint8_t b) { return b == pad; })) {
            size -= pad;
        }
    }
    return std::string(reinterpret_cast<const char*>(plain.data()), size);
}

std::vector<Trophy> ParseTrophies(std::string_view xml) {
    std::vector<Trophy> trophies;
    std::size_t pos = 0;
    while ((pos = xml.find("<trophy ", pos)) != std::string_view::npos) {
        const auto tag_end = xml.find('>', pos);
        if (tag_end == std::string_view::npos) {
            break;
        }
        const std::string_view tag = xml.substr(pos, tag_end - pos);
        Trophy t;
        t.id = Number(Attribute(tag, "id"), -1);
        const auto grade = Attribute(tag, "ttype");
        t.grade = grade.empty() ? '?' : grade[0];
        t.platinum = Number(Attribute(tag, "pid"), -1);
        t.hidden = Attribute(tag, "hidden") == "yes";
        std::size_t next = tag_end + 1;
        if (tag.back() != '/') { // <trophy ...>...</trophy>: the name and detail inside
            const auto close = xml.find("</trophy>", tag_end);
            const std::string_view body =
                xml.substr(tag_end + 1, (close == std::string_view::npos ? xml.size() : close) - tag_end - 1);
            t.name = Element(body, "name");
            t.detail = Element(body, "detail");
            next = close == std::string_view::npos ? xml.size() : close;
        }
        if (t.id >= 0) {
            trophies.push_back(std::move(t));
        }
        pos = next;
    }
    return trophies;
}

std::vector<int> Unlock(const std::vector<Trophy>& trophies, std::set<int>& unlocked, int id) {
    std::vector<int> announce;
    if (!unlocked.insert(id).second) {
        return announce;
    }
    announce.push_back(id);
    const auto it = std::find_if(trophies.begin(), trophies.end(), [id](const Trophy& t) { return t.id == id; });
    if (it == trophies.end() || it->platinum < 0 || unlocked.contains(it->platinum)) {
        return announce;
    }
    const int platinum = it->platinum;
    const bool complete = std::all_of(trophies.begin(), trophies.end(), [&](const Trophy& t) {
        return t.platinum != platinum || unlocked.contains(t.id);
    });
    if (complete) {
        unlocked.insert(platinum);
        announce.push_back(platinum);
    }
    return announce;
}

std::optional<std::vector<std::uint8_t>> ParseKey(std::string_view hex) {
    while (!hex.empty() && (hex.back() == ' ' || hex.back() == '\r' || hex.back() == '\n' || hex.back() == '"')) {
        hex.remove_suffix(1);
    }
    while (!hex.empty() && (hex.front() == ' ' || hex.front() == '"')) {
        hex.remove_prefix(1);
    }
    if (hex.size() != 32) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> key(16);
    for (std::size_t i = 0; i < 16; ++i) {
        int v = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = hex[i * 2 + k];
            const int d = c >= '0' && c <= '9'   ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                 : -1;
            if (d < 0) {
                return std::nullopt;
            }
            v = v * 16 + d;
        }
        key[i] = std::uint8_t(v);
    }
    return key;
}

std::vector<Trophy> FallbackTrophiesFor(std::string_view np_comm_id, std::string_view title_id) {
    const bool is_gintama = (np_comm_id == "NPWR13340_00" || np_comm_id == "NPWR13339_00" ||
                             title_id == "CUSA08201" || title_id == "CUSA08278" || title_id == "CUSA08279");
    if (!is_gintama) {
        return {};
    }
    struct Entry {
        int id;
        char grade;
        const char* name;
        const char* detail;
    };
    static constexpr Entry kList[50] = {
        {0,  'P', "Those who protect everything", "Acquired all trophies."},
        {1,  'G', "Shiroyasha", "Acquired S rating for all Gintama Chronicles scenarios."},
        {2,  'G', "People are more free than they would believe", "Unlocked all skills for all playable characters."},
        {3,  'G', "We'll return for sure", "Collected all Super Silver Orbs."},
        {4,  'S', "I'll do anything for this guy", "Unlocked all Gintama Chronicles Achievements."},
        {5,  'S', "Once the flag waves, it's goodbye", "Viewed all Gintama Chronicles Special Finishes."},
        {6,  'S', "The Best Disciple", "Carried out maximum upgrades for a single playable character."},
        {7,  'S', "What fine adults we've become", "Unlocked all playable characters."},
        {8,  'S', "City of Iron", "Cleared Kabukicho Ultimate Rumble with all playable characters."},
        {9,  'S', "Shall we reminisce about the good old days?", "Completed all Gintama Motion Pictures."},
        {10, 'B', "A Monster's Child", "Cleared Prologue."},
        {11, 'B', "The stupidest samurai In the universe!", "Cleared the Chronicle Benizakura."},
        {12, 'B', "Here on earth, dawn always follows the night", "Cleared the Chronicle Yoshiwara In Flames."},
        {13, 'B', "You smoke too much, Old Man", "Cleared the Chronicle Kabukicho's Four Deities."},
        {14, 'B', "Don't think you'll get past these thorns easily!", "Cleared the Chronicle Baragaki."},
        {15, 'B', "The courtesans have come to topple the nation", "Cleared the Chronicle Nation's Courtesan."},
        {16, 'B', "Farewell, my dearest homies...", "Cleared the Chronicle Shogun's Assassination."},
        {17, 'B', "Shinsengumiii!! Fight!!!!", "Cleared the Chronicle Farewell, Shinsengumi."},
        {18, 'B', "Let's go home as a family", "Cleared the Chronicle Battle at Rakuyo."},
        {19, 'B', "Land of the Samurai", "Cleared the Side Stories."},
        {20, 'B', "Watch out for death flags", "Activated a Gintama Chronicles Special Finish."},
        {21, 'B', "Don't look down on planet Earth's cops", "Unlocked more than 30 Gintama Chronicles Achievements."},
        {22, 'B', "Bonds come in all shapes and sizes", "Activated Super Silver Orb Set Abilities."},
        {23, 'B', "You are indeed always this strong", "Activated Hurricane Clash."},
        {24, 'B', "Kamehamehaaa!!", "Used a Special Skill."},
        {25, 'B', "I'll purge every single one of you", "Defeated 100 enemies during a single Awakening."},
        {26, 'B', "This is where you'll all be executed", "Achieved 1,000 kills in a single battle."},
        {27, 'B', "Get in my way and I'll kill you", "Achieved 1,500 kills in a single battle."},
        {28, 'B', "I don't need a license to run someone over", "Achieved 2,000 combos in a single battle."},
        {29, 'B', "Just try and stop my ambition", "Achieved 5,000 combos in a single battle."},
        {30, 'B', "The orbs are in Fever Mode", "Activated 3 Ginpachinko in a single battle."},
        {31, 'B', "Good-For-Nothing Old Man", "Activated 5 Ginpachinko in a single battle."},
        {32, 'B', "Ultimate Attacks that are too difficult to execute can't be used", "Activated Awakening Rumble 5 times in a single battle."},
        {33, 'B', "This eye sees all", "Executed Just Guard 10 times in a single battle."},
        {34, 'B', "Redbeanbunredbeanbunredbeanbunredbeanbunredbeanbun", "Acquired 5 Red Bean Buns in a single battle."},
        {35, 'B', "I'll simply destroy this rotten world", "Defeated over 10,000 enemies."},
        {36, 'B', "I wouldn't mind overthrowing a country", "Defeated over 100,000 enemies."},
        {37, 'B', "Just a couple more walls to go", "Defeated over 5,000 enemies while in Awakening mode."},
        {38, 'B', "Our practice swings can kill", "Defeated over 1,000 enemies with Awakening Rumble."},
        {39, 'B', "A lawless town attracts crazy folk", "Cleared Kabukicho Ultimate Rumble."},
        {40, 'B', "So we've learned to save the best for last", "Defeated a Kabukicho Ultimate Rumble Interloper boss in your last turn."},
        {41, 'B', "Yesterday's enemy is still today's enemy, or something like that", "Defeated all Kabukicho Ultimate Rumble Interloper bosses."},
        {42, 'B', "Your blade cannot cut me", "Won a battle without taking any damage."},
        {43, 'B', "Who needs censorship", "Defeated 50 enemies with Mosaic activated."},
        {44, 'B', "It's the Shogunnn?!", "Acquired the Shigeshige Tokugawa Silver Orb."},
        {45, 'B', "I am Cello - Uuuaaarghh!!", "Defeated 100 enemies as Cello."},
        {46, 'B', "Everyone looks like they have Mohawks!", "Acquired 3,000,000 Pachi Orbs."},
        {47, 'B', "Welcome to the Shoka Sonjuku School", "Viewed all Gintama Motion Picture tutorials."},
        {48, 'B', "I know you'll have my back", "Acquired 100 Super Silver Orbs."},
        {49, 'B', "Shut up, I'm changing my Image", "Acquired all costumes."},
    };
    std::vector<Trophy> out;
    out.reserve(50);
    for (const auto& e : kList) {
        Trophy t;
        t.id = e.id;
        t.grade = e.grade;
        t.platinum = (e.id == 0) ? -1 : 0;
        t.hidden = false;
        t.name = e.name;
        t.detail = e.detail;
        out.push_back(std::move(t));
    }
    return out;
}

} // namespace BbTrophy
