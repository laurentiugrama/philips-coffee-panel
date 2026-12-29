# Panel asset generator

Regenerates `firmware/main/ui/assets/`, `firmware/main/ui/fonts/` and `firmware/main/ui/ui_tokens.h`.

    cd tools/assets && npm ci && node gen_assets.mjs [--preview /private/tmp/claude-501/assets.png]

Needs node, python3, curl and unzip. On first run the script downloads Inter 4.1 (OFL) into `.cache/`
(git-ignored), creates `.cache/venv` with `fonttools` + `opentype-feature-freezer`, freezes `tnum`
(tabular digits), then runs `lv_font_conv` 1.5.3 (bpp 4, no compression).

- `img_bg`: the `.screen` radial gradients of `mockup/mockup.html`, rendered with resvg, 8x8 Bayer-dithered to
  little-endian RGB565.
- `ic_*`: `icons/*.svg`, white, A8. The 96 px size uses stroke 1.8, the others 2.2 (as in the mockup).
- `fx_*`: white Gaussian glows, A8, peak alpha normalised to 255; set the final strength with the object opacity.
  The geometry of each one is documented in `assets.h`.
- Fonts: glyphs 0x20-0x7E, U+00B7, U+00D7, U+2014, U+2026, U+2192. Mockup size to font size: 8.5 -> 9,
  9.5 -> 10, 10.5 -> 11, 11.5 -> 12. Weight 250 (brewing clock) -> 300.
- `ui_tokens.h`: colours rounded to the nearest RGB565 value, alphas as `LV_OPA` values, radii.
