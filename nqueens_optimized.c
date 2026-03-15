#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define MAX_N 15
#define BASE_TASKS_PER_THREAD 128u
#define MIN_TASKS 128u
#define MAX_SPLIT_DEPTH 7u
#define SERIAL_CUTOFF_N 11

static uint32_t g_sort_mask;
static uint8_t g_popcount_table[1u << MAX_N];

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
    uint32_t reserved;
    uint64_t local_count;
    char pad[24];
} worker_ctx_t;

_Static_assert(sizeof(worker_ctx_t) == 64, "worker_ctx_t must remain cache-line sized");

static inline uint32_t lsb_u32(uint32_t x) {
    return x & (uint32_t)(-((int32_t)x));
}

static inline uint32_t popcount_u32(uint32_t x) {
    return g_popcount_table[x];
}

static void init_popcount_table(void) {
    g_popcount_table[0] = 0;
    for (uint32_t i = 1; i < (1u << MAX_N); ++i) {
        g_popcount_table[i] = (uint8_t)(g_popcount_table[i >> 1] + (uint8_t)(i & 1u));
    }
}

static inline uint32_t available_positions(uint32_t cols, uint32_t diag_left, uint32_t diag_right,
                                           uint32_t mask) {
    return mask & ~(cols | diag_left | diag_right);
}

static inline uint64_t solve_row(uint32_t cols, uint32_t diag_left, uint32_t diag_right,
                                 uint32_t mask, uint32_t rows_left) {
    if (rows_left == 0u) {
        return 1;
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
            uint32_t available2 = available_positions(cols1, diag_left1, diag_right1, mask);

            while (available2) {
                uint32_t bit2 = lsb_u32(available2);
                available2 ^= bit2;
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
        count += solve_row(cols | bit, (diag_left | bit) << 1, (diag_right | bit) >> 1, mask, rows_left - 1u);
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
        size_t new_capacity = arr->capacity ? arr->capacity * 2 : 128u;
        task_array_reserve(arr, new_capacity);
    }
    arr->data[arr->size++] = task;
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

static inline uint32_t task_available(const task_t *task, uint32_t mask) {
    return available_positions(task->cols, task->diag_left, task->diag_right, mask);
}

static inline uint32_t task_priority(const task_t *task, uint32_t mask) {
    uint32_t branch_count = popcount_u32(task_available(task, mask));
    return ((uint32_t)(MAX_N - task->row) << 8) | branch_count;
}

static size_t pick_expand_candidate(const task_array_t *tasks, uint32_t mask) {
    size_t best_index = SIZE_MAX;
    uint32_t best_priority = 0;

    for (size_t i = 0; i < tasks->size; ++i) {
        const task_t *task = &tasks->data[i];
        if (task->row >= MAX_SPLIT_DEPTH || task->cols == mask) {
            continue;
        }

        uint32_t available = task_available(task, mask);
        if ((available & (available - 1u)) == 0) {
            continue;
        }

        uint32_t priority = ((uint32_t)(MAX_N - task->row) << 8) | popcount_u32(available);
        if (best_index == SIZE_MAX || priority > best_priority) {
            best_index = i;
            best_priority = priority;
        }
    }

    return best_index;
}

static int compare_tasks_desc(const void *lhs, const void *rhs) {
    uint32_t mask = g_sort_mask;
    const task_t *a = (const task_t *)lhs;
    const task_t *b = (const task_t *)rhs;
    uint32_t pa = task_priority(a, mask);
    uint32_t pb = task_priority(b, mask);
    if (pa < pb) {
        return 1;
    }
    if (pa > pb) {
        return -1;
    }
    return 0;
}

static void sort_tasks(task_array_t *tasks, uint32_t mask) {
    g_sort_mask = mask;
    qsort(tasks->data, tasks->size, sizeof(tasks->data[0]), compare_tasks_desc);
}

static void expand_tasks(task_array_t *tasks, uint32_t mask, size_t target_task_count) {
    while (tasks->size < target_task_count) {
        size_t idx = pick_expand_candidate(tasks, mask);
        if (idx == SIZE_MAX) {
            break;
        }

        task_t parent = tasks->data[idx];
        tasks->data[idx] = tasks->data[tasks->size - 1];
        --tasks->size;

        uint32_t available = task_available(&parent, mask);
        while (available) {
            uint32_t bit = lsb_u32(available);
            available ^= bit;
            task_array_push(tasks, (task_t){
                                      .cols = parent.cols | bit,
                                      .diag_left = (parent.diag_left | bit) << 1,
                                      .diag_right = (parent.diag_right | bit) >> 1,
                                      .row = parent.row + 1,
                                      .multiplier = parent.multiplier,
                                  });
        }
    }

    sort_tasks(tasks, mask);
}

static inline uint64_t solve_task(const task_t *task, uint32_t mask) {
    uint32_t rows_left = popcount_u32(mask) - task->row;
    return (uint64_t)task->multiplier * solve_row(task->cols, task->diag_left, task->diag_right, mask, rows_left);
}

static inline uint32_t select_chunk_size(void) {
    return 2u;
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
            local += solve_task(&ctx->tasks[i], ctx->mask);
        }
    }

    ctx->local_count = local;
    return NULL;
}

static uint64_t solve_serial_tasks(const task_t *tasks, size_t task_count, uint32_t mask) {
    uint64_t total = 0;
    for (size_t i = 0; i < task_count; ++i) {
        total += solve_task(&tasks[i], mask);
    }
    return total;
}

static uint64_t solve_parallel(const task_t *tasks, size_t task_count, uint32_t mask, int num_threads, int n) {
    if (task_count == 0) {
        return 0;
    }

    if (num_threads <= 1 || task_count == 1 || n <= SERIAL_CUTOFF_N) {
        return solve_serial_tasks(tasks, task_count, mask);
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
    uint32_t chunk_size = select_chunk_size();

    int created = 0;
    for (int i = 0; i < num_threads; ++i) {
        ctxs[i].tasks = tasks;
        ctxs[i].task_count = (uint32_t)task_count;
        ctxs[i].mask = mask;
        ctxs[i].next_index = &next_index;
        ctxs[i].chunk_size = chunk_size;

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
    if (num_threads <= 1 || n <= SERIAL_CUTOFF_N) {
        return 0;
    }

    uint32_t per_thread = (n >= 15) ? BASE_TASKS_PER_THREAD : 64u;
    size_t target = (size_t)num_threads * per_thread;
    if (target < MIN_TASKS) {
        target = MIN_TASKS;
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
    if (target_task_count != 0) {
        expand_tasks(&tasks, mask, target_task_count);
    }

    uint64_t total = solve_parallel(tasks.data, tasks.size, mask, num_threads, n);
    printf("%" PRIu64 "\n", total);

    task_array_destroy(&tasks);
    return EXIT_SUCCESS;
}
