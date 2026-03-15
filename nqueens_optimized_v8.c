#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_N 15
#ifndef NQ_BASE_TASKS_PER_THREAD
#define NQ_BASE_TASKS_PER_THREAD 128u
#endif
#ifndef NQ_MIN_TASKS
#define NQ_MIN_TASKS 128u
#endif
#ifndef NQ_MAX_SPLIT_DEPTH
#define NQ_MAX_SPLIT_DEPTH 7u
#endif
#ifndef NQ_SERIAL_CUTOFF_N
#define NQ_SERIAL_CUTOFF_N 11
#endif
#ifndef NQ_CHUNK_SIZE
#define NQ_CHUNK_SIZE 2u
#endif
#ifndef NQ_MANUAL_STACK_SWITCH
#define NQ_MANUAL_STACK_SWITCH 8u
#endif
#define NQ_PRIORITY_BUCKETS 256u
#define NQ_POPCOUNT_TABLE_SIZE (1u << MAX_N)

typedef struct {
    uint32_t cols;
    uint32_t diag_left;
    uint32_t diag_right;
    uint32_t row;
    uint32_t multiplier;
} task_t;

typedef struct {
    task_t *data;
    size_t size;
    size_t capacity;
} task_array_t;

typedef struct {
    const task_t *tasks;
    uint32_t task_count;
    uint32_t mask;
    atomic_uint *next_index;
    uint32_t chunk_size;
    uint32_t n;
    uint64_t local_count;
    char pad[24];
} worker_ctx_t;

_Static_assert(sizeof(worker_ctx_t) == 64, "worker_ctx_t must remain cache-line sized");

static uint8_t g_popcount15[NQ_POPCOUNT_TABLE_SIZE];

static inline uint32_t lsb_u32(uint32_t x) {
    return x & (uint32_t)(-((int32_t)x));
}

static inline uint32_t popcount_u32(uint32_t x) {
    return (uint32_t)g_popcount15[x & ((1u << MAX_N) - 1u)];
}

static inline uint32_t available_positions(uint32_t cols, uint32_t diag_left, uint32_t diag_right,
                                           uint32_t mask) {
    return mask & ~(cols | diag_left | diag_right);
}

static void init_popcount_table(void) {
    g_popcount15[0] = 0;
    for (uint32_t i = 1; i < NQ_POPCOUNT_TABLE_SIZE; ++i) {
        g_popcount15[i] = (uint8_t)(g_popcount15[i >> 1] + (i & 1u));
    }
}

static inline uint64_t solve_row_recursive_base(uint32_t cols, uint32_t diag_left, uint32_t diag_right,
                                                uint32_t mask, uint32_t rows_left) {
    if (rows_left == 0u) {
        return 1u;
    }

    uint32_t available = available_positions(cols, diag_left, diag_right, mask);
    if (rows_left == 1u) {
        return (uint64_t)popcount_u32(available);
    }

    if (rows_left == 2u) {
        uint64_t count = 0;
        while (available) {
            uint32_t bit = lsb_u32(available);
            available ^= bit;
            uint32_t next_cols = cols | bit;
            uint32_t next_diag_left = (diag_left | bit) << 1;
            uint32_t next_diag_right = (diag_right | bit) >> 1;
            count += (uint64_t)popcount_u32(available_positions(next_cols, next_diag_left, next_diag_right, mask));
        }
        return count;
    }

    if (rows_left == 3u) {
        uint64_t count = 0;
        while (available) {
            uint32_t bit1 = lsb_u32(available);
            available ^= bit1;

            uint32_t cols1 = cols | bit1;
            uint32_t diag_left1 = (diag_left | bit1) << 1;
            uint32_t diag_right1 = (diag_right | bit1) >> 1;
            uint32_t available1 = available_positions(cols1, diag_left1, diag_right1, mask);

            while (available1) {
                uint32_t bit2 = lsb_u32(available1);
                available1 ^= bit2;
                uint32_t cols2 = cols1 | bit2;
                uint32_t diag_left2 = (diag_left1 | bit2) << 1;
                uint32_t diag_right2 = (diag_right1 | bit2) >> 1;
                count += (uint64_t)popcount_u32(available_positions(cols2, diag_left2, diag_right2, mask));
            }
        }
        return count;
    }

    uint64_t count = 0;
    while (available) {
        uint32_t bit = lsb_u32(available);
        available ^= bit;
        count += solve_row_recursive_base(cols | bit, (diag_left | bit) << 1, (diag_right | bit) >> 1, mask, rows_left - 1u);
    }

    return count;
}

