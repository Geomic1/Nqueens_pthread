CC = gcc
CFLAGS = -std=c11 -O3 -flto -fomit-frame-pointer -DNDEBUG -march=native -pthread -mtune=native
LDFLAGS = -flto -pthread

TARGET = nqueens
SRC = nqueens_optimized_v8.c

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET) $(LDFLAGS)

clean:
	rm -f $(TARGET)
