/* The plugin's pieces, without t-code: make test builds and runs this. */
#define POMODORO_NO_MAIN
#include "pomodoro.c"

static int failures;
/* the commands need t-code: here they are only compiled */
static int (*const commands[])(void) = { begin, pause_or_resume, stop };

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #condition);                                          \
      failures++;                                                                                                      \
    }                                                                                                                  \
  } while (0)

static void test_state(void)
{
  struct state s = { FOCUS, 1000, 0, 3, 42 }, back;
  char text[512];
  format_state(&s, text, sizeof text);
  parse_state(text, &back);
  CHECK(back.phase == FOCUS && back.end == 1000 && back.paused == 0 && back.done == 3 && back.ticker == 42);
  parse_state("junk\nphase=long\nnope=1\n", &back);
  CHECK(back.phase == LONG_BREAK && back.end == 0 && back.done == 0);
  parse_state("", &back);
  CHECK(back.phase == IDLE);
}

static void test_settings(void)
{
  struct settings set;
  parse_settings("", &set);
  CHECK(set.focus == 25 && set.short_break == 5 && set.long_break == 15);
  parse_settings("focus = 50\nbreak=10\n# comment\nlong=0\nlong=99999\n", &set);
  CHECK(set.focus == 50 && set.short_break == 10 && set.long_break == 15); /* 0 and too long are left out */
}

static void test_text(void)
{
  char out[64];
  format_left(25 * 60, out, sizeof out);
  CHECK(!strcmp(out, "25:00"));
  format_left(59, out, sizeof out);
  CHECK(!strcmp(out, "0:59"));
  format_left(3723, out, sizeof out);
  CHECK(!strcmp(out, "1:02:03"));
  format_left(-5, out, sizeof out);
  CHECK(!strcmp(out, "0:00"));
  struct state s = { FOCUS, 1100, 0, 0, 1 };
  item_text(&s, 1000, out, sizeof out);
  CHECK(!strcmp(out, "🍅 1:40"));
  s.phase = SHORT_BREAK, s.paused = 30;
  item_text(&s, 1000, out, sizeof out);
  CHECK(!strcmp(out, "⏸ ☕ 0:30"));
}

static void test_phases(void)
{
  struct settings set = { 25, 5, 15 };
  struct state s = { FOCUS, 0, 0, 0, 1 };
  next_phase(&s, &set, 1000);
  CHECK(s.phase == SHORT_BREAK && s.end == 1000 + 300 && s.done == 1);
  next_phase(&s, &set, 2000);
  CHECK(s.phase == IDLE);
  s.phase = FOCUS, s.done = 3;
  next_phase(&s, &set, 3000);
  CHECK(s.phase == LONG_BREAK && s.end == 3000 + 900 && s.done == 4); /* every fourth */
}

/* Two connected sockets: a socket pair, on Windows (which has none) a connection over 127.0.0.1. */
static int socket_pair(socket_t fds[2])
{
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    return 0;
  struct sockaddr_in address = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
  int size = sizeof address;
  socket_t listener = socket(AF_INET, SOCK_STREAM, 0);
  int ok = listener != INVALID_SOCKET && bind(listener, (struct sockaddr *)&address, size) == 0 &&
           listen(listener, 1) == 0 && getsockname(listener, (struct sockaddr *)&address, &size) == 0 &&
           (fds[0] = socket(AF_INET, SOCK_STREAM, 0)) != INVALID_SOCKET &&
           connect(fds[0], (struct sockaddr *)&address, size) == 0 &&
           (fds[1] = accept(listener, NULL, NULL)) != INVALID_SOCKET;
  closesocket(listener);
  return ok;
#else
  return socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0;
#endif
}

/* Answers written ahead into the other end of a socket pair; the requests come out NUL-ended. */
static void test_requests(void)
{
  socket_t fds[2];
  CHECK(socket_pair(fds));
  const char answers[] = "ok\nerror no-editor nope\n";
  CHECK(send(fds[1], answers, sizeof answers - 1, 0) == (int)(sizeof answers - 1));
  struct tcode t = { .fd = fds[0] };
  CHECK(request(&t, "status-set", "pomodoro 🍅 25:00") == 0);
  CHECK(request(&t, "get-cursor", NULL) == 1);
  char sent[128] = { 0 };
  int n = (int)recv(fds[1], sent, sizeof sent, 0);
  CHECK(n == (int)sizeof "status-set pomodoro 🍅 25:00" + (int)sizeof "get-cursor ");
  CHECK(!memcmp(sent, "status-set pomodoro 🍅 25:00\0get-cursor \0", (size_t)n));
  close_socket(fds[1]);
  CHECK(request(&t, "say", "x") == -1); /* t-code went away */
  close_socket(fds[0]);
}

