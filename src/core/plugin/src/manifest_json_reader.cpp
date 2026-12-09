module;

#include <iguana/json_reader.hpp>

module ToneFerry.Core.Plugin.Detail.ManifestReader;

import std;

namespace tone_ferry::core::plugin
{
namespace
{

// Non-contiguous iterators select Iguana's byte-wise string reader, which also
// works on targets that require aligned word loads.
using InputBuffer = std::deque<char>;

// Iguana decodes individual UTF-16 units. Combine surrogate pairs before DOM
// parsing so escaped and literal supplementary characters have identical bytes.
bool append_escape(std::string_view& input, InputBuffer& buffer)
{
    if (input.size() < 2)
    {
        return false;
    }
    if (input[1] != 'u')
    {
        if (!std::string_view{R"("\/bfnrt)"}.contains(input[1]))
        {
            return false;
        }
        buffer.insert(buffer.end(), input.begin(), input.begin() + 2);
        input.remove_prefix(2);
        return true;
    }
    if (input.size() < 6)
    {
        return false;
    }
    auto       cursor = input.begin() + 2;
    const auto unit   = iguana::parse_unicode_hex4(cursor);
    if (unit < 0xd800 || unit > 0xdfff)
    {
        buffer.insert(buffer.end(), input.begin(), cursor);
        input.remove_prefix(6);
        return true;
    }
    if (unit > 0xdbff || input.size() < 12 || !input.substr(6).starts_with(R"(\u)"))
    {
        return false;
    }
    cursor         += 2;
    const auto low  = iguana::parse_unicode_hex4(cursor);
    if (low < 0xdc00 || low > 0xdfff)
    {
        return false;
    }
    iguana::encode_utf8(buffer, 0x10000 + ((unit - 0xd800) << 10U) + (low - 0xdc00));
    input.remove_prefix(12);
    return true;
}

bool append_string(std::string_view& input, InputBuffer& buffer)
{
    buffer.push_back('"');
    input.remove_prefix(1);
    while (!input.empty())
    {
        const auto byte = static_cast<unsigned char>(input.front());
        if (byte < 0x20)
        {
            return false;
        }
        if (byte == '\\')
        {
            if (!append_escape(input, buffer))
            {
                return false;
            }
        }
        else if (byte >= 0x80)
        {
            const auto length = static_cast<std::size_t>(std::countl_one(byte));
            if (length < 2 || length > 4 || input.size() < length)
            {
                return false;
            }
            auto     cursor = input.begin();
            unsigned codepoint{};
            if (!iguana::decode_utf8(cursor, codepoint))
            {
                return false;
            }
            buffer.insert(buffer.end(), input.begin(), cursor);
            input.remove_prefix(length);
        }
        else
        {
            buffer.push_back(input.front());
            input.remove_prefix(1);
            if (byte == '"')
            {
                return true;
            }
        }
    }
    return false;
}

// Iguana stores every number as a double. V1 admits only unsigned integer
// spellings; represent other valid numbers as null so field validation rejects
// them with the same diagnostic as any other value of the wrong type.
std::optional<std::string_view> manifest_scalar(std::string_view token)
{
    if (token == "null" || token == "true" || token == "false" || token == "-0")
    {
        return token;
    }

    const auto digits  = token.starts_with('-') ? token.substr(1) : token;
    const auto isDigit = [](char value) { return value >= '0' && value <= '9'; };
    if (digits.empty() || !isDigit(digits.front()) ||
        (digits.starts_with('0') && digits.size() > 1 && isDigit(digits[1])))
    {
        return std::nullopt;
    }

    const char* end = token.data() + token.size();
    if (token.find_first_of(".eE") != std::string_view::npos)
    {
        // from_chars also accepts "1.". JSON requires a digit after the point.
        const auto point = token.find('.');
        if (point != std::string_view::npos && (point + 1 == token.size() || !isDigit(token[point + 1])))
        {
            return std::nullopt;
        }
        double number{};
        const auto [next, error] = iguana::detail::from_chars<false>(token.data(), end, number);
        if (next == end && error == std::errc{} && std::isfinite(number))
        {
            return "null";
        }
    }
    else if (token.starts_with('-'))
    {
        std::int64_t integer{};
        const auto [next, error] = std::from_chars(token.data(), end, integer);
        if (next == end && error == std::errc{})
        {
            return "null";
        }
    }
    else
    {
        std::uint64_t integer{};
        const auto [next, error] = std::from_chars(token.data(), end, integer);
        if (next == end && error == std::errc{})
        {
            return token;
        }
    }
    return std::nullopt;
}

/* en: Storage validates number spelling only. Do not round or limit JSON numbers to machine types.
 * zh_CN: 存储只校验数字的词法形式，不能按机器数值类型舍入或截断 JSON 数字。 */
std::optional<std::string_view> storage_scalar(std::string_view token)
{
    if (token == "true" || token == "false" || token == "null")
        return token;
    const auto consumeIf{[&](std::string_view chars) {
        if (token.empty() || !chars.contains(token.front()))
            return false;
        token.remove_prefix(1);
        return true;
    }};
    const auto digits{[&] {
        const auto length{token.find_first_not_of("0123456789")};
        token.remove_prefix(std::min(length, token.size()));
    }};
    consumeIf("-");
    if (!consumeIf("0"))
    {
        if (!consumeIf("123456789"))
            return std::nullopt;
        digits();
    }
    if (consumeIf("."))
    {
        if (!consumeIf("0123456789"))
            return std::nullopt;
        digits();
    }
    if (consumeIf("eE"))
    {
        consumeIf("+-");
        if (!consumeIf("0123456789"))
            return std::nullopt;
        digits();
    }
    if (!token.empty())
        return std::nullopt;
    return "null";
}

enum class Document
{
    Manifest,
    Storage
};

bool prepare_tokens(std::string_view input, InputBuffer& buffer, Document document)
{
    constexpr std::string_view kWhitespace  = " \t\n\r";
    constexpr std::string_view kPunctuation = "{}[],:";
    const int                  maxDepth{document == Document::Manifest ? 16 : 64};
    int                        depth = 0;
    while (!input.empty())
    {
        const char character = input.front();
        if (character == '"')
        {
            if (!append_string(input, buffer))
            {
                return false;
            }
        }
        else if (kWhitespace.contains(character))
        {
            input.remove_prefix(1);
        }
        else if (kPunctuation.contains(character))
        {
            if (character == '{' || character == '[')
            {
                ++depth;
            }
            else if (character == '}' || character == ']')
            {
                --depth;
            }
            if (depth < 0 || depth > maxDepth)
            {
                return false;
            }
            buffer.push_back(character);
            input.remove_prefix(1);
        }
        else
        {
            const auto token  = input.substr(0, input.find_first_of(" \t\n\r{}[],:\""));
            const auto scalar = document == Document::Manifest ? manifest_scalar(token) : storage_scalar(token);
            if (!scalar)
            {
                return false;
            }
            buffer.insert(buffer.end(), scalar->begin(), scalar->end());
            buffer.push_back(' ');  // Keep adjacent scalar tokens distinct.
            input.remove_prefix(token.size());
        }
    }
    return depth == 0 && !buffer.empty();
}

using TokenCursor = InputBuffer::const_iterator;

bool consume(TokenCursor& cursor, TokenCursor end, char character)
{
    if (cursor == end || *cursor != character)
    {
        return false;
    }
    ++cursor;
    return true;
}

// Iguana's object parser throws on a duplicate before it reads the value.
// Keep duplicates in their owning object until the whole document is read:
// syntax errors take precedence, then schema validation supplies the reason.
bool read_value(TokenCursor& cursor, TokenCursor end, iguana::jvalue& value)
{
    if (cursor == end)
    {
        return false;
    }
    const bool object = *cursor == '{';
    if (!object && *cursor != '[')
    {
        iguana::parse(value, cursor, end, /*parse_as_double=*/true);
        return true;
    }

    ++cursor;
    const char close = object ? '}' : ']';
    if (object)
    {
        value.emplace<iguana::jobject>();
    }
    else
    {
        value.emplace<iguana::jarray>();
    }
    if (consume(cursor, end, close))
    {
        return true;
    }

    do
    {
        if (object)
        {
            if (cursor == end || *cursor != '"')
            {
                return false;
            }
            std::string key;
            iguana::from_json(key, cursor, end);
            if (!consume(cursor, end, ':'))
            {
                return false;
            }
            iguana::jvalue child;
            if (!read_value(cursor, end, child))
            {
                return false;
            }
            auto [member, inserted] = std::get<iguana::jobject>(value).try_emplace(std::move(key), std::move(child));
            if (!inserted)
            {
                // No JSON token produces monostate (JSON null is nullptr_t).
                member->second.emplace<std::monostate>();
            }
        }
        else if (!read_value(cursor, end, std::get<iguana::jarray>(value).emplace_back()))
        {
            return false;
        }
    }
    while (consume(cursor, end, ','));
    return consume(cursor, end, close);
}

std::optional<iguana::jvalue> read_document(std::string_view input, Document document)
{
    constexpr std::string_view kUtf8Bom = "\xef\xbb\xbf";
    if (document == Document::Manifest && input.starts_with(kUtf8Bom))
    {
        input.remove_prefix(kUtf8Bom.size());
    }
    try
    {
        InputBuffer buffer;
        if (!prepare_tokens(input, buffer, document))
        {
            return std::nullopt;
        }
        // The DOM reader uses one character of lookahead at the logical end.
        buffer.push_back('\0');
        auto           cursor = buffer.cbegin();
        auto           end    = buffer.cend() - 1;
        iguana::jvalue root;
        if (!read_value(cursor, end, root) || cursor != end)
        {
            return std::nullopt;
        }
        return root;
    }
    catch (const std::runtime_error&)
    {
        // Parser exceptions can contain input keys. Keep them out of ServiceError.
        return std::nullopt;
    }
}

} /* namespace */

std::optional<iguana::jvalue> read_manifest_document(std::string_view input)
{
    return read_document(input, Document::Manifest);
}

std::optional<iguana::jvalue> read_storage_document(std::string_view input)
{
    return read_document(input, Document::Storage);
}

} /* namespace tone_ferry::core::plugin */
