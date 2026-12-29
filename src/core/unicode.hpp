#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace miniexpand {

// Strict RFC 3629 UTF-8 validation (rejects overlongs, surrogates, >U+10FFFF).
bool isValidUtf8(std::string_view text);

// Returns the number of Unicode scalar values (UCS-4 code points), or nullopt on invalid UTF-8.
std::optional<size_t> utf8CodepointCount(std::string_view text);

// Returns byte offset of the nth Unicode code point, or nullopt if invalid/out of range.
std::optional<size_t> utf8ByteOffsetAtCodepoint(std::string_view text, size_t codepoints);

// Returns true if text contains forbidden control characters.
// If allowMultilineWhitespace is true, '\n', '\r', and '\t' are permitted.
bool hasForbiddenControlChars(std::string_view text, bool allowMultilineWhitespace);

// Returns true if id is non-empty and contains only ASCII [A-Za-z0-9_-].
bool isValidAsciiId(std::string_view id);

// Unicode full case folding via ICU (U_FOLD_CASE_DEFAULT).
// Returns nullopt if input is invalid UTF-8 or ICU conversion fails.
std::optional<std::string> foldCaseUnicode(std::string_view text);

// Pops the last UTF-8 code point from s in place. Returns false if s is empty or malformed.
bool popLastUtf8Codepoint(std::string &s);

// Returns the last maxCodepoints code points of valid UTF-8 text (as byte view).
std::string_view utf8TailCodepoints(std::string_view text, size_t maxCodepoints);

} // namespace miniexpand
