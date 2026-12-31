#include "ogs_gswin5.h"

/* 99 个已命名 opcode（yami gswin5 scw5.py OP_NAME，
   调度器 239 case 中本作实际用到集，普查见 docs/gswin5.md）。
   category/wait 为后端接线分类：wait=1 表示执行后阻塞
   （定时/输入/声音/淡入淡出，tap 可跳过定时类）。 */
static const ogs5_op_info kOps[] = {
    { 0x0009, "END", OGS5_CAT_SYSTEM, 0 },
    { 0x00C8, "SET", OGS5_CAT_SYSTEM, 0 },
    { 0x00C9, "FLAG_FILL", OGS5_CAT_SYSTEM, 0 },
    { 0x00CC, "STR_FILL", OGS5_CAT_SYSTEM, 0 },
    { 0x00CE, "CFG_SET", OGS5_CAT_SYSTEM, 0 },
    { 0x00D0, "SYS_SET", OGS5_CAT_SYSTEM, 0 },
    { 0x00D2, "CG_FLAG", OGS5_CAT_SYSTEM, 0 },
    { 0x00D3, "SYS_RESET", OGS5_CAT_SYSTEM, 0 },
    { 0x00D4, "ROOT_SET", OGS5_CAT_SYSTEM, 0 },
    { 0x00D5, "SAVE_SLOT", OGS5_CAT_SYSTEM, 0 },
    { 0x00D8, "LOAD_SLOT", OGS5_CAT_SYSTEM, 0 },
    { 0x00DD, "TITLE_EXIT", OGS5_CAT_SYSTEM, 0 },
    { 0x00DE, "CFG_APPLY", OGS5_CAT_SYSTEM, 0 },
    { 0x00DF, "WAIT", OGS5_CAT_SYSTEM, 1 },
    { 0x00E1, "KEY_WAIT", OGS5_CAT_SYSTEM, 1 },
    { 0x00E3, "STAFF_START", OGS5_CAT_SYSTEM, 0 },
    { 0x00E4, "STAFF_WAIT", OGS5_CAT_SYSTEM, 0 },
    { 0x00EB, "CFG_LAYER", OGS5_CAT_SYSTEM, 0 },
    { 0x0130, "SPR_INIT", OGS5_CAT_SPRITE, 0 },
    { 0x0133, "SPR_SIZE", OGS5_CAT_SPRITE, 0 },
    { 0x0134, "SPR_CLIP", OGS5_CAT_SPRITE, 0 },
    { 0x013A, "SPR_RECT", OGS5_CAT_SPRITE, 0 },
    { 0x013F, "SPR_PARAM", OGS5_CAT_SPRITE, 0 },
    { 0x0148, "SPR_POS", OGS5_CAT_SPRITE, 0 },
    { 0x0154, "LAYER_ANIM", OGS5_CAT_SPRITE, 0 },
    { 0x0156, "SPR_HIDE", OGS5_CAT_SPRITE, 1 },
    { 0x0168, "FADE", OGS5_CAT_SPRITE, 0 },
    { 0x0169, "UI_MODE", OGS5_CAT_SPRITE, 0 },
    { 0x016C, "SPR_GRID", OGS5_CAT_SPRITE, 0 },
    { 0x0171, "WARP_DRAW", OGS5_CAT_SPRITE, 0 },
    { 0x0178, "SPR_ALPHA", OGS5_CAT_SPRITE, 0 },
    { 0x017A, "SPR_TIME", OGS5_CAT_SPRITE, 0 },
    { 0x017C, "SPR_MOVE", OGS5_CAT_SPRITE, 0 },
    { 0x017D, "SPR_SHOW", OGS5_CAT_SPRITE, 1 },
    { 0x017F, "SPR_LOAD", OGS5_CAT_SPRITE, 0 },
    { 0x0184, "LOGO_LOAD", OGS5_CAT_SPRITE, 0 },
    { 0x0186, "BG", OGS5_CAT_SPRITE, 1 },
    { 0x0191, "BG_FADE", OGS5_CAT_SPRITE, 1 },
    { 0x019B, "BG_WAIT", OGS5_CAT_SPRITE, 1 },
    { 0x01A1, "CHR_POS", OGS5_CAT_MSG, 0 },
    { 0x01A4, "DLG_RECT", OGS5_CAT_MSG, 0 },
    { 0x01A8, "MSG", OGS5_CAT_MSG, 1 },
    { 0x01A9, "MSG_V", OGS5_CAT_MSG, 1 },
    { 0x01AF, "WIN_CLR", OGS5_CAT_MSG, 0 },
    { 0x01B0, "WIN_MODE", OGS5_CAT_MSG, 0 },
    { 0x01B2, "RESET_CLR", OGS5_CAT_MSG, 0 },
    { 0x01B3, "LOAD_CLR", OGS5_CAT_MSG, 0 },
    { 0x01B5, "WARP_CLR", OGS5_CAT_MSG, 0 },
    { 0x01BD, "GOTO", OGS5_CAT_FLOW, 0 },
    { 0x01BE, "GOTO_IF", OGS5_CAT_FLOW, 0 },
    { 0x01BF, "IF", OGS5_CAT_FLOW, 0 },
    { 0x01C0, "ELIF", OGS5_CAT_FLOW, 0 },
    { 0x01C1, "ELSE", OGS5_CAT_FLOW, 0 },
    { 0x01C2, "ENDIF", OGS5_CAT_FLOW, 0 },
    { 0x01C3, "CALL_SCR", OGS5_CAT_FLOW, 0 },
    { 0x01C4, "GOTO_LBL", OGS5_CAT_FLOW, 0 },
    { 0x01C6, "RET_SCR", OGS5_CAT_FLOW, 0 },
    { 0x01C7, "RET_MAIN", OGS5_CAT_FLOW, 0 },
    { 0x01C8, "RET_RESET", OGS5_CAT_FLOW, 0 },
    { 0x01C9, "SCENE", OGS5_CAT_FLOW, 0 },
    { 0x01CC, "SEL_START", OGS5_CAT_FLOW, 0 },
    { 0x01CD, "SEL_END", OGS5_CAT_FLOW, 1 },
    { 0x01CE, "SEL_ITEM", OGS5_CAT_FLOW, 0 },
    { 0x01D5, "BGM_PLAY", OGS5_CAT_AUDIO, 0 },
    { 0x01D6, "BGM_FADE", OGS5_CAT_AUDIO, 0 },
    { 0x01D9, "SE_LOOP", OGS5_CAT_AUDIO, 0 },
    { 0x01DA, "SE_WAIT", OGS5_CAT_AUDIO, 0 },
    { 0x01DD, "SND_FADE", OGS5_CAT_AUDIO, 0 },
    { 0x01DF, "SE_PLAY", OGS5_CAT_AUDIO, 0 },
    { 0x01E0, "SE_STOP", OGS5_CAT_AUDIO, 0 },
    { 0x01E2, "SE_WAIT_ALL", OGS5_CAT_AUDIO, 1 },
    { 0x01E3, "SND_FADE2", OGS5_CAT_AUDIO, 0 },
    { 0x01E6, "SE_STOP_ALL", OGS5_CAT_AUDIO, 0 },
    { 0x01E9, "SND_FADE3", OGS5_CAT_AUDIO, 0 },
    { 0x01F2, "MENU_INIT", OGS5_CAT_MENU, 0 },
    { 0x01F3, "SAVE_INIT", OGS5_CAT_MENU, 0 },
    { 0x01F4, "CG_INIT", OGS5_CAT_MENU, 0 },
    { 0x01F5, "MENU_ONKEY", OGS5_CAT_MENU, 0 },
    { 0x01F6, "MENU_END", OGS5_CAT_MENU, 0 },
    { 0x01F7, "MENU_GROUP", OGS5_CAT_MENU, 0 },
    { 0x01F8, "MENU_FLAG", OGS5_CAT_MENU, 0 },
    { 0x01F9, "MENU_BTN", OGS5_CAT_MENU, 0 },
    { 0x01FE, "MENU_BTN_EX", OGS5_CAT_MENU, 0 },
    { 0x01FF, "MENU_BTN_IMG", OGS5_CAT_MENU, 0 },
    { 0x0202, "MENU_SEL", OGS5_CAT_MENU, 1 },
    { 0x0206, "MENU_CANCEL", OGS5_CAT_MENU, 0 },
    { 0x0209, "MENU_PARAM", OGS5_CAT_MENU, 0 },
    { 0x020B, "TITLE_SE", OGS5_CAT_MENU, 0 },
    { 0x0213, "MENU_SCROLL", OGS5_CAT_MENU, 0 },
    { 0x0223, "ENTRY_SCR", OGS5_CAT_SYSTEM, 0 },
    { 0x0224, "CFG_OPT", OGS5_CAT_SYSTEM, 0 },
    { 0x0225, "CFG_VAL", OGS5_CAT_SYSTEM, 0 },
    { 0x022A, "TITLE_OPT", OGS5_CAT_SYSTEM, 0 },
    { 0x028B, "SAVE_DRAW", OGS5_CAT_UI, 1 },
    { 0x028C, "LOAD_UI", OGS5_CAT_UI, 1 },
    { 0x028D, "CFG_UI", OGS5_CAT_UI, 0 },
    { 0x028E, "LOAD_RUN", OGS5_CAT_UI, 0 },
    { 0x0292, "BGM_UI", OGS5_CAT_UI, 0 },
    { 0x029A, "SND_STOP_FADE", OGS5_CAT_UI, 0 },
};

const ogs5_op_info *ogs5_opcode_table(size_t *count)
{
    if (count)
        *count = sizeof(kOps) / sizeof(kOps[0]);
    return kOps;
}

const ogs5_op_info *ogs5_opcode_info(uint16_t opcode)
{
    size_t i;
    for (i = 0; i < sizeof(kOps) / sizeof(kOps[0]); i++)
        if (kOps[i].opcode == opcode)
            return &kOps[i];
    return 0;
}

const char *ogs5_opcode_name(uint16_t opcode)
{
    const ogs5_op_info *info = ogs5_opcode_info(opcode);
    return info ? info->name : 0;
}
