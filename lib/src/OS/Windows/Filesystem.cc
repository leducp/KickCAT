#include <windows.h>

#include <string>

#include "OS/Filesystem.h"

namespace kickcat::filesystem
{
    namespace
    {
        constexpr DWORD CHUNK_SIZE = 64 * 1024;

        unexpected<std::error_code> failure(DWORD error)
        {
            return unexpected{std::error_code{static_cast<int>(error), std::system_category()}};
        }

        bool isAbsent(DWORD error)
        {
            return (error == ERROR_FILE_NOT_FOUND) or (error == ERROR_PATH_NOT_FOUND);
        }
    }

    bool exists(std::string const& path)
    {
        return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    bool isDirectory(std::string const& path)
    {
        DWORD attributes = GetFileAttributesA(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            return false;
        }
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    result<void> createDirectory(std::string const& path)
    {
        if ((CreateDirectoryA(path.c_str(), nullptr) != 0) or (GetLastError() == ERROR_ALREADY_EXISTS))
        {
            return {};
        }
        return failure(GetLastError());
    }

    result<void> removeFile(std::string const& path)
    {
        if ((DeleteFileA(path.c_str()) != 0) or isAbsent(GetLastError()))
        {
            return {};
        }
        return failure(GetLastError());
    }

    result<void> removeDirectory(std::string const& path)
    {
        if ((RemoveDirectoryA(path.c_str()) != 0) or isAbsent(GetLastError()))
        {
            return {};
        }
        return failure(GetLastError());
    }

    result<std::vector<Entry>> list(std::string const& path)
    {
        WIN32_FIND_DATAA item;
        HANDLE search = FindFirstFileA(join(path, "*").c_str(), &item);
        if (search == INVALID_HANDLE_VALUE)
        {
            return failure(GetLastError());
        }

        std::vector<Entry> entries;
        do
        {
            std::string name{item.cFileName};
            if ((name == ".") or (name == ".."))
            {
                continue;
            }
            entries.push_back(Entry{name, (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
        }
        while (FindNextFileA(search, &item) != 0);

        DWORD error = GetLastError();
        FindClose(search);
        if (error != ERROR_NO_MORE_FILES)
        {
            return failure(error);
        }
        return entries;
    }

    namespace
    {
        // Takes ownership of file
        result<std::vector<uint8_t>> readAll(HANDLE file)
        {
            std::vector<uint8_t> content;
            LARGE_INTEGER size;
            if ((GetFileSizeEx(file, &size) != 0) and (size.QuadPart > 0))
            {
                content.reserve(static_cast<std::size_t>(size.QuadPart));
            }

            std::vector<uint8_t> chunk(CHUNK_SIZE);
            while (true)
            {
                DWORD count = 0;
                if (ReadFile(file, chunk.data(), CHUNK_SIZE, &count, nullptr) == 0)
                {
                    DWORD error = GetLastError();
                    CloseHandle(file);
                    return failure(error);
                }
                if (count == 0)
                {
                    break;
                }
                content.insert(content.end(), chunk.begin(), chunk.begin() + count);
            }

            CloseHandle(file);
            return content;
        }

        // Takes ownership of file
        result<void> writeAll(HANDLE file, void const* data, std::size_t size)
        {
            auto const* bytes = static_cast<uint8_t const*>(data);
            std::size_t written = 0;
            while (written < size)
            {
                DWORD chunk = CHUNK_SIZE;
                if ((size - written) < CHUNK_SIZE)
                {
                    chunk = static_cast<DWORD>(size - written);
                }

                DWORD count = 0;
                if (WriteFile(file, bytes + written, chunk, &count, nullptr) == 0)
                {
                    DWORD error = GetLastError();
                    CloseHandle(file);
                    return failure(error);
                }
                written += count;
            }

            CloseHandle(file);
            return {};
        }

        // Closes file and fails if it is not a regular file with a single name. Opened with
        // FILE_FLAG_OPEN_REPARSE_POINT, a symbolic link or a junction is the handle itself and shows in its attributes.
        result<void> checkRegular(HANDLE file)
        {
            if (GetFileType(file) != FILE_TYPE_DISK)
            {
                CloseHandle(file);
                return failure(ERROR_ACCESS_DENIED);
            }

            BY_HANDLE_FILE_INFORMATION info;
            if (GetFileInformationByHandle(file, &info) == 0)
            {
                DWORD error = GetLastError();
                CloseHandle(file);
                return failure(error);
            }
            if (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
            {
                CloseHandle(file);
                return failure(ERROR_ACCESS_DENIED);
            }
            if (info.nNumberOfLinks > 1)
            {
                CloseHandle(file);
                return failure(ERROR_ACCESS_DENIED);
            }
            return {};
        }
    }

    result<std::vector<uint8_t>> readFile(std::string const& path)
    {
        HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            return failure(GetLastError());
        }
        return readAll(file);
    }

    result<void> writeFile(std::string const& path, void const* data, std::size_t size)
    {
        HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            return failure(GetLastError());
        }
        return writeAll(file, data, size);
    }

    result<std::vector<uint8_t>> readRegularFile(std::string const& path)
    {
        HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            return failure(GetLastError());
        }
        result<void> regular = checkRegular(file);
        if (not regular)
        {
            return unexpected{regular.error()};
        }
        return readAll(file);
    }

    result<void> writeRegularFile(std::string const& path, void const* data, std::size_t size)
    {
        // CREATE_NEW fails on any existing name, a link included
        std::string temporary = path + "." + std::to_string(GetCurrentProcessId()) + ".tmp";
        HANDLE file = CreateFileA(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            return failure(GetLastError());
        }

        result<void> written = writeAll(file, data, size);
        if (not written)
        {
            DeleteFileA(temporary.c_str());
            return written;
        }

        if (MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) == 0)
        {
            DWORD error = GetLastError();
            DeleteFileA(temporary.c_str());
            return failure(error);
        }
        return {};
    }
}
