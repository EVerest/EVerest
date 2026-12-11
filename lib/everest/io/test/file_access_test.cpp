// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Owner, group and mode of a device a client creates, on a pty slave and through pty_handler and
// event_pty. The tests run unprivileged, so they change the group only to the caller's own, which
// needs no privilege.

#include <everest/io/utilities/file_access.hpp>

#include <gtest/gtest.h>

#include <everest/io/event/fd_event_handler.hpp>
#include <everest/io/serial/event_pty.hpp>
#include <everest/io/serial/pty_handler.hpp>
#include <everest/io/serial/serial.hpp>

#include <cerrno>
#include <chrono>
#include <grp.h>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using everest::lib::io::serial::event_pty;
using everest::lib::io::serial::pty_handler;
using everest::lib::io::utilities::apply_file_access;
using everest::lib::io::utilities::file_access;
using everest::lib::io::utilities::parse_file_mode;

namespace {

struct stat_result {
    mode_t mode;
    gid_t gid;
};

stat_result stat_of(std::string const& path) {
    struct stat st {};
    EXPECT_EQ(::stat(path.c_str(), &st), 0) << path;
    return {static_cast<mode_t>(st.st_mode & 07777), st.st_gid};
}

std::string own_group_name() {
    auto const* entry = getgrgid(getgid());
    return entry != nullptr ? entry->gr_name : std::to_string(getgid());
}

class Pty : public testing::Test {
protected:
    void SetUp() override {
        m_pty = everest::lib::io::serial::openpty();
        ASSERT_TRUE(m_pty.has_value());
        m_slave = m_pty->slave_path;
    }

    std::optional<everest::lib::io::serial::pty> m_pty;
    std::string m_slave;
};

void run_loop_once(everest::lib::io::event::fd_event_handler& loop) {
    loop.poll(std::chrono::milliseconds(100));
    loop.run_actions();
}

} // namespace

TEST(ParseFileMode, AcceptsOctalUpTo0777) {
    EXPECT_EQ(parse_file_mode("0660"), mode_t{0660});
    EXPECT_EQ(parse_file_mode("660"), mode_t{0660});
    EXPECT_EQ(parse_file_mode("0"), mode_t{0});
    EXPECT_EQ(parse_file_mode("0777"), mode_t{0777});
}

TEST(ParseFileMode, RejectsEverythingElse) {
    for (auto const* text : {"", "0668", "4660", "1777", "07777", "00660", "rw-rw----", "-660", " 660", "0x1b0"}) {
        EXPECT_FALSE(parse_file_mode(text).has_value()) << "'" << text << "'";
    }
}

TEST_F(Pty, EmptyAccessLeavesThePtyAsCreated) {
    auto const before = stat_of(m_slave);
    EXPECT_FALSE(apply_file_access(m_pty->slave_fd, file_access{}).has_value());
    auto const after = stat_of(m_slave);
    EXPECT_EQ(after.mode, before.mode);
    EXPECT_EQ(after.gid, before.gid);
}

TEST_F(Pty, GroupByNameAndModeAreApplied) {
    auto const error = apply_file_access(m_pty->slave_fd, {"", own_group_name(), mode_t{0660}});
    ASSERT_FALSE(error.has_value()) << error->message;
    auto const after = stat_of(m_slave);
    EXPECT_EQ(after.mode, mode_t{0660});
    EXPECT_EQ(after.gid, getgid());
}

TEST_F(Pty, NumericIdsAreApplied) {
    auto const error =
        apply_file_access(m_pty->slave_fd, {std::to_string(getuid()), std::to_string(getgid()), mode_t{0600}});
    ASSERT_FALSE(error.has_value()) << error->message;
    auto const after = stat_of(m_slave);
    EXPECT_EQ(after.mode, mode_t{0600});
    EXPECT_EQ(after.gid, getgid());
}

TEST_F(Pty, UnknownNamesAreReportedAndChangeNothing) {
    auto const before = stat_of(m_slave);
    auto const no_user = apply_file_access(m_pty->slave_fd, {"no-such-user-cb", "", mode_t{0666}});
    ASSERT_TRUE(no_user.has_value());
    EXPECT_NE(no_user->message.find("no user 'no-such-user-cb'"), std::string::npos) << no_user->message;
    EXPECT_EQ(no_user->error, ENOENT);
    auto const no_group = apply_file_access(m_pty->slave_fd, {"", "no-such-group-cb", mode_t{0666}});
    ASSERT_TRUE(no_group.has_value());
    EXPECT_NE(no_group->message.find("no group 'no-such-group-cb'"), std::string::npos) << no_group->message;
    EXPECT_EQ(no_group->error, ENOENT);
    EXPECT_EQ(stat_of(m_slave).mode, before.mode);
}

