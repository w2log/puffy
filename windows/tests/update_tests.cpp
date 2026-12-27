#include "check.h"
#include "update/release.h"

#include <fstream>

using namespace puffy::update;

namespace {

const std::string hash(64, 'a');

std::string release(const std::string& tag, const std::string& flags = "", const std::string& digest = "sha256:" + hash,
                    const std::string& host = "https://github.com/w2log/puffy/releases/download/") {
    return R"({"tag_name":")" + tag + "\"," + flags + R"("assets":[{"name":"SHA256SUMS.txt"},{"name":"PuffySetup.exe","state":"uploaded",)"
           R"("size":1702912,"digest":")" + digest + R"(","browser_download_url":")" + host + tag + "/PuffySetup.exe\"}]}";
}

}  // namespace

TEST(versionsCompareAsNumbers) {
    CHECK(parseVersion("0.10.0") > parseVersion("0.9.9"));
    CHECK(parseVersion("1.0.0") > parseVersion("0.99.0"));
    for (const char* text : {"", "1", "1.2", "1.2.3.4", "1.2.x", "v1.2.3", "1.2.3-beta", "1.-2.3", "1..3"}) CHECK(!parseVersion(text));
}

TEST(findsTheNewestWindowsRelease) {
    const auto json = "[" + release("ios-v9.0.0") + "," + release("windows-v0.4.1") + "," + release("windows-v0.10.0") + "," +
                      release("windows-v0.9.0") + "]";
    const auto found = newerRelease(json, "0.4.0");
    CHECK(found.has_value());
    CHECK(found->version == "0.10.0");
    CHECK(found->sha256 == hash);
    CHECK(found->size == 1702912);
    CHECK(found->url == "https://github.com/w2log/puffy/releases/download/windows-v0.10.0/PuffySetup.exe");
    CHECK(!newerRelease(json, "0.10.0"));
    CHECK(!newerRelease(json, "1.0.0"));
}

TEST(skipsReleasesItCantTrust) {
    const auto none = [](const std::string& one) { return !newerRelease("[" + one + "]", "0.4.0"); };
    CHECK(none(release("windows-v0.5.0", R"("draft":true,)")));
    CHECK(none(release("windows-v0.5.0", R"("prerelease":true,)")));
    CHECK(none(release("windows-v0.5.0", "", "")));
    CHECK(none(release("windows-v0.5.0", "", "sha256:123")));
    CHECK(none(release("windows-v0.5.0", "", "sha256:" + hash, "https://example.com/")));
    CHECK(none(R"({"tag_name":"windows-v0.5.0","assets":null})"));
    CHECK(none("7"));
    CHECK(!newerRelease("[]", "0.4.0"));
    CHECK_THROWS(std::runtime_error, newerRelease(R"({"message":"rate limit"})", "0.4.0"), [](const auto&) { return true; });
}

TEST(checksTheDownload) {
    const auto path = std::filesystem::temp_directory_path() / "puffy-update-test.bin";
    std::ofstream(path, std::ios::binary) << "abc";
    Release release{"0.5.0", "", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 3};
    CHECK(isIntact(path, release));
    release.size = 4;
    CHECK(!isIntact(path, release));
    release.size = 3;
    release.sha256 = hash;
    CHECK(!isIntact(path, release));
    std::filesystem::remove(path);
    CHECK(!isIntact(path, release));
    CHECK(sha256(path).empty());
}
