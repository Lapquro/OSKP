#include <signal.h>
#include <stdio.h>

void setup_console(void);
void start_server(void);
void serve(void);
void close_server(void);
void pause_chat(void);
void fail(const char *text);

static volatile sig_atomic_t stopped;

static void stop(int signal_number) {
    (void)signal_number;
    stopped = 1;
}

int main(void) {
    setup_console();
    if (signal(SIGINT, stop) == SIG_ERR || signal(SIGTERM, stop) == SIG_ERR) {
        fail("Не удалось настроить завершение сервера.");
    }
    start_server();
    puts("SERVER START");

    while (!stopped) {
        serve();
        pause_chat();
    }
    close_server();
    puts("SERVER STOP");
    return 0;
}
