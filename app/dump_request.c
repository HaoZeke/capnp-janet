/* Plugin that writes the CodeGeneratorRequest from stdin to request.bin. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
  size_t cap = 4096, n = 0;
  char *buf = (char *)malloc(cap);
  FILE *out;
  if (!buf)
    return 1;
  for (;;) {
    size_t got, want;
    if (n == cap) {
      char *nb = cap > SIZE_MAX / 2 ? NULL : (char *)realloc(buf, cap * 2);
      if (!nb) {
        free(buf);
        return 1;
      }
      buf = nb;
      cap *= 2;
    }
    want = cap - n;
    got = fread(buf + n, 1, want, stdin);
    n += got;
    if (got < want)
      break;
  }
  out = fopen("request.bin", "wb");
  if (!out || fwrite(buf, 1, n, out) != n) {
    if (out)
      fclose(out);
    free(buf);
    return 1;
  }
  fclose(out);
  free(buf);
  return 0;
}
