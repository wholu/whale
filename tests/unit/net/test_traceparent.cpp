#include "test_framework.h"
#include "whale/net/Traceparent.h"

#include <string>

using namespace whale;
using namespace whale::net;

TEST_CASE(net_traceparent_format_and_parse_round_trip) {
    TraceSpanContext context;
    for (u32 i = 0; i < 16u; ++i) {
        context.trace_id[i] = static_cast<u8>(i + 1u);
    }
    for (u32 i = 0; i < 8u; ++i) {
        context.span_id[i] = static_cast<u8>(0xA0u + i);
    }
    context.sampled = true;

    const std::string text = format_traceparent(context);
    REQUIRE(text.size() == 55u);
    CHECK(text.substr(0u, 3u) == "00-");
    CHECK(text.substr(52u) == "-01");
    CHECK(text.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos);

    const auto parsed = parse_traceparent(text);
    REQUIRE(parsed.has_value());
    CHECK(parsed->trace_id == context.trace_id);
    CHECK(parsed->span_id == context.span_id);
    CHECK(parsed->sampled);

    context.sampled = false;
    const auto not_sampled = parse_traceparent(format_traceparent(context));
    REQUIRE(not_sampled.has_value());
    CHECK(!not_sampled->sampled);
}

TEST_CASE(net_traceparent_rejects_malformed_and_uppercase) {
    TraceSpanContext context;
    context.trace_id.fill(0x12u);
    context.span_id.fill(0x34u);
    const std::string valid = format_traceparent(context);

    CHECK(!parse_traceparent("").has_value());
    CHECK(!parse_traceparent(valid.substr(0u, 54u)).has_value()); // too short
    CHECK(!parse_traceparent(valid + "0").has_value());           // too long

    std::string uppercase = valid;
    uppercase[3] = 'A';
    CHECK(!parse_traceparent(uppercase).has_value()); // W3C: uppercase rejected

    std::string bad_version = valid;
    bad_version[0] = '0';
    bad_version[1] = '1';
    CHECK(!parse_traceparent(bad_version).has_value());

    std::string bad_separator = valid;
    bad_separator[2] = ':';
    CHECK(!parse_traceparent(bad_separator).has_value());

    // A non-sampled flag with other bits set keeps only the sampled bit.
    std::string flags = valid;
    flags[53] = '0';
    flags[54] = 'f';
    const auto parsed = parse_traceparent(flags);
    REQUIRE(parsed.has_value());
    CHECK(parsed->sampled); // 0x0f & 0x01 -> true
}

TEST_CASE(net_traceparent_invalid_context_formats_empty) {
    CHECK(format_traceparent(TraceSpanContext{}).empty());
    CHECK(!parse_traceparent(format_traceparent(TraceSpanContext{})).has_value());
}
