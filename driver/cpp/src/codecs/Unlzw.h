// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

// The LZW variant of the chunks of the Vietcong archives (.cbf). Written from the description of the format below, which
// was found by decoding streams made for that purpose; it has no code of other decoders.
//
// The stream has no header. The codes are packed from the least significant bit, the first ones with 9 bits:
//   0 to 255   that byte
//   256        clear: the dictionary is emptied, the codes have 9 bits again and the next one starts at the next whole byte
//   257...     entries of the dictionary: every code after the first one (of the stream or after a clear) adds the string of
//              the code before it plus the first byte of its own string; the new entry can be the code itself
// The codes get one bit more when the number of the next entry plus one needs it (after the entry 510 for 10 bits), without
// padding and without a largest width. The last code can lack its high bits, which are 0.
#pragma once

#include <cstddef>
#include <cstdint>

namespace Dud
{
// Unpacks the input into the output buffer (zero filled by the caller; its size is the expected size); returns
// the number of bytes written. Bad data gives a short count, never an error.
auto UnlzwDecode(const uint8_t *in, size_t inSize, uint8_t *out, size_t outSize) -> size_t;
} // namespace Dud
