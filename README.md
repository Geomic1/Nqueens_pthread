Name:   Giorgos Papasideris <br>
AM:     csd5219

# Assignment 1

### Overall description
This program solves the **N-Queens** problem in parallel using **pthreads**.

Given:
- `N`: the size of the chessboard
- `T`: the number of threads

The program supports values up to **N = 15**.<br>
The program prints the total number of distinct N-Queens solutions as  a single integer on stdout.

### Compilation
The program was developed and tested on csd5219@ananke.csd.uoc.gr and is expected to work on the university machines.

``` bash 
make
```
This creates the executable ./nqueens 
#### Usage
```
./nqueens N THREADS
```
To remove it run: 
```
make clean
```

### Algorithm
The implementation is based on bitboard backtracking.<br>
Instead of storing the whole board explicitly, the program keeps only three bit masks:
- occupied columns
- occupied left diagonals
- occupied right diagonals
This makes conflict checking very fast, because legal moves are computed with bitwise operations.

### Main sequential optimizations

**1. Bitboard representation**<br>
The board state is represented with integer masks instead of a 2D array.<br>
This reduces memory usage and makes attack checks very cheap.

**2. Fast legal move generation**<br>
For each row, available positions are computed with bit operations from the current masks.

**3. Symmetry pruning**<br>
The solver uses symmetry to avoid exploring equivalent branches.
- First row mirror pruning
    - Only the left half of the first row is explored.
    - The result is multiplied accordingly. 
- Odd N center optimization
    - When the first queen is placed in the center column, the second row is also symmetry pruned carefully.<br>
These optimizations reduce the search space significantly, while still producing the correct count of distinct solutions.

**4. Hybrid DFS kernel**<br>
The deep search uses a hybrid recursive / manual stack DFS approach.<br>
The idea is:<br>
    - Keep the upper search levels simple.<br>
    - Optimize the deeper hot part of the search with a lighter manual stack style traversal. <br>
This reduces some recursion overhead in the most frequently executed part of the search.

**5. Leaf-level specialization**<br>
The final few rows are handled with specialized logic instead of full generic recursion, reducing overhead near the leaves of the search tree.

**6. Serial cutoff for small N**<br>
For smaller board sizes, parallel overhead can dominate the actual search time.<br>
Therefore, for small N the program uses a serial fast path.<br>
In this implementation, the cutoff is benchmark-driven and set at N <= 11.

### Parallelization strategy

**1. Prefix task generation**<br>
The search tree is not parallelized at every recursive call.<br>
Instead, the program first generates a set of partial search tasks near the top of the tree.<br>
Each task contains:<br>
    - current row<br>
    - current column mask<br>
    - current diagonal masks<br>
    - subtree multiplier

**2. Dynamic scheduling**<br>
The generated tasks are stored in a contiguous array.<br>
Threads dynamically take work from this array using a shared index.<br>
This is better than static assignment because different subtrees have very different sizes.

**3. Chunk-based task claiming**<br>
Each thread grabs tasks in small chunks instead of one by one.<br>
This reduces scheduling overhead while still keeping good load balance.

**4. Thread local counting**<br>
Each thread keeps its own solution counter.<br>
At the end, all local counters are summed once.<br>
This avoids expensive synchronization in the hot search path.

**5. False sharing avoidance**<br>
Per thread worker state is stored in a cache line sized structure.<br>
This reduces the chance that frequently updated thread local fields from different threads occupy the same cache line, which helps avoid false sharing.

### Summary of techniques used
##### General optimization techniques
    - bitboard backtracking
    - symmetry pruning
    - hybrid recursive/manual stack DFS
    - specialized handling for small remaining depth
    - optimized compiler flags
    - benchmark driven serial cutoff for small N

##### Parallel optimization techniques
    - pthread worker threads
    - prefix task decomposition near the root
    - dynamic scheduling
    - chunked work distribution
    - thread local counters
    - minimal synchronization in the hot path
    - cache line sized per thread worker state to reduce false sharing

### Notes
- The hardcoded values inside the code are the result of many cycles of:
    -> benchmarking sweeps for different values of N and numbers of threads 
    -> comparing results with previous versions
    -> fine tuning 
    -> benchmarking for validation. 
- The implementation is optimized for performance, especially for larger values of N (especially N > 11).
- Benchmarking showed that for smaller board sizes, thread creation and scheduling overhead can outweigh the benefit of parallel execution, so a serial cutoff was used for small N.
- The first run can sometimes be slower due to cold caches and startup overhead.
- I have validated the correctness of the results for all N up to N = 15
