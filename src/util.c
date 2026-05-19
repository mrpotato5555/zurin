/**
 * @file util.c
 * @brief Utility functions for the compositor
 *
 * General-purpose helper functions used throughout the codebase:
 * - Memory allocation with error handling
 * - Fatal error reporting
 * - File descriptor manipulation
 */

#include "zurin.h"
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief Print error message and exit
 *
 * Prints a formatted error message to stderr and terminates.
 * If the format string ends with ':', appends the system error.
 *
 * @param fmt Format string (printf-style)
 * @param ... Variable arguments
 */
void die(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  if (fmt[0] && fmt[strlen(fmt) - 1] == ':') {
    fputc(' ', stderr);
    perror(NULL);
  } else {
    fputc('\n', stderr);
  }
  exit(1);
}

/**
 * @brief Allocate zeroed memory, die on failure
 *
 * Wrapper around calloc() that terminates the program
 * if allocation fails.
 *
 * @param nmemb Number of elements
 * @param size Size of each element
 * @return Pointer to allocated memory
 */
void *ecalloc(size_t nmemb, size_t size) {
  void *p;
  if (!(p = calloc(nmemb, size)))
    die("calloc:");
  return p;
}

/**
 * @brief Set file descriptor to non-blocking mode
 *
 * @param fd File descriptor to modify
 * @return 0 on success, -1 on failure
 */
int fd_set_nonblock(int fd) {
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0) {
    perror("fcntl(F_GETFL):");
    return -1;
  }
  if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    perror("fcntl(F_SETFL):");
    return -1;
  }
  return 0;
}
