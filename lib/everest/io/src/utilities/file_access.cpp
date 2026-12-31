// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <everest/io/utilities/file_access.hpp>

#include <cerrno>
#include <charconv>
#include <cstdint>
#include <everest/util/async/monitor.hpp>
#include <grp.h>
#include <iomanip>
#include <map>
#include <pwd.h>
#include <sstream>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {

using everest::lib::io::utilities::file_access_error;

constexpr std::size_t max_lookup_buffer_size = 1024 * 1024;

std::string errno_message(int error) {
    return std::error_code(error, std::generic_category()).message();
}

// A numeric id that fits id_t, or nothing. (id_t)-1 means "unchanged" to chown, so it is no id.
std::optional<id_t> parse_id(std::string const& text) {
    std::uint64_t id{0};
    auto const* const end = text.data() + text.size();
    auto const [ptr, ec] = std::from_chars(text.data(), end, id);
    if (text.empty() or ec != std::errc{} or ptr != end or id >= static_cast<id_t>(-1)) {
        return std::nullopt;
    }
    return static_cast<id_t>(id);
}

// getpwnam_r or getgrnam_r for name, growing the buffer while it is too small. As for chown(1), digits
// are an id only when no user or group has them as its name.
template <class EntryT, class IdT>
std::optional<file_access_error> lookup_id(std::string const& kind, std::string const& name, int buffer_size_name,
                                           int (*lookup)(char const*, EntryT*, char*, std::size_t, EntryT**),
                                           IdT EntryT::*id_member, IdT& id) {
    auto const suggested = sysconf(buffer_size_name);
    std::vector<char> buffer(suggested > 0 ? static_cast<std::size_t>(suggested) : 16384);
    for (;;) {
        EntryT entry{};
        EntryT* result = nullptr;
        auto const error = lookup(name.c_str(), &entry, buffer.data(), buffer.size(), &result);
        if (error == ERANGE and buffer.size() < max_lookup_buffer_size) {
            buffer.resize(buffer.size() * 2);
            continue;
        }
        if (result != nullptr) {
            id = result->*id_member;
            return std::nullopt;
        }
        if (auto const numeric = parse_id(name)) {
            id = static_cast<IdT>(*numeric);
            return std::nullopt;
        }
        // getpwnam_r(3): these mean the name was not found.
        if (error == 0 or error == ENOENT or error == ESRCH or error == EBADF or error == EPERM) {
            return file_access_error{ENOENT, "no " + kind + " '" + name + "'"};
        }
        // The name service failed, not the kernel: reported as EAGAIN, so that e.g. an EACCES of a
        // backend that is not up yet is not taken for a refused chown.
        return file_access_error{EAGAIN, "looking up " + kind + " '" + name + "': " + errno_message(error)};
    }
}

// lookup_id() once per name: the lookup may block on a network name service, and callers reopen
// devices from their event loop. Names that failed are looked up again.
template <class EntryT, class IdT>
std::optional<file_access_error> resolve(std::string const& kind, std::string const& name, int buffer_size_name,
                                         int (*lookup)(char const*, EntryT*, char*, std::size_t, EntryT**),
                                         IdT EntryT::*id_member, IdT& id) {
    static everest::lib::util::monitor<std::map<std::string, IdT>> resolved;
    {
        auto known = resolved.handle();
        if (auto const it = known->find(name); it != known->end()) {
            id = it->second;
            return std::nullopt;
        }
    }
    if (auto error = lookup_id(kind, name, buffer_size_name, lookup, id_member, id)) {
        return error;
    }
    resolved.handle()->emplace(name, id);
    return std::nullopt;
}

file_access_error syscall_error(char const* call) {
    auto const error = errno;
    return {error, std::string(call) + ": " + errno_message(error)};
}

} // namespace

namespace everest::lib::io::utilities {

std::optional<mode_t> parse_file_mode(std::string const& text) {
    if (text.empty() or text.size() > 4) {
        return std::nullopt;
    }
    unsigned int mode{0};
    auto const* const end = text.data() + text.size();
    auto const [ptr, ec] = std::from_chars(text.data(), end, mode, 8);
    if (ec != std::errc{} or ptr != end or mode > 0777) {
        return std::nullopt;
    }
    return static_cast<mode_t>(mode);
}

std::optional<file_access_error> apply_file_access(int fd, file_access const& access) {
    if (access.empty()) {
        return std::nullopt;
    }
    auto uid = static_cast<uid_t>(-1);
    auto gid = static_cast<gid_t>(-1);
    if (not access.owner.empty()) {
        if (auto error = resolve("user", access.owner, _SC_GETPW_R_SIZE_MAX, &getpwnam_r, &passwd::pw_uid, uid)) {
            return error;
        }
    }
    if (not access.group.empty()) {
        if (auto error = resolve("group", access.group, _SC_GETGR_R_SIZE_MAX, &getgrnam_r, &group::gr_gid, gid)) {
            return error;
        }
    }
    // Mode first: once the owner changed, chmod needs CAP_FOWNER.
    if (access.mode and ::fchmod(fd, *access.mode) != 0) {
        return syscall_error("chmod");
    }
    if ((not access.owner.empty() or not access.group.empty()) and ::fchown(fd, uid, gid) != 0) {
        return syscall_error("chown");
    }
    return std::nullopt;
}

std::string to_string(file_access const& access) {
    std::ostringstream text;
    auto const* separator = "";
    auto const add = [&text, &separator](char const* key) -> std::ostream& {
        text << separator << key << " ";
        separator = ", ";
        return text;
    };
    if (not access.owner.empty()) {
        add("owner") << access.owner;
    }
    if (not access.group.empty()) {
        add("group") << access.group;
    }
    if (access.mode) {
        add("mode") << std::oct << std::setw(4) << std::setfill('0') << *access.mode;
    }
    return text.str();
}

} // namespace everest::lib::io::utilities
