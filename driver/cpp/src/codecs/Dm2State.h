// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <span>
#include <string>

namespace Dud
{
/// The contents of a SiN demo (protocol 4) as text.
struct Dm2State
{
    std::string Player;   // CSV: the state of the player in each frame
    std::string Entities; // CSV: a row for each entity that appears, changes or goes away in a frame
    std::string Events;   // JSON: texts, commands, sounds, effects, consoles and surfaces, with the frame before them
    std::string Summary;  // JSON object: counts, and what could not be read
};

/// Decodes the messages of the packets, in the order of the file. A packet that cannot be read is counted and the rest goes on.
/// The layout was worked out from the parser in sin.exe: docs/formats/SIN_DM2.md. bytes: the whole file or its first part.
auto DecodeSinDemo(std::span<const std::byte> bytes) -> Dm2State;
} // namespace Dud
