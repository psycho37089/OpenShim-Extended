// Validates an OpenShim Workshop item folder with the runtime's OWN parsers.
// Usage: ws_validate.exe <itemDir>
// Parses OpenShimManifest.lua (payload manifest + asset sets) exactly like
// plugins/openshim.dll does, then verifies every payload and asset file on
// disk against the manifest hashes and sizes.
#include "openshim_update_manifest.h"
#include "openshim_asset_sets.h"

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace BZROpenShim;

static std::string ReadAll(const fs::path& p, bool& ok)
{
    std::ifstream f(p, std::ios::binary);
    ok = f.good();
    if (!ok) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static int failures = 0;

static void CheckFile(const fs::path& item, const std::string& relSource,
                      const std::string& wantSha, uint64_t wantSize, const char* what)
{
    const fs::path p = item / relSource;
    if (!fs::is_regular_file(p))
    {
        std::printf("  FAIL %-14s missing file %s\n", what, relSource.c_str());
        ++failures;
        return;
    }
    std::string sha;
    uint64_t size = 0;
    if (!Sha256HexOfFile(p, sha, size))
    {
        std::printf("  FAIL %-14s cannot hash %s\n", what, relSource.c_str());
        ++failures;
        return;
    }
    if (wantSize && size != wantSize)
    {
        std::printf("  FAIL %-14s size %llu != manifest %llu\n", what,
                    (unsigned long long)size, (unsigned long long)wantSize);
        ++failures;
        return;
    }
    if (!wantSha.empty() && sha != wantSha)
    {
        std::printf("  FAIL %-14s sha %s != manifest %s\n", what,
                    sha.c_str(), wantSha.c_str());
        ++failures;
        return;
    }
    std::printf("  ok   %-14s %8llu bytes %s\n", what, (unsigned long long)size, sha.substr(0, 12).c_str());
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::printf("usage: ws_validate.exe <itemDir>\n");
        return 2;
    }
    const fs::path item = argv[1];
    bool ok = false;
    const std::string manifestText = ReadAll(item / "OpenShimManifest.lua", ok);
    if (!ok)
    {
        std::printf("cannot read %s\n", (item / "OpenShimManifest.lua").string().c_str());
        return 2;
    }

    OpenShimUpdateManifest m;
    std::string err;
    if (!ParseOpenShimUpdateManifest(manifestText, m, err))
    {
        std::printf("MANIFEST PARSE FAILED: %s\n", err.c_str());
        return 1;
    }
    std::printf("manifest OK: format=%u version=%s arch=%s winmm=%s\n",
                m.formatVersion, m.version.c_str(), m.winmm.architecture.c_str(),
                m.winmm.sha256.substr(0, 12).c_str());

    OpenShimAssetSets sets;
    std::string err2;
    if (!ParseOpenShimAssetSets(manifestText, sets, err2))
    {
        std::printf("ASSET SET PARSE FAILED: %s\n", err2.c_str());
        return 1;
    }
    std::printf("asset sets OK: %zu set(s)\n", sets.sets.size());
    for (const auto& s : sets.sets)
        std::printf("  set=%-14s files=%u entries=%zu hash=%s\n",
                    s.name.c_str(), s.files, s.entries.size(), s.sha256.substr(0, 12).c_str());
    for (const auto& ig : sets.ignored)
        std::printf("  ignored section: %s\n", ig.c_str());

    // ---- on-disk verification -------------------------------------------
    std::printf("payloads:\n");
    CheckFile(item, m.winmm.source, m.winmm.sha256, m.winmm.size, "winmm");
    CheckFile(item, m.loader.source, m.loader.sha256, m.loader.size, "loader");
    CheckFile(item, m.plugin.source, m.plugin.sha256, m.plugin.size, "plugin");
    CheckFile(item, m.network.source, m.network.sha256, m.network.size, "network");
    CheckFile(item, m.patches.source, m.patches.sha256, m.patches.size, "patches");
    CheckFile(item, m.playerConfig.source, m.playerConfig.sha256, m.playerConfig.size, "playerConfig");
    CheckFile(item, m.assetManifest.source, m.assetManifest.sha256, m.assetManifest.size, "assetManifest");
    CheckFile(item, m.helper.source, m.helper.sha256, m.helper.size, "helper");
    if (m.dxvkD3d11.size != 0)
        CheckFile(item, m.dxvkD3d11.source, m.dxvkD3d11.sha256, m.dxvkD3d11.size, "dxvkD3d11");
    if (m.dxvkDxgi.size != 0)
        CheckFile(item, m.dxvkDxgi.source, m.dxvkDxgi.sha256, m.dxvkDxgi.size, "dxvkDxgi");

    std::printf("asset files:\n");
    size_t assetFailures = 0;
    for (const auto& s : sets.sets)
    {
        // entries use backslashes relative to the set source
        for (const auto& e : s.entries)
        {
            std::string rel = s.source;
            for (char& c : rel) if (c == '\\') c = '/';
            std::string path = rel;
            path += '/';
            for (char c : e.path)
            {
                if (c == '\\') path += '/';
                else path += c;
            }
            const size_t before = failures;
            CheckFile(item, path, e.sha256, e.size, s.name.c_str());
            if (failures != before) ++assetFailures;
        }
    }

    std::printf("%s: %d failure(s)\n", failures ? "VALIDATION FAILED" : "VALIDATION PASSED", failures);
    return failures ? 1 : 0;
}
