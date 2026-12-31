/* Four threads load distinct schema messages at once. Each thread reads
 * its own copy of the bytes. A shared fault record or amplification
 * counter races here. */
#include <capnp-janet/capnp_dyn.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Loads each node as its own SchemaLoader::load call would, so every
 * node's check can be read. capnp_dyn_init fails on the first. */
int capnp_dyn_init_copy(capnp_dyn_t **out, const uint8_t *request, size_t len,
                        int copy_on);

static int fails;

static uint8_t *slurp(const char *path, size_t *n) {
  FILE *f = fopen(path, "rb");
  long sz;
  uint8_t *b;
  if (!f)
    return NULL;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return NULL;
  }
  sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return NULL;
  }
  rewind(f);
  b = (uint8_t *)malloc((size_t)sz);
  if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) {
    free(b);
    fclose(f);
    return NULL;
  }
  fclose(f);
  *n = (size_t)sz;
  return b;
}

struct job {
  char path[512];
  int loops;
  int rc;
};

static void *worker(void *arg) {
  struct job *job = arg;
  int i;
  for (i = 0; i < job->loops; i++) {
    size_t n = 0;
    uint8_t *b = slurp(job->path, &n);
    capnp_dyn_t *d = NULL;
    if (!b || capnp_dyn_init_copy(&d, b, n, 1) != 0) {
      job->rc = 1;
      capnp_dyn_free(d);
      free(b);
      return NULL;
    }
    capnp_dyn_free(d);
    free(b);
  }
  job->rc = 0;
  return NULL;
}

int main(int argc, char **argv) {
  static const char *names[] = {
      "ann-farvoid.bin",
      "brand-depth-32.bin",
      "kind-ann.bin",
      "super-c.bin",
  };
  struct job jobs[4];
  pthread_t th[4];
  const char *dir;
  int i;
  if (argc < 2) {
    fprintf(stderr, "usage: %s schema-parity-dir\n", argv[0]);
    return 2;
  }
  dir = argv[1];
  for (i = 0; i < 4; i++) {
    int n = snprintf(jobs[i].path, sizeof(jobs[i].path), "%s/%s", dir, names[i]);
    if (n < 0 || (size_t)n >= sizeof(jobs[i].path))
      return 2;
    jobs[i].loops = 20;
    jobs[i].rc = -1;
  }
  for (i = 0; i < 4; i++) {
    if (pthread_create(&th[i], NULL, worker, &jobs[i]) != 0) {
      fprintf(stderr, "thread %d failed to start\n", i);
      return 1;
    }
  }
  for (i = 0; i < 4; i++)
    pthread_join(th[i], NULL);
  for (i = 0; i < 4; i++) {
    if (jobs[i].rc != 0) {
      fprintf(stderr, "load failed: %s\n", jobs[i].path);
      fails++;
    }
  }
  if (fails) {
    fprintf(stderr, "schema race: %d failed\n", fails);
    return 1;
  }
  printf("schema race ok\n");
  return 0;
}