static inline uint64_t solve_row(uint32_t cols, uint32_t diag_left, uint32_t diag_right,
                                 uint32_t mask, uint32_t rows_left) {
    if (rows_left <= NQ_MANUAL_STACK_SWITCH) {
        return solve_row_recursive_base(cols, diag_left, diag_right, mask, rows_left);
    }

    uint32_t cols_stack[MAX_N + 1u];
    uint32_t diag_left_stack[MAX_N + 1u];
    uint32_t diag_right_stack[MAX_N + 1u];
    uint32_t avail_stack[MAX_N + 1u];
    uint32_t rows_left_stack[MAX_N + 1u];

    int sp = 0;
    cols_stack[0] = cols;
    diag_left_stack[0] = diag_left;
    diag_right_stack[0] = diag_right;
    rows_left_stack[0] = rows_left;
    avail_stack[0] = available_positions(cols, diag_left, diag_right, mask);

    uint64_t count = 0;

    while (sp >= 0) {
        uint32_t remaining = rows_left_stack[sp];
        if (remaining <= NQ_MANUAL_STACK_SWITCH) {
            count += solve_row_recursive_base(cols_stack[sp], diag_left_stack[sp], diag_right_stack[sp], mask, remaining);
            --sp;
            continue;
        }

        uint32_t available = avail_stack[sp];
        if (available == 0u) {
            --sp;
            continue;
        }

        uint32_t bit = lsb_u32(available);
        avail_stack[sp] = available ^ bit;

        uint32_t next_cols = cols_stack[sp] | bit;
        uint32_t next_diag_left = (diag_left_stack[sp] | bit) << 1;
        uint32_t next_diag_right = (diag_right_stack[sp] | bit) >> 1;
        uint32_t next_rows_left = remaining - 1u;

        if (next_rows_left <= NQ_MANUAL_STACK_SWITCH) {
            count += solve_row_recursive_base(next_cols, next_diag_left, next_diag_right, mask, next_rows_left);
            continue;
        }

        ++sp;
        cols_stack[sp] = next_cols;
        diag_left_stack[sp] = next_diag_left;
        diag_right_stack[sp] = next_diag_right;
        rows_left_stack[sp] = next_rows_left;
        avail_stack[sp] = available_positions(next_cols, next_diag_left, next_diag_right, mask);
    }

    return count;
}

static int parse_positive_int(const char *s, const char *name) {
    char *end = NULL;
    errno = 0;
    long value = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || value <= 0 || value > 1000000L) {
        fprintf(stderr, "Invalid %s: %s\n", name, s);
        exit(EXIT_FAILURE);
    }
    return (int)value;
}

static void task_array_init(task_array_t *arr) {
    arr->data = NULL;
    arr->size = 0;
    arr->capacity = 0;
}

static void task_array_destroy(task_array_t *arr) {
    free(arr->data);
    arr->data = NULL;
    arr->size = 0;
    arr->capacity = 0;
}

static void task_array_reserve(task_array_t *arr, size_t new_capacity) {
    if (new_capacity <= arr->capacity) {
        return;
    }

    task_t *new_data = realloc(arr->data, new_capacity * sizeof(*new_data));
    if (new_data == NULL) {
        fprintf(stderr, "Task allocation failed\n");
        exit(EXIT_FAILURE);
    }

    arr->data = new_data;
    arr->capacity = new_capacity;
}

static inline void task_array_push(task_array_t *arr, task_t task) {
    if (arr->size == arr->capacity) {
        size_t new_capacity = arr->capacity ? arr->capacity * 2u : 128u;
        task_array_reserve(arr, new_capacity);
    }
    arr->data[arr->size++] = task;
}

static inline uint32_t task_available(const task_t *task, uint32_t mask) {
    return available_positions(task->cols, task->diag_left, task->diag_right, mask);
}

static inline uint32_t task_branch_count(const task_t *task, uint32_t mask) {
    return popcount_u32(task_available(task, mask));
}

static inline uint32_t task_priority(const task_t *task, uint32_t mask) {
    uint32_t depth_score = (uint32_t)(MAX_N - task->row) & 0x0fu;
    uint32_t branch_score = task_branch_count(task, mask) & 0x0fu;
    return (depth_score << 4) | branch_score;
}

