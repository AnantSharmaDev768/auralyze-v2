# Third-Party Notices

`auralyze_core` and `auralyze_c` (`/core`) have **zero third-party dependencies** and compile solely against standard C++20 and compiler intrinsics.

The optional host applications, plugins, and test suites in `/hosts` and `/tests` incorporate or fetch the following third-party open-source dependencies:

## 1. GoogleTest (`v1.18.0` — `/tests`)
- **License:** BSD-3-Clause
- **Copyright:** `Copyright 2008, Google Inc. All rights reserved.`

## 2. GLFW (`3.4` — `/hosts/studio`)
- **License:** zlib/libpng License
- **Copyright:** `Copyright (c) 2002-2006 Marcus Geelnard`, `Copyright (c) 2006-2019 Camilla Löwy`

## 3. Dear ImGui (`master` — `/hosts/studio`)
- **License:** MIT License
- **Copyright:** `Copyright (c) 2014-2026 Omar Cornut`

## 4. miniaudio (`master` — `/hosts/studio`, `/hosts/bridge`)
- **License:** Public Domain (Unlicense) or MIT No Attribution (MIT-0)
- **Copyright:** David Reid (`mackron`)

## 5. dr_libs (`master` — `/hosts/cli`)
- **License:** Public Domain (Unlicense) or MIT No Attribution (MIT-0)
- **Copyright:** David Reid (`mackron`)

## 6. CLAP (`1.2.10` — `/hosts/clap`)
- **License:** MIT License
- **Copyright:** `Copyright (c) 2021 Alexandre BIQUE`

## 7. clap-wrapper (`v0.18.0` — `/hosts/clap`)
- **License:** MIT License
- **Copyright:** `Copyright (c) 2022 defiantnerd`
- **Bundled / Transitive Components:**
  - **WIL (Windows Implementation Libraries)** (Windows): MIT License — `Copyright (c) Microsoft Corporation. All rights reserved.`
  - **PreSonus Gain Reduction Extension:** Public Domain (PreSonus Software Ltd.)

## 8. Steinberg VST 3 SDK (`v3.8.0_build_66` — `/hosts/clap` via `clap-wrapper`)
- **License:** MIT License
- **Copyright:** `Copyright (c) 2025 Steinberg Media Technologies GmbH`
- **Trademark Notice:** VST is a trademark of Steinberg Media Technologies GmbH, registered in Europe and other countries. Use of the VST trademark or VST Compatible Logo is not required under the MIT License, but any display of the VST trademark or logo must comply with the *Steinberg VST Usage Guidelines*.
