# Third-party software and assets

Farplay itself is licensed under the GNU Affero General Public License, version 3, with an OpenSSL linking exception (see [LICENSE](LICENSE)). It is built from, and distributed together with, the following works. Each remains under its own licence; the full licence texts are in the source distributions linked below. The ones that require it are reproduced at the end of this file; those of the LGPL and the Apache License are in the `licenses` folder. The app shows all of them under Settings > Help and reports > About Farplay > Licences.

| Component | Used for | Licence | Source |
| --- | --- | --- | --- |
| chiaki-ng (library) | Remote Play protocol: discovery, pairing, session, stream transport | AGPL-3.0-only with OpenSSL exception | https://github.com/streetpea/chiaki-ng |
| SDL 3 | Window, input, controllers, audio, rendering | zlib | https://github.com/libsdl-org/SDL |
| Dear ImGui | User interface | MIT | https://github.com/ocornut/imgui |
| FFmpeg (libavcodec, libavutil, libswscale) | Video decoding | LGPL-2.1-or-later | https://ffmpeg.org |
| Opus | Audio decoding and microphone encoding | BSD-3-Clause | https://opus-codec.org |
| RNNoise | Taking background noise out of the microphone's sound | BSD-3-Clause | https://github.com/xiph/rnnoise |
| OpenSSL | Cryptography and TLS | Apache-2.0 | https://www.openssl.org |
| curl | HTTPS and WebSocket requests | curl licence (MIT-style) | https://curl.se |
| nanopb | Protocol Buffers encoding | zlib | https://github.com/nanopb/nanopb |
| Jerasure and GF-Complete | Forward error correction of the stream | BSD-3-Clause | https://github.com/tsuraan/Jerasure, https://github.com/ceph/gf-complete |
| json-c | JSON parsing inside the protocol library | MIT | https://github.com/json-c/json-c |
| MiniUPnPc | Opening ports for internet play | BSD-3-Clause | https://github.com/miniupnp/miniupnp |
| libevent | Networking inside the protocol library | BSD-3-Clause | https://libevent.org |
| JSON for Modern C++ | Settings file | MIT | https://github.com/nlohmann/json |
| Inter typeface | Interface font | SIL Open Font License 1.1 | https://github.com/rsms/inter |
| Mozilla CA certificate list (as packaged by the curl project) | Verifying HTTPS servers on phones | MPL-2.0 | https://curl.se/docs/caextract.html |

The Windows, macOS, iOS and Android builds link the libraries above as built by [vcpkg](https://github.com/microsoft/vcpkg); the Windows package also contains Microsoft's Visual C++ runtime libraries, redistributed under the terms of the Visual Studio licence. The Android app contains SDL's Java sources (zlib licence) and the C++ runtime of the Android NDK (Apache-2.0 with LLVM exceptions).

## FFmpeg

This software uses libraries from the FFmpeg project under the LGPLv2.1. FFmpeg is built without its GPL and non-free parts. The licence's text is in [licenses/LGPL-2.1.txt](licenses/LGPL-2.1.txt). Its source code is available from https://ffmpeg.org, and the build recipe used is the `ffmpeg` port of vcpkg at the revision named in `.github/workflows/build.yml`. Because Farplay's own source code is available under the AGPL, you can rebuild the app against a modified FFmpeg.

## Inter

Copyright (c) 2016 The Inter Project Authors (https://github.com/rsms/inter). Licensed under the SIL Open Font License, Version 1.1; the licence text is in [assets/fonts/LICENSE.txt](assets/fonts/LICENSE.txt).

## Dear ImGui

The MIT License (MIT)

Copyright (c) 2014-2026 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## SDL

Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

This software is provided 'as-is', without any express or implied warranty. In no event will the authors be held liable for any damages arising from the use of this software.

Permission is granted to anyone to use this software for any purpose, including commercial applications, and to alter it and redistribute it freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software. If you use this software in a product, an acknowledgment in the product documentation would be appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.

## Opus

Copyright 2001-2023 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin, Timothy B. Terriberry, CSIRO, Gregory Maxwell, Mark Borgerding, Erik de Castro Lopo, Mozilla, Amazon

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:

- Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
- Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation and/or other materials provided with the distribution.
- Neither the name of Internet Society, IETF or IETF Trust, nor the names of specific contributors, may be used to endorse or promote products derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## curl

Copyright (c) 1996 - 2026, Daniel Stenberg, <daniel@haxx.se>, and many contributors, see the THANKS file.

All rights reserved.

Permission to use, copy, modify, and distribute this software for any purpose with or without fee is hereby granted, provided that the above copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF THIRD PARTY RIGHTS. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of a copyright holder shall not be used in advertising or otherwise to promote the sale, use or other dealings in this Software without prior written authorization of the copyright holder.

## OpenSSL

Copyright (c) 1998-2026 The OpenSSL Project Authors. Copyright (c) 1995-1998 Eric A. Young, Tim J. Hudson. All rights reserved. Licensed under the Apache License, Version 2.0; its text is in [licenses/Apache-2.0.txt](licenses/Apache-2.0.txt).

## Other BSD- and MIT-licensed components

Jerasure: Copyright (c) 2013, James S. Plank and Kevin Greenan. GF-Complete: Copyright (c) 2013, James S. Plank, Ethan L. Miller, Kevin M. Greenan, Benjamin A. Arnold, John A. Burnum, Adam W. Disney, Allen C. McBride. MiniUPnPc: Copyright (c) 2005-2026, Thomas BERNARD. RNNoise: Copyright (c) 2017, Mozilla, Copyright (c) 2007-2017, Jean-Marc Valin, Copyright (c) 2005-2017, Xiph.Org Foundation, Copyright (c) 2003-2004, Mark Borgerding. libevent: Copyright (c) 2000-2007 Niels Provos, Copyright (c) 2007-2012 Niels Provos and Nick Mathewson. These are distributed under the 3-clause BSD licence, whose conditions and disclaimer are those reproduced in the Opus section above, with the respective copyright holders' names in place of the ones listed there.

json-c: Copyright (c) 2009-2012 Eric Haszlakiewicz, Copyright (c) 2004, 2005 Metaparadigm Pte Ltd. JSON for Modern C++: Copyright (c) 2013-2026 Niels Lohmann. These are distributed under the MIT licence, whose text is the one reproduced in the Dear ImGui section above.

nanopb: Copyright (c) 2011 Petteri Aimonen. Distributed under the zlib licence, whose text is the one reproduced in the SDL section above.

## The Linux AppImage

The AppImage additionally carries the shared libraries the Linux build uses, unchanged, as packaged by Ubuntu 24.04: FFmpeg and the codec libraries it is built with there, Opus, OpenSSL, json-c, MiniUPnPc, libevent and their own dependencies. The copyright and licence file of each of those packages is inside the AppImage under `usr/share/doc/<package>/copyright` (run the AppImage with `--appimage-extract` to read them), and their source code is available from Ubuntu's archive under the same package names.
