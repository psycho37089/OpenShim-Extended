#include "skirmish_map_info.h"
#include "skirmish_ship_info.h"
#include "test_check.h"
#include <string>

using namespace BZROpenShim::SkirmishMapInfo;
using OpenShimTest::Check;

int main()
{
    // The real multst32.des header (reference/ReduxAssets/en/multst32.des), CRLF
    // and a trailing tab after the geyser count.
    const std::string multst32 =
        "WORLD: Mars\r\nSIZE: Large\r\nPOWERUPS: No\r\nGEYSERS: 6\t\r\nSCRAP: 300";
    const Info a = ParseHeader(multst32);
    Check(a.have, "multst32 header parsed");
    Check(a.value[0] == "MARS", "world");
    Check(a.value[1] == "LARGE", "size");
    Check(a.value[2] == "NO", "powerups");
    Check(a.value[3] == "6", "geysers, trailing tab trimmed");
    Check(a.value[4] == "300", "scrap");
    Check(Compose(a, 1) == "WORLD: MARS   SIZE: LARGE", "line 1");
    Check(Compose(a, 2) == "POWERUPS: NO   GEYSERS: 6   SCRAP: 300", "line 2");

    // A briefing paragraph after the header does not leak into the values;
    // the block ends at the first line that is not a header key.
    const Info b = ParseHeader("WORLD: Europa\nSIZE: Medium\nGEYSERS: 9\n\nSteal a scavenger.");
    Check(b.have, "partial header parsed");
    Check(b.value[0] == "EUROPA" && b.value[1] == "MEDIUM" && b.value[3] == "9", "partial fields");
    Check(b.value[2].empty() && b.value[4].empty(), "absent fields stay empty");
    Check(Compose(b, 2) == "GEYSERS: 9", "missing fields left out");
    Check(Compose(b, 1) == "WORLD: EUROPA   SIZE: MEDIUM", "line 1 without absent fields");

    // A briefing that opens with prose (no header) yields nothing.
    const Info c = ParseHeader("Steal a Chinese scavenger, inspect the base.\n\nWORLD: Mars\n");
    Check(!c.have, "prose first: no header");
    Check(Compose(c, 1).empty() && Compose(c, 2).empty(), "no header: empty lines");

    // Empty / malformed input.
    const Info d = ParseHeader("");
    Check(!d.have, "empty text");
    const Info e = ParseHeader("WORLD Mars\nSIZE: Large\n");
    Check(!e.have, "a line without a colon ends the block");
    const Info f = ParseHeader("world: mars\nsize: large\n");
    Check(f.have && f.value[0] == "MARS" && f.value[1] == "LARGE", "keys are case-insensitive");

    // multst35 ships a "?" placeholder header: FillPlaceholders supplies its
    // values from its own files (Titan sky, 10 geysers, 400 scrap), every
    // other map is left untouched.
    {
        const Info p = ParseHeader("WORLD: ?\r\nSIZE: ?\r\nPOWERUPS: ?\r\nGEYSERS: ?\t\r\nSCRAP: ?");
        Info q = p;
        FillPlaceholders("multst35", q);
        Check(q.value[0] == "TITAN" && q.value[1] == "MEDIUM" && q.value[2] == "NO" && q.value[3] == "10" &&
                  q.value[4] == "400",
              "multst35 placeholder filled");
        Info r = ParseHeader("WORLD: Moon\r\nSIZE: Small\r\nPOWERUPS: No\r\nGEYSERS: 11\t\r\nSCRAP: 360");
        FillPlaceholders("multst01", r);
        Check(r.value[0] == "MOON" && r.value[3] == "11", "other maps untouched");
    }

    // Ship description lines: the ODF's <odf>.des (lobby DESCRIPTION column).
    {
        using BZROpenShim::SkirmishShipInfo::Lines;
        // avtank.des (Grizzly), as shipped.
        const auto grizzly = Lines("HULL: 3000\r\nAMMO: 1200\r\nAT-Stabber\r\nMinigun\r\nThumper\r\nMDM Mortar\r\n", 6);
        Check(grizzly.size() == 6 && grizzly[0] == "HULL: 3000" && grizzly[1] == "AMMO: 1200", "hull and ammo lines");
        Check(grizzly[2] == "AT-Stabber" && grizzly[5] == "MDM Mortar", "weapon lines, trailing newline not a line");
        // avtump.des (Badger): three lines.
        const auto badger = Lines("HULL: 4000\r\nAMMO: 2000\r\nMinigun x2", 6);
        Check(badger.size() == 3 && badger[2] == "Minigun x2", "short description");
        // The cap: extra lines are dropped.
        Check(Lines("a\r\nb\r\nc\r\nd\r\ne\r\nf\r\ng\r\n", 6).size() == 6, "capped at maxLines");
        Check(Lines("", 6).empty() && Lines("\r\n\r\n", 6).empty(), "blank text: no lines");
        Check(Lines("  HULL: 1  \r\n", 6).size() == 1 && Lines("  HULL: 1  \r\n", 6)[0] == "HULL: 1", "lines trimmed");
    }

    return OpenShimTest::ExitCode();
}