static void seed_root_tasks(task_array_t *tasks, int n, uint32_t mask) {
    const uint32_t half = (uint32_t)n / 2u;

    for (uint32_t col = 0; col < half; ++col) {
        uint32_t bit = 1u << col;
        task_array_push(tasks, (task_t){
                                  .cols = bit,
                                  .diag_left = bit << 1,
                                  .diag_right = bit >> 1,
                                  .row = 1,
                                  .multiplier = 2,
                              });
    }

    if ((n & 1) == 0 || n == 1) {
        if (n == 1) {
            task_array_push(tasks, (task_t){
                                      .cols = 1u,
                                      .diag_left = 2u,
                                      .diag_right = 0u,
                                      .row = 1,
                                      .multiplier = 1,
                                  });
        }
        return;
    }

    uint32_t center_bit = 1u << half;
    uint32_t cols = center_bit;
    uint32_t diag_left = center_bit << 1;
    uint32_t diag_right = center_bit >> 1;
    uint32_t available = available_positions(cols, diag_left, diag_right, mask);
    available &= center_bit - 1u;

    while (available) {
        uint32_t bit = lsb_u32(available);
        available ^= bit;
        task_array_push(tasks, (task_t){
                                  .cols = cols | bit,
                                  .diag_left = (diag_left | bit) << 1,
                                  .diag_right = (diag_right | bit) >> 1,
                                  .row = 2,
                                  .multiplier = 2,
                              });
    }
}

static size_t pick_expand_candidate(const task_array_t *tasks, uint32_t mask) {
    size_t best_index = SIZE_MAX;
    uint32_t best_priority = 0;

    for (size_t i = 0; i < tasks->size; ++i) {
        const task_t *task = &tasks->data[i];
        if (task->row >= NQ_MAX_SPLIT_DEPTH || task->cols == mask) {
            continue;
        }

        uint32_t available = task_available(task, mask);
        if ((available & (available - 1u)) == 0u) {
            continue;
        }

        uint32_t priority = task_priority(task, mask);
        if (best_index == SIZE_MAX || priority > best_priority) {
            best_index = i;
            best_priority = priority;
        }
    }

    return best_index;
}

static void sort_tasks(task_array_t *tasks, uint32_t mask) {
    if (tasks->size < 2u) {
        return;
    }

    size_t counts[NQ_PRIORITY_BUCKETS];
    size_t offsets[NQ_PRIORITY_BUCKETS];
    memset(counts, 0, sizeof(counts));

    for (size_t i = 0; i < tasks->size; ++i) {
        ++counts[task_priority(&tasks->data[i], mask)];
    }

    size_t cursor = 0;
    for (int prio = (int)NQ_PRIORITY_BUCKETS - 1; prio >= 0; --prio) {
        offsets[prio] = cursor;
        cursor += counts[prio];
    }

    task_t *tmp = malloc(tasks->size * sizeof(*tmp));
    if (tmp == NULL) {
        fprintf(stderr, "Task allocation failed\n");
        exit(EXIT_FAILURE);
    }

    for (size_t i = 0; i < tasks->size; ++i) {
        uint32_t prio = task_priority(&tasks->data[i], mask);
        tmp[offsets[prio]++] = tasks->data[i];
    }

    memcpy(tasks->data, tmp, tasks->size * sizeof(*tmp));
    free(tmp);
}

static void expand_tasks(task_array_t *tasks, uint32_t mask, size_t target_task_count) {
    while (tasks->size < target_task_count) {
        size_t idx = pick_expand_candidate(tasks, mask);
        if (idx == SIZE_MAX) {
            break;
        }

        task_t parent = tasks->data[idx];
        tasks->data[idx] = tasks->data[tasks->size - 1u];
        --tasks->size;

        uint32_t available = task_available(&parent, mask);
        while (available) {
            uint32_t bit = lsb_u32(available);
            available ^= bit;
            task_array_push(tasks, (task_t){
                                      .cols = parent.cols | bit,
                                      .diag_left = (parent.diag_left | bit) << 1,
                                      .diag_right = (parent.diag_right | bit) >> 1,
                                      .row = parent.row + 1u,
                                      .multiplier = parent.multiplier,
                                  });
        }
    }

    sort_tasks(tasks, mask);
}

static inline uint64_t solve_task(const task_t *task, uint32_t mask, uint32_t n) {
    return (uint64_t)task->multiplier * solve_row(task->cols, task->diag_left, task->diag_right, mask, n - task->row);
}

