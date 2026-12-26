# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# A small "game folder" for the tests of the Explorer panel (OUT, in the build tree), without the settings of an earlier run.
file(REMOVE_RECURSE ${OUT})
file(MAKE_DIRECTORY ${OUT}/game/data ${OUT}/game/music)
file(COPY ${FIXTURES}/test.pak DESTINATION ${OUT}/game/data)
file(WRITE ${OUT}/game/readme.txt "a text file\n")
file(WRITE ${OUT}/game/unknown.zzz "no format of the driver")
# the layout of a maximized window as saved before the Explorer panel existed
file(WRITE ${OUT}/old_layout.ini "[Layout]\ngeometry=AdnQywADAAD////9////4gAABPwAAAPhAAAAAAAAABQAAAXbAAADlwAAAAACAAAABQAAAAAAAAAAAAAABPkAAAPe\nstate=AAAA/wAAAAD9AAAAAwAAAAAAAAEEAAADFvwCAAAAAfsAAAAaAGQAbwBjAGsASABpAGUAcgBhAHIAYwBoAHkBAAAAOAAAAxYAAABeAP///wAAAAEAAALLAAADFvwCAAAAAvsAAAAUAGQAbwBjAGsAVgBpAGUAdwBlAHIBAAAAOAAAAl0AAADkAP////sAAAAaAGQAbwBjAGsASQBuAHMAcABlAGMAdABvAHIBAAAClgAAALgAAABeAP///wAAAAMAAAT6AAAAevwBAAAAAfwAAAAAAAAE+gAAAHsA////+gAAAAEBAAAAAvsAAAAWAGQAbwBjAGsAQwBvAG4AcwBvAGwAZQEAAAAA/////wAAAEgA////+wAAABAAZABvAGMAawBKAG8AYgBzAQAAAAD/////AAAASAD///8AAAEpAAADFgAAAAQAAAAEAAAACAAAAAj8AAAAAQAAAAIAAAABAAAAFgB0AG8AbwBsAEIAYQByAE0AYQBpAG4BAAAAAP////8AAAAAAAAAAA==\n")
