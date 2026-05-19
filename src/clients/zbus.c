#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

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
  strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

  if (connect(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    perror("connect");
    close(sock_fd);
    return 1;
  }

  // Construct message
  char buffer[4096] = {0};
  for (int i = 1; i < argc; i++) {
    strcat(buffer, argv[i]);
    if (i < argc - 1) {
      strcat(buffer, " ");
    }
  }

  // Send message
  if (write(sock_fd, buffer, strlen(buffer)) < 0) {
    perror("write");
    close(sock_fd);
    return 1;
  }

  // Read response
  memset(buffer, 0, sizeof(buffer));
  ssize_t n = read(sock_fd, buffer, sizeof(buffer) - 1);
  if (n < 0) {
    perror("read");
    close(sock_fd);
    return 1;
  }

  printf("%s", buffer);

  close(sock_fd);
  return 0;
}
