#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Операции из memory.c. */
void fail(const char *text);
int open_locks(int server);
void *map_memory(int server, size_t length);
void close_memory(void *view, size_t length);
int take(int byte, int wait);
void release(int byte);
void pause_chat(void);
int64_t now_ms(void);
int sync_queue(FILE *file);
int replace_queue(void);

/* Формат chat.map одинаков для сервера и клиента. */
enum { CLIENTS = 12, MESSAGES = 256, LOGIN = 25, TEXT = 513, DELAY = 604800 };
enum { SERVER, DATA, FIRST_SLOT };
enum { EMPTY, CONNECTING, ONLINE, REJECTED };
enum { NO_COMMAND, SEND_NOW, SEND_LATER };
enum { NO_REPLY, SAVED, INVALID, FULL, WRITE_ERROR };
enum { WAITING = 1, READY };

typedef struct {
    uint64_t id;
    int64_t due;
    int state;
    char from[LOGIN], to[LOGIN], text[TEXT];
} Message;

typedef struct {
    int status;
    char login[LOGIN];
    int command, delay;
    char target[LOGIN], text[TEXT];
    int reply;
    uint64_t reply_id;
    int64_t reply_due;
    Message incoming;
    uint64_t ack;
} Slot;

typedef struct {
    uint32_t magic;
    uint64_t session;
    int ready;
    Slot slot[CLIENTS];
} Chat;

static const uint32_t chat_magic = 0x43485431;
static Chat *chat;

static int occupied(int byte) {
    if (!take(byte, 0)) return 1;
    release(byte);
    return 0;
}

static void open_chat(int server) {
    if (!open_locks(server)) {
        fail(server ? "Не удалось открыть chat.lock." : "Сначала запустите сервер в этой папке.");
    }
    take(DATA, 1);
    if (server && !take(SERVER, 0)) fail("Сервер уже запущен.");
    if (!server && !occupied(SERVER)) fail("Сервер недоступен.");
    chat = map_memory(server, sizeof(*chat));
    if (chat == NULL) fail("Не удалось отобразить chat.map.");
    /* DATA остаётся захваченным до конца начальной настройки. */
}