TEST_F(Pty, IdBeyondIdRangeIsAnUnknownName) {
    for (auto const* id : {"4294967295", "4294967296", "99999999999999999999"}) {
        auto const error = apply_file_access(m_pty->slave_fd, {id, "", std::nullopt});
        ASSERT_TRUE(error.has_value()) << id;
        EXPECT_NE(error->message.find(std::string("no user '") + id + "'"), std::string::npos) << error->message;
    }
}

TEST_F(Pty, RefusedChownReportsTheErrno) {
    // With CAP_CHOWN the change succeeds, in a user namespace without uid 0 it is EINVAL.
    if (::chown(m_slave.c_str(), 0, static_cast<gid_t>(-1)) == 0 or errno != EPERM) {
        GTEST_SKIP() << "changing the owner is not refused with EPERM here";
    }
    auto const error = apply_file_access(m_pty->slave_fd, {"0", "", std::nullopt});
    ASSERT_TRUE(error.has_value());
    EXPECT_NE(error->message.find("chown: "), std::string::npos) << error->message;
    EXPECT_EQ(error->error, EPERM);
}

TEST(FileAccess, ToStringNamesTheSetMembers) {
    using everest::lib::io::utilities::to_string;
    EXPECT_EQ(to_string(file_access{}), "");
    EXPECT_EQ(to_string({"", "everest", std::nullopt}), "group everest");
    EXPECT_EQ(to_string({"cb", "1500", mode_t{0660}}), "owner cb, group 1500, mode 0660");
    EXPECT_EQ(to_string({"", "", mode_t{0}}), "mode 0000");
}

TEST(FileAccess, ClosedDescriptorReportsTheErrno) {
    auto const error = apply_file_access(-1, {"", "", mode_t{0660}});
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->error, EBADF);
}

TEST(PtyHandlerAccess, OpenAppliesGroupAndMode) {
    pty_handler handler;
    ASSERT_TRUE(handler.open({"", own_group_name(), mode_t{0660}})) << handler.get_error_string();
    EXPECT_EQ(handler.get_error(), 0);
    EXPECT_TRUE(handler.get_error_string().empty());
    auto const slave = stat_of(handler.get_slave_path());
    EXPECT_EQ(slave.mode, mode_t{0660});
    EXPECT_EQ(slave.gid, getgid());
}

TEST(PtyHandlerAccess, OpenFailsWithoutAPtyWhenAccessCannotBeApplied) {
    pty_handler handler;
    EXPECT_FALSE(handler.open({"", "no-such-group-io", std::nullopt}));
    EXPECT_EQ(handler.get_error(), ENOENT);
    EXPECT_NE(handler.get_error_string().find("no group 'no-such-group-io'"), std::string::npos)
        << handler.get_error_string();
    EXPECT_EQ(handler.get_fd(), -1);
    EXPECT_TRUE(handler.get_slave_path().empty());
}

TEST(EventPtyAccess, EveryPtyTheClientOpensGetsTheAccess) {
    everest::lib::io::event::fd_event_handler loop;
    event_pty pty(file_access{"", own_group_name(), mode_t{0660}});
    ASSERT_TRUE(loop.register_event_handler(&pty));

    auto const first = pty.get_slave_path();
    ASSERT_FALSE(first.empty());
    EXPECT_EQ(stat_of(first).mode, mode_t{0660});

    pty.reset();
    run_loop_once(loop);
    auto const second = pty.get_slave_path();
    ASSERT_FALSE(second.empty());
    auto const slave = stat_of(second);
    EXPECT_EQ(slave.mode, mode_t{0660});
    EXPECT_EQ(slave.gid, getgid());
}

TEST(EventPtyAccess, FailedAccessReachesTheErrorHandler) {
    everest::lib::io::event::fd_event_handler loop;
    event_pty pty(file_access{"", "no-such-group-io", std::nullopt});
    int reported{0};
    std::string text;
    pty.set_error_handler([&](int error, std::string const& message) {
        reported = error;
        text = message;
    });
    ASSERT_TRUE(loop.register_event_handler(&pty));
    for (auto i = 0; i < 10 and reported == 0; ++i) {
        run_loop_once(loop);
    }
    EXPECT_EQ(reported, ENOENT);
    EXPECT_NE(text.find("no group 'no-such-group-io'"), std::string::npos) << text;
    EXPECT_TRUE(pty.get_slave_path().empty());
}
