#include "common/compression.h"
#include "utils/test_utils.h"

#include <stdint.h>
#include <string.h>

/**
 * @file test_compression.c
 * @brief Tests for the LZ4 wrapper: round-trip, bounds and errors.
 */

/* Compressing then decompressing returns exactly the original buffer. */
static void test_round_trip(void) {
  const char *msg = "bittorrent-project checkpoint 2: file pipeline "
                    "file -> SHA-256 -> fragmentation -> LZ4 -> checksum -> "
                    "transfer; repeated text repeated text text.";
  size_t in_len = strlen(msg);
  uint8_t comp[512];
  uint8_t back[512];
  size_t comp_len = 0;
  size_t back_len = 0;

  expect(lz4_compress_bound(in_len) > 0, "compress_bound > 0");
  expect(lz4_compress_bound(in_len) <= sizeof comp, "buffer fits the bound");

  expect(lz4_compress((const uint8_t *)msg, in_len, comp, sizeof comp,
                      &comp_len) == COMP_OK,
         "lz4_compress OK");
  expect(comp_len > 0, "comp_len > 0");

  expect(lz4_decompress(comp, comp_len, back, sizeof back, &back_len) == COMP_OK,
         "lz4_decompress OK");
  expect(back_len == in_len, "back_len == in_len");
  expect(memcmp(msg, back, in_len) == 0, "content identical to original");
}

/* Highly redundant data must compress to less than the original. */
static void test_compresses_redundant(void) {
  uint8_t in[4096];
  uint8_t comp[8192];
  size_t comp_len = 0;

  memset(in, 'A', sizeof in);
  expect(lz4_compress(in, sizeof in, comp, sizeof comp, &comp_len) == COMP_OK,
         "compress of redundant block OK");
  expect(comp_len < sizeof in, "compresses redundant data");
}

/* Invalid arguments and short buffers return COMP_ERROR without crashing. */
static void test_error_paths(void) {
  uint8_t in[64];
  uint8_t comp[128];
  uint8_t tiny[2];
  size_t out_len = 0;

  memset(in, 0x5A, sizeof in);

  expect(lz4_compress(NULL, sizeof in, comp, sizeof comp, &out_len) == COMP_ERROR,
         "compress rejects NULL in");
  expect(lz4_compress(in, 0, comp, sizeof comp, &out_len) == COMP_ERROR,
         "compress rejects in_len 0");
  expect(lz4_compress(in, sizeof in, tiny, sizeof tiny, &out_len) == COMP_ERROR,
         "compress rejects insufficient out_cap");
  expect(lz4_compress_bound(0) == 0, "compress_bound(0) == 0");
}

/*
 * Truncating the compressed input is detected by "safe" decompression.
 * Note: the LZ4 block format has no checksum, so flipping a single byte
 * is not always detectable; content integrity in the pipeline comes
 * from the per-chunk SHA-256 and the framing CRC32, not from LZ4.
 */
static void test_truncated_input(void) {
  const char *msg = "arbitrary content to compress and then truncate on the wire";
  size_t in_len = strlen(msg);
  uint8_t comp[256];
  uint8_t back[256];
  size_t comp_len = 0;
  size_t back_len = 0;

  expect(lz4_compress((const uint8_t *)msg, in_len, comp, sizeof comp,
                      &comp_len) == COMP_OK,
         "compress for truncation test");
  expect(comp_len > 1, "compressed output has more than 1 byte");
  expect(lz4_decompress(comp, comp_len - 1, back, sizeof back, &back_len) ==
             COMP_ERROR,
         "decompress rejects truncated input");
}

int main(void) {
  test_round_trip();
  test_compresses_redundant();
  test_error_paths();
  test_truncated_input();
  return test_report();
}
