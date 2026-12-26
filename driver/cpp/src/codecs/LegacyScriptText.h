// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>

namespace Dud
{
// SiN layouts, definitions, scripts and localized menu filenames. The extension
// only selects a candidate; all text bytes still have to pass validation.
inline auto IsLegacyScriptExtension(std::string_view ext) -> bool
{
    constexpr std::string_view names[] = {"def", "scr", "mnu", "mn1", "hdh", "hdl", "imh", "iml", "msf",
        "mus", "cfg", "lst", "sed", "map", "prt", "bak", "tmp", "sav", "den", "spr", "txt"};
    if (std::ranges::find(names, ext) != std::end(names))
        return true;
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto letter = [](char c) { return c == 'a' || c == 'b'; };
    return (ext.size() == 3 && std::ranges::all_of(ext, digit)) ||
           (ext.size() == 3 && ext.front() == 'e' && digit(ext[1]) && digit(ext[2])) ||
           (ext.size() == 4 && digit(ext[0]) && digit(ext[1]) && digit(ext[2]) && letter(ext[3])) ||
           (ext.size() == 4 && digit(ext[0]) && letter(ext[1]) && digit(ext[2]) && letter(ext[3]));
}

inline auto IsLegacyScriptTextByte(std::uint8_t c) -> bool
{
    return (c >= 32 && c != 127) || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

/// Some editors of DOS closed the text files with Ctrl+Z (0x1A), sometimes more than once: it is not part of the text.
template <typename Byte>
auto WithoutDosEnd(std::span<const Byte> bytes) -> std::span<const Byte>
{
    while (!bytes.empty() && static_cast<std::uint8_t>(bytes.back()) == 0x1A)
        bytes = bytes.first(bytes.size() - 1);
    return bytes;
}
} // namespace Dud
