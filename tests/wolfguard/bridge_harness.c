/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * bridge_harness.c — runs the REAL bridge provider (wg_bridge.c and its
 * I/O, codec and crypto files, unchanged) against a fake game host, so
 * the whole mod side of the protocol can be tested against an agent
 * without building or starting the game. Used by run_bridge_e2e.sh
 * with tools/wg_test_agent.py on the other end (Linux/macOS).
 *
 * The fake host plays a tiny "map": slot 0 is a human with a cl_guid,
 * slot 1 a bot. Every 10 ms "frame" it feeds usercmds for both, a shot
 * and a hit now and then, and one check finding, then calls the
 * provider's frame hook — the same order of calls qagame makes.
 * Everything the provider logs or prints goes to stdout prefixed with
 * LOG:/CON:/ACT:, which the shell script greps.
 *
 * Usage: bridge_harness <socket> <seconds> [flood]
 *   flood: 20 human slots at full usercmd rate, to fill the queue while
 *   the agent stalls (drop-policy test).
 *
 * v0.9.0 (enforcement path): the fake host also offers act_ex and
 * serverinfo_set like wg_host.c. act_ex prints ACT:... and carries out
 * every tier (the real host's message formatting and drop are tested on
 * the rig; here the bridge side is under test). A non-zero
 * client_connect prints REJECT:slot=N — that is the deny cache at work.
 * The deny cache file lives under $WG_HOME/vanguard/wolfguard/ (cvar
 * fs_homepath), so the scripts can test persistence across runs.
 *
 * POSIX only (nanosleep, clock_gettime); it is a test tool, not part of
 * qagame.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "wg_interface.h"

static const char *s_path;
static int         s_slots = 2;       /* connected slots (flood: 20)   */
static long        s_start;

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void h_log(wg_log_level_t lvl, const char *text)
{
	printf("LOG:%d:%s\n", (int)lvl, text);
	fflush(stdout);
}

/* Same policy as wg_host.c today: OBSERVED/FLAGGED carried out (0),
 * KICK and above refused (1). */
static int h_act(int c, wg_ban_tier_t t, const char *id, const char *reason)
{
	printf("ACT:client=%d tier=%d ban=%s reason=%s\n", c, (int)t, id ? id : "-",
	       reason ? reason : "");
	fflush(stdout);
	return t >= WG_TIER_KICK ? 1 : 0;
}

/* v0.9.0 act_ex: print everything the bridge passes, carry it out. */
static int h_act_ex(int c, wg_ban_tier_t t, const char *id, const char *reason,
                    unsigned long until, int flags, const char *src)
{
	printf("ACT:client=%d tier=%d ban=%s reason=%s until=%lu flags=%d src=%s\n", c, (int)t,
	       id ? id : "-", reason ? reason : "", until, flags, src ? src : "-");
	fflush(stdout);
	return 0;
}

static int h_serverinfo_set(const char *key, const char *value)
{
	printf("INFO:%s=%s\n", key, value);
	fflush(stdout);
	return 0;
}

static int h_cvar_get(const char *name, char *buf, int size)
{
	const char *v = "";

	if (!strcmp(name, "wg_bridge"))
	{
		v = s_path;
	}
	else if (!strcmp(name, "mapname"))
	{
		v = "harness";
	}
	else if (!strcmp(name, "net_port"))
	{
		v = "27960";
	}
	else if (!strcmp(name, "wg_integrity"))
	{
		v = "ok";
	}
	else if (!strcmp(name, "fs_homepath"))
	{
		v = getenv("WG_HOME") ? getenv("WG_HOME") : "/nonexistent";
	}
	else if (!strcmp(name, "fs_game"))
	{
		v = "vanguard";
	}
	strncpy(buf, v, (size_t)size - 1);
	buf[size - 1] = '\0';
	return (int)strlen(buf);
}

static int h_client_info(int c, wg_client_info_t *out)
{
	memset(out, 0, sizeof(*out));
	if (c < 0 || c >= 64)
	{
		return 1;
	}
	if (c >= s_slots)
	{
		return 0;   /* free slot: connected 0 */
	}
	out->connected = 2;
	out->isBot     = (c == 1) ? 1 : 0;
	out->team      = 1 + (c % 2);
	/* Name and IP are filled like the real host does — the test checks
	 * that the bridge never forwards them. */
	strcpy(out->name, "SecretName");
	strcpy(out->ip, "10.1.2.3");
	if (c != 1)
	{
		sprintf(out->guid, "%032X", c + 0xABCDEF);
	}
	return 0;
}

static int h_trace(int a, int b)
{
	(void)a;
	(void)b;
	return 1;
}

