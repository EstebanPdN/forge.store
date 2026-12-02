// Download bench for forge.test builds (-DFT_RUN). Public builds compile the timers away.
#pragma once
enum { B_PERFORM, B_POLL, B_DELIVER_IN, B_DELIVER_OUT, B_AES, B_INFLATE, B_SHA, B_FWRITE, B_IDLE, B_UI, B_N };
#ifdef FT_RUN
#include <3ds/types.h>
extern volatile u64 bench_ticks[B_N];
extern volatile u32 bench_connects, bench_pieces, bench_requests;
extern volatile u64 bench_perform_max;  // longest single curl_multi_perform, ticks
u64 bench_tick(void);
#define BENCH_TIME(i, stmt) do { u64 bench_t0_ = bench_tick(); stmt; u64 bench_d_ = bench_tick() - bench_t0_; bench_ticks[i] += bench_d_; if (i == B_PERFORM && bench_d_ > bench_perform_max) bench_perform_max = bench_d_; } while (0)
#define BENCH_COUNT(stmt) do { stmt; } while (0)
void install_bench_start(void);
bool install_bench_done(void);
void install_bench_stop(void);
u64 install_bench_bytes(void);
const char *install_bench_result(void);
#else
#define BENCH_TIME(i, stmt) do { stmt; } while (0)
#define BENCH_COUNT(stmt) do { } while (0)
#endif
