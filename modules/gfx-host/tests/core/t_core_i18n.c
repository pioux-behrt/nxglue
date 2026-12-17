// t_core_i18n: the string tables at run time (UI i18n M1 step 5): lookup and fallback, contexts, the positional formatter.
// Linked with the tables tools/i18n_gen makes from tests/i18n/{en,xx}.tsv (xx: the tests' pseudo-language). No GPU.
// SPDX-License-Identifier: MIT
#include "i18n.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "t_core_i18n:%d: %s\n", __LINE__, #c); fails++; } } while (0)
#define EQ(a, b) do { const char *a_ = (a), *b_ = (b); if (strcmp(a_, b_)) { fprintf(stderr, "t_core_i18n:%d: \"%s\" != \"%s\"\n", __LINE__, a_, b_); fails++; } } while (0)

int main(void) {
    char o[128];
    // English: the identity (a ctx| prefix dropped), any key
    EQ(gfxhost__i18n_lang(), "en");
    EQ(gfxhost__tr("On"), "On");
    EQ(gfxhost__tr("vsync|On"), "On");
    EQ(gfxhost__tr("Not a key at all"), "Not a key at all");
    EQ(gfxhost__tr(NULL), "");
    EQ(gfxhost__tr("a|b|c"), "b|c");
    EQ(gfxhost__tr("Two Words|x"), "Two Words|x");   // (not a context: upper case and a space)
    // the language switch and its epoch
    uint32_t e0 = gfxhost__i18n_epoch();
    CHECK(!gfxhost__i18n_set("zz") && gfxhost__i18n_epoch() == e0);
    CHECK(gfxhost__i18n_set("xx") && gfxhost__i18n_epoch() == e0 + 1);
    CHECK(gfxhost__i18n_set("xx") && gfxhost__i18n_epoch() == e0 + 1);   // (no change, no bump)
    EQ(gfxhost__i18n_lang(), "xx");
    EQ(gfxhost__tr("On"), "\xc3\x96n");
    EQ(gfxhost__tr("vsync|On"), "\xc3\x96n (v\xc3\xbfnc)");
    EQ(gfxhost__tr("Only English"), "Only English");   // (missing in xx: English)
    EQ(gfxhost__tr("# hash first"), "# h\xc3\xa2sh");  // (the \# escape)
    EQ(gfxhost__tr_in("en", "On"), "On");
    EQ(gfxhost__tr_in("nope", "On"), "On");
    // step 8: short forms (flag s) are the language's own, never another's, never the full text
    EQ(gfxhost__tr_short_in("xx", "Match the display (1080p)"), "\u00c9cran (1080p)");
    EQ(gfxhost__tr_in("xx", "Match the display (1080p)"), "[\u00c0\u00fcx d\u00e9 l\u2019\u00e9cran \u00ab1080p\u00bb tr\u00e8s long]");
    CHECK(gfxhost__tr_short_in("xx", "On") == NULL);
    CHECK(gfxhost__tr_short_in("en", "Match the display (1080p)") == NULL);
    CHECK(gfxhost__tr_short_in("xx", NULL) == NULL);
    // the formatter: reordered slots, ints, floats with precision, %%, a literal %, a missing slot
    CHECK(gfxhost__trf(o, sizeof o, "Keep %1$s: %2$s?", (GfxhostArg[]){TR_S("Vsync"), TR_S("Off")}, 2) == strlen(o));
    EQ(o, "Off \xe2\x86\x90 Vsync \xc3\xa9?");
    gfxhost__trf(o, sizeof o, "(%1$d-%2$d of %3$d)", (GfxhostArg[]){TR_D(1), TR_D(9), TR_D(40)}, 3);
    EQ(o, "(40: 1-9)");
    gfxhost__trf(o, sizeof o, "Auto (%1$s)", (GfxhostArg[]){TR_S("Fast")}, 1);
    EQ(o, "[\xc3\x80\xc3\xbct\xc3\xb6 \xc2\xab" "Fast\xc2\xbb]");
    gfxhost__trf(o, sizeof o, "%1$.1f fps", (GfxhostArg[]){TR_F(59.94)}, 1);
    EQ(o, "59.9 fps");
    gfxhost__fmt(o, sizeof o, "100%% and 25% of 1%lo", NULL, 0);
    EQ(o, "100% and 25% of 1%lo");
    gfxhost__fmt(o, sizeof o, "a %2$s b", (GfxhostArg[]){TR_S("x")}, 1);   // (slot 2 has no argument: nothing)
    EQ(o, "a  b");
    CHECK(gfxhost__fmt(o, sizeof o, "%1$d", (GfxhostArg[]){TR_S("x")}, 1) == (size_t)-1);   // (a type mismatch)
    gfxhost__trf(o, sizeof o, "Keep %1$s: %2$s?", (GfxhostArg[]){TR_D(1), TR_S("Off")}, 2);   // (mismatch in xx -> English, also mismatched -> "")
    EQ(o, "");
    // cut on a codepoint boundary, never inside a UTF-8 sequence
    char s[6];
    gfxhost__fmt(s, sizeof s, "ab\xc3\xa9\xc3\xa9", NULL, 0);   // (a b é é = 6 bytes, room for 5)
    EQ(s, "ab\xc3\xa9");
    gfxhost__fmt(s, 4, "\xe2\x86\x90\xe2\x86\x90", NULL, 0);
    EQ(s, "\xe2\x86\x90");
    gfxhost__fmt(s, 3, "\xe2\x86\x90", NULL, 0);
    EQ(s, "");
    // back to English
    CHECK(gfxhost__i18n_set("en"));
    EQ(gfxhost__tr("On"), "On");

    // step 7: the OS locale's language (LC_ALL, then LC_MESSAGES, then LANG; the first non-empty one)
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "de_DE.UTF-8"), "de");
    EQ(gfxhost__i18n_detect_from("fr_FR.UTF-8", "es_ES", "de_DE.UTF-8"), "fr");   // (LC_ALL wins)
    EQ(gfxhost__i18n_detect_from("", "es_ES", "de_DE"), "es");                     // (an empty one is skipped)
    EQ(gfxhost__i18n_detect_from(NULL, "", "pt_BR.UTF-8"), "pt");                  // (pt_BR: Portuguese)
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "PL"), "pl");
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "nl@euro"), "nl");
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "it-IT"), "it");
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "C"), "en");
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "C.UTF-8"), "en");
    EQ(gfxhost__i18n_detect_from("POSIX", NULL, "de_DE"), "en");                   // (LC_ALL=POSIX wins: English)
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "zh_CN.UTF-8"), "en");                // (not an M1 language)
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "ja"), "en");
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "deu_DE"), "en");                     // (garbage)
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "d"), "en");
    EQ(gfxhost__i18n_detect_from(NULL, NULL, "\xc3\xa9" "e"), "en");
    EQ(gfxhost__i18n_detect_from(NULL, NULL, NULL), "en");
    EQ(gfxhost__i18n_detect_from("", "", ""), "en");
    // the names, in their own language
    EQ(gfxhost__i18n_name("fr"), "Fran\xc3\xa7" "ais");
    EQ(gfxhost__i18n_name("de"), "Deutsch");
    EQ(gfxhost__i18n_name("zz"), "zz");
    // the row's text applied: a code with a table switches, one without stays English, auto follows the environment
    uint32_t e1 = gfxhost__i18n_epoch();
    EQ(gfxhost__i18n_apply("xx"), "xx");
    CHECK(gfxhost__i18n_epoch() == e1 + 1);
    EQ(gfxhost__i18n_apply("de"), "en");   // (no de table in the tests: English, logged)
    // (auto follows the OS locale the port side hands in as NXGLUE_DEBUG_FACT=os_locale; the core reads no environment, F5.4)
    EQ(gfxhost__i18n_detect(), "en");   // (none handed in)
    setenv("LANG", "de_DE.UTF-8", 1);
    EQ(gfxhost__i18n_detect(), "en");   // (the environment itself is never read)
    gfxhost__i18n_set_os_locale("de_DE.UTF-8");
    EQ(gfxhost__i18n_detect(), "de");
    EQ(gfxhost__i18n_apply("auto"), "en");
    gfxhost__i18n_set_os_locale("C");
    EQ(gfxhost__i18n_detect(), "en");
    gfxhost__i18n_set_os_locale(NULL);
    EQ(gfxhost__i18n_detect(), "en");
    EQ(gfxhost__i18n_apply(""), "en");
    if (fails) { fprintf(stderr, "t_core_i18n: %d failures\n", fails); return 1; }
    printf("t_core_i18n: PASS\n");
    return 0;
}
