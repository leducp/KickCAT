#ifndef KICKCAT_OS_FILESYSTEM_H
#define KICKCAT_OS_FILESYSTEM_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "kickcat/Result.h"

namespace kickcat::filesystem
{
    // Thin wrappers over the platform's own file API, deliberately not <filesystem>/<fstream>:
    // EmulatedESC is compiled for the embedded targets, whose C++ export has neither, and on MinGW
    // those two headers bind the binary to libstdc++ symbols the runtime DLL it finds may not
    // export (a load-time STATUS_ENTRYPOINT_NOT_FOUND, seen in CI).
    //
    // Paths are byte strings separated by '/', on every platform: the Win32 API accepts '/' too.
    // Nothing here resolves symlinks, expands '..' or makes a path absolute.
    //
    // Errors are the OS error codes: errno values in the generic category on Unix, Win32 codes in the system category
    // on Windows.

    struct Entry
    {
        std::string name;           // leaf name, not a path
        bool        is_directory;
    };

    /// \return true if the path exists, whatever its kind.
    bool exists(std::string const& path);

    /// \return true if the path exists and is a directory.
    bool isDirectory(std::string const& path);

    /// \brief Delete one file. A file already absent is a success.
    [[nodiscard]] result<void> removeFile(std::string const& path);

    /// \brief Create one directory. The parent must already exist. A directory already there is a success.
    [[nodiscard]] result<void> createDirectory(std::string const& path);

    /// \brief Delete one directory, which must be empty. A directory already absent is a success.
    [[nodiscard]] result<void> removeDirectory(std::string const& path);

    /// \brief One directory level, in whatever order the OS reports. '.' and '..' are not listed.
    result<std::vector<Entry>> list(std::string const& path);

    /// \brief Every file below directory, as paths prefixed with directory. Directories themselves
    ///        are not listed, and the order is unspecified.
    result<std::vector<std::string>> listFilesRecursive(std::string const& directory);

    /// \return everything before the last separator, empty if the path has none.
    std::string parent(std::string const& path);

    /// \return the leaf name: everything after the last separator.
    std::string filename(std::string const& path);

    /// \return the last '.' of the leaf name and what follows, empty if the leaf has none.
    std::string extension(std::string const& path);

    /// \brief Append name to directory, inserting a separator only where one is missing. An empty
    ///        directory yields name unchanged, so joining onto parent() of a bare filename works.
    std::string join(std::string const& directory, std::string const& name);

    /// \brief Read a whole file.
    result<std::vector<uint8_t>> readFile(std::string const& path);

    /// \brief Create or truncate a file and write it whole.
    [[nodiscard]] result<void> writeFile(std::string const& path, void const* data, std::size_t size);
    [[nodiscard]] result<void> writeFile(std::string const& path, std::string const& content);

    // For a path whose last component someone else may control (e.g. a file name received from the network).

    /// \brief readFile() that refuses a symbolic link, anything else than a regular file, and a file with several
    ///        hard links (another name may be outside of the expected directory). The checks are made on the opened
    ///        file, so swapping the file in between cannot defeat them.
    result<std::vector<uint8_t>> readRegularFile(std::string const& path);

    /// \brief writeFile() through a temporary file renamed over path: the previous content stays until the new one is
    ///        complete, and the rename replaces the name itself, never what a link points to. On Unix, a replaced
    ///        regular file keeps its permission bits (set-user-ID and alike dropped); on Windows, the new file gets
    ///        the permissions a new file of the directory gets.
    [[nodiscard]] result<void> writeRegularFile(std::string const& path, void const* data, std::size_t size);
}

#endif
