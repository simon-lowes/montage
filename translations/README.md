# Montage in other languages

Each `montage_<language>.ts` file here is one translation of Montage's interface, built into Montage (Window ›
Language, applied at the next start). The files are Qt Linguist's format: open one in
[Qt Linguist](https://doc.qt.io/qt-6/linguist-translators.html), translate, and mark each text done (Ctrl+Enter) once
it reads well.

## The main words

`main-words.csv` holds the words seen most, about 3,900 texts of the menus, panels, workspaces, tools, transport,
track headers, mixer, Inspector, Start window, Simple mode, common buttons, effects and transitions, in every language
here, as film and television crews say them. They go into the `.ts` files before Opus-MT drafts the rest:

```sh
montage-cli apply-main-words translations/main-words.csv translations/*.ts          # (--check: only say what differs)
```

**An AI wrote this table. No speaker of these languages has checked it**, so its texts stay unfinished like the
drafts, and corrections are very welcome. To correct a word, change it in the table and run the command: every place
that shows it changes together. A text marked done in the `.ts` file is a speaker's, and wins over the table; the
command lists it where the two differ.

A row is a text in **English** exactly as in the source, and its translation under each language. **Context** is empty
when the row is for that text wherever it stands; a row that names a context (`montage::MixerPanel`) is for that place
only, where the word means something else there. **Place** says where it is seen, for the reader. The `&` of a menu
entry stays on a letter no other entry of the same menu uses (Chinese and Arabic: `(&O)` after the text). An empty
cell leaves the text to the drafts, and a plural (`%n`) cannot be in the table. Keep the file UTF-8 with commas.

Tests hold every `.ts` file to the table, every row to a text the interface still has, and every menu's `&` letters to
no more clashes than in English. When a text in the source changes, change its row as well.

## Machine drafts

Texts no translator has looked at yet may hold a first draft from Opus-MT, made on a computer with
`scripts/draft-translations.sh` (every language: the files brought up to date with the source, the main words put in,
then the rest drafted) or `montage-cli draft-interface translations/montage_<language>.ts` (one). A draft is shown in
Montage, but stays **unfinished** in Qt Linguist until a speaker of the language checks it and marks it done; Window ›
Language says how much of each language is checked. Opus-MT learned from mixed sources, so its drafts often use the
wrong word for an editing term (a "clip", a "cut", a "track") in the longer texts the table of main words has not:
check those first. Rich text is drafted a run of words at a time with its tags kept; a plural's draft is the same in
each of the language's forms, so put each form right. Montage only picks a language from the system's own when at
least half of it is checked; drafts otherwise appear only when chosen in Window › Language.

`montage-cli check-interface translations/*.ts` makes Qt Linguist's own checks of every translated text (an
accelerator, the whitespace around the text, its ending punctuation, its place markers) and fails while one fails;
`--fix` puts the drafts right where that can be done mechanically and takes out those it cannot (the text is then in
English until translated). A test runs the checks on every file here.

It also holds each text to two rules of Montage's own, which a draft, a correction and a row of the table have to
keep as well. A name stays as it is in every language: Montage itself, and formats, standards and quantities such as
HDR, IMF or LUT, which drafts had turned into "human development report" and "monetary fund". And some words are never
said: for each language there is a short list of words a machine draft chose that insult people or are absurd here,
each with the English it was chosen for (`neverSaid` in `src/media/InterfaceDrafts.cpp`; German "der Farbige" for the
colourist). Add to it when you find another.

## Review by a speaker

Without Qt Linguist, a review sheet works in any spreadsheet:

```sh
montage-cli interface-review translations/montage_<language>.ts -o review.csv      # the unfinished texts (--all: every one)
montage-cli apply-interface-review translations/montage_<language>.ts review.csv
```

Each row is a text (a plural: a row for each form) with its draft. Write a better translation under **Correction**,
`yes` under **Approved** for a draft that reads well as it is (`no` takes the draft out), and anything for the next
translator under **Note**; leave the other columns as they are. A text whose every form is corrected or approved is
marked done, and a note becomes its translator comment in Qt Linguist. A correction that loses a placeholder or ends
with other punctuation than the source is not applied: the command lists it, with the reason, and fails. The
whitespace around a text and its accelerator are put back if the spreadsheet or the reviewer left them off (Chinese
and Arabic: `(&O)` after the text). An apostrophe before a text that starts like a formula (`'-6 dB`) keeps the
spreadsheet from working it out; it is not part of the text.

## Keep as they are

- Placeholders: `%1`, `%L1` (a number in the reader's own format), `%n` (a count: give each plural form).
- The `&` before a letter marks the key for Alt+letter; keep one in each menu entry, on a letter of the translation.
- The name Montage.
- Keyboard shortcuts after a tab, file format names (ProRes, EXR, IMF), timecodes, and the names of the agent link's
  tools and parameters (`montage_…`), which are not translated.

## Adding a language

```sh
lupdate -locations none -no-obsolete src -target-language <language> -ts translations/montage_<language>.ts
```

Give it a column in `main-words.csv` too, named as in the file's name (its cells may stay empty).

Then `cmake --build build --target montage_lupdate` brings every file here up to date as the source changes. Montage
needs Qt's lrelease (Qt Linguist tools) to build them in; without it, Montage is in English.

The texts under **Engine** are the names the engine gives the interface: effects and their settings, ready-made
titles, colour spaces, export presets. `montage-cli interface-texts -o src/app/EngineTexts.cpp` lists them for lupdate
when they change (a test says when the list is out of date).

## Checking with the test language

Window › Language › Test Language shows every translated text accented, about 40 % longer and between ⟦ and ⟧. Text
without the marks did not go through `tr()`, and text cut short has too little room for a longer language.
