#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void fail(const char *text) {
    fprintf(stderr, "%s\n", text);
    fflush(stderr);
    _Exit(EXIT_FAILURE);
}

static int lock_file;

int open_locks(int server) {
    lock_file = open("chat.lock", O_RDWR | (server ? O_CREAT : 0), 0600);
    return lock_file != -1;
}

void *map_memory(int server, size_t length) {
    int file = open("chat.map", O_RDWR | (server ? O_CREAT : 0), 0600);
    if (file == -1) return NULL;
    struct stat status;
    void *view = MAP_FAILED;
    if (fstat(file, &status) == 0 &&
        (status.st_size == (off_t)length ||
         (server && status.st_size == 0 && ftruncate(file, length) == 0))) {
        view = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    }
    close(file);
    return view == MAP_FAILED ? NULL : view;
}

int take(int byte, int wait) {
    struct flock range = {0};
    range.l_type = F_WRLCK;
    range.l_whence = SEEK_SET;
    range.l_start = byte;
    range.l_len = 1;
    int result;
    do {
        result = fcntl(lock_file, wait ? F_SETLKW : F_SETLK, &range);
    } while (result == -1 && errno == EINTR);
    if (result == 0) return 1;
    if (!wait && (errno == EACCES || errno == EAGAIN)) return 0;
    fail("Ошибка блокировки.");
    return 0;
}

void release(int byte) {
    struct flock range = {0};
    range.l_type = F_UNLCK;
    range.l_whence = SEEK_SET;
    range.l_start = byte;
    range.l_len = 1;
    if (fcntl(lock_file, F_SETLK, &range) == -1) fail("Ошибка снятия блокировки.");
}

void close_memory(void *view, size_t length) {
    munmap(view, length);
    close(lock_file);
}

void pause_chat(void) {
    struct timespec delay = {0, 50000000};
    nanosleep(&delay, NULL);
}

void setup_console(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
}

int64_t now_ms(void) {
    struct timespec time;
    if (clock_gettime(CLOCK_REALTIME, &time) != 0) fail("Ошибка системных часов.");
    return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

int sync_queue(FILE *file) {
    return fsync(fileno(file)) == 0;
}

int replace_queue(void) {
    return rename("messages.tmp", "messages.bin") == 0;
}
