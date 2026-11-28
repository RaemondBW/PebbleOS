/* SPDX-License-Identifier: Apache-2.0 */

#include "completion.h"

#include <stdbool.h>
#include <string.h>

static const char s_words[] =
#include "lexicon_en_us.inc"
    ;

static bool prv_lowercase_word(const char *word, size_t length) {
  if (length == 0 || length > TEXT_ENTRY_WORD_MAX) {
    return false;
  }
  for (size_t i = 0; i < length; i++) {
    if (word[i] < 'a' || word[i] > 'z') {
      return false;
    }
  }
  return true;
}

void text_entry_complete(const char *word, size_t length, const char *out[TEXT_ENTRY_CANDIDATES]) {
  memset(out, 0, TEXT_ENTRY_CANDIDATES * sizeof(*out));
  if (!prv_lowercase_word(word, length)) {
    return;
  }
  size_t count = 0;
  for (const char *candidate = s_words; *candidate; candidate += strlen(candidate) + 1) {
    if (strncmp(word, candidate, length) == 0 && candidate[length] != '\0') {
      out[count++] = candidate;
      if (count == TEXT_ENTRY_CANDIDATES) {
        break;
      }
    }
  }
}

static bool prv_one_edit(const char *word, size_t length, const char *candidate, size_t other) {
  if (length > other + 1 || other > length + 1) {
    return false;
  }
  size_t prefix = 0;
  while (prefix < length && prefix < other && word[prefix] == candidate[prefix]) {
    prefix++;
  }
  if (other > length) {
    return memcmp(word + prefix, candidate + prefix + 1, length - prefix) == 0;
  }
  if (length > other) {
    return memcmp(word + prefix + 1, candidate + prefix, other - prefix) == 0;
  }
  if (prefix == length) {
    return false;
  }
  const size_t tail = length - prefix - 1;
  return memcmp(word + prefix + 1, candidate + prefix + 1, tail) == 0 ||
         (tail > 0 && word[prefix] == candidate[prefix + 1] &&
          word[prefix + 1] == candidate[prefix] &&
          memcmp(word + prefix + 2, candidate + prefix + 2, tail - 1) == 0);
}

const char *text_entry_correct(const char *word, size_t length) {
  if (length < 3 || !prv_lowercase_word(word, length)) {
    return NULL;
  }

  const char *best = NULL;
  size_t best_rank = 0;
  size_t rank = 0;
  bool ambiguous = false;
  for (const char *candidate = s_words; *candidate; candidate += strlen(candidate) + 1, rank++) {
    const size_t other = strlen(candidate);
    if (other == length && memcmp(word, candidate, length) == 0) {
      return NULL;
    }
    if (rank < 1024 && prv_one_edit(word, length, candidate, other)) {
      if (best == NULL) {
        best = candidate;
        best_rank = rank;
      } else if (rank < 3 * (best_rank + 1) + 35) {
        ambiguous = true;
      }
    }
  }
  return ambiguous ? NULL : best;
}
