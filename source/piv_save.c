/* piv_save.c -- keeps the save on the SD card while the game is running.
 *
 * Unity only writes PlayerPrefs when the game quits: everything the game sets
 * lives in the engine's memory until then, and a game closed from the Switch's
 * HOME menu gets no callback at all -- that is why the whole session was lost
 * (hardware 2026-11-24). The port therefore writes the values it reads out of
 * the engine to the SD card every couple of seconds, so a session cut short
 * from the HOME menu loses at most that much.
 *
 * Calling the engine's own PlayerPrefs.Save() from the frame loop was tried
 * first and does nothing here: it returns, but the engine never hands a single
 * value to the SharedPreferences layer afterwards (hardware log 2026-11-24:
 * puts and commits stop at start-up and the file is not touched again until
 * the game's own quit path). So the port reads the values out of the engine
 * itself instead: for every key in the save, it asks the managed
 * UnityEngine.PlayerPrefs.GetInt/GetFloat/GetString for the value the engine
 * holds right now, and writes the ones that differ to the SD card through
 * piv_prefs.c.
 *
 * Guard: if the engine answers nothing at all, or not one key agrees with the
 * save on disk, the engine's prefs are not readable from here and the file is
 * left exactly as it is rather than being overwritten with zeros. The game's
 * own save on quit still works in that case.
 *
 * All of this runs on the thread the engine runs managed code on (UnityMain),
 * the same thread its own PlayerPrefs code runs on.
 * MIT.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "piv_prefs.h"
#include "piv_save.h"
#include "so_util.h"
#include "util.h"

extern so_module mono_mod;

/* Frames between saves: 120 is about two seconds at 60 fps, so a force-quit
 * loses at most a couple of seconds of progress. The first one waits for the
 * first scene, so a slow load is not interrupted by a file write. */
#define SAVE_INTERVAL 120
#define SAVE_FIRST_FRAME 240

/* Room for one save's keys and values when reading them out of the engine. */
#define MAX_KEYS 256
#define KEY_LEN 128
#define VAL_LEN 192

typedef void (*fn_assembly_foreach)(void (*fn)(void *, void *), void *user);
typedef void *(*fn_assembly_get_image)(void *assembly);
typedef const char *(*fn_image_get_name)(void *image);
typedef void *(*fn_class_from_name)(void *image, const char *ns, const char *name);
typedef void *(*fn_method_from_name)(void *klass, const char *name, int nargs);
typedef void *(*fn_runtime_invoke)(void *method, void *obj, void **params, void **exc);
typedef void *(*fn_domain_get)(void);
typedef void *(*fn_string_new)(void *domain, const char *text);
typedef char *(*fn_string_to_utf8)(void *str);
typedef void *(*fn_object_unbox)(void *obj);
typedef void (*fn_free)(void *p);

static fn_assembly_get_image g_get_image;
static fn_image_get_name g_get_image_name;
static fn_runtime_invoke g_invoke;
static fn_string_new g_string_new;
static fn_string_to_utf8 g_to_utf8;
static fn_object_unbox g_unbox;
static fn_free g_free;
static void *g_domain;
static void *g_image;  /* UnityEngine.dll's image, once found */
static void *g_method; /* UnityEngine.PlayerPrefs::Save() */
static void *g_get_int;    /* PlayerPrefs::GetInt(string) */
static void *g_get_float;  /* PlayerPrefs::GetFloat(string) */
static void *g_get_string; /* PlayerPrefs::GetString(string) */

static int g_tried, g_ready;

/* mono_assembly_foreach callback: the first assembly whose image is
 * UnityEngine(\.dll) holds PlayerPrefs. */
static void image_cb(void *assembly, void *user) {
  (void)user;
  if (g_image)
    return;
  void *img = g_get_image(assembly);
  const char *name = img ? g_get_image_name(img) : NULL;
  if (name && !strncmp(name, "UnityEngine", 11))
    g_image = img;
}

/* Resolve the managed calls once. Returns 1 when PlayerPrefs can be read and
 * saved; leaves a retry for a later frame if the domain is not up yet. */
