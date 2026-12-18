// The layout builder: zip files and Stream Deck profiles.

#include "check.h"
#include "deck/layout.h"
#include "deck/zip.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

using namespace puffy;
using namespace puffy::deck;
using namespace winrt::Windows::Data::Json;

namespace {

JsonObject json(const std::string& text) {
    static const bool started = [] {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
        } catch (...) {
        }
        return true;
    }();
    (void)started;
    JsonObject object{nullptr};
    if (!JsonObject::TryParse(winrt::to_hstring(text), object)) check::fail(__FILE__, __LINE__, "not JSON: " + text);
    return object;
}

ProfileOptions testOptions() {
    ProfileOptions options;
    options.pluginVersion = "0.2.0.0";
    auto counter = std::make_shared<int>(0);
    options.uuid = [counter] {
        char text[40];
        std::snprintf(text, sizeof(text), "00000000-0000-4000-8000-%012d", ++*counter);
        return std::string(text);
    };
    return options;
}

const File* find(const std::vector<File>& files, const std::string& suffix, const std::string& containing = "") {
    for (const auto& f : files) {
        if (f.path.ends_with(suffix) && f.data.find(containing) != std::string::npos) return &f;
    }
    return nullptr;
}

}  // namespace

TEST(crcMatchesTheStandard) {
    CHECK(zip::crc32("123456789") == 0xCBF43926u);
    CHECK(zip::crc32("") == 0);
}

TEST(zipReadsBackWhatItWrites) {
    const std::vector<zip::Entry> entries = {{"folder/", ""}, {"folder/a.json", "{\"x\":1}"}, {"b.txt", std::string(5000, 'z')}};
    const auto archive = zip::archive(entries);
    CHECK(archive.substr(0, 4) == std::string("PK\x03\x04", 4));
    const auto back = zip::read(archive);
    CHECK(back.size() == 3);
    CHECK(back[1].name == "folder/a.json");
    CHECK(back[1].data == "{\"x\":1}");
    CHECK(back[2].data.size() == 5000);
    // A damaged byte fails the check.
    auto damaged = archive;
    damaged[82] ^= 1;  // inside folder/a.json's data
    CHECK(zip::read(damaged).empty());
}

TEST(everyDeviceGetsAFullSuggestion) {
    for (const auto& d : devices()) {
        const auto layout = suggested(d);
        CHECK(static_cast<int>(layout.keys.size()) == d.keys());
        CHECK(static_cast<int>(layout.dials.size()) == d.dials);
        CHECK(std::count(layout.keys.begin(), layout.keys.end(), Slot::session) == 1);
    }
    const auto plus = suggested(*device("20GBD9901"));
    CHECK(plus.dials[0] == Slot::sessionDial);
    CHECK(plus.keys[0] == Slot::profile1);
    CHECK(plus.keys[4] == Slot::session);
}

TEST(layoutsSurviveSaving) {
    const auto& plus = *device("20GBD9901");
    auto layout = suggested(plus);
    layout.keys[7] = Slot::heat;
    layout.keys[6] = Slot::clean;
    layout.keys[5] = Slot::battery;
    layout.dials[3] = Slot::cleanDial;
    const auto text = encode(layout);
    CHECK(decode(plus, text) == layout);
    // A layout for another device, or a damaged one, isn't used.
    CHECK(!decode(*device("20GAI9901"), text));
    CHECK(!decode(plus, "s,p1|sd"));
    CHECK(!decode(plus, "sd,-,-,-,-,-,-,-|-,-,-,-"));
    const auto& mini = *device("20GAI9901");
    CHECK(decode(mini, encode(suggested(mini))) == suggested(mini));
}

TEST(profilePlacesKeysAndDials) {
    const auto& plus = *device("20GBD9901");
    const auto files = profileFiles(suggested(plus), testOptions());
    const auto* package = find(files, "package.json");
    CHECK(package != nullptr);
    CHECK(json(package->data).GetNamedString(L"DeviceModel") == L"20GBD9901");
    CHECK(json(package->data).GetNamedArray(L"RequiredPlugins").GetStringAt(0) == L"dev.puffy.peak");

    // The profile's own manifest names the page, in lowercase as Stream Deck writes it.
    const auto* manifest = find(files, ".sdProfile/manifest.json");
    CHECK(manifest != nullptr);
    const auto top = json(manifest->data);
    CHECK(top.GetNamedObject(L"Device").GetNamedString(L"Model") == L"20GBD9901");
    const auto pageId = winrt::to_string(top.GetNamedObject(L"Pages").GetNamedString(L"Current"));
    CHECK(pageId == "00000000-0000-4000-8000-000000000002");
    for (const auto& f : files) CHECK(f.path.starts_with("package.json") || f.path.starts_with("Profiles/00000000-0000-4000-8000-000000000001.sdProfile") || f.path == "Profiles/");

    const auto* page = find(files, "/manifest.json", "Keypad\"},");
    CHECK(page != nullptr);
    CHECK(page->path.find("00000000-0000-4000-8000-000000000002") != std::string::npos);
    const auto controllers = json(page->data).GetNamedArray(L"Controllers");
    const auto keys = controllers.GetObjectAt(0).GetNamedObject(L"Actions");
    CHECK(keys.Size() == 8);
    CHECK(keys.GetNamedObject(L"0,0").GetNamedString(L"UUID") == L"dev.puffy.peak.profile");
    CHECK(keys.GetNamedObject(L"3,0").GetNamedObject(L"Settings").GetNamedNumber(L"slot") == 3);
    CHECK(keys.GetNamedObject(L"0,1").GetNamedString(L"UUID") == L"dev.puffy.peak.session");
    CHECK(keys.GetNamedObject(L"0,1").GetNamedObject(L"Settings").GetNamedBoolean(L"hold"));
    CHECK(keys.GetNamedObject(L"3,1").GetNamedString(L"UUID") == L"dev.puffy.peak.clean");
    CHECK(keys.GetNamedObject(L"3,1").GetNamedObject(L"Settings").GetNamedNumber(L"fahrenheit") == 325);
    const auto dials = controllers.GetObjectAt(1);
    CHECK(dials.GetNamedString(L"Type") == L"Encoder");
    CHECK(dials.GetNamedObject(L"Actions").GetNamedObject(L"1,0").GetNamedString(L"UUID") == L"dev.puffy.peak.dial.boost");
    CHECK(dials.GetNamedObject(L"Actions").GetNamedObject(L"3,0").GetNamedString(L"UUID") == L"dev.puffy.peak.dial.clean");
}

TEST(profileForKeysOnlyDeviceHasNoDials) {
    const auto files = profileFiles(suggested(*device("20GBA9901")), testOptions());
    const auto* page = find(files, "/manifest.json", "Keypad");
    CHECK(page != nullptr);
    CHECK(json(page->data).GetNamedArray(L"Controllers").Size() == 1);
}

TEST(profileFileIsAZipOfTheFiles) {
    const auto layout = suggested(*device("20GBD9901"));
    const auto archive = streamDeckProfile(layout, testOptions());
    const auto entries = zip::read(archive);
    const auto files = profileFiles(layout, testOptions());
    CHECK(entries.size() == files.size());
    CHECK(entries[0].name == "package.json");
    CHECK(streamDeckProfile(Layout{"unknown", {}, {}}, testOptions()).empty());
}