int valid_login(const char *name) {
    int i = 0;
    for (; i < LOGIN && name[i] != '\0'; i++) {
        char ch = name[i];
        if (!(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z') &&
            !(ch >= '0' && ch <= '9') && ch != '_' && ch != '-') return 0;
    }
    return i > 0 && i < LOGIN;
}

int valid_delay(long seconds) {
    return seconds >= 1 && seconds <= DELAY;
}

int valid_text(const char *text) {
    return text && text[0] && strlen(text) < TEXT;
}

/* Очередь и обработка запросов на сервере. */
typedef struct {
    uint64_t next_id;
    int count;
    Message message[MESSAGES];
} Queue;

static Queue queue;
static const char signature[] = "CHAT30-1";

static void load_queue(void) {
    FILE *file = fopen("messages.bin", "rb");
    if (file == NULL) {
        if (errno != ENOENT) fail("Не удалось открыть messages.bin.");
        queue.next_id = 1;
        return;
    }
    char mark[sizeof(signature)];
    int ok = fread(mark, sizeof(mark), 1, file) == 1 &&
             memcmp(mark, signature, sizeof(mark)) == 0 &&
             fread(&queue, sizeof(queue), 1, file) == 1 && fgetc(file) == EOF && !ferror(file);
    if (fclose(file) != 0 || !ok || queue.next_id == 0 ||
        queue.count < 0 || queue.count > MESSAGES) fail("Повреждён файл messages.bin.");
    uint64_t previous = 0;
    for (int i = 0; i < queue.count; i++) {
        Message *m = &queue.message[i];
        if (m->id <= previous || m->id >= queue.next_id || m->due < 0 ||
            (m->state != READY && m->state != WAITING) || !valid_login(m->from) ||
            !valid_login(m->to) || !m->text[0] || !memchr(m->text, '\0', TEXT)) {
            fail("Повреждён файл messages.bin.");
        }
        previous = m->id;
    }
}

static int save_queue(void) {
    FILE *file = fopen("messages.tmp", "wb");
    if (file == NULL) return 0;
    int ok = fwrite(signature, sizeof(signature), 1, file) == 1 &&
             fwrite(&queue, sizeof(queue), 1, file) == 1 && fflush(file) == 0;
    if (ok) ok = sync_queue(file);
    if (fclose(file) != 0) ok = 0;
    if (ok) ok = replace_queue();
    if (!ok) remove("messages.tmp");
    return ok;
}

static void login_client(Slot *slot) {
    slot->status = REJECTED;
    if (!valid_login(slot->login)) return;
    for (int i = 0; i < CLIENTS; i++) {
        Slot *other = &chat->slot[i];
        if (other->status == ONLINE && strcmp(other->login, slot->login) == 0) return;
    }
    slot->status = ONLINE;
    printf("LOGIN %s\n", slot->login);
}

static int accept_message(Slot *slot) {
    int later = slot->command == SEND_LATER;
    if ((!later && slot->command != SEND_NOW) || !valid_login(slot->target) ||
        !slot->text[0] || !memchr(slot->text, '\0', TEXT) ||
        (later && !valid_delay(slot->delay))) return INVALID;
    if (queue.count == MESSAGES || queue.next_id == UINT64_MAX) return FULL;

    Message *m = &queue.message[queue.count++];
    memset(m, 0, sizeof(*m));
    m->id = queue.next_id++;
    m->due = now_ms() + (later ? (int64_t)slot->delay * 1000 : 0);
    m->state = later ? WAITING : READY;
    strcpy(m->from, slot->login);
    strcpy(m->to, slot->target);
    strcpy(m->text, slot->text);
    if (!save_queue()) {
        queue.count--;
        queue.next_id--;
        memset(m, 0, sizeof(*m));
        return WRITE_ERROR;
    }
    slot->reply_id = m->id;
    slot->reply_due = m->due;
    printf("%s #%" PRIu64 " %s -> %s\n", later ? "SCHEDULED" : "READY", m->id, m->from, m->to);
    return SAVED;
}

static void finish_message(Slot *slot) {
    for (int i = 0; i < queue.count; i++) {
        Message *m = &queue.message[i];
        if (m->id != slot->ack || strcmp(m->to, slot->login) != 0) continue;
        queue.count--;
        for (int j = i; j < queue.count; j++) queue.message[j] = queue.message[j + 1];
        memset(&queue.message[queue.count], 0, sizeof(Message));
        if (!save_queue()) fail("Не удалось сохранить подтверждение доставки.");
        printf("DELIVERED #%" PRIu64 " to %s\n", slot->ack, slot->login);
        break;
    }
    slot->ack = 0;
    slot->incoming.id = 0;
}

static void activate_messages(void) {
    int64_t now = now_ms();
    int activated[MESSAGES];
    int count = 0;
    for (int i = 0; i < queue.count; i++) {
        Message *m = &queue.message[i];
        if (m->state == WAITING && m->due <= now) {
            m->state = READY;
            activated[count++] = i;
        }
    }
    if (count > 0 && !save_queue()) fail("Не удалось сохранить готовые сообщения.");
    for (int i = 0; i < count; i++) {
        Message *m = &queue.message[activated[i]];
        printf("READY #%" PRIu64 " %s -> %s\n", m->id, m->from, m->to);
    }
}

static void offer_message(Slot *slot) {
    if (slot->incoming.id != 0) return;
    for (int i = 0; i < queue.count; i++) {
        Message *m = &queue.message[i];
        if (m->state == READY && strcmp(m->to, slot->login) == 0) {
            slot->incoming = *m;
            return;
        }
    }
}

void serve(void) {
    take(DATA, 1);
    for (int i = 0; i < CLIENTS; i++) {
        Slot *slot = &chat->slot[i];
        if (slot->status != EMPTY && !occupied(FIRST_SLOT + i)) memset(slot, 0, sizeof(*slot));
    }
    for (int i = 0; i < CLIENTS; i++) {
        Slot *slot = &chat->slot[i];
        if (slot->status == CONNECTING) login_client(slot);
        if (slot->status == ONLINE && slot->ack != 0) finish_message(slot);
    }
    for (int i = 0; i < CLIENTS; i++) {
        Slot *slot = &chat->slot[i];
        if (slot->status == ONLINE && slot->command != NO_COMMAND) {
            slot->reply = accept_message(slot);
            slot->command = NO_COMMAND;
        }
    }
    activate_messages();
    for (int i = 0; i < CLIENTS; i++) {
        if (chat->slot[i].status == ONLINE) offer_message(&chat->slot[i]);
    }
    release(DATA);
}

void start_server(void) {
    open_chat(1);
    load_queue();
    uint64_t session = chat->magic == chat_magic ? chat->session + 1 : 1;
    memset(chat, 0, sizeof(*chat));
    chat->magic = chat_magic;
    chat->session = session;
    chat->ready = 1;
    release(DATA);
}

void close_server(void) {
    take(DATA, 1);
    chat->ready = 0;
    release(DATA);
    close_memory(chat, sizeof(*chat));
}

/* Действия клиента с его ячейкой. */
static int number;
static uint64_t session;
static Slot *my_slot;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

static int connected(void) {
    return chat->ready && chat->session == session && occupied(SERVER);
}

static void enter(void) {
    pthread_mutex_lock(&mutex);
    take(DATA, 1);
    if (!connected()) fail("Связь с сервером потеряна.");
}

static void leave(void) {
    release(DATA);
    pthread_mutex_unlock(&mutex);
}

void connect_client(const char *login) {
    open_chat(0);
    if (chat->magic != chat_magic || !chat->ready) fail("Сервер недоступен.");
    for (number = 0; number < CLIENTS; number++) {
        if (take(FIRST_SLOT + number, 0)) break;
    }
    if (number == CLIENTS) fail("Нет свободного места для подключения.");
    session = chat->session;
    my_slot = &chat->slot[number];
    memset(my_slot, 0, sizeof(*my_slot));
    strcpy(my_slot->login, login);
    my_slot->status = CONNECTING;
    release(DATA);

    int status;
    do {
        pause_chat();
        enter();
        status = my_slot->status;
        leave();
    } while (status == CONNECTING);
    if (status != ONLINE) fail("Логин уже занят или недопустим.");
    printf("Подключён как %s\n", login);
}

void receive_message(void) {
    enter();
    Message m = {0};
    if (my_slot->ack == 0) m = my_slot->incoming;
    leave();
    if (m.id != 0) {
        if (printf("Получено #%" PRIu64 " от %s: %s\n", m.id, m.from, m.text) < 0) {
            fail("Не удалось вывести сообщение.");
        }
        enter();
        my_slot->ack = m.id;
        leave();
    }
}

void send_message(const char *to, const char *text, int delay) {
    enter();
    strcpy(my_slot->target, to);
    strcpy(my_slot->text, text);
    my_slot->delay = delay;
    my_slot->reply = NO_REPLY;
    my_slot->command = delay ? SEND_LATER : SEND_NOW;
    leave();

    int reply;
    uint64_t id;
    int64_t due;
    do {
        pause_chat();
        enter();
        reply = my_slot->reply;
        id = my_slot->reply_id;
        due = my_slot->reply_due;
        leave();
    } while (reply == NO_REPLY);

    if (reply == SAVED && delay == 0) {
        printf("Принято сервером #%" PRIu64 "\n", id);
    } else if (reply == SAVED) {
        time_t seconds = (time_t)(due / 1000);
        struct tm *local = localtime(&seconds);
        char shown[32];
        if (local && strftime(shown, sizeof(shown), "%d.%m.%Y %H:%M:%S", local)) {
            printf("Запланировано #%" PRIu64 " на %s\n", id, shown);
        } else {
            printf("Запланировано #%" PRIu64 "\n", id);
        }
    } else if (reply == FULL) {
        puts("Очередь сообщений заполнена.");
    } else if (reply == WRITE_ERROR) {
        puts("Сервер не смог сохранить сообщение.");
    } else {
        puts("Сервер отклонил сообщение.");
    }
}

void disconnect(void) {
    for (;;) {
        take(DATA, 1);
        if (!connected()) {
            release(DATA);
            break;
        }
        if (my_slot->ack == 0) {
            memset(my_slot, 0, sizeof(*my_slot));
            release(FIRST_SLOT + number);
            release(DATA);
            break;
        }
        release(DATA);
        pause_chat();
    }
    close_memory(chat, sizeof(*chat));
}
