# Translations

The openhouse apps (overlay, installer, dongle manager, updater) are translated with gettext `.po` files

## Adding a language

1. Make a folder named after the language code, for example `tr` or `pt-BR`, and copy every `.pot` into it as `.po` (`overlay.pot` becomes `tr/overlay.po`).
2. Fill in the header of each file:
   ```
   "Language: tr\n"
   "X-Language-Name: Türkçe\n"
   ```
   `X-Language-Name` is what the language picker shows.
3. Translate each `msgstr`. Leave a string empty to keep it as English
4. Keep the placeholders (`%s`, `%d`, `%%`) in the same order!
5. Open a pull request!

## Updating a language

`scripts/i18n-extract.py` updates the `.pot` files and adds the new texts to every `.po` file as empty. So make sure to run it after adding new text to the apps

If a Simplified Chinese or Japanese translation has new characters, you need to generate the fonts again by following the [Fusion Pixel subset instructions](../../third_party/fusion-pixel/README.md)

## For developers

- Put UI text in `TR("...")`. If the text has values in it, use `lh::i18n::Fmt(TR("Turn %s off?"), name)`
- Use `TRN("%d device", "%d devices", n)` for plurals
- Use `NOTR("...")` for text that stays in English (IDs and the Debug page). Logs stay in English too
- Run an app with `OPENHOUSE_LANGUAGE=qps` to see every translated text as `[[text]]`, so you can spot the missing ones
- Before opening a pull request, run `scripts/i18n-extract.py --check` to see if the templates are up to date and `scripts/i18n-wrap.py --check` to find text that can't be translated yet. CI only checks if the fonts have every character
