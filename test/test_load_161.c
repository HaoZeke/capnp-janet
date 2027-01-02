/* Every request fixture loads as a whole the way 1.6.1 SchemaLoader::load
 * over all of its nodes does. load-161.tsv comes from
 * scripts/gen-load-161.sh: "ok", or "err" with the exception description
 * that capnp_dyn_init_ex must write. load-161-gaps.tsv lists the open
 * differences with this library's present result, "ok" when it loads the
 * request, so a gap that closes
 * or changes fails here until its line is removed. */
#include <capnp-janet/capnp_dyn.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *slurp(const char *path, size_t *n) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *b;
  if (!f)
    return NULL;
  if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0) {
    fclose(f);
    return NULL;
  }
  rewind(f);
  b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) {
    free(b);
    fclose(f);
    return NULL;
  }
  fclose(f);
  *n = (size_t)sz;
  return b;
}

static char gaps[16][2][1024];
static int ngaps;

static int gap_of(const char *file) {
  int i;
  for (i = 0; i < ngaps; i++)
    if (strcmp(gaps[i][0], file) == 0)
      return i;
  return -1;
}

static int check_gap(const char *file, int g, const uint8_t *b, size_t n) {
  char err[4096];
  capnp_dyn_t *d = NULL;
  int rc = capnp_dyn_init_ex(&d, b, n, err, sizeof err);
  capnp_dyn_free(d);
  if (strcmp(gaps[g][1], "ok") == 0 ? rc != CAPNP_OK || err[0]
                                     : rc != CAPNP_ERR_SCHEMA ||
                                           strcmp(err, gaps[g][1]) != 0) {
    fprintf(stderr, "FAIL %s: gap changed, rc %d: %s\n", file, rc, err);
    return 1;
  }
  printf("gap %s: %s\n", file, gaps[g][1]);
  return 0;
}

static int check(const char *dir, const char *file, const char *want,
                 const char *text) {
  char path[4096], err[4096];
  capnp_dyn_t *d = NULL;
  uint8_t *b;
  size_t n = 0;
  int rc, rc2;
  snprintf(path, sizeof path, "%s/%s", dir, file);
  b = slurp(path, &n);
  if (!b) {
    fprintf(stderr, "FAIL %s: unreadable\n", file);
    return 1;
  }
  if (gap_of(file) >= 0) {
    rc = check_gap(file, gap_of(file), b, n);
    free(b);
    return rc;
  }
  rc = capnp_dyn_init_ex(&d, b, n, err, sizeof err);
  if (strcmp(want, "ok") == 0) {
    capnp_dyn_free(d);
    d = NULL;
    rc2 = capnp_dyn_init(&d, b, n);
    capnp_dyn_free(d);
    free(b);
    if (rc != CAPNP_OK || rc2 != CAPNP_OK || err[0]) {
      fprintf(stderr, "FAIL %s: want ok, rc %d/%d: %s\n", file, rc, rc2, err);
      return 1;
    }
    return 0;
  }
  if (rc != CAPNP_ERR_SCHEMA || d != NULL) {
    capnp_dyn_free(d);
    free(b);
    fprintf(stderr, "FAIL %s: want CAPNP_ERR_SCHEMA, rc %d\n", file, rc);
    return 1;
  }
  rc2 = capnp_dyn_init(&d, b, n);
  free(b);
  if (rc2 != CAPNP_ERR_SCHEMA || d != NULL) {
    capnp_dyn_free(d);
    fprintf(stderr, "FAIL %s: capnp_dyn_init rc %d\n", file, rc2);
    return 1;
  }
  if (strcmp(err, text) != 0) {
    fprintf(stderr, "FAIL %s:\n  want %s\n  have %s\n", file, text, err);
    return 1;
  }
  return 0;
}

int main(int argc, char **argv) {
  char line[8192];
  FILE *f;
  int fails = 0, cases = 0;
  if (argc != 4) {
    fprintf(stderr, "usage: %s FIXTURE_DIR TSV GAPS\n", argv[0]);
    return 2;
  }
  f = fopen(argv[3], "r");
  if (!f) {
    fprintf(stderr, "cannot open %s\n", argv[3]);
    return 2;
  }
  while (ngaps < 16 && fgets(line, sizeof line, f)) {
    char *tab = strchr(line, '\t');
    size_t l = strlen(line);
    if (line[0] == '#' || !tab)
      continue;
    if (l && line[l - 1] == '\n')
      line[--l] = 0;
    *tab++ = 0;
    if (strlen(line) >= sizeof gaps[0][0] || strlen(tab) >= sizeof gaps[0][1])
      continue;
    memcpy(gaps[ngaps][0], line, strlen(line) + 1);
    memcpy(gaps[ngaps][1], tab, strlen(tab) + 1);
    ngaps++;
  }
  fclose(f);
  f = fopen(argv[2], "r");
  if (!f) {
    fprintf(stderr, "cannot open %s\n", argv[2]);
    return 2;
  }
  while (fgets(line, sizeof line, f)) {
    char *file = line, *want, *text;
    size_t l = strlen(line);
    if (l && line[l - 1] == '\n')
      line[--l] = 0;
    want = strchr(file, '\t');
    if (!want)
      continue;
    *want++ = 0;
    text = strchr(want, '\t');
    if (text)
      *text++ = 0;
    else
      text = "";
    fails += check(argv[1], file, want, text);
    cases++;
  }
  fclose(f);
  if (cases == 0) {
    fprintf(stderr, "FAIL no cases in %s\n", argv[2]);
    return 1;
  }
  printf("%d cases, %d failed\n", cases, fails);
  return fails != 0;
}
