// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#pragma once

#include "UnitySerial.h"

#include <span>
#include <string_view>

namespace Dud
{
// Decode the embedded AnimationClip type tree into JSON, including streamed frames.
auto ExportUnityAnimation(const UsObject &object, const std::vector<UsNode> &nodes, std::string_view engineVersion,
                          std::span<const uint8_t> bytes, std::string &name, std::string &json) -> bool;
}
