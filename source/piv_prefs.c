/* piv_prefs.c -- android.content.SharedPreferences, i.e. the save game.
 *
 * Unity's PlayerPrefs on Android ARE SharedPreferences (the file
 * "<package>.v2.playerprefs"), reached through JNI. So this store is the save
 * data, and it is written in Android's own on-disk format:
 *
 *   <root>/data/shared_prefs/<name>.xml
 *   <?xml version='1.0' encoding='utf-8' standalone='yes' ?>
 *   <map>
 *       <string name="key">value</string>
 *       <int name="key" value="1" />   <long .../>  <float .../>  <boolean .../>
 *   </map>
 *
 * which means a save copied off a phone (/data/data/<package>/shared_prefs/)
 * drops straight in, and the file is readable and editable by hand.
 *
 * Writes: every change an editor stages is applied to the store as it is
 * made, and piv_prefs_flush() (the frame loop, once a second) writes the
 * store, via a temporary file renamed over the old one, so a power cut never
 * leaves half a save. commit()/apply() also write at once.
 *
 * Why writes do not wait for the engine: Unity only commits PlayerPrefs when
 * the game quits (PlayerPrefs.Save() in its shutdown path), so a game closed
 * from the Switch's HOME menu -- which terminates the process with no
 * callback -- lost everything it had set that session (hardware
 * 2026-11-24). Applying each edit as it is made and flushing the file on a
 * timer keeps the progress the engine has already handed over.
 * MIT.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <sys/stat.h>
#include <unistd.h>

#include "piv_prefs.h"
#include "util.h"

const char *dcr_game_root(void);

#define MAX_STORES 8

typedef struct {
  char type;     /* 's' string, 'i' int, 'l' long, 'f' float, 'b' boolean */
  char *key;
  char *val;     /* textual value */
} Entry;

struct PivPrefs {
  char name[128];
  Entry *e;
  int n, cap;
  int dirty; /* changed since the last write to the SD card */
  Mutex lock;
};

static PivPrefs g_stores[MAX_STORES];
static int g_nstores;
static Mutex g_stores_lock;