static void *worker_main(void *arg) {
    worker_ctx_t *ctx = (worker_ctx_t *)arg;
    uint64_t local = 0;

    for (;;) {
        uint32_t start = atomic_fetch_add_explicit(ctx->next_index, ctx->chunk_size, memory_order_relaxed);
        if (start >= ctx->task_count) {
            break;
        }

        uint32_t end = start + ctx->chunk_size;
        if (end > ctx->task_count) {
            end = ctx->task_count;
        }

        for (uint32_t i = start; i < end; ++i) {
            local += solve_task(&ctx->tasks[i], ctx->mask, ctx->n);
        }
    }

    ctx->local_count = local;
    return NULL;
}

static uint64_t solve_serial_tasks(const task_t *tasks, size_t task_count, uint32_t mask, uint32_t n) {
    uint64_t total = 0;
    for (size_t i = 0; i < task_count; ++i) {
        total += solve_task(&tasks[i], mask, n);
    }
    return total;
}

static uint64_t solve_parallel(const task_t *tasks, size_t task_count, uint32_t mask, int num_threads, int n) {
    if (task_count == 0u) {
        return 0u;
    }

    if (num_threads <= 1 || task_count == 1u || n <= NQ_SERIAL_CUTOFF_N) {
        return solve_serial_tasks(tasks, task_count, mask, (uint32_t)n);
    }

    if ((size_t)num_threads > task_count) {
        num_threads = (int)task_count;
    }

    pthread_t *threads = malloc((size_t)num_threads * sizeof(*threads));
    worker_ctx_t *ctxs = calloc((size_t)num_threads, sizeof(*ctxs));
    if (threads == NULL || ctxs == NULL) {
        fprintf(stderr, "Memory allocation failed\n");
        free(threads);
        free(ctxs);
        exit(EXIT_FAILURE);
    }

    atomic_uint next_index;
    atomic_init(&next_index, 0u);

    int created = 0;
    for (int i = 0; i < num_threads; ++i) {
        ctxs[i].tasks = tasks;
        ctxs[i].task_count = (uint32_t)task_count;
        ctxs[i].mask = mask;
        ctxs[i].next_index = &next_index;
        ctxs[i].chunk_size = NQ_CHUNK_SIZE;
        ctxs[i].n = (uint32_t)n;

        if (pthread_create(&threads[i], NULL, worker_main, &ctxs[i]) != 0) {
            fprintf(stderr, "pthread_create failed\n");
            for (int j = 0; j < created; ++j) {
                pthread_join(threads[j], NULL);
            }
            free(threads);
            free(ctxs);
            exit(EXIT_FAILURE);
        }
        ++created;
    }

    uint64_t total = 0;
    for (int i = 0; i < created; ++i) {
        if (pthread_join(threads[i], NULL) != 0) {
            fprintf(stderr, "pthread_join failed\n");
            free(threads);
            free(ctxs);
            exit(EXIT_FAILURE);
        }
        total += ctxs[i].local_count;
    }

    free(threads);
    free(ctxs);
    return total;
}

static size_t choose_target_task_count(int n, int num_threads) {
    if (num_threads <= 1 || n <= NQ_SERIAL_CUTOFF_N) {
        return 0u;
    }

    uint32_t per_thread = (n >= 15) ? NQ_BASE_TASKS_PER_THREAD : 64u;
    size_t target = (size_t)num_threads * per_thread;
    if (target < NQ_MIN_TASKS) {
        target = NQ_MIN_TASKS;
    }
    return target;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <N> <num_threads>\n", argv[0]);
        return EXIT_FAILURE;
    }

    int n = parse_positive_int(argv[1], "N");
    int num_threads = parse_positive_int(argv[2], "num_threads");

    if (n < 1 || n > MAX_N) {
        fprintf(stderr, "N must be in the range [1, %d]\n", MAX_N);
        return EXIT_FAILURE;
    }

    init_popcount_table();

    uint32_t mask = (1u << n) - 1u;
    task_array_t tasks;
    task_array_init(&tasks);

    seed_root_tasks(&tasks, n, mask);

    size_t target_task_count = choose_target_task_count(n, num_threads);
    if (target_task_count != 0u) {
        expand_tasks(&tasks, mask, target_task_count);
    }

    uint64_t total = solve_parallel(tasks.data, tasks.size, mask, num_threads, n);
    printf("%" PRIu64 "\n", total);

    task_array_destroy(&tasks);
    return EXIT_SUCCESS;
}
