#include "core/unicode.hpp"

#include <unicode/uchar.h>
#include <unicode/ustring.h>
#include <unicode/utypes.h>

#include <vector>

namespace miniexpand {

namespace {

// Decodes one RFC 3629 UTF-8 code point starting at data[pos].
// Returns false if invalid/truncated; advances pos past the code point on success.
bool decodeNextUtf8(std::string_view data, size_t &pos, uint32_t &cpOut) {
    if (pos >= data.size()) {
        return false;
    }
    const auto b0 = static_cast<uint8_t>(data[pos]);
    if (b0 <= 0x7F) {
        cpOut = b0;
        pos += 1;
        return true;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (pos + 1 >= data.size()) return false;
        const auto b1 = static_cast<uint8_t>(data[pos + 1]);
        if ((b1 & 0xC0) != 0x80) return false;
        cpOut = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        pos += 2;
        return true;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (pos + 2 >= data.size()) return false;
        const auto b1 = static_cast<uint8_t>(data[pos + 1]);
        const auto b2 = static_cast<uint8_t>(data[pos + 2]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
        if (b0 == 0xE0 && b1 < 0xA0) return false; // overlong
        if (b0 == 0xED && b1 >= 0xA0) return false; // UTF-16 surrogates
        cpOut = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
        pos += 3;
        return true;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (pos + 3 >= data.size()) return false;
        const auto b1 = static_cast<uint8_t>(data[pos + 1]);
        const auto b2 = static_cast<uint8_t>(data[pos + 2]);
        const auto b3 = static_cast<uint8_t>(data[pos + 3]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
        if (b0 == 0xF0 && b1 < 0x90) return false; // overlong
        if (b0 == 0xF4 && b1 >= 0x90) return false; // > U+10FFFF
        cpOut = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
        pos += 4;
        return true;
    }
    return false;
}

} // namespace

bool isValidUtf8(std::string_view text) {
    size_t pos = 0;
    uint32_t cp = 0;
    while (pos < text.size()) {
        if (!decodeNextUtf8(text, pos, cp)) {
            return false;
        }
    }
    return true;
}

std::optional<size_t> utf8CodepointCount(std::string_view text) {
    size_t pos = 0;
    size_t count = 0;
    uint32_t cp = 0;
    while (pos < text.size()) {
        if (!decodeNextUtf8(text, pos, cp)) {
            return std::nullopt;
        }
        ++count;
    }
    return count;
}

std::optional<size_t> utf8ByteOffsetAtCodepoint(std::string_view text, size_t codepoints) {
    size_t pos = 0;
    size_t count = 0;
    uint32_t cp = 0;
    while (count < codepoints) {
        if (pos >= text.size() || !decodeNextUtf8(text, pos, cp)) {
            return std::nullopt;
        }
        ++count;
    }
    return pos;
}

bool hasForbiddenControlChars(std::string_view text, bool allowMultilineWhitespace) {
    size_t pos = 0;
    uint32_t cp = 0;
    while (pos < text.size()) {
        if (!decodeNextUtf8(text, pos, cp)) {
            return true;
        }
        if (cp < 0x20) {
            if (allowMultilineWhitespace && (cp == '\n' || cp == '\r' || cp == '\t')) {
                continue;
            }
            return true;
        }
        if (cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) {
            return true;
        }
    }
    return false;
}

bool isValidAsciiId(std::string_view id) {
    if (id.empty()) {
        return false;
    }
    for (char c : id) {
        const bool ok = (c >= 'A' && c <= 'Z') ||
                        (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') ||
                        c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> foldCaseUnicode(std::string_view text) {
    if (!isValidUtf8(text)) {
        return std::nullopt;
    }
    if (text.empty()) {
        return std::string{};
    }

    // Convert UTF-8 -> UTF-16
    UErrorCode status = U_ZERO_ERROR;
    int32_t utf16Len = 0;
    u_strFromUTF8(nullptr, 0, &utf16Len, text.data(), static_cast<int32_t>(text.size()), &status);
    if (status != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(status)) {
        return std::nullopt;
    }
    std::vector<UChar> utf16(static_cast<size_t>(utf16Len) + 1);
    status = U_ZERO_ERROR;
    u_strFromUTF8(utf16.data(), static_cast<int32_t>(utf16.size()), &utf16Len,
                  text.data(), static_cast<int32_t>(text.size()), &status);
    if (U_FAILURE(status)) {
        return std::nullopt;
    }

    // Fold case (full Unicode case folding)
    status = U_ZERO_ERROR;
    int32_t foldedLen = u_strFoldCase(nullptr, 0, utf16.data(), utf16Len, U_FOLD_CASE_DEFAULT, &status);
    if (status != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(status)) {
        return std::nullopt;
    }
    std::vector<UChar> folded(static_cast<size_t>(foldedLen) + 1);
    status = U_ZERO_ERROR;
    foldedLen = u_strFoldCase(folded.data(), static_cast<int32_t>(folded.size()),
                              utf16.data(), utf16Len, U_FOLD_CASE_DEFAULT, &status);
    if (U_FAILURE(status)) {
        return std::nullopt;
    }

    // Convert UTF-16 -> UTF-8
    status = U_ZERO_ERROR;
    int32_t utf8Len = 0;
    u_strToUTF8(nullptr, 0, &utf8Len, folded.data(), foldedLen, &status);
    if (status != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(status)) {
        return std::nullopt;
    }
    std::string out(static_cast<size_t>(utf8Len), '\0');
    status = U_ZERO_ERROR;
    u_strToUTF8(out.data(), utf8Len, &utf8Len, folded.data(), foldedLen, &status);
    if (U_FAILURE(status)) {
        return std::nullopt;
    }
    out.resize(static_cast<size_t>(utf8Len));
    return out;
}

bool popLastUtf8Codepoint(std::string &s) {
    if (s.empty()) {
        return false;
    }
    size_t pos = s.size();
    do {
        --pos;
    } while (pos > 0 && (static_cast<uint8_t>(s[pos]) & 0xC0) == 0x80);
    s.resize(pos);
    return true;
}

std::string_view utf8TailCodepoints(std::string_view text, size_t maxCodepoints) {
    if (maxCodepoints == 0 || text.empty()) {
        return {};
    }
    size_t pos = text.size();
    size_t seen = 0;
    while (pos > 0 && seen < maxCodepoints) {
        --pos;
        if ((static_cast<uint8_t>(text[pos]) & 0xC0) != 0x80) {
            ++seen;
        }
    }
    return text.substr(pos);
}

} // namespace miniexpand