/* ------------------------------------------------------------ helpers */
static char *xml_unescape(const char *s, size_t n) {
  char *out = malloc(n + 1), *o = out;
  for (size_t i = 0; i < n;) {
    if (s[i] == '&') {
      static const struct { const char *ent; char c; } ents[] = {
          {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
      int done = 0;
      for (unsigned k = 0; k < sizeof ents / sizeof ents[0]; k++) {
        size_t l = strlen(ents[k].ent);
        if (i + l <= n && !strncmp(s + i, ents[k].ent, l)) {
          *o++ = ents[k].c;
          i += l;
          done = 1;
          break;
        }
      }
      if (!done && i + 3 < n && s[i + 1] == '#') {
        char *end;
        long v = s[i + 2] == 'x' ? strtol(s + i + 3, &end, 16) : strtol(s + i + 2, &end, 10);
        if (*end == ';' && v > 0 && v < 0x80) {
          *o++ = (char)v;
          i = (size_t)(end - s) + 1;
          done = 1;
        }
      }
      if (!done)
        *o++ = s[i++];
    } else {
      *o++ = s[i++];
    }
  }
  *o = 0;
  return out;
}

static void xml_escape(FILE *f, const char *s) {
  for (; *s; s++) {
    switch (*s) {
    case '&': fputs("&amp;", f); break;
    case '<': fputs("&lt;", f); break;
    case '>': fputs("&gt;", f); break;
    case '"': fputs("&quot;", f); break;
    default: fputc(*s, f); break;
    }
  }
}

static void path_for(const PivPrefs *p, char *out, size_t cap, const char *suffix) {
  snprintf(out, cap, "%s/data/shared_prefs/%s.xml%s", dcr_game_root(), p->name, suffix);
}

static Entry *find(PivPrefs *p, const char *key) {
  for (int i = 0; i < p->n; i++)
    if (!strcmp(p->e[i].key, key))
      return &p->e[i];
  return NULL;
}

static void set_locked(PivPrefs *p, char type, const char *key, const char *val) {
  Entry *e = find(p, key);
  if (!e) {
    if (p->n == p->cap) {
      int cap = p->cap ? p->cap * 2 : 64;
      Entry *ne = realloc(p->e, (size_t)cap * sizeof *ne);
      if (!ne)
        return;
      p->e = ne;
      p->cap = cap;
    }
    e = &p->e[p->n++];
    e->key = strdup(key);
    e->val = NULL;
  }
  free(e->val);
  e->type = type;
  e->val = strdup(val ? val : "");
}

static void remove_locked(PivPrefs *p, const char *key) {
  Entry *e = find(p, key);
  if (!e)
    return;
  free(e->key);
  free(e->val);
  *e = p->e[--p->n];
}

/* Attribute value of name="..." inside one tag. */
static char *attr(const char *tag, size_t tlen, const char *name) {
  char pat[32];
  snprintf(pat, sizeof pat, "%s=\"", name);
  const char *a = tag;
  while ((a = strstr(a, pat)) && a < tag + tlen) {
    if (a == tag || a[-1] == ' ' || a[-1] == '\t' || a[-1] == '\n') {
      a += strlen(pat);
      const char *e = strchr(a, '"');
      if (!e || e > tag + tlen)
        return NULL;
      return xml_unescape(a, (size_t)(e - a));
    }
    a++;
  }
  return NULL;
}

static void load(PivPrefs *p) {
  char path[512];
  path_for(p, path, sizeof path, "");
  FILE *f = fopen(path, "rb");
  if (!f)
    return;
  fseek(f, 0, SEEK_END);
  long len = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *buf = malloc((size_t)len + 1);
  if (!buf || fread(buf, 1, (size_t)len, f) != (size_t)len) {
    free(buf);
    fclose(f);
    debugPrintf("[prefs] %s: read failed\n", path);
    return;
  }
  fclose(f);
  buf[len] = 0;

  static const struct { const char *tag; char type; } kinds[] = {
      {"<string ", 's'}, {"<int ", 'i'}, {"<long ", 'l'}, {"<float ", 'f'}, {"<boolean ", 'b'}};
  for (char *c = buf; (c = strchr(c, '<'));) {
    int k = -1;
    for (unsigned j = 0; j < sizeof kinds / sizeof kinds[0]; j++)
      if (!strncmp(c, kinds[j].tag, strlen(kinds[j].tag)))
        k = (int)j;
    char *gt = strchr(c, '>');
    if (!gt)
      break;
    if (k < 0) {
      c = gt + 1;
      continue;
    }
    size_t tlen = (size_t)(gt - c);
    char *key = attr(c, tlen, "name");
    if (key) {
      if (kinds[k].type == 's') {
        char *val = NULL;
        if (gt[-1] == '/') {
          val = strdup("");
        } else {
          char *close = strstr(gt + 1, "</string>");
          if (close) {
            val = xml_unescape(gt + 1, (size_t)(close - gt - 1));
            gt = close + 8;
          }
        }
        if (val)
          set_locked(p, 's', key, val);
        free(val);
      } else {
        char *val = attr(c, tlen, "value");
        if (val)
          set_locked(p, kinds[k].type, key, val);
        free(val);
      }
      free(key);
    }
    c = gt + 1;
  }
  free(buf);
  debugPrintf("[prefs] %s: %d entries loaded\n", p->name, p->n);
}

static int save_locked(PivPrefs *p) {
  char path[512], tmp[512];
  path_for(p, path, sizeof path, "");
  path_for(p, tmp, sizeof tmp, ".tmp");
  FILE *f = fopen(tmp, "wb");
  if (!f) {
    debugPrintf("[prefs] cannot write %s\n", tmp);
    return -1;
  }
  fputs("<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<map>\n", f);
  for (int i = 0; i < p->n; i++) {
    const Entry *e = &p->e[i];
    static const char *const names[] = {"int", "long", "float", "boolean"};
    const char *tn = e->type == 'i' ? names[0] : e->type == 'l' ? names[1]
                   : e->type == 'f' ? names[2] : e->type == 'b' ? names[3] : NULL;
    fputs("    <", f);
    fputs(tn ? tn : "string", f);
    fputs(" name=\"", f);
    xml_escape(f, e->key);
    if (tn) {
      fputs("\" value=\"", f);
      xml_escape(f, e->val);
      fputs("\" />\n", f);
    } else {
      fputs("\">", f);
      xml_escape(f, e->val);
      fputs("</string>\n", f);
    }
  }
  fputs("</map>\n", f);
  int ok = fflush(f) == 0 && !ferror(f);
  fclose(f);
  if (!ok) {
    unlink(tmp);
    debugPrintf("[prefs] write of %s failed; previous save kept\n", path);
    return -1;
  }
  unlink(path); /* fsdev's rename does not replace */
  if (rename(tmp, path) != 0) {
    debugPrintf("[prefs] rename %s -> %s failed\n", tmp, path);
    return -1;
  }
  fsdevCommitDevice("sdmc");
  p->dirty = 0;
  debugPrintf("[prefs] wrote %s (%d entries)\n", p->name, p->n);
  return 0;
}

/* Write every store the engine has changed. Cheap when nothing changed, so
 * the frame loop can call it on a timer. */
void piv_prefs_flush(void) {
  mutexLock(&g_stores_lock);
  for (int i = 0; i < g_nstores; i++) {
    PivPrefs *p = &g_stores[i];
    mutexLock(&p->lock);
    if (p->dirty && save_locked(p) == 0) {
      static int logged;
      if (!logged++)
        debugPrintf("[prefs] %s written on the fly (%d entries)\n", p->name, p->n);
    }
    mutexUnlock(&p->lock);
  }
  mutexUnlock(&g_stores_lock);
}

/* ------------------------------------------------------------- public */
PivPrefs *piv_prefs_open(const char *name) {
  mutexLock(&g_stores_lock);
  for (int i = 0; i < g_nstores; i++)
    if (!strcmp(g_stores[i].name, name)) {
      mutexUnlock(&g_stores_lock);
      return &g_stores[i];
    }
  if (g_nstores >= MAX_STORES) {
    mutexUnlock(&g_stores_lock);
    return &g_stores[0];
  }
  PivPrefs *p = &g_stores[g_nstores++];
  memset(p, 0, sizeof *p);
  snprintf(p->name, sizeof p->name, "%s", name && *name ? name : "default");
  for (char *c = p->name; *c; c++)
    if (*c == '/' || *c == '\\' || *c == ':')
      *c = '_';
  mutexInit(&p->lock);
  load(p);
  mutexUnlock(&g_stores_lock);
  return p;
}

char *piv_prefs_get(PivPrefs *p, const char *key, char *type_out) {
  mutexLock(&p->lock);
  Entry *e = find(p, key);
  char *v = e ? strdup(e->val) : NULL;
  if (type_out)
    *type_out = e ? e->type : 0;
  mutexUnlock(&p->lock);
  return v;
}

int piv_prefs_count(PivPrefs *p) { return p->n; }

int piv_prefs_store_count(void) { return g_nstores; }

PivPrefs *piv_prefs_store_at(int i) {
  return i >= 0 && i < g_nstores ? &g_stores[i] : NULL;
}

const char *piv_prefs_name(PivPrefs *p) { return p ? p->name : ""; }

/* The autosave sets a key from what the engine holds now; 1 if it differed. */
int piv_prefs_update(PivPrefs *p, char type, const char *key, const char *val) {
  if (!p || !key)
    return 0;
  int changed = 0;
  mutexLock(&p->lock);
  Entry *e = find(p, key);
  if (!e || e->type != type || !e->val || strcmp(e->val, val ? val : "")) {
    set_locked(p, type, key, val);
    p->dirty = 1;
    changed = 1;
  }
  mutexUnlock(&p->lock);
  return changed;
}

int piv_prefs_entry(PivPrefs *p, int i, const char **key, const char **val, char *type) {
  mutexLock(&p->lock);
  int ok = i >= 0 && i < p->n;
  if (ok) {
    if (key) *key = p->e[i].key;
    if (val) *val = p->e[i].val;
    if (type) *type = p->e[i].type;
  }
  mutexUnlock(&p->lock);
  return ok;
}

/* ----- editor: staged changes, applied together ----- */
struct PivPrefsEdit {
  PivPrefs *p;
  int clear;
  int n, cap;
  struct { char op; char type; char *key; char *val; } *ops; /* op: 's'et / 'r'emove */
};

PivPrefsEdit *piv_prefs_edit(PivPrefs *p) {
  PivPrefsEdit *e = calloc(1, sizeof *e);
  e->p = p;
  return e;
}

static void edit_push(PivPrefsEdit *e, char op, char type, const char *key, const char *val) {
  if (e->n == e->cap) {
    int cap = e->cap ? e->cap * 2 : 16;
    void *n = realloc(e->ops, (size_t)cap * sizeof *e->ops);
    if (!n)
      return;
    e->ops = n;
    e->cap = cap;
  }
  e->ops[e->n].op = op;
  e->ops[e->n].type = type;
  e->ops[e->n].key = strdup(key ? key : "");
  e->ops[e->n].val = val ? strdup(val) : NULL;
  e->n++;
}

/* An editor's change is applied to the store as it is made (and marked for the
 * next flush), not held until commit(): the engine only commits when it quits,
 * and a force-quit has to keep what the game had already set. The op is still
 * staged, so commit() re-applies it harmlessly. */
void piv_prefs_put(PivPrefsEdit *e, char type, const char *key, const char *val) {
  edit_push(e, 's', type, key, val);
  if (!e->p || !key)
    return;
  mutexLock(&e->p->lock);
  set_locked(e->p, type, key, val);
  e->p->dirty = 1;
  mutexUnlock(&e->p->lock);
}

void piv_prefs_remove(PivPrefsEdit *e, const char *key) {
  edit_push(e, 'r', 0, key, NULL);
  if (!e->p || !key)
    return;
  mutexLock(&e->p->lock);
  remove_locked(e->p, key);
  e->p->dirty = 1;
  mutexUnlock(&e->p->lock);
}

void piv_prefs_clear(PivPrefsEdit *e) {
  e->clear = 1;
  for (int i = 0; i < e->n; i++) {
    free(e->ops[i].key);
    free(e->ops[i].val);
  }
  e->n = 0;
  if (!e->p)
    return;
  mutexLock(&e->p->lock);
  for (int i = 0; i < e->p->n; i++) {
    free(e->p->e[i].key);
    free(e->p->e[i].val);
  }
  e->p->n = 0;
  e->p->dirty = 1;
  mutexUnlock(&e->p->lock);
}

int piv_prefs_commit(PivPrefsEdit *e) {
  PivPrefs *p = e->p;
  mutexLock(&p->lock);
  if (e->clear) {
    for (int i = 0; i < p->n; i++) {
      free(p->e[i].key);
      free(p->e[i].val);
    }
    p->n = 0;
  }
  for (int i = 0; i < e->n; i++) {
    if (e->ops[i].op == 's')
      set_locked(p, e->ops[i].type, e->ops[i].key, e->ops[i].val);
    else
      remove_locked(p, e->ops[i].key);
    free(e->ops[i].key);
    free(e->ops[i].val);
  }
  int had = e->n || e->clear || p->dirty;
  e->n = 0;
  e->clear = 0;
  int r = had ? save_locked(p) : 0;
  mutexUnlock(&p->lock);
  return r;
}

void piv_prefs_edit_free(PivPrefsEdit *e) {
  if (!e)
    return;
  for (int i = 0; i < e->n; i++) {
    free(e->ops[i].key);
    free(e->ops[i].val);
  }
  free(e->ops);
  free(e);
}
