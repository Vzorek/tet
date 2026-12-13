# Font licences

`roboto_15.c` and `roboto_25.c` are the routing game's box firmware's fonts, LVGL bitmap fonts made by
[lv_font_conv](https://github.com/lvgl/lv_font_conv) (its options are at the top of each file). Each holds glyphs
from two font files:

- **`RobotoMonoNerdFont-Medium.ttf`**: [Roboto Mono](https://fonts.google.com/specimen/Roboto+Mono) Medium, patched
  by [Nerd Fonts](https://github.com/ryanoasis/nerd-fonts). Latin from 32 to 383 and a few icons:
  - Roboto Mono, by Christian Robertson for Google: Apache License 2.0.
  - The Nerd Fonts patcher: MIT License.
  - The icons from U+F001 to U+F304: [Font Awesome](https://fontawesome.com/), as Nerd Fonts carries it: the
    SIL Open Font License 1.1 for the font, CC BY 4.0 for the icons.
  - U+E690: Nerd Fonts' Seti-UI and custom icons: MIT License.
  - U+F006E and U+F17B1: [Material Design Icons](https://pictogrammers.com/library/mdi/) by Pictogrammers, as Nerd
    Fonts carries them: Apache License 2.0.
- **`material-icons.woff`**: Google's [Material Icons](https://github.com/google/material-design-icons), ten icons
  (U+E322, U+E8B8, U+EA0B, U+EA25, U+EA3A, U+EA4B, U+EB9B, U+EBBA, U+EC08, U+F049): Apache License 2.0.

The licence texts are beside this page, and go into the firmware's notices (`scripts/firmware.py`):

- [`LICENSE-Apache-2.0.txt`](LICENSE-Apache-2.0.txt): Roboto Mono, Material Design Icons, Material Icons.
- [`LICENSE-NerdFonts.txt`](LICENSE-NerdFonts.txt): the Nerd Fonts patcher and icons (MIT), and the SIL Open Font
  License 1.1 that its patched fonts carry.
- [`LICENSE-FontAwesome.txt`](LICENSE-FontAwesome.txt): Font Awesome Free, with the SIL Open Font License 1.1 for the font.
- [`LICENSE-MaterialDesignIcons.txt`](LICENSE-MaterialDesignIcons.txt): the Pictogrammers' terms for Material Design Icons.
- [`LICENSE-CC-BY-4.0.txt`](LICENSE-CC-BY-4.0.txt): Creative Commons Attribution 4.0, for Font Awesome's icons.
