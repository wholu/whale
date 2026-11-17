#include "test_framework.h"
#include "whale/net/OverrideWriteChain.h"

using namespace whale;
using namespace whale::net;

TEST_CASE(net_override_write_chain_consumes_in_order) {
    OverrideWriteChain chain;
    u32 calls = 0;
    chain.add([&](const OverrideWrite&) {
        ++calls;
        return false; // pass through
    });
    chain.add([&](const OverrideWrite& write) {
        ++calls;
        return write.entity == 7u; // consume only entity 7
    });
    chain.add([&](const OverrideWrite&) {
        ++calls;
        return true; // should not be reached for entity 7
    });

    const OverrideWrite matched{7u, 1.0f, 2.0f, 3.0f, 0.5f};
    CHECK(chain.try_consume(matched));
    CHECK(calls == 2u); // short-circuit at the consuming handler

    calls = 0;
    const OverrideWrite other{9u, 0.0f, 0.0f, 0.0f, 0.0f};
    CHECK(chain.try_consume(other)); // third handler catches it
    CHECK(calls == 3u);

    chain.clear();
    CHECK(chain.size() == 0u);
    CHECK(!chain.try_consume(matched)); // no handler -> default write proceeds
}

TEST_CASE(net_override_write_chain_sees_full_payload) {
    OverrideWriteChain chain;
    OverrideWrite seen{};
    chain.add([&](const OverrideWrite& write) {
        seen = write;
        return true;
    });
    const OverrideWrite payload{42u, 1.5f, -2.5f, 3.75f, 0.25f};
    REQUIRE(chain.try_consume(payload));
    CHECK(seen.entity == 42u);
    CHECK_NEAR(seen.x, 1.5, 1.0e-6);
    CHECK_NEAR(seen.y, -2.5, 1.0e-6);
    CHECK_NEAR(seen.z, 3.75, 1.0e-6);
    CHECK_NEAR(seen.yaw, 0.25, 1.0e-6);
}
