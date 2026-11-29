/*
 * Compares the C palette picker (main/obk_palette.c) with the upstream
 * TypeScript, row by row, from the TSV that obk_palette_ref.mjs dumps:
 * class<TAB>seed<TAB>index. An empty seed field means the empty string.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obk_palette.h"

#define MAX_ROWS 256
#define EXPECTED_ROWS 51

typedef struct {
    char cls[16];
    char seed[256];
    int index;
} row_t;

static row_t rows[MAX_ROWS];
static int nrows;
static int failures;
static int skipped;

static void check(const char *what, int ok)
{
    printf("%-36s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) {
        failures++;
    }
}

static int row_matches(const row_t *r)
{
    return (int)(obk_palette_for_seed(r->seed) - OBK_PALETTES) == r->index;
}

/* True when every row of the given class (or either of two) matches. */
static int class_matches(const char *a, const char *b)
{
    int ok = 1;

    for (int i = 0; i < nrows; i++) {
        if ((strcmp(rows[i].cls, a) == 0 || (b && strcmp(rows[i].cls, b) == 0)) &&
            !row_matches(&rows[i])) {
            ok = 0;
        }
    }
    return ok;
}

static int load(const char *path)
{
    char line[512];
    FILE *f = fopen(path, "r");

    if (!f) {
        perror(path);
        return 0;
    }
    while (nrows < MAX_ROWS && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *t1 = strchr(line, '\t');
        char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (!t2) {
            if (line[0] != '\0') { /* blank lines are not rows */
                fprintf(stderr, "%s: skipping malformed line: %s\n", path, line);
                skipped++;
            }
            continue;
        }
        *t1 = *t2 = '\0';
        snprintf(rows[nrows].cls, sizeof(rows[nrows].cls), "%s", line);
        snprintf(rows[nrows].seed, sizeof(rows[nrows].seed), "%s", t1 + 1);
        rows[nrows].index = atoi(t2 + 1);
        nrows++;
    }
    fclose(f);
    return nrows > 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || !load(argv[1])) {
        fprintf(stderr, "usage: %s obk_palette.tsv\n", argv[0]);
        return 2;
    }

    check("palette_starters",
          obk_palette_index("general-assistant") == 6 &&
          obk_palette_index("personal-assistant") == 0 &&
          class_matches("starter", NULL));
    check("palette_utf16", class_matches("utf16", NULL));
    check("palette_reroute", class_matches("reroute", "uuid"));
    check("palette_table_ends",
          OBK_PALETTES[0].c[0] == 0x23d5a2 && OBK_PALETTES[6].c[3] == 0xb3a6f5);

    int matched = 0;
    for (int i = 0; i < nrows; i++) {
        matched += row_matches(&rows[i]);
    }
    if (skipped) {
        fprintf(stderr, "%d malformed reference line(s) skipped\n", skipped);
        failures++;
    }
    if (nrows == EXPECTED_ROWS && matched == nrows) {
        printf("all %d seeds match\n", EXPECTED_ROWS);
    } else {
        printf("%d of %d seeds match\n", matched, EXPECTED_ROWS);
        failures++;
    }
    return failures ? 1 : 0;
}
