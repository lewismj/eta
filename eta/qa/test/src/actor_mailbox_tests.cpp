#include <boost/test/unit_test.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include "eta/runtime/actor/mailbox.h"

using eta::runtime::actor::Mailbox;

namespace {

[[nodiscard]] Mailbox::Message tagged(std::uint8_t tag) {
    return Mailbox::Message::make_payload(Mailbox::BinaryMessage{tag});
}

[[nodiscard]] std::uint8_t tag_of(const Mailbox::Message& message) {
    return message.payload.empty() ? std::uint8_t{0} : message.payload.front();
}

} // namespace

BOOST_AUTO_TEST_SUITE(actor_mailbox_tests)

/// pop_matching runs the matcher with the mailbox unlocked. A message that
/// arrives then must still be looked at: before the fix it was skipped and
/// the receive slept until its timeout, with the message in the queue.
BOOST_AUTO_TEST_CASE(pop_matching_sees_a_message_that_arrives_during_the_scan) {
    Mailbox mailbox;
    BOOST_REQUIRE(mailbox.push(tagged(1)));

    bool pushed = false;
    const auto start = std::chrono::steady_clock::now();
    auto result = mailbox.pop_matching(
        std::chrono::milliseconds(2000),
        [&](const Mailbox::Message& candidate) -> Mailbox::MatchDecision {
            if (!pushed) {
                pushed = true;
                /// The lock is released while the matcher runs.
                if (!mailbox.push(tagged(2))) return false;
            }
            return tag_of(candidate) == 2;
        });
    const auto elapsed = std::chrono::steady_clock::now() - start;

    BOOST_REQUIRE(result.has_value());
    BOOST_REQUIRE(result->has_value());
    BOOST_TEST(tag_of(**result) == 2);
    BOOST_TEST(elapsed < std::chrono::milliseconds(1000));
    BOOST_TEST(mailbox.size() == 1u); /// the unmatched message stays queued
}

BOOST_AUTO_TEST_CASE(pop_matching_keeps_unmatched_messages_in_order) {
    Mailbox mailbox;
    for (int tag : {1, 2, 3, 4}) BOOST_REQUIRE(mailbox.push(tagged(static_cast<std::uint8_t>(tag))));

    auto result = mailbox.pop_matching(
        std::chrono::milliseconds(0),
        [](const Mailbox::Message& candidate) -> Mailbox::MatchDecision {
            return tag_of(candidate) == 3;
        });
    BOOST_REQUIRE(result.has_value());
    BOOST_REQUIRE(result->has_value());
    BOOST_TEST(tag_of(**result) == 3);

    std::vector<std::uint8_t> rest;
    while (auto next = mailbox.pop(std::chrono::milliseconds(0))) rest.push_back(tag_of(*next));
    BOOST_TEST(rest == (std::vector<std::uint8_t>{1, 2, 4}), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(pop_matching_times_out_when_nothing_matches) {
    Mailbox mailbox;
    BOOST_REQUIRE(mailbox.push(tagged(1)));

    auto result = mailbox.pop_matching(
        std::chrono::milliseconds(50),
        [](const Mailbox::Message&) -> Mailbox::MatchDecision { return false; });
    BOOST_REQUIRE(result.has_value());
    BOOST_TEST(!result->has_value());
    BOOST_TEST(mailbox.size() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()
