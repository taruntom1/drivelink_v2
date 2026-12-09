#pragma once

#include "format.hpp"

namespace cli
{
struct ConfigCommandResult
{
    Json data = Json::object();
    std::string text;
    std::optional<Error> error;
};

ConfigCommandResult runConfig(const std::vector<std::string> &args, const std::string &endpoint,
                              const SessionOptions &session_options, bool take_lease, bool json);
} // namespace cli
