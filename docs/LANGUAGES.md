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

## Layout rules for longer words
The European game loads `locale_lyt.val`, `locale_stwk.val` and `esc_tweaks.val` from the language archive: rules
that nudge, size or remove single items of named layouts so longer words fit. The USA code has no reader for them.
- `locale_lyt.val` (menu layouts, `.lyt`): read by the port (`patches/locale-layout.patch.txt`, autolyt.cpp) for every
  language but English. Each layout's rules have a key, `name=<widget name>` or `text=<text before translation>`,
  and an action: `x+=10`, `y-=5`, `w+=25`, `h+=0`, `s*=.85` (size) or `delete`. Examples: German moves the volume
  sliders right so "Lautstärke Musik" no longer touches its arrow; Spanish widens the race music choice; Japanese
  takes the cup names off the Versus country list. Left out: `namenter.lyt`, whose rules widen the name keyboard for
  the European keyboard's longer rows (see below).
- The race briefing's "Sound Options" and "Continue" prompts have no rule; in Spanish they touched. The port draws
  the left one smaller when the two would touch (loading.cpp, same patch file); widths there must skip the text's
  leading 0x01 mark, which drawing skips but `CalculateTextWidth` counts.
- Not ported yet: `locale_stwk.val` (the race screens' `.val` layouts: HUD, pause menu, results, replay) and
  `esc_tweaks.val`. Their rules also move animation paths (`path-text=`, `path-name=`) and change `base_scale` and
  `font_size`.

## Name entry
Profile names can't have accented letters in any language. The European fonts have them (two-byte codes, as in
the rest of the text) and every European `lang.lng` carries its keyboard rows (`NameChooser:R0` to `R3`, with
letters such as ä, ñ, é), but the USA name keyboard (keyboard.cpp) has fixed rows and handles one byte per letter
when typing, deleting, counting and drawing. A port fix would read those rows and make the name keyboard work by
letter instead of by byte.

The USA disc's English font is different: it has 130 glyphs and no accented letters, so with USA data in English
an accented name can't be drawn at all. The text code also looks glyphs up without checking the font's glyph
count, so a fix that lets accented names in must guard that lookup (for example by drawing the plain letter).
