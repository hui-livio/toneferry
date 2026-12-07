module;

#include <iguana/json_reader.hpp>

module ToneFerry.Core.Plugin;

import std;
import :BundlePath;
import :ZipDirectory;

namespace tone_ferry::core::plugin
{
namespace
{

constexpr std::string_view kEndSignature          = "PK\x05\x06";
constexpr std::string_view kZip64EndSignature     = "PK\x06\x06";
constexpr std::string_view kZip64LocatorSignature = "PK\x06\x07";
constexpr std::string_view kCentralSignature      = "PK\x01\x02";
constexpr std::string_view kLocalSignature        = "PK\x03\x04";
constexpr std::size_t      kEndSize               = 22;
constexpr std::size_t      kCentralHeaderSize     = 46;
constexpr std::size_t      kLocalHeaderSize       = 30;
constexpr std::size_t      kZip64EndMinSize       = 56;
constexpr std::size_t      kZip64LocatorSize      = 20;
constexpr std::size_t      kMaxCommentSize        = std::numeric_limits<std::uint16_t>::max();
constexpr std::size_t      kMaxExtraFieldBytes    = 4 * 1024;
constexpr std::size_t      kMaxExtraFields        = 32;
constexpr std::size_t      kMaxEntries            = 256;
constexpr std::uint16_t    kUtf8Flag              = 1U << 11U;
constexpr std::uint16_t    kUnicodePathField      = 0x7075;
constexpr std::uint16_t    kZip64Field            = 0x0001;

constexpr const char* kInvalidDirectory = "plugin.package_open_failed";
constexpr const char* kInvalidCount     = "plugin.package_entry_count_invalid";
constexpr const char* kMetadataLimit    = "plugin.package_zip_metadata_limit";
constexpr const char* kInvalidPath      = "plugin.package_path_invalid";

// Each caller checks that the fixed-width field fits in its record first.
std::uint16_t read16(std::string_view record, std::size_t offset)
{
    return static_cast<std::uint16_t>(
        static_cast<unsigned char>(record[offset]) |
        (static_cast<unsigned int>(static_cast<unsigned char>(record[offset + 1])) << 8U));
}

std::uint32_t read32(std::string_view record, std::size_t offset)
{
    return read16(record, offset) | (static_cast<std::uint32_t>(read16(record, offset + 2)) << 16U);
}

std::uint64_t read64(std::string_view record, std::size_t offset)
{
    return read32(record, offset) | (static_cast<std::uint64_t>(read32(record, offset + 4)) << 32U);
}

// A nested resource also has a locator, but its offsets are relative to the resource.
// Do not require the ZIP64 record to be adjacent to the locator: libzip may inspect it anyway.
bool points_to_zip64_end(std::string_view archive, std::size_t locatorOffset)
{
    const auto locator   = archive.substr(locatorOffset, kZip64LocatorSize);
    const auto endOffset = read64(locator, 8);
    if (endOffset > locatorOffset || locatorOffset - endOffset < kZip64EndMinSize)
    {
        return false;
    }
    return archive.substr(static_cast<std::size_t>(endOffset)).starts_with(kZip64EndSignature);
}

struct Directory
{
    std::size_t offset_;
    std::size_t size_;
    std::size_t count_;
};

std::expected<Directory, const char*> find_directory(std::string_view archive)
{
    if (archive.size() < kEndSize)
    {
        return std::unexpected(kInvalidDirectory);
    }

    // libzip's tail buffer allows one byte more than the largest ZIP comment.
    constexpr auto kFooterWindow   = kMaxCommentSize + 1 + kEndSize;
    constexpr auto kTailBufferSize = kFooterWindow + kZip64LocatorSize;
    // When the buffer is full, legacy libzip skips the locator-sized prefix. Newer
    // versions can scan it, but no footer there has a preceding locator in the buffer
    // or can satisfy ZIP_CHECKCONS's comment-length check before directory allocation.
    const auto               start = archive.size() >= kTailBufferSize ? archive.size() - kFooterWindow : 0;
    std::optional<Directory> directory;
    for (auto position = archive.find(kEndSignature, start);
         position != std::string_view::npos && position <= archive.size() - kEndSize;
         position = archive.find(kEndSignature, position + 1))
    {
        const auto end             = archive.substr(position, kEndSize);
        const bool hasZip64Locator = position >= kZip64LocatorSize &&
                                     archive.substr(position - kZip64LocatorSize).starts_with(kZip64LocatorSignature);
        if (hasZip64Locator && points_to_zip64_end(archive, position - kZip64LocatorSize))
        {
            return std::unexpected(kInvalidDirectory);
        }
        if (read32(end, 4) != 0)
        {
            continue;  // Only single-disk ZIPs can describe this archive.
        }
        const auto offset = read32(end, 16);
        const auto size   = read32(end, 12);
        if (offset > position || size > position - offset)
        {
            continue;
        }
        const bool adjacent              = size == position - offset;
        const auto count                 = read16(end, 10);
        const bool endsAtArchiveBoundary = read16(end, 20) == archive.size() - position - kEndSize;
        if (read16(end, 8) != count)
        {
            if (adjacent && endsAtArchiveBoundary)
            {
                return std::unexpected(kInvalidCount);
            }
            continue;
        }
        // Older libzip releases may allocate an entry table for non-adjacent candidates,
        // before checking whether their comment reaches the end of the archive.
        if (count > kMaxEntries)
        {
            return std::unexpected(kInvalidCount);
        }
        if (!adjacent && !endsAtArchiveBoundary)
        {
            continue;
        }
        // Never let libzip parse a second directory whose record count we did not validate.
        if (directory || !adjacent || !endsAtArchiveBoundary || hasZip64Locator)
        {
            return std::unexpected(kInvalidDirectory);
        }
        directory = Directory{offset, size, count};
    }
    if (!directory)
    {
        return std::unexpected(kInvalidDirectory);
    }
    if (directory->count_ == 0)
    {
        return std::unexpected(kInvalidCount);
    }
    return *directory;
}

bool valid_utf8_path(std::string_view path, std::uint16_t flags)
{
    if (!is_safe_bundle_path(path))
    {
        return false;
    }
    auto cursor = path.begin();
    while (cursor != path.end())
    {
        const auto byte = static_cast<unsigned char>(*cursor);
        if (byte < 0x80)
        {
            if (byte < 0x20 || byte == 0x7f)
            {
                return false;
            }
            ++cursor;
            continue;
        }
        const auto length = std::countl_one(byte);
        unsigned   codepoint{};
        if ((flags & kUtf8Flag) == 0 || length < 2 || length > 4 || path.end() - cursor < length ||
            !iguana::decode_utf8(cursor, codepoint))
        {
            return false;
        }
    }
    return true;
}

// Paths have one spelling. In particular, an extra field cannot supply another name.
std::expected<void, const char*> inspect_extra_fields(std::string_view fields, bool central)
{
    if (fields.size() > kMaxExtraFieldBytes)
    {
        return std::unexpected(kMetadataLimit);
    }
    constexpr std::size_t kFieldHeaderSize = 4;
    std::size_t           fieldCount{};
    while (!fields.empty())
    {
        if (++fieldCount > kMaxExtraFields)
        {
            return std::unexpected(kMetadataLimit);
        }
        if (fields.size() < kFieldHeaderSize)
        {
            return std::unexpected(kInvalidPath);
        }
        const auto id   = read16(fields, 0);
        const auto size = read16(fields, 2);
        fields.remove_prefix(kFieldHeaderSize);
        if (size > fields.size() || id == kUnicodePathField || (central && id == kZip64Field))
        {
            return std::unexpected(kInvalidPath);
        }
        fields.remove_prefix(size);
    }
    return {};
}

std::expected<void, const char*> check_local_header(std::string_view files, std::string_view central,
                                                    std::string_view name)
{
    const auto offset = read32(central, 42);  // Relative offset of local file header.
    if (offset > files.size())
    {
        return std::unexpected(kInvalidDirectory);
    }
    const auto local = files.substr(offset);
    if (local.size() < kLocalHeaderSize || !local.starts_with(kLocalSignature))
    {
        return std::unexpected(kInvalidDirectory);
    }
    const auto nameSize       = read16(local, 26);
    const auto extraSize      = read16(local, 28);
    const auto headerSize     = kLocalHeaderSize + nameSize + extraSize;
    const auto compressedSize = read32(central, 20);
    if (headerSize > local.size() || compressedSize > local.size() - headerSize)
    {
        return std::unexpected(kInvalidDirectory);
    }
    if (local.substr(kLocalHeaderSize, nameSize) != name || ((read16(local, 6) ^ read16(central, 8)) & kUtf8Flag) != 0)
    {
        return std::unexpected(kInvalidPath);
    }
    return inspect_extra_fields(local.substr(kLocalHeaderSize + nameSize, extraSize), false);
}

}  // namespace

std::expected<std::vector<std::string_view>, const char*> inspect_zip_directory(std::span<const std::byte> bytes)
{
    const std::string_view archive{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    const auto             directory = find_directory(archive);
    if (!directory)
    {
        return std::unexpected(directory.error());
    }

    auto                          records = archive.substr(directory->offset_, directory->size_);
    const auto                    files   = archive.substr(0, directory->offset_);
    std::vector<std::string_view> names;
    names.reserve(directory->count_);
    std::map<std::string_view, bool> paths;
    for (std::size_t index = 0; index < directory->count_; ++index)
    {
        if (records.size() < kCentralHeaderSize || !records.starts_with(kCentralSignature) || read16(records, 34) != 0)
        {
            return std::unexpected(kInvalidDirectory);
        }
        const auto nameSize   = read16(records, 28);
        const auto extraSize  = read16(records, 30);
        const auto recordSize = kCentralHeaderSize + nameSize + extraSize + read16(records, 32);
        if (recordSize > records.size())
        {
            return std::unexpected(kInvalidDirectory);
        }
        const auto name        = records.substr(kCentralHeaderSize, nameSize);
        const bool isDirectory = name.ends_with('/');
        const auto path        = isDirectory ? name.substr(0, name.size() - 1) : name;
        if (!valid_utf8_path(path, read16(records, 8)) || !paths.try_emplace(path, isDirectory).second)
        {
            return std::unexpected(kInvalidPath);
        }
        if (const auto extras = inspect_extra_fields(records.substr(kCentralHeaderSize + nameSize, extraSize), true);
            !extras)
        {
            return std::unexpected(extras.error());
        }
        if (const auto local = check_local_header(files, records, name); !local)
        {
            return std::unexpected(local.error());
        }
        names.push_back(name);
        records.remove_prefix(recordSize);
    }
    if (!records.empty())
    {
        return std::unexpected(kInvalidCount);
    }
    for (const auto& [path, isDirectory] : paths)
    {
        if (isDirectory)
        {
            continue;
        }
        const auto prefix = std::string{path} + '/';
        const auto child  = paths.lower_bound(prefix);
        if (child != paths.end() && child->first.starts_with(prefix))
        {
            return std::unexpected(kInvalidPath);
        }
    }
    return names;
}

}  // namespace tone_ferry::core::plugin
