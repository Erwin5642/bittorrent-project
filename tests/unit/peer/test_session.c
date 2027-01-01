#include "peer/session.h"
#include "utils/test_utils.h"

#include <string.h>

/**
 * @file test_session.c
 * @brief session_split tests: tokens, quotes, comments and errors.
 */

static int split(const char *text, char **argv, size_t cap) {
  static char buf[SESSION_LINE_MAX];

  strncpy(buf, text, sizeof buf - 1);
  buf[sizeof buf - 1] = '\0';
  return session_split(buf, argv, cap);
}

static void test_simples(void) {
  char *argv[SESSION_ARGV_MAX];
  int n = split("upload document_a.pdf\n", argv, SESSION_ARGV_MAX);

  expect(n == 2, "two tokens");
  expect(strcmp(argv[0], "upload") == 0, "first token");
  expect(strcmp(argv[1], "document_a.pdf") == 0, "second token without the \\n");
}

static void test_espacos_extras(void) {
  char *argv[SESSION_ARGV_MAX];
  int n = split("  \t state   127.0.0.1\t5101 \r\n", argv, SESSION_ARGV_MAX);

  expect(n == 3, "tokens ignoring spaces and tabs at the ends");
  expect(strcmp(argv[0], "state") == 0, "state");
  expect(strcmp(argv[1], "127.0.0.1") == 0, "host");
  expect(strcmp(argv[2], "5101") == 0, "port without the \\r");
}

static void test_vazio_e_comentario(void) {
  char *argv[SESSION_ARGV_MAX];

  expect(split("", argv, SESSION_ARGV_MAX) == 0, "empty line");
  expect(split("   \n", argv, SESSION_ARGV_MAX) == 0, "only spaces");
  expect(split("# comment\n", argv, SESSION_ARGV_MAX) == 0, "comment");
  expect(split("   # comment\n", argv, SESSION_ARGV_MAX) == 0, "indented comment");
  expect(split("put a #b\n", argv, SESSION_ARGV_MAX) == 3, "# in the middle of a line is text");
}

static void test_aspas(void) {
  char *argv[SESSION_ARGV_MAX];
  int n = split("upload \"my file.pdf\" x\n", argv, SESSION_ARGV_MAX);

  expect(n == 3, "quotes group a token");
  expect(strcmp(argv[1], "my file.pdf") == 0, "quotes are stripped from the token");
  expect(strcmp(argv[2], "x") == 0, "token after the quotes");

  n = split("put name \"\"\n", argv, SESSION_ARGV_MAX);
  expect(n == 3 && argv[2][0] == '\0', "empty token between quotes");
}

static void test_erros(void) {
  char *argv[3];

  expect(split("upload \"no end\n", argv, 3) == -1, "unclosed quote");
  expect(split("upload \"a\"b\n", argv, 3) == -1, "text glued to the closing quote");
  expect(split("a b c d\n", argv, 3) == -1, "more tokens than capacity");
  expect(split("a b c\n", argv, 3) == 3, "exactly the capacity");
  expect(session_split(NULL, argv, 3) == -1, "NULL line");
  expect(session_split((char[]){"a"}, NULL, 3) == -1, "NULL argv");
}

int main(void) {
  test_simples();
  test_espacos_extras();
  test_vazio_e_comentario();
  test_aspas();
  test_erros();
  return test_report();
}
