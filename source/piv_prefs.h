/* piv_prefs.h -- SharedPreferences (Unity PlayerPrefs) store; see piv_prefs.c. */
#ifndef PIV_PREFS_H
#define PIV_PREFS_H

typedef struct PivPrefs PivPrefs;
typedef struct PivPrefsEdit PivPrefsEdit;

PivPrefs *piv_prefs_open(const char *name);
/* The stores opened so far, for the autosave: it asks the engine for every
 * key's current value and writes the ones that differ. */
int piv_prefs_store_count(void);
PivPrefs *piv_prefs_store_at(int i);
const char *piv_prefs_name(PivPrefs *p);
/* Set a key from outside the JNI editor (the autosave): 1 when the value
 * actually changed, so the caller can count what it saved. */
int piv_prefs_update(PivPrefs *p, char type, const char *key, const char *val);
/* Copy of the value text (free() it) and its type ('s','i','l','f','b'), or
 * NULL if absent. */
char *piv_prefs_get(PivPrefs *p, const char *key, char *type_out);
int piv_prefs_count(PivPrefs *p);
int piv_prefs_entry(PivPrefs *p, int i, const char **key, const char **val, char *type);

PivPrefsEdit *piv_prefs_edit(PivPrefs *p);
void piv_prefs_put(PivPrefsEdit *e, char type, const char *key, const char *val);
void piv_prefs_remove(PivPrefsEdit *e, const char *key);
void piv_prefs_clear(PivPrefsEdit *e);
int piv_prefs_commit(PivPrefsEdit *e);   /* apply + write to the SD card */
void piv_prefs_edit_free(PivPrefsEdit *e);

/* Write every store that has changed to the SD card. Called from the frame
 * loop and on the way out, so a force-quit from the HOME menu keeps the save
 * (the engine only commits its own PlayerPrefs when it quits): every change
 * an editor stages is applied to the store at once, and this writes it. */
void piv_prefs_flush(void);

#endif
