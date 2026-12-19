# Tonewood licensing and third-party notices

Copyright © 2026 Tonewood contributors.

Tonewood is licensed under the GNU General Public License, version 3 only
(SPDX: `GPL-3.0-only`). See [LICENSE](LICENSE). Third-party material retains
its original notices and terms.

## Adapted code

The GTK equaliser sliders and hints in `gui/graphic.c` and the accent controls
in `gui/preferences.c` were adapted from code that Geezer’s contributors
licensed under MIT at the time of adaptation.
The original notice is in `gui/Geezer-LICENSE` and is installed with the
GTK client as `share/licenses/tonewood-gtk/Geezer-LICENSE`.

## Audio processing and test data

- JamesDSP for Linux, EasyEffects and ViPER4Android informed the design.
  Tonewood does not ship their code or assets. The Dynamic Bass and Output
  Limiter plugins are Tonewood implementations, not ports of JamesDSP.
- Crossfeed uses fixed coefficients derived from libbs2b 3.1.0 responses.
  Only the regression tests link libbs2b as a reference.
- AutoEq informed the import format and ten-band layout. Tonewood generates
  synthetic test profiles and impulses. It does not supply third-party
  headphone corrections or grant rights to files imported by users.

## System dependencies

PipeWire/SPA and WirePlumber provide the audio graph and routing. The
controller uses libsndfile, and the private plugins use the system LADSPA
header at build time. The optional clients use GTK, libadwaita, GLib, Cairo,
Pango and GNOME Shell. These projects are supplied separately under their
own licences. In particular, libsndfile and the GTK stack use LGPL-licensed
shared libraries. Keep the applicable notices and licence texts with binary
distributions.

## PipeWire/SPA headers (MIT)

- Copyright © 2016 Axis Communications <dev-gstreamer@axis.com>
- Copyright © 2018 Wim Taymans
- Copyright © 2019 Wim Taymans
- Copyright © 2020 Wim Taymans
- Copyright © 2021 Red Hat, Inc.
- Copyright © 2021 Wim Taymans
- Copyright © 2023 PipeWire authors
- Copyright © 2023 Wim Taymans
- Copyright © 2025 Wim Taymans

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.

## libbs2b (MIT)

Copyright (c) 2005 Boris Mikhaylov

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
