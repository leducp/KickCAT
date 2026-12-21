#ifndef KICKCAT_ENI_PARSER_H
#define KICKCAT_ENI_PARSER_H

#include <string>

#include "kickcat/ENI/Config.h"
#include "kickcat/Result.h"

namespace kickcat::ENI
{
    /// Error code from xml::Error, or ENOENT and EIO for the file; the offending element is logged by eni_error.
    result<Config> loadFile(std::string const& path);
    result<Config> loadString(std::string const& xml);
}

#endif
