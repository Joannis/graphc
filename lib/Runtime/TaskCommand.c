// The same frame parser and result validator as ordinary commands.
static int gc_report_tasks;

void graphc_task_entry(const int64_t *input, int64_t *output) {
  GCTaskOutcome value;
  GCTaskCounters stats = {0};
  int code =
      gc_task_install() ? gc_task_run(&gc_plan, input, NULL, &value, &stats) : GC_TASK_SYSTEM;
  if (gc_report_tasks &&
      gc_report(
          0,
          "{\"task_group\":{\"started\":%u,\"peak\":%u,\"cancelled\":%u,\"skipped\":%u}}\n",
          stats.started, stats.peak, stats.cancelled, gc_plan.count - stats.started) &&
      code == GC_TASK_OK)
    exit(3);
  switch (code) {
  case GC_TASK_OK:
    memcpy(output, value.result, gc_plan.output_width * sizeof(int64_t));
    return;
  case GC_TASK_GUARD:
    graphc_fail(value.code, value.high, value.low, value.site);
  case GC_TASK_TIMEOUT:
    exit(gc_report(124, "{\"error\":\"timeout\"}\n"));
  case GC_TASK_CANCELLED:
    exit(gc_report(130, "{\"error\":\"cancelled\"}\n"));
  default:
    exit(gc_report(3, "{\"error\":\"task_group\"}\n"));
  }
}
