/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
 */

/*
 * ui_vg_admin.h — the in-game admin menu (admin system phase 2):
 * menu file etmain/ui/vg_admin.menu, data from cgame
 * (src/cgame/cg_vg_admin.c), design in docs/ADMIN.md
 * "In-game admin menu".
 */

#ifndef VANGUARD_UI_UI_VG_ADMIN_H
#define VANGUARD_UI_UI_VG_ADMIN_H

/* Console commands of the UI module (registered in ui_atoms.c). */
void UI_VgAdmin_OpenMenu_f(void);   /* vg_adminmenu: open the menu       */
void UI_VgAdmin_Init(void);         /* from UI_Init: resync the level after a UI restart (v0.13.1) */
void UI_VgAdmin_Perms_f(void);      /* vgadm_ui_perms <level> [cmd ...] (from cgame) */
void UI_VgAdmin_List_f(void);       /* vgadm_ui_list ... (from cgame)    */
/* v0.12.0 admin panel (etmain/ui/vg_adminpanel.menu) */
void UI_VgAdmin_OpenPanel_f(void);  /* vg_adminpanel: open the panel     */
void UI_VgAdmin_Out_f(void);        /* vgadm_ui_out <cmd> <hex>          */
void UI_VgAdmin_Chat_f(void);       /* vgadm_ui_chat <kind> <hex>        */
void UI_VgAdmin_Bans_f(void);       /* vgadm_ui_bans <page> <pages> <total> */
void UI_VgAdmin_Ban_f(void);        /* vgadm_ui_ban <num> <sid> <secs> <hex> <hex> <hex> */
/* v0.13.0 FUN panel (etmain/ui/vg_adminfun.menu) */
void UI_VgAdmin_Fun_f(void);        /* vgadm_ui_fun <tyranny> <all> (from cgame) */
void UI_VgAdmin_War_f(void);        /* vgadm_ui_war <funmode> <mode> <bits> (v0.14.0, from cgame) */
/* v0.14.0 BOTS panel (etmain/ui/vg_adminbots.menu) */
void UI_VgAdmin_Bot_f(void);        /* vgadm_ui_bot <13 integers> (from cgame) */

/* Feeders FEEDER_VG_ADMINPLAYERS / FEEDER_VG_ADMINMAPS and, since
 * v0.12.0, FEEDER_VG_ADMINOUT / FEEDER_VG_ADMINCHAT /
 * FEEDER_VG_ADMINBANS (menudef.h); since v0.13.1 also
 * FEEDER_VG_ADMINOUT_NARROW (the results wrapped for the admin menu
 * strip). */
int UI_VgAdmin_FeederCount(int feederID);
const char *UI_VgAdmin_FeederItemText(int feederID, int index, int column);
void UI_VgAdmin_FeederSelection(int feederID, int index);

/**
 * @brief "uiScript vgAdmin <action> [arg]" from the menu: builds the
 *        "!command <slot> ..." client command and sends it. args points
 *        behind "vgAdmin".
 */
void UI_VgAdmin_Script(char **args);

/* v0.16.0: shared helpers of ui_vg_admin.c for the BANNERS / LEVELS
 * pages (ui_vg_admin_pages.c). */
void UI_VgAdmin_SendLine(const char *line);                  /* client command to the server */
void UI_VgAdmin_NoteText(const char *text);                  /* note in console + results    */
void UI_VgAdmin_Safe(const char *in, char *out, int size);   /* typed text, command-line safe */
void UI_VgAdmin_OpenByName(const char *menuName);            /* open with the level check    */
void UI_VgAdmin_HexArgText(int arg, char *out, int size);    /* hex argument -> clean text   */

/* v0.16.0 BANNERS / LEVELS pages (ui_vg_admin_pages.c). */
void UI_VgPages_Init(void);
qboolean UI_VgPages_Open(const char *which);                 /* "banners" / "levels"          */
qboolean UI_VgPages_Script(const char *action);              /* uiScript vgAdmin bnr... / lvl... */
int UI_VgPages_FeederCount(int feederID);                    /* -1 = not a page feeder        */
const char *UI_VgPages_FeederItemText(int feederID, int index, int column); /* NULL = not ours */
qboolean UI_VgPages_FeederSelection(int feederID, int index);
void UI_VgPages_Bnrs_f(void);    /* vgadm_ui_bnrs <on> <interval> <order> <count> <writable> */
void UI_VgPages_Bnr_f(void);     /* vgadm_ui_bnr <8 ints> <hex text> <hex text_de>           */
void UI_VgPages_Lvls_f(void);    /* vgadm_ui_lvls <mylevel> <canedit> <writable> <count> <letters> */
void UI_VgPages_Lvl_f(void);     /* vgadm_ui_lvl <level> <admins> <letters> <hex name> <hex greeting> */
void UI_VgPages_Lvlah_f(void);   /* vgadm_ui_lvlah <level> <page> <pages> <total>            */
void UI_VgPages_Lvla_f(void);    /* vgadm_ui_lvla <level> <sid> <slot> <hex name>            */

#endif /* VANGUARD_UI_UI_VG_ADMIN_H */