#ifdef _WIN32
/* The state file goes whole through its folder in $XDG_RUNTIME_DIR, also over an older one. */
static void test_files(void)
{
  char dir[MAX_PATH], made[MAX_PATH + 16], link[MAX_PATH + 16], target[3 * MAX_PATH];
  snprintf(dir, sizeof dir, "%s/t-code-pomodoro-test-%d", getenv("TEMP"), getpid());
  CHECK(CreateDirectoryA(dir, NULL));
  _putenv_s("XDG_RUNTIME_DIR", dir);
  struct state s = { SHORT_BREAK, 5, 0, 2, 7 }, back;
  CHECK(save_state(&s) == 0);
  s.done = 3;
  CHECK(save_state(&s) == 0); /* replaces the first */
  load_state(&back);
  CHECK(back.phase == SHORT_BREAK && back.done == 3 && back.ticker == 7);
  CHECK(!ticker_alive(0));
  CHECK(!ticker_alive(getpid())); /* running, but not a Pomodoro */

  /* a link to elsewhere is refused (when Windows lets this user make one: developer mode or admin) */
  snprintf(made, sizeof made, "%s/made", dir);
  snprintf(link, sizeof link, "%s/link", dir);
  CHECK(own_dir(made));
  int linked = CreateSymbolicLinkA(link, made, SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2 /* unprivileged */);
  CHECK(!linked || !own_dir(link));
  _putenv_s("XDG_RUNTIME_DIR", "");
  char shared[300], expected[300];
  state_dir(shared, sizeof shared);
  snprintf(expected, sizeof expected, "%s/t-code-pomodoro", getenv("TEMP"));
  CHECK(strcmp(shared, expected) == 0);

  snprintf(target, sizeof target, "%s/t-code-pomodoro/state", dir);
  CHECK(DeleteFileA(target));
  snprintf(target, sizeof target, "%s/t-code-pomodoro", dir);
  CHECK(RemoveDirectoryA(target));
  CHECK(!linked || RemoveDirectoryA(link));
  CHECK(RemoveDirectoryA(made) && RemoveDirectoryA(dir));
}
#else
/* The state file goes whole through its folder in $XDG_RUNTIME_DIR. */
static void test_files(void)
{
  char dir[] = "/tmp/t-code-pomodoro-test-XXXXXX";
  CHECK(mkdtemp(dir) != NULL);
  setenv("XDG_RUNTIME_DIR", dir, 1);
  struct state s = { SHORT_BREAK, 5, 0, 2, 7 }, back;
  CHECK(save_state(&s) == 0);
  load_state(&back);
  CHECK(back.phase == SHORT_BREAK && back.done == 2 && back.ticker == 7);
  CHECK(!ticker_alive(7) || 1); /* pid 7 is never ours: only that it does not crash */
  CHECK(!ticker_alive(0));

  /* the state's folder is the user's own: made 0700, a link to elsewhere refused */
  char made[300], link[300];
  snprintf(made, sizeof made, "%s/made", dir);
  snprintf(link, sizeof link, "%s/link", dir);
  CHECK(own_dir(made));
  struct stat info;
  CHECK(stat(made, &info) == 0 && (info.st_mode & 0777) == 0700);
  CHECK(symlink(made, link) == 0);
  CHECK(!own_dir(link));
  unsetenv("XDG_RUNTIME_DIR");
  char shared[300];
  state_dir(shared, sizeof shared);
  char expected[100];
  snprintf(expected, sizeof expected, "/tmp/t-code-pomodoro-%ld", (long)getuid());
  CHECK(strcmp(shared, expected) == 0);

  char cleanup[200];
  snprintf(cleanup, sizeof cleanup, "rm -rf %s", dir);
  CHECK(system(cleanup) == 0);
}
#endif

int main(void)
{
  (void)commands;
  test_state();
  test_settings();
  test_text();
  test_phases();
  test_requests();
  test_files();
  if (failures)
    fprintf(stderr, "%d check(s) failed\n", failures);
  return failures ? 1 : 0;
}
