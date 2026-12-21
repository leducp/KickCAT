#include "kickcat/simulation/DirectoryStorage.h"

#include <algorithm>
#include <vector>

#include "kickcat/FoE/protocol.h"
#include "kickcat/OS/Filesystem.h"

namespace kickcat::sim
{
    namespace
    {
        class Reader final : public FoE::AbstractReader
        {
        public:
            Reader(std::vector<uint8_t> content)
                : content_{std::move(content)}
            {
            }

            kickcat::result<uint32_t> read(uint8_t* buffer, uint32_t capacity) override
            {
                uint32_t size = static_cast<uint32_t>(std::min<std::size_t>(capacity, content_.size() - offset_));
                std::copy_n(content_.data() + offset_, size, buffer);   // memcpy is undefined on an empty file
                offset_ += size;
                return size;
            }

        private:
            std::vector<uint8_t> content_;
            std::size_t offset_{0};
        };

        class Writer final : public FoE::AbstractWriter
        {
        public:
            Writer(std::string path, uint32_t max_size)
                : path_{std::move(path)}
                , max_size_{max_size}
            {
            }

            [[nodiscard]] kickcat::result<void> write(uint8_t const* data, uint32_t size) override
            {
                if ((content_.size() + size) > max_size_)
                {
                    return unexpected(FoE::result::DISK_FULL);
                }
                content_.insert(content_.end(), data, data + size);
                return {};
            }

            [[nodiscard]] kickcat::result<void> commit() override
            {
                // The name comes from the network: a link planted in the directory shall not make the simulator
                // (possibly privileged) write anything outside of it
                if (not filesystem::writeRegularFile(path_, content_.data(), content_.size()))
                {
                    return unexpected(FoE::result::ACCESS_DENIED);
                }
                return {};
            }

        private:
            std::string path_;
            uint32_t max_size_;
            std::vector<uint8_t> content_;
        };
    }


    DirectoryStorage::DirectoryStorage(Config config)
        : config_{std::move(config)}
    {
    }


    kickcat::result<std::string> DirectoryStorage::resolve(std::string_view name, uint32_t password) const
    {
        if ((config_.password != 0) and (password != config_.password))
        {
            return unexpected(FoE::result::NO_RIGHTS);
        }

        if (name.empty() or (name == ".") or (name == ".."))
        {
            return unexpected(FoE::result::ACCESS_DENIED);
        }

        for (char c : name)
        {
            unsigned char u = static_cast<unsigned char>(c);
            if ((c == '/') or (c == '\\') or (c == ':') or (u < 0x20) or (u == 0x7F))
            {
                return unexpected(FoE::result::ACCESS_DENIED);
            }
        }

        return filesystem::join(config_.directory, std::string{name});
    }


    kickcat::result<std::unique_ptr<FoE::AbstractReader>> DirectoryStorage::openRead(std::string_view name, uint32_t password)
    {
        auto path = resolve(name, password);
        if (not path)
        {
            return unexpected(path.error());
        }

        if ((not filesystem::exists(*path)) or filesystem::isDirectory(*path))
        {
            return unexpected(FoE::result::NOT_FOUND);
        }

        // Same as for a write: never follow a link planted in the directory
        result<std::vector<uint8_t>> content = filesystem::readRegularFile(*path);
        if (not content)
        {
            return unexpected(FoE::result::ACCESS_DENIED);
        }
        return std::make_unique<Reader>(std::move(*content));
    }


    kickcat::result<std::unique_ptr<FoE::AbstractWriter>> DirectoryStorage::openWrite(std::string_view name, uint32_t password)
    {
        auto path = resolve(name, password);
        if (not path)
        {
            return unexpected(path.error());
        }

        if (config_.read_only)
        {
            return unexpected(FoE::result::ACCESS_DENIED);
        }

        return std::make_unique<Writer>(std::move(*path), config_.max_size);
    }
}
