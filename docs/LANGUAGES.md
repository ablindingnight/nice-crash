# Text languages from the player's disc (2026-12-14)

## What each disc has
| Disc | Text archives | HOME menu (`HomeButton2/`, `HomeButton3/`) |
|---|---|---|
| USA (REXE01) | usenglish | all languages |
| Europe (REXP01) | usenglish, french, german, italian, spanish, japanese | all languages |
| Japan (REXJ01) | usenglish, french, german, italian, spanish, japanese | all languages |

- Europe and Japan: the same resources in every archive; only `japanese.res` differs, in its two UI fonts and
  `lang.lng`. Neither has a `dutch.res`, though their `main.dol` names one.
- Every `lang.lng` there has 543 strings: all 523 keys the USA code asks for, plus 20 only the European code uses
  (name-chooser rows, European credits, plural forms). Lookup is by key, so order doesn't matter. The largest is
  30 KB; the game's buffer is 50,000 bytes.
- Each archive brings its own fonts (`uifnt`, `uifnt_o`, `bigtext`, `digits`, `digiface`). The USA code draws them
  unchanged: accented letters and Japanese are two-byte UTF-8 codes that index the font's glyph table.
- Units: the French, German, Italian, Spanish and Japanese archives carry a metric `units.val`; both English ones are
  imperial (the European game switches its English to `eunits.val`, which the USA code never loads).
- Sound: no language-specific voice or effect files (`racesnd.res` resources are identical on all three).

## How the port does it
- `patches/language.patch.txt`: wherever `locale.cpp` names the language archive, `port_language_res` swaps
  `usenglish.res` for the chosen one. `sdk/language.cpp` picks once per run; `SCGetLanguage` (HOME menu) agrees.
- `game.language`: `auto` (default: Windows' display language if the disc has it, else English), or
  `en fr de es it ja` (`lib/language.h`, shared with the launcher). A language the disc lacks gives English.

## Not ported
The European game also loads `locale_lyt.val`, `locale_stwk.val` and `esc_tweaks.val` from the language archive:
rules that nudge or shrink single text items in named layouts so longer words fit. The USA code has no reader for
them, so a few labels may sit a little off or run long.