static int h_level_time(void)
{
	return (int)(now_ms() - s_start);
}

static int h_real_time(void)
{
	return (int)(now_ms() - s_start) + 100000;
}

static void h_console_print(const char *t)
{
	printf("CON:%s\n", t);
	fflush(stdout);
}

static int h_cmd_args(char *buf, int size)
{
	strncpy(buf, "wg_test_cmd hello agent", (size_t)size - 1);
	buf[size - 1] = '\0';
	return (int)strlen(buf);
}

static int h_session_id(int c, char *buf, int size)
{
	if (c < 0 || c >= s_slots)
	{
		buf[0] = '\0';
		return 0;
	}
	sprintf(buf, "%08x", 0x5e550000 + c);
	(void)size;
	return 8;
}

static const wg_host_t s_host =
{
	WG_API_VERSION, sizeof(wg_host_t), h_log, h_act, h_cvar_get, h_client_info, h_trace,
	h_level_time, h_real_time, h_console_print, h_cmd_args, h_session_id,
	h_act_ex, h_serverinfo_set
};

static void sleep_ms(long ms)
{
	struct timespec ts;

	ts.tv_sec  = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000L;
	nanosleep(&ts, NULL);
}

int main(int argc, char **argv)
{
	const wg_interface_t *p = WG_GetProvider();
	wg_init_info_t       info;
	wg_usercmd_t         u;
	wg_fire_t            f;
	wg_damage_t          d;
	long                 end, frame = 0, maxFrame = 0;
	int                  c, secs;

	if (argc < 3)
	{
		fprintf(stderr, "usage: %s <socket> <seconds> [flood]\n", argv[0]);
		return 2;
	}
	s_path = argv[1];
	secs   = atoi(argv[2]);
	if (argc > 3 && !strcmp(argv[3], "flood"))
	{
		s_slots = 20;
	}
	s_start = now_ms();

	memset(&info, 0, sizeof(info));
	info.mapname    = "harness";
	info.modVersion = "v0.9.0-harness";
	info.mode       = "cup-orthodox";
	info.netcode    = "cup";
	if (p->init(&s_host, &info) != 0)
	{
		printf("init failed\n");
		return 1;
	}
	printf("STATE:%s\n", p->state_text());

	for (c = 0; c < s_slots; c++)
	{
		if (p->client_connect(c, "\\rate\\25000\\snaps\\20", 1, c == 1) != 0)
		{
			/* Refused (deny cache): the game never begins this client. */
			printf("REJECT:slot=%d\n", c);
			fflush(stdout);
			continue;
		}
		p->client_begin(c);
	}

	end = now_ms() + secs * 1000L;
	while (now_ms() < end)
	{
		long t0 = now_ms(), dt;

		frame++;
		for (c = 0; c < s_slots; c++)
		{
			/* ~125 cmds/s per player in flood mode, 1 per frame else. */
			int k, reps = (s_slots > 2) ? 2 : 1;

			for (k = 0; k < reps; k++)
			{
				memset(&u, 0, sizeof(u));
				u.clientNum     = c;
				u.levelTime     = h_level_time();
				u.serverTime    = u.levelTime + 50;
				u.msec          = 8;
				u.viewangles[1] = (float)((frame * 3 + c) % 360) - 180.0f;
				u.isBot         = (c == 1);
				if (p->usercmd)
				{
					p->usercmd(&u);
				}
			}
		}
		if (frame % 10 == 0 && p->weapon_fire)
		{
			memset(&f, 0, sizeof(f));
			f.clientNum = 0;
			f.levelTime = h_level_time();
			f.weapon    = 8;
			p->weapon_fire(&f);
		}
		if (frame % 20 == 0 && p->damage)
		{
			memset(&d, 0, sizeof(d));
			d.attacker  = 0;
			d.target    = 1;
			d.levelTime = h_level_time();
			d.damage    = 18;
			d.distance  = 512.0f;
			p->damage(&d);
		}
		if (frame == 150)
		{
			p->check(0, "turn_rate", 120, 90);
			p->client_userinfo_changed(0, "\\name\\SecretName\\ip\\10.1.2.3\\rate\\5000\\snaps\\20");
			p->console_command("wg_test_cmd");
		}
		p->frame(h_level_time());
		dt = now_ms() - t0;
		if (dt > maxFrame)
		{
			maxFrame = dt;
		}
		sleep_ms(10);
	}

	p->client_disconnect(0);
	p->frame(h_level_time());
	printf("STATE:%s\n", p->state_text());
	p->print_status();
	printf("MAXFRAME_MS:%ld\n", maxFrame);
	p->shutdown(0);
	return 0;
}
