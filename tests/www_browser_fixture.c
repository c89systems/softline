#define _POSIX_C_SOURCE 200809L
#include "www_mock.h"

#include "softline_demo_assets.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static volatile sig_atomic_t done;
static void stop(int signum) {
  (void)signum;
  done = 1;
}
int main(int argc, char **argv) {
  sl_www_config_t config;
  const char *animations = getenv("SOFTLINE_WEB_ANIMATIONS");
  sl_www_asset_t assets[1 + sizeof(demo_assets) / sizeof(demo_assets[0])];
  demo_www_t *www;
  FILE *file;
  unsigned char *bytes;
  long length;
  int failed = 0;
  if (argc != 2) {
    fprintf(stderr, "usage: %s tests/web-browser.html\n", argv[0]);
    return 2;
  }
  file = fopen(argv[1], "rb");
  if (!file)
    return 1;
  if (fseek(file, 0, SEEK_END) || (length = ftell(file)) < 0 ||
      length > 128 * 1024 || fseek(file, 0, SEEK_SET)) {
    fclose(file);
    return 1;
  }
  bytes = malloc((size_t)length);
  if (!bytes || fread(bytes, 1, (size_t)length, file) != (size_t)length) {
    free(bytes);
    fclose(file);
    return 1;
  }
  fclose(file);
  sl_www_config_init(&config);
  config.enabled = 1;
  config.animations = animations && !strcmp(animations, "1");
  assets[0].path = "/browser-check.html";
  assets[0].content_type = "text/html; charset=utf-8";
  assets[0].data = bytes;
  assets[0].length = (size_t)length;
  memcpy(assets + 1, demo_assets, sizeof(demo_assets));
  config.assets = assets;
  config.asset_count = sizeof(assets) / sizeof(assets[0]);
  www = demo_www_open(&config, 8082, NULL);
  if (!www) {
    perror("browser check listener");
    free(bytes);
    return 1;
  }
  printf("Browser checks: http://127.0.0.1:%u/browser-check.html\n",
         (unsigned int)demo_www_port(www));
  fflush(stdout);
  signal(SIGINT, stop);
  signal(SIGTERM, stop);
  signal(SIGPIPE, SIG_IGN);
  while (!done)
    if (demo_www_poll(www, 100)) {
      failed = 1;
      break;
    }
  demo_www_close(www);
  free(bytes);
  return failed;
}
