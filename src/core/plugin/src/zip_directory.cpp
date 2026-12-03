#include "toneferry/core/plugin/detail/zip_directory.hpp"

#include "toneferry/core/plugin/detail/bundle_path.hpp"

#include <bit>
#include <cstdint>
#include <iguana/json_reader.hpp>
#include <limits>
#include <map>
#include <optional>
#include <string>

namespace toneferry::core::plugin {
namespace {

constexpr std::string_view endSignature          = "PK\x05\x06";
constexpr std::string_view zip64EndSignature     = "PK\x06\x06";
constexpr std::string_view zip64LocatorSignature = "PK\x06\x07";
constexpr std::string_view centralSignature      = "PK\x01\x02";
constexpr std::string_view localSignature        = "PK\x03\x04";
constexpr std::size_t      endSize               = 22;
constexpr std::size_t      centralHeaderSize     = 46;
constexpr std::size_t      localHeaderSize       = 30;
constexpr std::size_t      zip64EndMinSize       = 56;
constexpr std::size_t      zip64LocatorSize      = 20;
constexpr std::size_t      maxCommentSize        = std::numeric_limits<std::uint16_t>::max();
constexpr std::size_t      maxExtraFieldBytes    = 4 * 1024;
constexpr std::size_t      maxExtraFields        = 32;
constexpr std::size_t      maxEntries            = 256;
constexpr std::uint16_t    utf8Flag              = 1U << 11U;
constexpr std::uint16_t    unicodePathField      = 0x7075;
constexpr std::uint16_t    zip64Field            = 0x0001;

constexpr const char* invalidDirectory = "plugin.package_open_failed";
constexpr const char* invalidCount     = "plugin.package_entry_count_invalid";
constexpr const char* metadataLimit    = "plugin.package_zip_metadata_limit";
constexpr const char* invalidPath      = "plugin.package_path_invalid";

// Each caller checks that the fixed-width field fits in its record first.
std::uint16_t read16(std::string_view record, std::size_t offset) {
    return static_cast<std::uint16_t>(
        static_cast<unsigned char>(record[offset]) |
        (static_cast<unsigned int>(static_cast<unsigned char>(record[offset + 1])) << 8U));
}

std::uint32_t read32(std::string_view record, std::size_t offset) {
    return read16(record, offset) | (static_cast<std::uint32_t>(read16(record, offset + 2)) << 16U);
}

std::uint64_t read64(std::string_view record, std::size_t offset) {
    return read32(record, offset) | (static_cast<std::uint64_t>(read32(record, offset + 4)) << 32U);
}

// A nested resource also has a locator, but its offsets are relative to the resource.
// Do not require the ZIP64 record to be adjacent to the locator: libzip may inspect it anyway.
bool pointsToZip64End(std::string_view archive, std::size_t locatorOffset) {
    const auto locator   = archive.substr(locatorOffset, zip64LocatorSize);
    const auto endOffset = read64(locator, 8);
    if (endOffset > locatorOffset || locatorOffset - endOffset < zip64EndMinSize) {
        return false;
    }
    return archive.substr(static_cast<std::size_t>(endOffset)).starts_with(zip64EndSignature);
}

struct Directory {
    std::size_t offset;
    std::size_t size;
    std::size_t count;
};

std::expected<Directory, const char*> findDirectory(std::string_view archive) {
    if (archive.size() < endSize) {
        return std::unexpected(invalidDirectory);
    }

    // libzip's tail buffer allows one byte more than the largest ZIP comment.
    constexpr auto footerWindow   = maxCommentSize + 1 + endSize;
    constexpr auto tailBufferSize = footerWindow + zip64LocatorSize;
    // When the buffer is full, legacy libzip skips the locator-sized prefix. Newer
    // versions can scan it, but no footer there has a preceding locator in the buffer
    // or can satisfy ZIP_CHECKCONS's comment-length check before directory allocation.
    const auto               start = archive.size() >= tailBufferSize ? archive.size() - footerWindow : 0;
    std::optional<Directory> directory;
    for (auto position = archive.find(endSignature, start);
         position != std::string_view::npos && position <= archive.size() - endSize;
         position = archive.find(endSignature, position + 1)) {
        const auto end             = archive.substr(position, endSize);
        const bool hasZip64Locator = position >= zip64LocatorSize &&
                                     archive.substr(position - zip64LocatorSize).starts_with(zip64LocatorSignature);
        if (hasZip64Locator && pointsToZip64End(archive, position - zip64LocatorSize)) {
            return std::unexpected(invalidDirectory);
        }
        if (read32(end, 4) != 0) {
            continue;  // Only single-disk ZIPs can describe this archive.
        }
        const auto offset = read32(end, 16);
        const auto size   = read32(end, 12);
        if (offset > position || size > position - offset) {
            continue;
        }
        const bool adjacent              = size == position - offset;
        const auto count                 = read16(end, 10);
        const bool endsAtArchiveBoundary = read16(end, 20) == archive.size() - position - endSize;
        if (read16(end, 8) != count) {
            if (adjacent && endsAtArchiveBoundary) {
                return std::unexpected(invalidCount);
            }
            continue;
        }
        // Older libzip releases may allocate an entry table for non-adjacent candidates,
        // before checking whether their comment reaches the end of the archive.
        if (count > maxEntries) {
            return std::unexpected(invalidCount);
        }
        if (!adjacent && !endsAtArchiveBoundary) {
            continue;
        }
        // Never let libzip parse a second directory whose record count we did not validate.
        if (directory || !adjacent || !endsAtArchiveBoundary || hasZip64Locator) {
            return std::unexpected(invalidDirectory);
        }
        directory = Directory{offset, size, count};
    }
    if (!directory) {
        return std::unexpected(invalidDirectory);
    }
    if (directory->count == 0) {
        return std::unexpected(invalidCount);
    }
    return *directory;
}

bool validUtf8Path(std::string_view path, std::uint16_t flags) {
    if (!isSafeBundlePath(path)) {
        return false;
    }
    auto cursor = path.begin();
    while (cursor != path.end()) {
        const auto byte = static_cast<unsigned char>(*cursor);
        if (byte < 0x80) {
            if (byte < 0x20 || byte == 0x7f) {
                return false;
            }
            ++cursor;
            continue;
        }
        const auto length = std::countl_one(byte);
        unsigned   codepoint{};
        if ((flags & utf8Flag) == 0 || length < 2 || length > 4 || path.end() - cursor < length ||
            !iguana::decode_utf8(cursor, codepoint)) {
            return false;
        }
    }
    return true;
}

// Paths have one spelling. In particular, an extra field cannot supply another name.
std::expected<void, const char*> inspectExtraFields(std::string_view fields, bool central) {
    if (fields.size() > maxExtraFieldBytes) {
        return std::unexpected(metadataLimit);
    }
    constexpr std::size_t fieldHeaderSize = 4;
    std::size_t           fieldCount{};
    while (!fields.empty()) {
        if (++fieldCount > maxExtraFields) {
            return std::unexpected(metadataLimit);
        }
        if (fields.size() < fieldHeaderSize) {
            return std::unexpected(invalidPath);
        }
        const auto id   = read16(fields, 0);
        const auto size = read16(fields, 2);
        fields.remove_prefix(fieldHeaderSize);
        if (size > fields.size() || id == unicodePathField || (central && id == zip64Field)) {
            return std::unexpected(invalidPath);
        }
        fields.remove_prefix(size);
    }
    return {};
}

std::expected<void, const char*> checkLocalHeader(std::string_view files, std::string_view central,
                                                  std::string_view name) {
    const auto offset = read32(central, 42);  // Relative offset of local file header.
    if (offset > files.size()) {
        return std::unexpected(invalidDirectory);
    }
    const auto local = files.substr(offset);
    if (local.size() < localHeaderSize || !local.starts_with(localSignature)) {
        return std::unexpected(invalidDirectory);
    }
    const auto nameSize       = read16(local, 26);
    const auto extraSize      = read16(local, 28);
    const auto headerSize     = localHeaderSize + nameSize + extraSize;
    const auto compressedSize = read32(central, 20);
    if (headerSize > local.size() || compressedSize > local.size() - headerSize) {
        return std::unexpected(invalidDirectory);
    }
    if (local.substr(localHeaderSize, nameSize) != name || ((read16(local, 6) ^ read16(central, 8)) & utf8Flag) != 0) {
        return std::unexpected(invalidPath);
    }
    return inspectExtraFields(local.substr(localHeaderSize + nameSize, extraSize), false);
}

}  // namespace

std::expected<std::vector<std::string_view>, const char*> inspectZipDirectory(std::span<const std::byte> bytes) {
    const std::string_view archive{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    const auto             directory = findDirectory(archive);
    if (!directory) {
        return std::unexpected(directory.error());
    }

    auto                          records = archive.substr(directory->offset, directory->size);
    const auto                    files   = archive.substr(0, directory->offset);
    std::vector<std::string_view> names;
    names.reserve(directory->count);
    std::map<std::string_view, bool> paths;
    for (std::size_t index = 0; index < directory->count; ++index) {
        if (records.size() < centralHeaderSize || !records.starts_with(centralSignature) || read16(records, 34) != 0) {
            return std::unexpected(invalidDirectory);
        }
        const auto nameSize   = read16(records, 28);
        const auto extraSize  = read16(records, 30);
        const auto recordSize = centralHeaderSize + nameSize + extraSize + read16(records, 32);
        if (recordSize > records.size()) {
            return std::unexpected(invalidDirectory);
        }
        const auto name        = records.substr(centralHeaderSize, nameSize);
        const bool isDirectory = name.ends_with('/');
        const auto path        = isDirectory ? name.substr(0, name.size() - 1) : name;
        if (!validUtf8Path(path, read16(records, 8)) || !paths.try_emplace(path, isDirectory).second) {
            return std::unexpected(invalidPath);
        }
        if (const auto extras = inspectExtraFields(records.substr(centralHeaderSize + nameSize, extraSize), true);
            !extras) {
            return std::unexpected(extras.error());
        }
        if (const auto local = checkLocalHeader(files, records, name); !local) {
            return std::unexpected(local.error());
        }
        names.push_back(name);
        records.remove_prefix(recordSize);
    }
    if (!records.empty()) {
        return std::unexpected(invalidCount);
    }
    for (const auto& [path, isDirectory] : paths) {
        if (isDirectory) {
            continue;
        }
        const auto prefix = std::string{path} + '/';
        const auto child  = paths.lower_bound(prefix);
        if (child != paths.end() && child->first.starts_with(prefix)) {
            return std::unexpected(invalidPath);
        }
    }
    return names;
}

}  // namespace toneferry::core::plugin
