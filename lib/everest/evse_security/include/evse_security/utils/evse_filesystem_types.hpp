// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <filesystem>
<<<<<<< HEAD
=======
#else
#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>
#endif
>>>>>>> 97b6623c0 (Add evse_security changes from CTL-verification)

namespace fs = std::filesystem;
namespace fsstd = std;
