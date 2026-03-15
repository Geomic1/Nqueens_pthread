CC = gcc
OPT_CFLAGS = -O3 -flto -march=native -mtune=native -fomit-frame-pointer -std=c11 -Wall -Wextra -pedantic -pthread
BASE_CFLAGS = -O3 -std=c11 -Wall -Wextra -pedantic -pthread

OPT_TARGET = nqueens
OPT_SRC = nqueens_optimized.c
OPT_V4_TARGET = nqueens_optimized_v4
OPT_V4_SRC = nqueens_optimized_v4.c
OPT_V3_TARGET = nqueens_optimized_v3
OPT_V3_SRC = nqueens_optimized_v3.c
OPT_V2_TARGET = nqueens_optimized_v2
OPT_V2_SRC = nqueens_optimized_v2.c
OPT_V1_TARGET = nqueens_optimized_v1
OPT_V1_SRC = nqueens_optimized_v1.c
BASE_TARGET = nqueens_baseline
BASE_SRC = nqueens_baseline.c

all: $(OPT_TARGET)

$(OPT_TARGET): $(OPT_SRC)
	$(CC) $(OPT_CFLAGS) -o $(OPT_TARGET) $(OPT_SRC)

baseline: $(BASE_TARGET)

$(BASE_TARGET): $(BASE_SRC)
	$(CC) $(BASE_CFLAGS) -o $(BASE_TARGET) $(BASE_SRC)

optimized_v4: $(OPT_V4_TARGET)

$(OPT_V4_TARGET): $(OPT_V4_SRC)
	$(CC) $(OPT_CFLAGS) -o $(OPT_V4_TARGET) $(OPT_V4_SRC)

optimized_v3: $(OPT_V3_TARGET)

$(OPT_V3_TARGET): $(OPT_V3_SRC)
	$(CC) $(OPT_CFLAGS) -o $(OPT_V3_TARGET) $(OPT_V3_SRC)

optimized_v2: $(OPT_V2_TARGET)

$(OPT_V2_TARGET): $(OPT_V2_SRC)
	$(CC) $(OPT_CFLAGS) -o $(OPT_V2_TARGET) $(OPT_V2_SRC)

optimized_v1: $(OPT_V1_TARGET)

$(OPT_V1_TARGET): $(OPT_V1_SRC)
	$(CC) $(OPT_CFLAGS) -o $(OPT_V1_TARGET) $(OPT_V1_SRC)

clean:
	rm -f $(OPT_TARGET) $(BASE_TARGET) $(OPT_V1_TARGET) $(OPT_V2_TARGET) $(OPT_V3_TARGET) $(OPT_V4_TARGET)

.PHONY: all baseline optimized_v1 optimized_v2 optimized_v3 optimized_v4 clean
