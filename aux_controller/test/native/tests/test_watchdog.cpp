#include "doctest.h"

#include "drivelink/aux_common/watchdog.hpp"

using drivelink::aux_common::TimeUs;
using drivelink::aux_common::Watchdog;

TEST_CASE("watchdog: disabled until configured")
{
    Watchdog w;
    w.feed(0, 1);
    CHECK_FALSE(w.poll(10'000'000));
    CHECK_FALSE(w.latched());
    CHECK_FALSE(w.enabled());
}

TEST_CASE("watchdog: trips once after the timeout without commands")
{
    Watchdog w;
    w.feed(0, 3);
    w.configure(20, 1000);
    CHECK_FALSE(w.poll(20'999));
    CHECK(w.poll(21'000));
    CHECK(w.latched());
    CHECK(w.expired());
    CHECK_FALSE(w.poll(50'000)); // one trip per loss
    CHECK(w.trips() == 1);
}

TEST_CASE("watchdog: commands restart the timeout")
{
    Watchdog w;
    w.configure(20, 0);
    for (TimeUs t = 10'000; t < 200'000; t += 10'000) {
        w.feed(t, 1);
        CHECK_FALSE(w.poll(t + 19'999));
    }
    CHECK_FALSE(w.latched());
}

TEST_CASE("watchdog: timing across the u32 wrap")
{
    Watchdog w;
    const TimeUs start = 0xFFFF'FF00U;
    w.configure(1, start);
    w.feed(start, 1);
    CHECK_FALSE(w.poll(start + 999U)); // wraps past 0
    CHECK(w.poll(start + 1000U));
}

TEST_CASE("watchdog: the latch holds on the same generation and releases on a newer one")
{
    Watchdog w;
    w.configure(20, 0);
    w.feed(0, 7);
    REQUIRE(w.poll(20'000));
    w.feed(30'000, 7); // frames resume, same generation
    CHECK_FALSE(w.expired());
    CHECK(w.latched());
    w.feed(31'000, 6); // older
    CHECK(w.latched());
    w.feed(32'000, 8); // newer
    CHECK_FALSE(w.latched());
}

TEST_CASE("watchdog: newer generation with u16 wrap-around")
{
    Watchdog w;
    w.configure(20, 0);
    w.feed(0, 0xFFFF);
    REQUIRE(w.poll(20'000));
    w.feed(21'000, 0x8000); // 32769 steps on: not newer
    CHECK(w.latched());
    w.feed(22'000, 0x0000); // one step on, across the wrap
    CHECK_FALSE(w.latched());
}

TEST_CASE("watchdog: a second loss keeps the first trip's generation")
{
    Watchdog w;
    w.configure(20, 0);
    w.feed(0, 4);
    REQUIRE(w.poll(20'000));
    w.feed(25'000, 4);
    REQUIRE(w.poll(45'000)); // lost again, still latched
    CHECK(w.trips() == 2);
    w.feed(50'000, 5);
    CHECK_FALSE(w.latched());
}

TEST_CASE("watchdog: a trip before any generation takes the first one seen")
{
    Watchdog w;
    w.configure(20, 0);
    REQUIRE(w.poll(20'000));
    w.feed(30'000, 9); // the trip's generation
    CHECK(w.latched());
    w.feed(31'000, 9);
    CHECK(w.latched());
    w.feed(32'000, 10);
    CHECK_FALSE(w.latched());
}

TEST_CASE("watchdog: disable forgets the old generation")
{
    Watchdog w;
    w.configure(20, 0);
    w.feed(0, 500);
    w.disable();
    w.configure(20, 1000);
    REQUIRE(w.poll(21'000)); // tripped before the new DriveLink's first command
    w.feed(22'000, 0);       // its generation, not the old 500, is the trip's
    CHECK(w.latched());
    w.feed(23'000, 1);
    CHECK_FALSE(w.latched());
}

TEST_CASE("watchdog: configure keeps the latch, disable clears it")
{
    Watchdog w;
    w.configure(20, 0);
    w.feed(0, 2);
    REQUIRE(w.poll(20'000));
    w.configure(50, 30'000); // a new START
    CHECK(w.latched());
    CHECK_FALSE(w.expired());
    w.disable(); // the configuration dropped
    CHECK_FALSE(w.latched());
    CHECK_FALSE(w.enabled());
    CHECK_FALSE(w.poll(10'000'000));
    w.configure(20, 40'000);
    w.feed(40'000, 0); // a rebooted DriveLink's low generation
    CHECK_FALSE(w.latched());
}
