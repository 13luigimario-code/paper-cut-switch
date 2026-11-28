/* Play as's picks whose animations a recipe makes from the player's disc at startup (port/include/port/anim_recipe.h,
 * luigi_model_pc.c): each recipe's tables, made by tools/port/anim_recipe.py cinc from port/assets/luigi/<pick>_recipe.json. */
#include "goombella_recipe.inc"
#include "yoshi_recipe.inc"
#include "vivian_recipe.inc"

/* (name, recipe) for tests/port/anim_recipe_test.c */
#define PORT_PLAY_AS_RECIPES {"goombella", &kGoombellaRecipe}, {"yoshi", &kYoshiRecipe}, {"vivian", &kVivianRecipe},
