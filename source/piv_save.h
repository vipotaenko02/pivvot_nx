/* piv_save.h -- keeps the save up to date while the game runs; see piv_save.c. */
#ifndef PIV_SAVE_H
#define PIV_SAVE_H

/* Call once per frame. Saves the game's PlayerPrefs every couple of seconds. */
void piv_save_tick(unsigned long long frame);

/* Save now: the engine's PlayerPrefs.Save() and the store's file. Called on
 * the way out. */
void piv_save_now(void);

#endif
