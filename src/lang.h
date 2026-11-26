/* lang.h - I18n / LanguageManager: the translation table of the selected language (lang/<code>.lang over en_us),
 * implemented in gui.c. Not GUI-specific: blocks, items, entities, commands and the server translate through it
 * too, so it has a header of its own rather than living in gui.h (which includes this one). */
#ifndef SC_LANG_H
#define SC_LANG_H

void i18n_load(const char *lang);                                        /* also re-reads on a resource reload */
int  i18n_is_unicode(void);                                               /* Locale.isUnicode */
const char *i18n(const char *key);                                        /* returns key if missing */
const char *i18n_fallback(const char *key);   /* I18n.translateToFallback: the default en_us string, NULL if missing */
const char *i18n_fmt(const char *key, ...);                               /* %s/%d/%1$s formats; static rotating buffer */
void i18n_put(const char *key, const char *value);                        /* mods.c: add or replace one entry */
int  i18n_has(const char *key);

#endif
