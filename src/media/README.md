# Media: pictures, sound, film, PDF

Decoders. They turn files into pixels and samples and know nothing about windows.

**Start reading at** `aac.cpp`: small, and complete.

| File | What it does |
|---|---|
| `image.cpp` | PNG, JPEG and GIF; unpacking, and changing the size |
| `webp.cpp`, `webp_tables.inc` | WebP |
| `svg.cpp` | Drawings (SVG) |
| `color.cpp` | The colours of newer style sheets |
| `jbig2.cpp`, `jpeg2000.cpp`, `mq.hpp`, `scans.hpp` | Pictures from scanners inside PDF documents |
| `pdf.cpp` | PDF: the file, its packing and passwords |
| `pdf_font.inc`, `pdf_draw.inc`, `pdf_tables.inc` | PDF: fonts, drawing, tables |
| `h264.cpp`, `h264_tables.inc` | H.264 video |
| `aac.cpp`, `aac_tables.inc` | AAC sound |
| `tune.cpp`, `mp3_tables.inc` | MP3, FLAC, WAV, and the names inside |
| `player.cpp` | Plays MP4 and sound files: timing, seeking, buffers |
| `shapes.hpp` | Curves and lines, for SVG and PDF |
| `media.hpp` | The decoders' functions |

## Good to know

- **Every file is hostile.** Check each number before it is used as a size or a place, and limit depth and size. On 64-bit systems the decoders run in a [closed process](../cage/README.md), on 32-bit ones in the kernel.
- They were built as normal programs with memory checks and fed with damaged files. Do that for every change here.
- Only files listed in `mk/sources.mk` may use floating point.

Sound: `tune.cpp` cuts a sound file into pieces (`tuneLook`, `tuneNext`), which `player.cpp` takes as the samples of a sound track, so seeking and timing are the same as for MP4, in web pages and in the player window alike. `tuneDecode` hides which decoder is at work. `jukebox.cpp` keeps a `Player` going in a task of its own.

PDF documents: `pdf.cpp` knows nothing of windows; `pdf.hpp` is all of it that others see. It keeps shared state, so only one task may call it: `reader.cpp` has a task that opens, draws, searches and copies, and hands finished pages (`Sheet`) to the window. That task has a large stack because forms and patterns nest. `stopped()` ends the drawing of a page nobody wants any more. The shape code in `shapes.hpp` is shared with `svg.cpp`.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
