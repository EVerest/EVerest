// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

/** \file */

#pragma once

#include <optional>
#include <string>
#include <sys/types.h>

namespace everest::lib::io::utilities {

/**
 * @struct file_access
 * Owner, group and permission mode of a device a client creates in the filesystem, e.g. the slave
 * of a \ref serial::pty_handler. Empty or unset members leave that attribute as created.
 */
struct file_access {
    /** @brief User name or numeric id. Digits that are also a user name mean the name. */
    std::string owner;
    /** @brief Group name or numeric id. Digits that are also a group name mean the name. */
    std::string group;
    /** @brief Permission bits, at most 0777 */
    std::optional<mode_t> mode;

    /**
     * @brief Check whether there is anything to apply
     * @return True if no member is set
     */
    bool empty() const {
        return owner.empty() and group.empty() and not mode.has_value();
    }
};

/**
 * @struct file_access_error
 * Why \ref apply_file_access failed
 */
struct file_access_error {
    /**
     * @brief The errno of the failing step. ENOENT for a user or group that does not exist, EAGAIN
     * for a lookup the name service failed.
     * @details EPERM, EACCES, EROFS and EINVAL (an id without a mapping in the caller's user
     * namespace) come only from the kernel refusing the change. An unknown user or group may appear
     * later, and a failed lookup may work later; the errno of the name service is in \ref message.
     */
    int error{0};
    /** @brief Description naming the failing step */
    std::string message;
};

/**
 * @brief Parse an octal permission mode
 * @param[in] text "660" or "0660", at most "0777"
 * @return The mode, \p std::nullopt for anything else
 */
std::optional<mode_t> parse_file_mode(std::string const& text);

/**
 * @brief Set owner, group and mode of an open file
 * @details Works on the descriptor, so all changes land on the same file and never on the target of
 * a symlink. The names are resolved first; nothing is changed if one of them is unknown. A name
 * is looked up until it resolves and keeps that id for the lifetime of the process, so later calls
 * do not block on the name service.
 * @param[in] fd Descriptor of the file
 * @param[in] access The attributes to set
 * @return The error, \p std::nullopt on success
 */
std::optional<file_access_error> apply_file_access(int fd, file_access const& access);

/**
 * @brief Describe the members that are set
 * @return E.g. "owner everest, group everest, mode 0660"
 */
std::string to_string(file_access const& access);

} // namespace everest::lib::io::utilities
