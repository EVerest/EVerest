// SPDX-License-Identifier: Apache-2.0
#include <ctl/state_file.hpp>

#include <everest/logging.hpp>
#include <nlohmann/json.hpp>

#include <evse_security/evse_types.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>

namespace evse_security::ctl {

using nlohmann::json;

namespace {

constexpr int k_schema_version = 1;

void write_all(int fd, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(std::string("state: write failed: ") + std::strerror(errno));
        }
        off += static_cast<std::size_t>(n);
    }
}

void write_atomic(const std::filesystem::path& path, const std::string& data) {
    const auto dir = path.has_parent_path() ? path.parent_path() : std::filesystem::path{"."};
    std::string tmpl = (dir / (path.filename().string() + ".XXXXXX")).string();

    const int fd = ::mkstemp(tmpl.data());  // creates with 0600
    if (fd < 0)
        throw std::runtime_error(std::string("state: mkstemp failed: ") + std::strerror(errno));

    ::fcntl(fd, F_SETFD, FD_CLOEXEC);

    try {
        write_all(fd, data);
        if (::fsync(fd) != 0)
            throw std::runtime_error(std::string("state: fsync failed: ") + std::strerror(errno));
        ::close(fd);
        if (::rename(tmpl.c_str(), path.c_str()) != 0)
            throw std::runtime_error(std::string("state: rename failed: ") + std::strerror(errno));
    } catch (...) {
        ::close(fd);
        ::unlink(tmpl.c_str());
        throw;
    }
}

} // namespace

void to_json(json& j, const InstalledRoot& r) {
    j = json{
        {"hash",
         {
             {"hash_algorithm",   static_cast<int>(r.hash.hash_algorithm)},
             {"issuer_name_hash", r.hash.issuer_name_hash},
             {"issuer_key_hash",  r.hash.issuer_key_hash},
             {"serial_number",    r.hash.serial_number},
         }},
        {"type", evse_security::conversions::ca_certificate_type_to_string(r.type)},
    };
}

void from_json(const json& j, InstalledRoot& r) {
    const auto& h = j.at("hash");
    r.hash.hash_algorithm   = static_cast<HashAlgorithm>(h.at("hash_algorithm").get<int>());
    r.hash.issuer_name_hash = h.at("issuer_name_hash").get<std::string>();
    r.hash.issuer_key_hash  = h.at("issuer_key_hash").get<std::string>();
    r.hash.serial_number    = h.at("serial_number").get<std::string>();

    const auto type_str = j.at("type").get<std::string>();
    if      (type_str == "V2G")  r.type = CaCertificateType::V2G;
    else if (type_str == "MO")   r.type = CaCertificateType::MO;
    else if (type_str == "MF")   r.type = CaCertificateType::MF;
    else if (type_str == "CSMS") r.type = CaCertificateType::CSMS;
    else throw std::runtime_error("state: unknown CaCertificateType string '" + type_str + "'");
}

void to_json(json& j, const State& s) {
    j = json{
        {"schema_version",  k_schema_version},
        {"ctl_version",     static_cast<int>(s.ctl_version)},
        {"sequence_number", s.sequence_number},
        {"installed_roots", s.installed_roots},
    };
}

void from_json(const json& j, State& s) {
    const int schema = j.at("schema_version").get<int>();
    if (schema != k_schema_version)
        throw std::runtime_error("state: unknown schema_version " + std::to_string(schema));

    s.ctl_version     = j.at("ctl_version").get<std::uint8_t>();
    s.sequence_number = j.at("sequence_number").get<std::uint16_t>();
    s.installed_roots = j.at("installed_roots").get<std::vector<InstalledRoot>>();
}


std::optional<State> read_state(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) return std::nullopt;  // absent — first run

    json doc;
    try {
        in >> doc;
        return doc.get<State>();
    } catch (const std::exception& e) {
        EVLOG_warning << "CTL state: " << path << " unusable (" << e.what()
                      << "), treating as first run — install-only, no removals";
        return std::nullopt;
    }
}

void write_state(const std::filesystem::path& path, const State& state) {
    write_atomic(path, json(state).dump(2) + "\n");
}

} // namespace evse_security::ctl