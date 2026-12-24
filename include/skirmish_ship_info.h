#pragma once
// The starting ship's DESCRIPTION lines: the lines of the ship ODF's
// <odf>.des (HULL: .. / AMMO: .. / weapon names), the same text the stock
// multiplayer lobby shows next to the vehicle preview. The shim SKIRMISH
// screen shows them beside its 3D ship preview. Header-only policy: no engine
// calls.
#include <cstddef>
#include <string>
#include <vector>

namespace BZROpenShim::SkirmishShipInfo
{
    // Non-empty trimmed lines of `text`, at most `maxLines` of them. CR/LF
    // tolerant; blank lines are skipped (a trailing newline is not a line).
    inline std::vector<std::string> Lines(const std::string& text, size_t maxLines)
    {
        std::vector<std::string> out;
        size_t pos = 0;
        while (pos < text.size() && out.size() < maxLines)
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
            const size_t b = raw.find_first_not_of(" \t");
            if (b == std::string::npos)
                continue;
            const size_t e = raw.find_last_not_of(" \t");
            out.push_back(raw.substr(b, e - b + 1));
        }
        return out;
    }
}
