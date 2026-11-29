/* piv_audio.h -- FMOD's Java output pump (piv_audio.c). */
#ifndef PIV_AUDIO_H
#define PIV_AUDIO_H

#include "jni.h"

int piv_audio_open(void);
void piv_audio_fmod_start(JObj *device);
void piv_audio_fmod_stop(void);
int piv_audio_fmod_running(void);

#endif /* PIV_AUDIO_H */
