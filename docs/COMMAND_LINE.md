# Command line

```
dragonunpacker [archive]
    --open=FILE --folder=a/b --select=NAME      open an archive and select something
    --open-folder=DIR                           show the files of a folder in the Explorer panel
    --extract-all=DIR | --extract-selected=DIR   extract and exit (with --quit)
    --convert-images  --convert-models           with --extract-all: images as PNG, models as glTF
    --theme=system|dark|light  --settings=FILE  appearance and settings file
    --plugin=FILE                               use another driver (or set DUP_PLUGIN)
    --screenshot=FILE.png  --quit               for automated tests
    -platform offscreen                         no display needed
```

Use `dragonunpacker --hyperripper=FILE --rip-diagnostics` to list HyperRipper results and scan diagnostics without a window. Raw matches are reported as type, offset, and size. Results found in decoded content include a source path and use offsets relative to that source. Add `--rip-deep` to try gzip and zlib streams, `--rip-inside` to continue scanning inside accepted matches, or `--rip-raw` to bypass the archive driver. In the dialog, HRF exports include matches with byte ranges in the original file. [HyperRipper recovery plan](HYPERRIPPER_PLAN.md)

