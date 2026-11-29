/* piv_config.h -- Pivvot's settings, from <game folder>/config.ini. */
#ifndef PIV_USER_CONFIG_H
#define PIV_USER_CONFIG_H

typedef struct {
  int res_w, res_h;   /* [display] resolution, resolved */
  int boost;          /* [performance] boost_cpu_when_loading */
  int controller_taps;/* [controls] controller_taps */
  int audio;          /* [audio] sound */
} PivConfig;

void dcr_config_load(void);
const PivConfig *piv_config(void);

#endif /* PIV_USER_CONFIG_H */
