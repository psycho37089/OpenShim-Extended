#include "skirmish_map_info.h"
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

    return OpenShimTest::ExitCode();
}
