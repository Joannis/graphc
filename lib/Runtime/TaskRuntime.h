#ifndef GRAPHC_TASK_RUNTIME_H
#define GRAPHC_TASK_RUNTIME_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { GC_TASK_SLOTS = 64, GC_TASK_ARGS = 8, GC_TASK_JOBS = 17, GC_TASK_WORKERS = 8 };
enum {
  GC_TASK_OK,
  GC_TASK_GUARD,
  GC_TASK_TIMEOUT,
  GC_TASK_CANCELLED,
  GC_TASK_ISOLATION,
  GC_TASK_INVALID,
  GC_TASK_SYSTEM
};
typedef void (*GCTaskCall)(const int64_t *, int64_t *);
typedef int (*GCTaskRestrict)(void);
typedef struct {
  unsigned source, offset, width;
} GCTaskInput;
typedef struct {
  GCTaskCall call;
  unsigned count, width, error_width;
  GCTaskInput args[GC_TASK_ARGS];
} GCTask;
typedef struct {
  unsigned workers, deadline_ms, input_width, output_width, channel_bytes, count;
  GCTask jobs[GC_TASK_JOBS];
} GCTaskPlan;
typedef struct {
  int64_t code;
  uint64_t high, low, site;
  int64_t result[GC_TASK_SLOTS];
} GCTaskOutcome;
typedef struct {
  unsigned started, peak, cancelled;
} GCTaskCounters;

// The coordinator is single-threaded. Only a child enters generated code.
int gc_task_install(void);
int gc_task_child(void);
void gc_task_guard(int64_t code, uint64_t high, uint64_t low, uint64_t site);
int gc_task_validate(const GCTaskPlan *plan);
int gc_task_run(const GCTaskPlan *plan, const int64_t *input, GCTaskRestrict restrict_child,
                GCTaskOutcome *out, GCTaskCounters *stats);

#ifdef __cplusplus
}
#endif
#endif
