#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_RESPONSE (1024 * 1024) /**< Upper bound for server responses */

void print_help(const char *prog_name) {
  printf("Usage: %s [OPTIONS] <command> [args...]\n\n", prog_name);
  printf("Options:\n");
  printf("  -h, --help    Show this help message\n\n");
  printf("Commands:\n");
  printf("  workspaces              List active workspaces\n");
  printf("  monitors                List connected monitors\n");
  printf("  clients                 List open windows\n");
  printf("  apps                    List configured applications\n");
  printf("  open <app_name>         Launch an application from config\n");
  printf("  close <id>              Close specific window\n");
  printf("  focus <id|next|prev>    Focus window or direction\n");
  printf("  show-focus              Show details of focused window (JSON)\n");
}

int main(int argc, char *argv[]) {
  if (argc < 2 || strcmp(argv[1], "-h") == 0 ||
      strcmp(argv[1], "--help") == 0) {
    print_help(argv[0]);
    return 0;
  }

  const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
  if (!runtime_dir) {
    fprintf(stderr, "Error: XDG_RUNTIME_DIR not set\n");
    return 1;
  }

  char path[1024];
  snprintf(path, sizeof(path), "%s/zurin.sock", runtime_dir);

  int sock_fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (sock_fd < 0) {
    perror("socket");
    return 1;
  }

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  if (strlen(path) >= sizeof(addr.sun_path)) {
    fprintf(stderr, "Error: socket path too long\n");
    close(sock_fd);
    return 1;
  }
  strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
  addr.sun_path[sizeof(addr.sun_path) - 1] = '\0';

  if (connect(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    perror("connect");
    close(sock_fd);
    return 1;
  }

  // Construct message with strict bounds checking.
  // Needed size = sum(strlen(argv[i])) + argc (space separators, trailing
  // newline terminator and NUL).
  char buffer[4096];
  size_t total = 1; // NUL terminator
  for (int i = 1; i < argc; i++) {
    size_t l = strlen(argv[i]);
    if (l > sizeof(buffer) - 1 || total > sizeof(buffer) - l - 1) {
      fprintf(stderr, "Error: command line too long\n");
      close(sock_fd);
      return 1;
    }
    total += l + 1; // +1 for separator space (or '\n' for the last arg)
  }
  if (total > sizeof(buffer)) {
    fprintf(stderr, "Error: command line too long\n");
    close(sock_fd);
    return 1;
  }

  size_t off = 0;
  for (int i = 1; i < argc; i++) {
    size_t l = strlen(argv[i]);
    memcpy(buffer + off, argv[i], l);
    off += l;
    if (i < argc - 1)
      buffer[off++] = ' ';
  }
  buffer[off++] = '\n';
  buffer[off] = '\0';

  // Send message, handling partial writes. send() with MSG_NOSIGNAL so an
  // early server close reports EPIPE instead of killing us with SIGPIPE.
  size_t msg_len = off;
  size_t sent = 0;
  while (sent < msg_len) {
    ssize_t n = send(sock_fd, buffer + sent, msg_len - sent, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        continue;
      perror("write");
      close(sock_fd);
      return 1;
    }
    sent += (size_t)n;
  }

  // Read response until EOF; large replies may exceed a single read.
  // +1 so a reply of exactly MAX_RESPONSE bytes still fits with the NUL.
  char *resp = malloc(MAX_RESPONSE + 1);
  if (!resp) {
    perror("malloc");
    close(sock_fd);
    return 1;
  }

  size_t total_read = 0;
  for (;;) {
    ssize_t n = read(sock_fd, resp + total_read, MAX_RESPONSE + 1 - total_read);
    if (n == 0)
      break; // EOF
    if (n < 0) {
      if (errno == EINTR)
        continue;
      perror("read");
      free(resp);
      close(sock_fd);
      return 1;
    }
    total_read += (size_t)n;
    if (total_read > MAX_RESPONSE) {
      fprintf(stderr, "Error: response too large\n");
      free(resp);
      close(sock_fd);
      return 1;
    }
  }

  resp[total_read] = '\0';
  printf("%s", resp);
  free(resp);

  close(sock_fd);
  return 0;
}
