#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Print the heap that was left just before the scheduler started.
void startup_heap_log(void);

#ifdef __cplusplus
}
#endif
