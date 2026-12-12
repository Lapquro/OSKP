#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void setup_console(void);
void pause_chat(void);
void fail(const char *text);
int valid_login(const char *name);
int valid_delay(long seconds);
int valid_text(const char *text);
void connect_client(const char *login);
void send_message(const char *to, const char *text, int delay);
void receive_message(void);
void disconnect(void);

static pthread_mutex_t stop_mutex = PTHREAD_MUTEX_INITIALIZER;
static int stopped;

static void *receive(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&stop_mutex);
        int should_stop = stopped;
        pthread_mutex_unlock(&stop_mutex);
        if (should_stop) break;

        receive_message();
        pause_chat();
    }
    return NULL;
}

static int read_line(char *line, int capacity) {
    if (fgets(line, capacity, stdin) == NULL) {
        if (ferror(stdin)) fail("Ошибка чтения ввода.");
        return 0;
    }
    size_t end = strcspn(line, "\r\n");
    if (line[end] == '\0' && !feof(stdin)) {
        int ch;
        do { ch = getchar(); } while (ch != '\n' && ch != EOF);
        if (ferror(stdin)) fail("Ошибка чтения ввода.");
        puts("Команда слишком длинная.");
        return -1;
    }
    line[end] = '\0';
    return 1;
}

static void help(void) {
    puts("send ЛОГИН ТЕКСТ\nlater СЕКУНДЫ ЛОГИН ТЕКСТ\n"
         "@me вместо логина означает отправку себе.\nhelp — команды, quit — выход.");
}

static void commands(const char *login) {
    char line[640];
    int result;
    while ((result = read_line(line, sizeof(line))) != 0) {
        if (result < 0) continue;
        const char *command = strtok(line, " \t");
        if (!command) continue;
        if (strcmp(command, "quit") == 0) return;
        if (strcmp(command, "help") == 0) { help(); continue; }

        long delay = 0;
        if (strcmp(command, "later") == 0) {
            const char *word = strtok(NULL, " \t");
            char *end;
            errno = 0;
            if (word) delay = strtol(word, &end, 10);
            if (!word || errno || *end != '\0' || !valid_delay(delay)) {
                puts("Введите задержку от 1 до 604800 секунд.");
                continue;
            }
        } else if (strcmp(command, "send") != 0) {
            puts("Неизвестная команда. Список команд: help");
            continue;
        }

        const char *to = strtok(NULL, " \t");
        const char *text = strtok(NULL, "");
        if (to && strcmp(to, "@me") == 0) to = login;
        if (text) text += strspn(text, " \t");
        if (!to || !valid_login(to) || !valid_text(text)) {
            puts("Нужны допустимый логин и текст длиной от 1 до 512 байт.");
            continue;
        }
        send_message(to, text, (int)delay);
    }
}

int main(int argc, char **argv) {
    setup_console();
    char input[64];
    const char *login;
    if (argc == 1) {
        printf("Логин: ");
        fflush(stdout);
        if (read_line(input, sizeof(input)) != 1) return EXIT_FAILURE;
        login = input;
    } else if (argc == 2) {
        login = argv[1];
    } else {
        fail("Запуск: client [логин]");
    }
    if (!valid_login(login)) fail("Логин: 1–24 латинские буквы, цифры, _ или -.");
    connect_client(login);
    help();
    pthread_t thread;
    if (pthread_create(&thread, NULL, receive, NULL) != 0) fail("Ошибка запуска потока приёма.");
    commands(login);
    pthread_mutex_lock(&stop_mutex);
    stopped = 1;
    pthread_mutex_unlock(&stop_mutex);
    if (pthread_join(thread, NULL) != 0) fail("Ошибка завершения потока приёма.");
    disconnect();
    return 0;
}
