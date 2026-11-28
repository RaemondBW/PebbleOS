/* SPDX-License-Identifier: Apache-2.0 */

#include <applib/ui/text_entry/completion.h>
#include <clar.h>

void test_text_entry_completion__correction_is_conservative(void) {
  cl_assert_equal_s("the", text_entry_correct("teh", 3));
  cl_assert_equal_s("this", text_entry_correct("thsi", 4));
  cl_assert_equal_s("receive", text_entry_correct("recieve", 7));
  cl_assert(text_entry_correct("there", 5) == NULL);
  cl_assert(text_entry_correct("Gogle", 5) == NULL);
  cl_assert(text_entry_correct("gogle.com", 9) == NULL);
  cl_assert(text_entry_correct("0xabc3", 6) == NULL);
  cl_assert(text_entry_correct("fom", 3) == NULL);
}

void test_text_entry_completion__returns_ordered_prefixes(void) {
  const char *results[TEXT_ENTRY_CANDIDATES];
  text_entry_complete("ther", 4, results);
  cl_assert_equal_s("there", results[0]);
  text_entry_complete("there", 5, results);
  cl_assert_equal_s("therefore", results[0]);
  text_entry_complete("a@", 2, results);
  for (unsigned i = 0; i < TEXT_ENTRY_CANDIDATES; i++) {
    cl_assert(results[i] == NULL);
  }
}
