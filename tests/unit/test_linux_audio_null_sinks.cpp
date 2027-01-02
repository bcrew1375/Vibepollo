#include "src/platform/linux/audio_null_sinks.h"

#include <algorithm>
#include <gtest/gtest.h>

using namespace platf::null_sinks;

namespace {
  constexpr std::uint16_t other_port = 50989;

  /// The sound server's list of sinks, shared by every host on the PC.
  struct server_t {
    std::vector<listed_t> sinks {{"speakers", 1}};
    std::uint32_t next {10};

    bool ensure(set_t &set) {
      return set.ensure(std::vector<listed_t>(sinks), [&](std::size_t i) {
        sinks.push_back({set.name(i), next});
        return next++;
      });
    }

    void remove(const set_t &set) {
      for (const auto module : set.modules()) {
        std::erase_if(sinks, [&](const auto &sink) {
          return sink.module == module;
        });
      }
    }

    bool has(std::string_view name) const {
      return std::ranges::any_of(sinks, [&](const auto &sink) {
        return sink.name == name;
      });
    }
  };
}  // namespace

TEST(LinuxAudioNullSinks, StandardPortKeepsTheStandardNames) {
  const set_t set {standard_port};
  for (std::size_t i = 0; i < count; ++i) {
    EXPECT_EQ(set.name(i), standard_names[i]);
  }
}

TEST(LinuxAudioNullSinks, AnotherPortGetsItsOwnNames) {
  const set_t set {other_port};
  EXPECT_EQ(set.name(0), "sink-sunshine-stereo-50989");
  EXPECT_TRUE(set.contains("sink-sunshine-surround71-50989"));
  EXPECT_FALSE(set.contains("sink-sunshine-stereo"));
  EXPECT_FALSE(set.contains(""));
}

TEST(LinuxAudioNullSinks, AConfiguredStandardNameIsStillCreated) {
  EXPECT_EQ((set_t {other_port, {"", "sink-sunshine-surround51"}}.name(0)), "sink-sunshine-stereo");
  EXPECT_EQ((set_t {other_port, {"speakers", ""}}.name(0)), "sink-sunshine-stereo-50989");
}

TEST(LinuxAudioNullSinks, TwoHostsLeaveEachOthersSinksAlone) {
  server_t server;
  set_t kept {other_port}, sunshine {standard_port};
  ASSERT_TRUE(server.ensure(kept));
  ASSERT_TRUE(server.ensure(sunshine));
  server.remove(sunshine);
  EXPECT_TRUE(server.has(kept.name(0)));
  EXPECT_FALSE(server.has(sunshine.name(0)));
}

TEST(LinuxAudioNullSinks, OnlyTheHostThatMadeASharedSinkRemovesIt) {
  server_t server;
  set_t first {standard_port}, second {standard_port};
  ASSERT_TRUE(server.ensure(first));
  ASSERT_TRUE(server.ensure(second));
  server.remove(second);
  EXPECT_TRUE(server.has(first.name(0)));
  ASSERT_TRUE(server.ensure(first));  // Looking again doesn't give up ownership.
  server.remove(first);
  EXPECT_FALSE(server.has(first.name(0)));
}

TEST(LinuxAudioNullSinks, ForgetsASinkThatAnotherHostReplaced) {
  server_t server;
  set_t first {standard_port}, second {standard_port};
  ASSERT_TRUE(server.ensure(first));
  server.remove(first);
  ASSERT_TRUE(server.ensure(second));
  ASSERT_TRUE(server.ensure(first));
  server.remove(first);
  EXPECT_TRUE(server.has(second.name(0)));
}

TEST(LinuxAudioNullSinks, CreatesRemovedSinksAgain) {
  server_t server;
  set_t set {other_port};
  ASSERT_TRUE(server.ensure(set));
  server.remove(set);
  ASSERT_FALSE(server.has(set.name(0)));
  ASSERT_TRUE(server.ensure(set));
  EXPECT_TRUE(server.has(set.name(0)));
  server.remove(set);
  EXPECT_EQ(server.sinks.size(), 1u);
}

TEST(LinuxAudioNullSinks, CleansUpAfterAKilledRun) {
  server_t server;
  set_t killed {other_port}, next {other_port};
  ASSERT_TRUE(server.ensure(killed));
  ASSERT_TRUE(server.ensure(next));
  server.remove(next);
  EXPECT_EQ(server.sinks.size(), 1u);
}

TEST(LinuxAudioNullSinks, ReportsASinkThatCantBeCreated) {
  set_t set {other_port};
  EXPECT_FALSE(set.ensure({}, [](std::size_t i) {
    return i == 1 ? no_module : static_cast<std::uint32_t>(i);
  }));
}
