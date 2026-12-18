#define _POSIX_C_SOURCE 200809L
#include "graphc/Runtime/NativeBinding.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
struct task {
  pthread_t worker;
  int result;
};
static void *run(void *arg) {
  struct task *task = arg;
  task->result = 42;
  return NULL;
}
static void join(void *arg) {
  struct task *task = arg;
  if (pthread_join(task->worker, NULL) || task->result != 42)
    abort();
  free(task);
}
static int invoke(GCNativeCall *call) {
  if (!strcmp(call->name, "test.spawn")) {
    struct task *t = calloc(1, sizeof *t);
    if (!t || pthread_create(&t->worker, NULL, run, t)) {
      free(t);
      return 1;
    }
    call->created = (GCNativeResource){t, join};
    return 0;
  }
  if (!strcmp(call->name, "test.work")) {
    if (!call->arguments[2])
      sleep(2);
    *call->result = 42;
    return 0;
  }
  return 1;
}
const GCNativeProvider graphc_native_probe = {GRAPHC_NATIVE_ABI, "probe", "1", invoke};