static int resolve(void) {
  if (g_ready)
    return 1;
  if (g_tried)
    return 0;
  g_tried = 1;

  fn_domain_get domain_get = (fn_domain_get)so_try_find_addr_rx(&mono_mod, "mono_domain_get");
  fn_assembly_foreach foreach =
      (fn_assembly_foreach)so_try_find_addr_rx(&mono_mod, "mono_assembly_foreach");
  g_get_image = (fn_assembly_get_image)so_try_find_addr_rx(&mono_mod, "mono_assembly_get_image");
  g_get_image_name = (fn_image_get_name)so_try_find_addr_rx(&mono_mod, "mono_image_get_name");
  fn_class_from_name class_from_name =
      (fn_class_from_name)so_try_find_addr_rx(&mono_mod, "mono_class_from_name");
  fn_method_from_name method_from_name =
      (fn_method_from_name)so_try_find_addr_rx(&mono_mod, "mono_class_get_method_from_name");
  g_invoke = (fn_runtime_invoke)so_try_find_addr_rx(&mono_mod, "mono_runtime_invoke");
  g_string_new = (fn_string_new)so_try_find_addr_rx(&mono_mod, "mono_string_new");
  g_to_utf8 = (fn_string_to_utf8)so_try_find_addr_rx(&mono_mod, "mono_string_to_utf8");
  g_unbox = (fn_object_unbox)so_try_find_addr_rx(&mono_mod, "mono_object_unbox");
  g_free = (fn_free)so_try_find_addr_rx(&mono_mod, "mono_free");

  if (!foreach || !g_get_image || !g_get_image_name || !class_from_name || !method_from_name ||
      !g_invoke || !g_string_new || !g_to_utf8 || !g_unbox) {
    debugPrintf("[save] Mono has no prefs calls; saving on quit only\n");
    return 0;
  }
  if (!domain_get || !(g_domain = domain_get())) { /* not in managed code yet */
    debugPrintf("[save] no Mono domain yet; will retry\n");
    g_tried = 0;
    return 0;
  }

  foreach(image_cb, NULL);
  if (!g_image) {
    debugPrintf("[save] UnityEngine.dll not loaded yet; will retry\n");
    g_tried = 0;
    return 0;
  }
  void *klass = class_from_name(g_image, "UnityEngine", "PlayerPrefs");
  g_method = klass ? method_from_name(klass, "Save", 0) : NULL;
  g_get_int = klass ? method_from_name(klass, "GetInt", 1) : NULL;
  g_get_float = klass ? method_from_name(klass, "GetFloat", 1) : NULL;
  g_get_string = klass ? method_from_name(klass, "GetString", 1) : NULL;
  if (!g_get_int || !g_get_float || !g_get_string) {
    debugPrintf("[save] PlayerPrefs getters not found; saving on quit only\n");
    return 0;
  }
  g_ready = 1;
  debugPrintf("[save] autosave on: engine values read every %d frames\n", SAVE_INTERVAL);
  return 1;
}

/* The value the engine holds for key right now, as text. Returns 0 when the
 * engine cannot be asked, 1 with out filled in otherwise. Booleans come back
 * as true/false like the file, floats with enough digits to round-trip. */
static int engine_get(const char *key, char type, char *out, size_t cap) {
  void *m = type == 's' ? g_get_string : type == 'f' ? g_get_float : g_get_int;
  if (!m || !g_domain)
    return 0;
  void *k = g_string_new(g_domain, key);
  if (!k)
    return 0;
  void *args[1] = {k};
  void *exc = NULL;
  void *r = g_invoke(m, NULL, args, &exc);
  if (exc)
    return 0;
  if (type == 's') {
    out[0] = 0;
    if (!r)
      return 1; /* Unity answers "" for a key that is not set */
    char *u = g_to_utf8(r);
    if (!u)
      return 0;
    snprintf(out, cap, "%s", u);
    if (g_free)
      g_free(u);
    return 1;
  }
  if (!r)
    return 0;
  if (type == 'f') {
    float f = *(float *)g_unbox(r);
    snprintf(out, cap, "%.9g", (double)f);
    return 1;
  }
  int v = *(int *)g_unbox(r);
  if (type == 'b')
    snprintf(out, cap, "%s", v ? "true" : "false");
  else
    snprintf(out, cap, "%d", v);
  return 1;
}

/* Ask the engine for every key of one store and write the ones that changed.
 * Nothing is overwritten unless the engine demonstrably has this save: at
 * least one value has to agree with the file on disk. */
static int sync_store(PivPrefs *p) {
  static char keys[MAX_KEYS][KEY_LEN];
  static char vals[MAX_KEYS][VAL_LEN];
  static char types[MAX_KEYS];
  static unsigned char got[MAX_KEYS];

  int n = piv_prefs_count(p);
  if (n <= 0 || n > MAX_KEYS)
    return 0;

  int answered = 0, agrees = 0;
  for (int i = 0; i < n; i++) {
    const char *k = NULL, *v = NULL;
    got[i] = 0;
    keys[i][0] = 0;
    if (!piv_prefs_entry(p, i, &k, &v, &types[i]) || !k)
      continue;
    snprintf(keys[i], sizeof keys[i], "%s", k);
    got[i] = (unsigned char)engine_get(keys[i], types[i], vals[i], sizeof vals[i]);
    if (!got[i])
      continue;
    answered++;
    if (v && !strcmp(v, vals[i]))
      agrees++;
  }

  if (!answered) {
    static int logged;
    if (!logged++)
      debugPrintf("[save] engine prefs unreadable; leaving %s as it is\n", piv_prefs_name(p));
    return 0;
  }
  if (!agrees) {
    static int logged;
    if (!logged++)
      debugPrintf("[save] engine prefs disagree with %s on every key; not overwriting\n",
                  piv_prefs_name(p));
    return 0;
  }

  int changed = 0;
  static int shown;
  for (int i = 0; i < n; i++) {
    if (!got[i])
      continue;
    if (!piv_prefs_update(p, types[i], keys[i], vals[i]))
      continue;
    changed++;
    if (shown < 12) {
      debugPrintf("[save] %s = %s\n", keys[i], vals[i]);
      shown++;
    }
  }
  return changed;
}

void piv_save_now(void) {
  if (resolve()) {
    void *exc = NULL;
    if (g_method)
      g_invoke(g_method, NULL, NULL, &exc); /* harmless, and completes a quit */
    int changed = 0;
    for (int i = 0; i < piv_prefs_store_count(); i++)
      changed += sync_store(piv_prefs_store_at(i));
    static int calls;
    if (calls < 3 || changed)
      debugPrintf("[save] sync #%d: %d value(s) written\n", calls + 1, changed);
    calls++;
  }
  piv_prefs_flush();
}

void piv_save_tick(unsigned long long frame) {
  if (frame < SAVE_FIRST_FRAME || frame % SAVE_INTERVAL)
    return;
  piv_save_now();
}
