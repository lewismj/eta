/**
 * @file semver_tests.cpp
 * @brief Versions and `[compatibility].eta` ranges (eta/package/semver.h).
 */

#include <boost/test/unit_test.hpp>

#include <optional>
#include <string>

#include "eta/package/semver.h"

namespace sv = eta::package::semver;

namespace {

bool in_range(const char* range, const char* version) {
    const auto r = sv::parse_range(range);
    const auto v = sv::parse_version(version);
    BOOST_REQUIRE_MESSAGE(r.has_value(), "range did not parse: " << range);
    BOOST_REQUIRE_MESSAGE(v.has_value(), "version did not parse: " << version);
    return r->contains(*v);
}

}  // namespace

BOOST_AUTO_TEST_SUITE(semver_tests)

BOOST_AUTO_TEST_CASE(parses_plain_partial_and_prefixed_versions) {
    const auto full = sv::parse_version("1.2.3");
    BOOST_REQUIRE(full.has_value());
    BOOST_TEST(full->major == 1u);
    BOOST_TEST(full->minor == 2u);
    BOOST_TEST(full->patch == 3u);
    BOOST_TEST(full->pre.empty());

    const auto partial = sv::parse_version("0.3");
    BOOST_REQUIRE(partial.has_value());
    BOOST_TEST(partial->to_string() == "0.3.0");

    BOOST_TEST(sv::parse_version("v0.2.1")->to_string() == "0.2.1");
    BOOST_TEST(sv::parse_version("1.0.0+build.7")->to_string() == "1.0.0");
    BOOST_TEST(sv::parse_version("0.3.0-rc1")->pre == "rc1");
}

BOOST_AUTO_TEST_CASE(git_describe_versions_count_as_their_release) {
    // A development build after v0.2.1 is not a pre-release of 0.2.1.
    for (const char* text : {"v0.2.1-14-gabc1234", "v0.2.1-14-gabc1234-dirty", "v0.2.1-dirty", "0.2.1-3-g0f"}) {
        const auto v = sv::parse_version(text);
        BOOST_REQUIRE_MESSAGE(v.has_value(), text);
        BOOST_TEST(v->to_string() == "0.2.1");
        BOOST_TEST(v->pre.empty());
    }
}

BOOST_AUTO_TEST_CASE(rejects_malformed_versions_and_ranges) {
    for (const char* bad : {"", "v", "1.", "1..2", "1.2.3.4", "a.b.c", "1.2.3-", "-1.0"}) {
        BOOST_TEST(!sv::parse_version(bad).has_value(), bad);
    }
    for (const char* bad : {"", ",", ">=0.2,", ">= x", "=>0.2"}) {
        BOOST_TEST(!sv::parse_range(bad).has_value(), bad);
    }
}

BOOST_AUTO_TEST_CASE(orders_pre_releases_before_their_release) {
    const auto rc = *sv::parse_version("0.3.0-rc1");
    const auto release = *sv::parse_version("0.3.0");
    const auto previous = *sv::parse_version("0.2.9");
    BOOST_TEST((rc < release));
    BOOST_TEST((previous < rc));
    BOOST_TEST((*sv::parse_version("0.3.0-rc1") < *sv::parse_version("0.3.0-rc2")));
}

BOOST_AUTO_TEST_CASE(comparator_ranges) {
    BOOST_TEST(in_range(">=0.2", "0.2.1"));
    BOOST_TEST(in_range(">=0.2", "1.4.0"));
    BOOST_TEST(!in_range(">=0.2", "0.1.9"));

    BOOST_TEST(in_range(">=0.3, <0.4", "0.3.0"));
    BOOST_TEST(in_range(">=0.3, <0.4", "0.3.7"));
    BOOST_TEST(!in_range(">=0.3, <0.4", "0.4.0"));
    BOOST_TEST(!in_range(">=0.3, <0.4", "0.2.1"));
    BOOST_TEST(!in_range(">=0.3, <0.4", "0.3.0-rc1"));

    BOOST_TEST(in_range(">0.2.1", "0.2.2"));
    BOOST_TEST(!in_range(">0.2.1", "0.2.1"));
    BOOST_TEST(in_range("<=0.2.1", "0.2.1"));
    BOOST_TEST(in_range("=0.2.1", "v0.2.1-4-gdeadbee"));
    BOOST_TEST(in_range("0.2.1", "0.2.1"));
    BOOST_TEST(!in_range("0.2.1", "0.2.2"));
    BOOST_TEST(in_range("*", "7.0.0"));
}

BOOST_AUTO_TEST_CASE(caret_and_tilde_ranges) {
    BOOST_TEST(in_range("^0.3", "0.3.4"));
    BOOST_TEST(!in_range("^0.3", "0.4.0"));
    BOOST_TEST(in_range("^1.2", "1.9.0"));
    BOOST_TEST(!in_range("^1.2", "2.0.0"));
    BOOST_TEST(!in_range("^1.2", "1.1.0"));
    BOOST_TEST(in_range("~1.2", "1.2.9"));
    BOOST_TEST(!in_range("~1.2", "1.3.0"));
}

BOOST_AUTO_TEST_CASE(compatibility_messages_name_package_range_and_version) {
    BOOST_TEST(!sv::check_compatibility("lab", ">=0.2, <0.3", "v0.2.1-14-gabc1234").has_value());

    const auto refused = sv::check_compatibility("lab", ">=0.3", "v0.2.1");
    BOOST_REQUIRE(refused.has_value());
    BOOST_TEST(refused->find("package 'lab' requires Eta >=0.3") != std::string::npos);
    BOOST_TEST(refused->find("this is Eta v0.2.1") != std::string::npos);
    BOOST_TEST(refused->find("ETA_IGNORE_COMPATIBILITY") != std::string::npos);

    const auto invalid = sv::check_compatibility("lab", ">= nonsense", "0.2.1");
    BOOST_REQUIRE(invalid.has_value());
    BOOST_TEST(invalid->find("invalid") != std::string::npos);

    // A custom build whose version cannot be read is not refused.
    BOOST_TEST(!sv::check_compatibility("lab", ">=0.3", "custom-build").has_value());
}

BOOST_AUTO_TEST_SUITE_END()
