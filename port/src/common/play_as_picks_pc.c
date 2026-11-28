/* Play as's picks as a table (port/include/port/play_as_picks.h): the four built in, as they were in
 * luigi_pc.c (kChars and its maps, the names), luigi_faces_aurora.c (the faces), mod_game_aurora.c (the
 * lettering's texture sets) and wardrobe_aurora.c (the stage), then the character packs that loaded
 * (char_pack_pc.c). tools/port/anim_parity.py reads the map tables here by their names. */
#include <stddef.h>
#include <string.h>
#include "port/play_as_picks.h"
#include "port/labs.h"
#include "port/brothers.h"
#include "port/char_pack.h"
#include "port/luigi.h"
#include "port/versus.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* Mario's animations a character has a disc version of; back: from the character's back-facing model
 * (Peach's c_peach_r) */
static const PortPickAnim kLuigiMap[] = {
    {"M_S_1", "S_1", 0},     {"M_Z_1", "Z_1", 0},     {"M_W_1", "W_1", 0},     {"M_R_1", "R_1", 0},
    {"M_J_1A", "J_1A", 0},   {"M_J_1B", "J_1B", 0},   {"M_J_1C", "J_1B", 0},   {"M_I_2", "T_1", 0},
    {"M_I_3", "T_1", 0},     {"M_S_1R", "S_1R", 0},   {"M_Z_1R", "Z_1R", 0},   {"M_W_1R", "W_1R", 0},
    {"M_R_1R", "R_1R", 0},   {"M_J_1BR", "J_1BR", 0}, {"M_J_1CR", "J_1BR", 0}, {"M_I_2R", "T_1R", 0},
    {"M_I_3R", "T_1R", 0},
};

/* Peach (c_peach, c_peach_r): her interlude set. She never jumps there: a hop
 * is her arms-out flourish until her own jump (the pack) is there. */
static const PortPickAnim kPeachMap[] = {
    {"M_S_1", "P_S_1", 0},    {"M_Z_1", "P_Z_1", 0},    {"M_W_1", "P_W_1", 0},    {"M_R_1", "P_R_1", 0},
    {"M_I_2", "P_T_1", 0},    {"M_I_3", "P_T_1", 0},    {"M_J_1A", "P_A_1", 0},   {"M_J_1B", "P_A_2", 0},
    {"M_J_1C", "P_A_2", 0},   {"M_I_1", "P_I_1", 0},    {"M_I_S", "P_S_4", 0},    {"M_D_6", "P_S_4", 0},
    {"M_V_1", "P_S_5", 0},    {"M_V_2", "P_S_5", 0},    {"M_N_8", "P_S_5", 0},    {"M_X_1", "P_S_5", 0},
    {"M_S_1R", "P_S_1R", 1},  {"M_Z_1R", "P_Z_1R", 1},  {"M_W_1R", "P_W_1R", 1},  {"M_R_1R", "P_R_1R", 1},
    {"M_I_2R", "P_T_1R", 1},  {"M_I_3R", "P_T_1R", 1},  {"M_J_1BR", "P_A_1R", 1}, {"M_J_1CR", "P_A_1R", 1},
};

/* Bowser (c_koopa, his 3D interlude set). Where our pack (c_koopa_pc) has
 * one of these names it wins; the rest are his disc poses that fit (getting
 * up, keeling over, lying dazed, asleep). The disc has no back view of him:
 * ours, c_koopa_r_pc, is his own parts as seen from behind, made over
 * c_koopa (tools/port/bowser_back.py), so his disc moves play on it too. */
static const PortPickAnim kBowserMap[] = {
    {"M_S_1", "KPA_S_1", 0},   {"M_Z_1", "KPA_Z_1", 0},   {"M_W_1", "KPA_W_1", 0},   {"M_R_1", "KPA_R_1", 0},
    {"M_J_1A", "KPA_J_1A", 0}, {"M_J_1B", "KPA_J_1B", 0}, {"M_J_1C", "KPA_J_1B", 0}, {"M_I_2", "KPA_T_1", 0},
    {"M_I_3", "KPA_T_1", 0},   {"M_D_1", "KPA_D_1", 0},   {"M_D_2", "KPA_D_2", 0},   {"M_D_6", "KPA_D_1", 0},
    {"M_H_1", "KPA_A_1B", 0},  {"M_H_4", "KPA_A_1B", 0},  {"M_H_7", "KPA_A_1B", 0},  {"M_V_1", "KPA_I_1", 0},
    {"M_V_2", "KPA_X_1", 0},   {"M_X_1", "KPA_X_1", 0},   {"M_U_3", "KPA_U_1", 0},   {"M_D_8", "KPA_D_2", 0},
    {"M_D_7", "KPA_D_4", 0},   {"M_Z_10", "KPA_Q_1", 0},  {"M_Z_11", "KPA_N_2", 0},  {"M_I_6", "KPA_N_2", 0},
    {"M_H_16", "KPA_U_1", 0},  {"M_S_1R", "KPA_S_1", 1}, {"M_Z_1R", "KPA_Z_1", 1},  {"M_W_1R", "KPA_W_1", 1},
    {"M_R_1R", "KPA_R_1", 1},  {"M_J_1BR", "KPA_J_1B", 1}, {"M_J_1CR", "KPA_J_1B", 1}, {"M_I_2R", "KPA_T_1", 1},
    {"M_I_3R", "KPA_T_1", 1},
};

/* Goombella (c_pkr): every one of Mario's is ours (goombella_recipe.json, made from her disc animations at
 * startup: anim_recipe.h), so the map only names her plain moves, for the stand-in's safety net. Never from
 * behind (her model has no back view): Mario's R animations play her front ones. */
static const PortPickAnim kGoombellaMap[] = {
    {"M_S_1", "PKR_S_1", 0}, {"M_Z_1", "PKR_Z_1", 0}, {"M_W_1", "PKR_W_1", 0}, {"M_R_1", "PKR_R_1", 0},
};

/* When Goombella is the pick, Mario plays her part: her NPC, and her partner following and fighting, are drawn
 * as him (luigi_pc.c npcSwap). Her animations to his: her plain moves to his, her Headbonk (the crouch, the
 * spring, the hop on the foe) to his jump's, Tattle (her notes, the reading, the telling) to his thinking and
 * talking, hurt, dizzy, asleep and peril to his, guard and the action menu to his guard, the Appeal and victory
 * to his cheers, item use to his holding one up. (Her battle unit's poses: unit_party_christine.c.) */
static const PortPickNpcAnim kGoombellaNpcMap[] = {
    {"PKR_S_1", "M_S_1", 0},  {"PKR_S_2", "M_S_1", 0},  {"PKR_Z_1", "M_Z_1", 0},   {"PKR_W_1", "M_W_1", 0},
    {"PKR_W_2", "M_W_1", 0},  {"PKR_R_1", "M_R_1", 0},  {"PKR_R_2", "M_R_1", 0},   {"PKR_T_1", "M_I_2", 0},
    {"PKR_J_1A", "M_J_1A", 0}, {"PKR_J_1B", "M_J_1B", 0}, {"PKR_A_1", "M_J_1A", 0}, {"PKR_A_2A", "M_P_1", 0},
    {"PKR_A_2B", "M_P_1", 0}, {"PKR_2A_1", "M_X_1", 0}, {"PKR_2A_2", "M_I_5", 1},  {"PKR_2A_3", "M_N_2", 1},
    {"PKR_2A_4", "M_N_2", 1}, {"PKR_2A_5", "M_N_B", 1}, {"PKR_D_1", "M_D_1", 0},   {"PKR_D_2", "M_D_6", 0},
    {"PKR_D_3", "M_D_1", 0},  {"PKR_D_4", "M_D_2", 0},  {"PKR_D_5", "M_D_8", 1},   {"PKR_Q_1", "M_D_7", 1},
    {"PKR_N_1", "M_I_6", 1},  {"PKR_X_1", "M_I_Z", 1},  {"PKR_Y_1", "M_V_2", 0},   {"PKR_O_1", "M_C_2", 0},
    {"PKR_C_1", "M_C_3", 1},  {"PKR_G_1", "M_C_3", 1},  {"PKR_G_2", "M_C_3", 1},   {"PKR_I_1", "M_I_1", 0},
    {"W_1", "M_W_1", 0}, /* (the Party page's figure of her, EFF_m_kuriko, walking: win_party.c) */
};

/* Yoshi (c_babyyoshi, and his other colours' c_babyyoshi2 .. 7) and Vivian (c_vivian): as Goombella's, every one
 * of Mario's is ours (yoshi_recipe.json, vivian_recipe.json: tools/port/yoshi_motions.py, vivian_motions.py), made
 * from their disc animations at startup; the maps only name their plain moves. Never from behind. */
static const PortPickAnim kYoshiMap[] = {
    {"M_S_1", "PYS_S_1", 0}, {"M_Z_1", "PYS_Z_1", 0}, {"M_W_1", "PYS_W_1", 0}, {"M_R_1", "PYS_R_1", 0},
};
static const PortPickAnim kVivianMap[] = {
    {"M_S_1", "PTR_S_1", 0}, {"M_Z_1", "PTR_Z_1", 0}, {"M_W_1", "PTR_W_1", 0}, {"M_R_1", "PTR_R_1", 0},
};

/* With Yoshi the pick, Mario plays his part (his partner following, carrying the player and fighting, drawn as
 * Mario): his runs (the ride's too) to Mario's, Gulp's tongue and swallow to his hammer's, the eggs to his throw,
 * Stampede to his run, hurt, dizzy, asleep, guard, the Appeal and victory to Mario's. (unit_party_yoshi.c) */
static const PortPickNpcAnim kYoshiNpcMap[] = {
    {"PYS_S_1", "M_S_1", 0},  {"PYS_S_2", "M_S_1", 0},  {"PYS_S_3", "M_S_1", 0},  {"PYS_Z_1", "M_Z_1", 0},
    {"PYS_W_1", "M_W_1", 0},  {"PYS_W_3", "M_W_1", 0},  {"PYS_R_1", "M_R_1", 0},  {"PYS_R_2", "M_R_1", 0},
    {"PYS_R_3", "M_R_1", 0},  {"PYS_R_4", "M_R_1", 0},  {"PYS_R_5", "M_R_1", 0},  {"PYS_T_1", "M_I_2", 0},
    {"PYS_J_1A", "M_J_1A", 0}, {"PYS_J_1B", "M_J_1B", 0}, {"PYS_J_2A", "M_J_1A", 0}, {"PYS_F_1", "M_J_1B", 0},
    {"PYS_A_1", "M_H_1", 0},  {"PYS_A_2", "M_H_1", 0},  {"PYS_A_3", "M_H_1", 0},  {"PYS_A_4", "M_H_1", 0},
    {"PYS_A_5", "M_H_1", 0},  {"PYS_A_6", "M_H_1", 0},  {"PYS_A_7", "M_H_1", 0},  {"PYS_A_8", "M_H_1", 0},
    {"PYS_A_12", "M_H_1", 0}, {"PYS_A_10", "M_R_1", 0}, {"PYS_A_11", "M_P_1", 0}, {"PYS_A2_1", "M_I_1", 0},
    {"PYS_A2_2", "M_I_1", 0}, {"PYS_A2_3", "M_C_1", 0}, {"PYS_A3_1", "M_I_1", 0}, {"PYS_A3_2", "M_I_1", 0},
    {"PYS_A3_3", "M_C_1", 0}, {"PYS_A4_1", "M_I_1", 0}, {"PYS_A4_2", "M_I_1", 0}, {"PYS_A4_3", "M_C_1", 0},
    {"PYS_D_1", "M_D_1", 0},  {"PYS_D_2", "M_D_6", 0},  {"PYS_D_3", "M_D_2", 0},  {"PYS_D_4", "M_D_2", 0},
    {"PYS_D_5", "M_D_8", 1},  {"PYS_Q_1", "M_D_7", 1},  {"PYS_N_1", "M_I_6", 1},  {"PYS_X_1", "M_I_Z", 1},
    {"PYS_Y_1", "M_V_2", 0},  {"PYS_O_1", "M_C_2", 0},  {"PYS_C_1", "M_C_3", 1},  {"PYS_G_1", "M_C_3", 1},
    {"PYS_G_2", "M_C_3", 1},  {"PYS_I_1", "M_I_1", 0},  {"PYS_H_1", "M_D_1", 0},  {"PYS_H_2", "M_D_1", 0},
    {"W_1", "M_W_1", 0}, /* (the Party page's figure of him, EFF_m_yoshi .. 7, walking: win_party.c) */
};

/* With Vivian the pick, Mario plays her part: her floats to his walks, Shade Fist (gathered, thrown) to his
 * hammer's, Veil to his crouch, Fiery Jinx and Infatuate to his cheers, hurt, dizzy, asleep, guard, the Appeal
 * and victory to his. (unit_party_vivian.c) */
static const PortPickNpcAnim kVivianNpcMap[] = {
    {"PTR_S_1", "M_S_1", 0},  {"PTR_S_2", "M_S_1", 0},  {"PTR_S_3", "M_S_1", 0},  {"PTR_S_4", "M_S_1", 0},
    {"PTR_S_5", "M_S_1", 0},  {"PTR_Z_1", "M_Z_1", 0},  {"PTR_W_1", "M_W_1", 0},  {"PTR_W_2", "M_W_1", 0},
    {"PTR_W_3", "M_W_1", 0},  {"PTR_W_4", "M_W_1", 0},  {"PTR_R_1", "M_R_1", 0},  {"PTR_R_2", "M_R_1", 0},
    {"PTR_R_3", "M_R_1", 0},  {"PTR_R_4", "M_R_1", 0},  {"PTR_T_1", "M_I_2", 0},  {"PTR_T_2", "M_I_2", 0},
    {"PTR_T_3", "M_I_2", 0},  {"PTR_T_4", "M_I_2", 0},  {"PTR_T_5", "M_I_2", 0},  {"PTR_T_6", "M_I_2", 0},
    {"PTR_A1_1", "M_H_1", 0}, {"PTR_A1_2", "M_H_1", 0}, {"PTR_A2_1", "M_P_1", 0}, {"PTR_A2_2", "M_P_1", 0},
    {"PTR_A2_3", "M_P_1", 0}, {"PTR_A2_4", "M_P_2", 0}, {"PTR_A3_1", "M_C_2", 0}, {"PTR_A4_1", "M_C_2", 0},
    {"PTR_A4_2", "M_C_2", 0}, {"PTR_D_1", "M_D_1", 0},  {"PTR_D_2", "M_D_6", 0},  {"PTR_D_3", "M_D_2", 0},
    {"PTR_F_1", "M_D_2", 0},  {"PTR_D_4", "M_D_8", 1},  {"PTR_Q_1", "M_D_7", 1},  {"PTR_N_1", "M_I_6", 1},
    {"PTR_X_1", "M_I_Z", 1},  {"PTR_Y_1", "M_V_2", 0},  {"PTR_O_1", "M_J_1A", 0}, {"PTR_O_2", "M_J_1B", 0},
    {"PTR_C_1", "M_C_3", 1},  {"PTR_G_1", "M_C_3", 1},  {"PTR_G_2", "M_C_3", 1},  {"PTR_I_1", "M_I_1", 0},
    {"PTR_B_1", "M_N_9", 1},  {"PTR_B_2", "M_N_9", 1},  {"PTR_H_1", "M_D_1", 0},  {"PTR_U_1", "M_J_1A", 0},
    {"PTR_M_1", "M_S_1", 0},
};

/* the disc's models of each: an NPC drawn with one is drawn as Mario (luigi_pc.c npcSwap). A partner pick's
 * include her figure on the Party page (win_party.c's winPartyDt: EFF_m_kuriko, EFF_m_yoshi .. 7; Vivian's
 * is c_vivian), so Mario stands in her partner slot there too. */
static const char* const kGoombellaModels[] = {"c_pkr", "EFF_m_kuriko", NULL};
static const char* const kYoshiModels[] = {"c_babyyoshi",  "c_babyyoshi2", "c_babyyoshi3", "c_babyyoshi4",
                                           "c_babyyoshi5", "c_babyyoshi6", "c_babyyoshi7", "EFF_m_yoshi",
                                           "EFF_m_yoshi2", "EFF_m_yoshi3", "EFF_m_yoshi4", "EFF_m_yoshi5",
                                           "EFF_m_yoshi6", "EFF_m_yoshi7", NULL};
static const char* const kVivianModels[] = {"c_vivian", NULL};
static const char* const kLuigiModels[] = {"c_luigi", NULL};
static const char* const kPeachModels[] = {"c_peach", "c_peach_r", "c_peach_f", NULL};
static const char* const kBowserModels[] = {"c_koopa", "c_koopa2", NULL};

#define JP_MARIO_SJIS "\x83\x7D\x83\x8A\x83\x49" /* マリオ */
#define JP_MARIO_UTF8 "\xE3\x83\x9E\xE3\x83\xAA\xE3\x82\xAA"

static PortPick sPicks[PORT_PICKS_MAX] = {
    {"mario", PORT_PLAY_AS_MARIO, -1, NULL, NULL, NULL, NULL, NULL, 0, 1.0f, 1.0f, 0, 0,
     {NULL}, {NULL}, NULL,
     "Mario", "MARIO", 'o', 'O', JP_MARIO_SJIS, JP_MARIO_UTF8, 0,
     {NULL, NULL, NULL}, "",
     {NULL, NULL, NULL, NULL, NULL, NULL},
     2.2f, PORT_PLAY_AS_MARIO},
    /* (menus 0.86: Mario's own height there, ~100 px; taller, his cap covered the Start menu's rank line,
     * "Rising St...", on the TV and on the second screen; 0.9 still touched it, GitHub #87) */
    {"luigi", PORT_PLAY_AS_LUIGI, -1, "c_luigi", "c_luigi_pc", NULL, NULL, kLuigiMap, COUNT(kLuigiMap), 1.0f, 0.86f,
     0, 0,
     {"Z_1", "S_1", "W_1", "R_1", "T_1", "J_1A", "J_1B", "S_1", "S_1"},
     {"Z_1R", "S_1R", "W_1R", "R_1R", "T_1R", "J_1AR", "J_1BR", "S_1R", "S_1R"}, kLuigiModels,
     "Luigi", "LUIGI", 'i', 'I', "\x83\x8B\x83\x43\x81\x5B\x83\x57",
     "\xE3\x83\xAB\xE3\x82\xA4\xE3\x83\xBC\xE3\x82\xB8", /* ルイージ */
     0,
     {"art/icons/luigi/luigi_hud.png", "art/icons/luigi/luigi_head.png", "art/icons/luigi/luigi_emblem.png"},
     "#luigi",
     {"SFX_FLD_NPC_LUIGI_MOVE1L", "SFX_FLD_NPC_LUIGI_MOVE1R", "SFX_FLD_NPC_LUIGI_JUMP1",
      "SFX_FLD_NPC_LUIGI_LANDING1", NULL, NULL},
     2.2f, PORT_PLAY_AS_LUIGI},
    {"peach", PORT_PLAY_AS_PEACH, -1, "c_peach", "c_peach_pc", "c_peach_r", "c_peach_r_pc", kPeachMap,
     COUNT(kPeachMap), 1.0f, 0.76f, 1, 0, /* (menus: Mario's height, crown to toe; at 0.88 her crown still covered the rank line
                                      and reached the name bar, GitHub #87) */
     {"P_Z_1", "P_S_1", "P_W_1", "P_R_1", "P_T_1", "P_A_1", "P_A_2", "P_S_4", "P_A_1"},
     {"P_Z_1R", "P_S_1R", "P_W_1R", "P_R_1R", "P_T_1R", "P_A_1R", "P_A_1R", "P_S_1R", "P_A_1R"}, kPeachModels,
     "Peach", "PEACH", 'h', 'H', "\x83\x73\x81\x5B\x83\x60", "\xE3\x83\x94\xE3\x83\xBC\xE3\x83\x81", /* ピーチ */
     1,
     {"art/icons/peach/peach_hud.png", "art/icons/peach/peach_head.png", "art/icons/peach/peach_emblem.png"},
     "#peach",
     {"SFX_PEACH_MOVE1L", "SFX_PEACH_MOVE1R", NULL, "SFX_PEACH_LANDING1", NULL, NULL},
     1.8f, PORT_PLAY_AS_PEACH},
    /* (Bowser is never shown from behind: his back view walking away looked wrong, so Mario's back-facing
     * animations play as his front ones, in the field, co-op and online ghosts alike; c_koopa_r_pc is still
     * made: the character export has it) */
    {"bowser", PORT_PLAY_AS_BOWSER, -1, "c_koopa", "c_koopa_pc", NULL, "c_koopa_r_pc", kBowserMap,
     COUNT(kBowserMap), 0.7f, 0.5f, 1, 1,
     {"KPA_Z_1", "KPA_S_1", "KPA_W_1", "KPA_R_1", "KPA_T_1", "KPA_J_1A", "KPA_J_1B", "KPA_D_1", "KPA_A_1B"},
     {"KPA_Z_1", "KPA_S_1", "KPA_W_1", "KPA_R_1", "KPA_T_1", "KPA_J_1A", "KPA_J_1B", "KPA_D_1", "KPA_A_1B"},
     kBowserModels,
     "Bowser", "BOWSER", 'r', 'R', "\x83\x4E\x83\x62\x83\x70", "\xE3\x82\xAF\xE3\x83\x83\xE3\x83\x91", /* クッパ */
     0,
     {"art/icons/bowser/bowser_hud.png", "art/icons/bowser/bowser_head.png",
      "art/icons/bowser/bowser_emblem.png"},
     "#bowser",
     {"SFX_KUPPA_MOVE1", "SFX_KUPPA_MOVE2", "SFX_KUPPA_JUMP1", "SFX_KUPPA_LANDING1", "SFX_KUPPA_HIP_DROP1",
      "SFX_KUPPA_HIP_DROP2"},
     1.6f, PORT_PLAY_AS_BOWSER},
    /* (Goombella: her names are the discs' own, name_party0; she is "she", Peach's grammar; her faces and the
     * pause tab's lettering from her own icons and the tabs' letters (goombella_icons.recipe,
     * goombella_tabs.recipe); her steps, jump and landing are the partners' own sounds; her colour row is the
     * Wardrobe's Goombella hair, her model keeping the disc's textures) */
    {"goombella", PORT_PLAY_AS_GOOMBELLA, -1, "c_pkr", "c_pkr_pc", NULL, NULL, kGoombellaMap, COUNT(kGoombellaMap),
     1.0f, 1.3f, 1, 1,
     {"PKR_Z_1", "PKR_S_1", "PKR_W_1", "PKR_R_1", "PKR_T_1", "PKR_J_1A", "PKR_J_1B", "PKR_D_1", "PKR_A_2A"},
     {"PKR_Z_1", "PKR_S_1", "PKR_W_1", "PKR_R_1", "PKR_T_1", "PKR_J_1A", "PKR_J_1B", "PKR_D_1", "PKR_A_2A"},
     kGoombellaModels,
     "Goombella", "GOOMBELLA", 'a', 'A', "\x83\x4E\x83\x8A\x83\x58\x83\x60\x81\x5B\x83\x6B",
     "\xE3\x82\xAF\xE3\x83\xAA\xE3\x82\xB9\xE3\x83\x81\xE3\x83\xBC\xE3\x83\x8C", /* クリスチーヌ */
     1,
     {"art/icons/goombella/goombella_hud.png", "art/icons/goombella/goombella_head.png",
      "art/icons/goombella/goombella_emblem.png"},
     "#goombella",
     {"SFX_FLD_NPC_PARTY_MOVE1L", "SFX_FLD_NPC_PARTY_MOVE1R", "SFX_FLD_NPC_PARTY_JUMP1", "SFX_FLD_NPC_PARTY_LANDING1",
      NULL, NULL},
     2.6f, -1,
     {"Gumbrina", "Goom\xC3\xA9lie", "Goomarina", "Goombella"},
     {"GUMBRINA", "GOOM\xC3\x89LIE", "GOOMARINA", "GOOMBELLA"},
     kGoombellaNpcMap, COUNT(kGoombellaNpcMap), 1},
    /* (Yoshi: the Yoshi kid, his names the discs' own, name_party3; "he"; drawn in the colour he hatched with
     * (luigi_pc.c charModel: his model made from each colour's, c_babyyoshi_pc .. c_babyyoshi7_pc) and his faces
     * in it too (yoshi_icons.recipe, luigi_faces_aurora.c); the partners' own steps and jump) */
    {"yoshi", PORT_PLAY_AS_YOSHI, -1, "c_babyyoshi", "c_babyyoshi_pc", NULL, NULL, kYoshiMap, COUNT(kYoshiMap),
     1.0f, 1.3f, 1, 1,
     {"PYS_Z_1", "PYS_S_1", "PYS_W_1", "PYS_R_1", "PYS_T_1", "PYS_J_1A", "PYS_J_1B", "PYS_D_1", "PYS_A_2"},
     {"PYS_Z_1", "PYS_S_1", "PYS_W_1", "PYS_R_1", "PYS_T_1", "PYS_J_1A", "PYS_J_1B", "PYS_D_1", "PYS_A_2"},
     kYoshiModels,
     "Yoshi", "YOSHI", 'i', 'I', "\x83\x60\x83\x72\x83\x88\x83\x62\x83\x56\x81\x5B",
     "\xE3\x83\x81\xE3\x83\x93\xE3\x83\xA8\xE3\x83\x83\xE3\x82\xB7\xE3\x83\xBC", /* チビヨッシー */
     0,
     {"art/icons/yoshi/yoshi_hud.png", "art/icons/yoshi/yoshi_head.png", "art/icons/yoshi/yoshi_emblem.png"},
     "#yoshi",
     {"SFX_FLD_NPC_PARTY_MOVE1L", "SFX_FLD_NPC_PARTY_MOVE1R", "SFX_FLD_NPC_PARTY_JUMP1", "SFX_FLD_NPC_PARTY_LANDING1",
      NULL, NULL},
     2.6f, -1,
     {"Mini-Yoshi", "PtiYoshi", "Yoshito", "Yoshino"},
     {"MINI-YOSHI", "PTIYOSHI", "YOSHITO", "YOSHINO"},
     kYoshiNpcMap, COUNT(kYoshiNpcMap), 1},
    /* (Vivian: her names the discs' own, name_party5; "she", Peach's grammar; her faces from her own icons
     * (vivian_icons.recipe)) */
    {"vivian", PORT_PLAY_AS_VIVIAN, -1, "c_vivian", "c_vivian_pc", NULL, NULL, kVivianMap, COUNT(kVivianMap),
     1.0f, 1.1f, 1, 1,
     {"PTR_Z_1", "PTR_S_1", "PTR_W_1", "PTR_R_1", "PTR_T_1", "PTR_S_2", "PTR_S_2", "PTR_D_1", "PTR_A1_2"},
     {"PTR_Z_1", "PTR_S_1", "PTR_W_1", "PTR_R_1", "PTR_T_1", "PTR_S_2", "PTR_S_2", "PTR_D_1", "PTR_A1_2"},
     kVivianModels,
     "Vivian", "VIVIAN", 'n', 'N', "\x83\x72\x83\x72\x83\x41\x83\x93",
     "\xE3\x83\x93\xE3\x83\x93\xE3\x82\xA2\xE3\x83\xB3", /* ビビアン */
     1,
     {"art/icons/vivian/vivian_hud.png", "art/icons/vivian/vivian_head.png", "art/icons/vivian/vivian_emblem.png"},
     "#vivian",
     {"SFX_FLD_NPC_PARTY_MOVE1L", "SFX_FLD_NPC_PARTY_MOVE1R", "SFX_FLD_NPC_PARTY_JUMP1", "SFX_FLD_NPC_PARTY_LANDING1",
      NULL, NULL},
     2.0f, -1,
     {"Barbara", "Viviane", "Bibiana", "Ombretta"},
     {"BARBARA", "VIVIANE", "BIBIANA", "OMBRETTA"},
     kVivianNpcMap, COUNT(kVivianNpcMap), 1},
};
static int sCount = PORT_PICK_PACK_FIRST;

int portPickCount(void) {
    return sCount;
}

const PortPick* portPick(int i) {
    return i >= 0 && i < sCount ? &sPicks[i] : NULL;
}

int portPickBase(int i) {
    return i >= 0 && i < sCount ? sPicks[i].base : PORT_PLAY_AS_MARIO;
}

int portPickAdd(const PortPick* pick) {
    if (pick == NULL || sCount >= PORT_PICKS_MAX || pick->base < PORT_PLAY_AS_MARIO ||
        pick->base >= PORT_PICK_PACK_FIRST) {
        return -1;
    }
    sPicks[sCount] = *pick;
    return sCount++;
}

int portPlayAsPack(void) {
    const int base = portPlayAs();
    const int pack = portCharPackChosen();
    /* (a pack shows on its own base only: with another pick, or Brothers mode (the brothers as themselves), it
     * doesn't; a versus battle's text and Luigi side are the brothers' already) */
    /* (Super Paper Mario's heroes, made from the player's linked disc, show with their own Lab: spm_heroes_pc.c) */
    const int labOn = portCharPackIsSource(pack) ? portLabOn("spm_heroes") : portLabOn("char_packs");
    if (pack < 0 || !labOn || portBrothersSetting() || portVersusOn() || portCharPackPick(pack) < 0 || portPickBase(portCharPackPick(pack)) != base) {
        return -1;
    }
    return pack;
}

int portPlayAsLook(void) {
    const int pack = portPlayAsPack();
    return pack >= 0 ? portCharPackPick(pack) : portPlayAs();
}

const char* portPickName(int i, int lang, int upper, int utf8) {
    const PortPick* p = portPick(i);
    if (p == NULL) {
        return NULL;
    }
    if (p->pack >= 0) {
        return portCharPackName(p->pack, lang, upper, utf8);
    }
    if (lang == 5) {
        return utf8 ? p->nameJpUtf8 : p->nameSjis;
    }
    if (lang >= 1 && lang <= 4 && (upper ? p->namesUpper[lang - 1] : p->names[lang - 1]) != NULL) {
        /* (a name of its own in that language: UTF-8, or the European discs' Latin-1, made once) */
        static char sLatin1[PORT_PICKS_MAX][4][2][32];
        const char* u = upper ? p->namesUpper[lang - 1] : p->names[lang - 1];
        char* out = sLatin1[i][lang - 1][upper != 0];
        size_t n = 0;
        if (utf8) {
            return u;
        }
        if (out[0] == '\0') {
            for (; *u != '\0' && n + 1 < sizeof(sLatin1[0][0][0]); u++) {
                const unsigned char c = (unsigned char)*u;
                if ((c == 0xC2 || c == 0xC3) && u[1] != '\0') {
                    out[n++] = (char)(((c & 0x03) << 6) | ((unsigned char)u[1] & 0x3F));
                    u++;
                } else {
                    out[n++] = (char)c;
                }
            }
            out[n] = '\0';
        }
        return out;
    }
    return upper ? p->nameUpper : p->name;
}
