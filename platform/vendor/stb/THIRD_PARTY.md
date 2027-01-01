# Third-Party Vendored Code — stb

These files are **not** part of Yeet. They are vendored, unmodified single-header
libraries from the `stb` collection by Sean Barrett (https://github.com/nothings/stb),
used by the stdlib's `Bitmap` module (decode/resize/encode) and the headless-UI
PNG export path.

| File                   | Library            | Version | Purpose                          |
|------------------------|--------------------|---------|----------------------------------|
| `stb_image.h`          | stb_image          | v2.30   | Image decode (PNG/JPEG/BMP/GIF/…)|
| `stb_image_resize2.h`  | stb_image_resize2  | v2.18   | Image resampling                 |
| `stb_image_write.h`    | stb_image_write    | v1.16   | Image encode (PNG/JPEG/BMP)      |

## License

Each header is dual-licensed — you may choose either:

- **MIT License** — Copyright (c) 2017 Sean Barrett
- **Public Domain** (Unlicense, https://unlicense.org)

Both are permissive with no copyleft. The full license text is reproduced
verbatim in the footer of each header file, which satisfies the MIT attribution
requirement as long as the files are kept intact.

## Updating

Replace a file with the corresponding upstream release from
https://github.com/nothings/stb (raw `master`). No local modifications are
applied, so updates are a straight drop-in. If you bump a version, update the
table above.
