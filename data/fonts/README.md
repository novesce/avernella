# Bundled font

`GoogleSans.ttf` is a reduced copy of Google Sans, used for all UI text ([docs](../../docs/en/ui.md#the-ui-font)). It is licensed under the SIL Open Font License 1.1 ([OFL.txt](OFL.txt)), which names no Reserved Font Names. "Google" and "Google Sans" are trademarks of Google LLC. Avernella is not affiliated with or endorsed by Google.

## Source

| | |
| - | - |
| File | `GoogleSans[GRAD,opsz,wght].ttf`, Google Sans v14.000 |
| Repository | <https://github.com/google/fonts/tree/d4eb04601981780781306966afb88e876652bab4/ofl/googlesans> |
| Download | <https://raw.githubusercontent.com/google/fonts/d4eb04601981780781306966afb88e876652bab4/ofl/googlesans/GoogleSans%5BGRAD%2Copsz%2Cwght%5D.ttf> |
| Upstream | <https://github.com/googlefonts/googlesans> at `5c8f512c5fb42a7be099b951a7c097f96209c78e` (release v14.000) |
| SHA-256 of the download | `d0a87d835a944b8b40d0e82a5651bb59ab97b936a2aeed5946eb57e7b2a3a90a` (4,974,940 bytes) |
| SHA-256 of `OFL.txt` | `2b75ef20f13d83a7514aee452c4782c20cdc9ff2dee17600f44d37a06d4fb958` |
| SHA-256 of `GoogleSans.ttf` | `c874f8ce399f6027ec2449fde9764496374f4a334db4086c2fd3f8ae366ec78d` (273,272 bytes) |

## How it was reduced

With fontTools 4.68.0:

```sh
fonttools varLib.instancer 'GoogleSans[GRAD,opsz,wght].ttf' \
	GRAD=0 opsz=17 wght=400:700 -o instance.ttf
pyftsubset instance.ttf --output-file=GoogleSans.ttf \
	--layout-features='*' --name-IDs='*' --name-languages='*' \
	--notdef-outline \
	--unicodes='U+0000-024F,U+0250-02FF,U+0300-036F,U+1E00-1EFF,U+2000-206F,U+20A0-20CF,U+2100-214F,U+2190-21FF,U+2200-22FF,U+2C60-2C7F,U+A720-A7FF,U+FB00-FB06,U+FEFF,U+FFFD,U+0E00-0E7F'
```

- **Axes.** It keeps the weight axis from 400 to 700, every weight the UI asks for. Grade is fixed at 0 and optical size at 17, the small-text end of its 17–18 range.
- **Characters.** It keeps Latin, Latin Extended, Vietnamese, punctuation, currency, arrows, basic math and Thai. Other scripts (Cyrillic, Greek, Arabic, CJK, Hangul) and emoji come from the system's fonts through the fallback list in `UI_FONT_FAMILY` ([`src/ui_font.h`](../../src/ui_font.h)). Adding basic Cyrillic would cost about 100 KB, mostly kerning.

It stays a TrueType file. HarfBuzz, which Pango shapes with, cannot read WOFF2, and package formats compress it anyway (to about 86 KB with xz).
