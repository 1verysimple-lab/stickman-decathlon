# Anthem MIDIs

These files come from **"National anthems of the world"** by Maicarons
(https://github.com/Maicarons/openttd-national-anthem-1 to -6), licensed under
**CC BY 4.0** (https://creativecommons.org/licenses/by/4.0/, see LICENSE.txt).

Changes: at build time, `tools/midi2tune.py` reduces each file to a melody line
(top voice) and a bass line (bottom voice), moves them to fixed octaves, cuts
them to about the first 34 seconds, and stores them as note tables that the
game plays as two-voice chiptune. The credit is also shown in the game's
Settings screen.

To add a country: drop its `xx.mid` here, add `xx` to `ANTHEM_CODES` in
`main/CMakeLists.txt`, and add the country plus its flag in `main/countries.c`.
