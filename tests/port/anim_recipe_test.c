/* anim_recipe_test MODEL RECIPE NAME OUT: the disc's model file MODEL with recipe RECIPE's animations (Play as's,
 * as the game makes them at startup: port/src/common/anim_recipe_pc.c), named NAME, written to OUT.
 * tests/port/anim_recipe_check.py runs it against tools/port/anim_recipe.py make_pick (byte for byte), and
 * checks the result with the game's own check (anim_check_pc.c, strict for the recipe's). */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/anim_check.h"
#include "port/anim_recipe.h"

#include "../../port/src/common/play_as_recipes.inc"
#include "anim_recipes/c_pkr_proof.inc"

static const struct {
    const char* name;
    const PortRecipe* recipe;
} kRecipes[] = {
    {"proof", &kPkrProofRecipe},
    PORT_PLAY_AS_RECIPES
};

static int recipeAnim(const char* name, void* user) {
    return portAnimRecipeHas((const PortRecipe*)user, name);
}

int main(int argc, char** argv) {
    FILE* f;
    long n;
    unsigned char* data;
    uint8_t* out;
    uint32_t outSize;
    char why[256];
    size_t k;
    const PortRecipe* r = NULL;
    if (argc != 5) {
        fprintf(stderr, "usage: anim_recipe_test MODEL RECIPE NAME OUT\n");
        return 2;
    }
    for (k = 0; k < sizeof(kRecipes) / sizeof(kRecipes[0]); k++) {
        if (!strcmp(kRecipes[k].name, argv[2])) {
            r = kRecipes[k].recipe;
        }
    }
    if (r == NULL || (f = fopen(argv[1], "rb")) == NULL) {
        fprintf(stderr, "no recipe %s, or no %s\n", argv[2], argv[1]);
        return 2;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)n + 1);
    if (data == NULL || fread(data, 1, (size_t)n, f) != (size_t)n) {
        return 2;
    }
    fclose(f);
    if (!portAnimRecipeMake(data, (uint32_t)n, r, argv[3], &out, &outSize, why, sizeof(why))) {
        printf("FAIL %s\n", why);
        return 1;
    }
    if (!portAnimCheckModel(out, outSize, recipeAnim, (void*)r, why, sizeof(why))) {
        printf("CHECK %s\n", why);
        return 1;
    }
    f = fopen(argv[4], "wb");
    if (f == NULL || fwrite(out, 1, outSize, f) != outSize) {
        return 2;
    }
    fclose(f);
    printf("OK %u\n", (unsigned)outSize);
    free(out);
    free(data);
    return 0;
}
