// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "ThirdParty/doctest.h"

TEST_CASE("doctest String can append itself across storage changes")
{
    const std::string originals[] = {"short", "abcdefghijkl", "already stored on the heap"};
    for (const auto &original : originals)
    {
        doctest::String text(original);
        text += text;
        CHECK(std::string(text.c_str()) == original + original);
    }
}
