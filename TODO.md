# To do

## Encrypted Vietcong archives (`.cbf`)

Support for the encrypted archives of Vietcong and Vietcong 2 (they start with `BIGF`, a byte 1 and `ZBL`) was removed: the decryption routines were adapted from GPL code (`cbfext.c`), and this project (MPL 2.0) has no GPL code. The archives that are not encrypted (`BIGF`, a byte 0, `ZBL`) are still supported by `driver/cpp/src/formats/Cbf.cpp`.

To bring it back, the decryption must be written independently:

- [ ] Get real encrypted archives of both games to work with; there are none among the test files.
- [ ] Find how the directory records and the uncompressed files are encrypted, from those archives or from a description of the format whose license allows it. Do not read `cbfext.c`, nor the versions of `Cbf.cpp`, `driver/tests/make_fixtures.py` and the v5 sources (tag `legacy-v5`) in the git history that have the routines. Whoever writes the new code must not have read them.
- [ ] Write down the format, then write the code from that description. The compressed files use the LZW decoder that is already there (`codecs/Unlzw`, itself written independently).
- [ ] Add a fixture and its line in `driver/tests/harness.c`, raise the number of formats there and in the documentation, and compare the extracted files with the real archives.
