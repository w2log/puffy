#include "check.h"
#include "config/config.h"

using namespace puffy;
using namespace puffy::config;
using namespace std::chrono_literals;

TEST(configFileStartsWithTheDefaults) {
    const auto parsed = parse(defaultText());
    CHECK(parsed.problems.empty());
    CHECK(parsed.config == Config{});
    CHECK(parse("").config == Config{});
}

TEST(configFileChangesSettings) {
    const auto parsed = parse("\xEF\xBB\xBF[Polling]\r\n default = 2000 # slower\r\nidle=5000\r\nidle_after = 10\r\nheating = 200\r\n"
                              "battery = 60\r\ndevice_settings = 120\r\n[connection]\r\nreconnect = 10\r\nsearch = 12\r\n"
                              "[updates]\r\nmode = Notify\r\ncheck_every = 48\r\n[window]\r\nclose_button = quit\r\n"
                              "[notifications]\r\ncleaning_done = off");
    CHECK(parsed.problems.empty());
    const auto& c = parsed.config;
    CHECK(c.polling.normal == 2000ms);
    CHECK(c.polling.idle == 5000ms);
    CHECK(c.polling.idleAfter == 10s);
    CHECK(c.polling.heating == 200ms);
    CHECK(c.polling.battery == 60s);
    CHECK(c.polling.settings == 120s);
    CHECK(c.reconnect == 10s);
    CHECK(c.scan == 12s);
    CHECK(c.updates == Updates::notify);
    CHECK(c.checkEvery == 48h);
    CHECK(c.closeQuits);
    CHECK(!c.cleaningNotice);
}

TEST(configFileKeepsDefaultsForBadLines) {
    const auto parsed = parse("[polling]\nidle = 60000\nheating = 5000\ndefault = 1.5\nbattery = 10\nspeed = 3\nhello\n[nope]\n"
                              "[updates]\nmode = yes\ncheck_every = 99999999999999\n");
    CHECK(parsed.config.polling.idle == Polling{}.idle);
    CHECK(parsed.config.polling.heating == Polling{}.heating);
    CHECK(parsed.config.polling.normal == Polling{}.normal);
    CHECK(parsed.config.polling.battery == 10s);
    CHECK(parsed.config.updates == Updates::automatic);
    CHECK(parsed.config.checkEvery == 24h);
    CHECK(parsed.problems.size() == 8);
    CHECK(parsed.problems[0] == "Line 2: idle has to be a whole number from 500 to 5000.");
}
