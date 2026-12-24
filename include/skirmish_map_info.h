#pragma once
// Map info header of a map's <stem>.des, as the stock multiplayer map screen
// shows it (WORLD / SIZE / POWERUPS / GEYSERS / SCRAP - the lines at the top
// of multst32.des). The shim SKIRMISH screen shows the same fields under the
// map thumbnail. Header-only policy: no engine calls.
#include <cstddef>
#include <string>

namespace BZROpenShim::SkirmishMapInfo
{
    inline constexpr int kFieldCount = 5;
    inline constexpr const char* kFieldKeys[kFieldCount] = { "WORLD", "SIZE", "POWERUPS", "GEYSERS", "SCRAP" };

    struct Info
    {
        bool have = false;
        std::string value[kFieldCount];
    };

    inline std::string Trim(const std::string& s)
    {
        size_t b = 0, e = s.size();
        while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n'))
            ++b;
        while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n'))
            --e;
        return s.substr(b, e - b);
    }

    inline std::string Upper(const std::string& s)
    {
        std::string out = s;
        for (char& c : out)
            if (c >= 'a' && c <= 'z')
                c = static_cast<char>(c - 'a' + 'A');
        return out;
    }

    // Reads consecutive "KEY: value" lines from the top of the text while the
    // key is one of the five header keys; the block ends at the first line that
    // is not (a blank line, a briefing paragraph, ...). Keys are matched
    // case-insensitively and values are returned upper-cased, as the stock
    // screen shows them.
    inline Info ParseHeader(const std::string& text)
    {
        Info info;
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t eol = text.find_first_of("\r\n", pos);
            const std::string raw = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
            if (eol == std::string::npos)
                pos = text.size();
            else
            {
                pos = eol;
                while (pos < text.size() && (text[pos] == '\r' || text[pos] == '\n'))
                    ++pos;
            }
            const std::string line = Trim(raw);
            if (line.empty())
                break;
            const size_t colon = line.find(':');
            if (colon == std::string::npos)
                break;
            const std::string key = Upper(Trim(line.substr(0, colon)));
            const std::string val = Trim(line.substr(colon + 1));
            int index = -1;
            for (int i = 0; i < kFieldCount; ++i)
                if (key == kFieldKeys[i])
                    index = i;
            if (index < 0)
                break;
            if (info.value[index].empty() && !val.empty())
            {
                info.value[index] = Upper(val);
                info.have = true;
            }
        }
        return info;
    }

    // The shop's unfinished map: multst35 (Titan) ships only a "?" header and
    // no heightmap (.hg2), lighting (.lgt) or thumbnail (.bmp) - the 1998 CD's
    // copy of its .des is the same "?" placeholder (Battlezone wiki: files
    // exist for an additional multst35, heightmap irreparably broken). The
    // values below come from the map's own files, read the way every other
    // stock map's header number matches its files 1:1:
    //   WORLD    trn [Sky] SkyTexture = titan.map (multst29 "Titan" ships the
    //            same sky)
    //   POWERUPS every stock map says No; the bzn has no powerup object
    //   GEYSERS  10 - geyser objects in the bzn (labels carrying "_geyser";
    //            every other stock header equals that count)
    //   SCRAP    400 - npscr objects in the bzn (every other stock header
    //            equals that count: multst01 360, multst34 560, ...)
    //   SIZE     MEDIUM - the fields cannot be derived from the files (every
    //            map's [Size] block reads 5120x5120); ESTIMATE: the value the
    //            other Titan map uses (multst29 Medium)
    // Fills fields that the header left empty or as "?".
    inline void FillPlaceholders(const std::string& stem, Info& info)
    {
        if (stem != "multst35")
            return;
        static const char* const kFallback[kFieldCount] = { "TITAN", "MEDIUM", "NO", "10", "400" };
        for (int i = 0; i < kFieldCount; ++i)
        {
            if (info.value[i].empty() || info.value[i] == "?")
            {
                info.value[i] = kFallback[i];
                info.have = true;
            }
        }
    }

    // The two display lines of the map box: line 1 holds WORLD and SIZE, line 2
    // POWERUPS, GEYSERS and SCRAP. Fields without a value are left out; an
    // empty result means the map ships no header.
    inline std::string Compose(const Info& info, int line)
    {
        std::string out;
        const int first = line == 1 ? 0 : 2;
        const int last = line == 1 ? 2 : kFieldCount;
        for (int i = first; i < last && i < kFieldCount; ++i)
        {
            if (info.value[i].empty())
                continue;
            if (!out.empty())
                out += "   ";
            out += kFieldKeys[i];
            out += ": ";
            out += info.value[i];
        }
        return out;
    }
}
