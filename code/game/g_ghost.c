// StarCraft-inspired Ghost kit for NeonArena (OpenArena).
// Activate with g_neonwave_ghost 1. Commands: cloak, emp, lockdown, nuke.
#include "g_local.h"
#include "g_neonwave.h"

#ifdef NEONARENA_MOD

#define GH_ENERGY_MAX		100
#define GH_ENERGY_START		60
#define GH_ENERGY_KILL		15
#define GH_REGEN_MS		1000
#define GH_REGEN_AMT		4
#define GH_DRAIN_AMT		5

// Ghost Loadouts (v1.2)
#define GH_LOADOUT_INFILTRATOR	0
#define GH_LOADOUT_SABOTEUR	1
#define GH_LOADOUT_SPECTRE	2
#define GH_LOADOUT_COUNT	3

static int gh_cvar_start;
static int gh_cvar_max;
static int gh_cvar_regen;
static int gh_cvar_drain = GH_DRAIN_AMT;
static qboolean gh_announced;

static void GH_ReadCvars( void ) {
	char buf[8];
	trap_Cvar_VariableStringBuffer( "g_ghost_energy_start", buf, sizeof(buf) );
	gh_cvar_start = atoi( buf );
	if ( gh_cvar_start <= 0 ) gh_cvar_start = GH_ENERGY_START;
	trap_Cvar_VariableStringBuffer( "g_ghost_energy_max", buf, sizeof(buf) );
	gh_cvar_max = atoi( buf );
	if ( gh_cvar_max <= 0 ) gh_cvar_max = GH_ENERGY_MAX;
	trap_Cvar_VariableStringBuffer( "g_ghost_regen_amt", buf, sizeof(buf) );
	gh_cvar_regen = atoi( buf );
	if ( gh_cvar_regen <= 0 ) gh_cvar_regen = GH_REGEN_AMT;
	trap_Cvar_VariableStringBuffer( "g_ghost_drain_amt", buf, sizeof(buf) );
	gh_cvar_drain = atoi( buf );
	if ( gh_cvar_drain <= 0 ) gh_cvar_drain = GH_DRAIN_AMT;
}
#define GH_CLOAK_COST		25
#define GH_AMBUSH_MS		2000
#define GH_EMP_COST		35
#define GH_EMP_CD		25000
#define GH_EMP_RADIUS		400
#define GH_EMP_STUN		1500
#define GH_EMP_SPEED		1600
#define GH_LOCK_COST		50
#define GH_LOCK_CD		20000
#define GH_LOCK_MS		4000
#define GH_LOCK_SPEED		900
#define GH_NUKE_COST		85
#define GH_NUKE_CD			45000
#define GH_NUKE_PAINT		1500
#define GH_NUKE_INBOUND		4000
#define GH_NUKE_RADIUS		600
#define GH_NUKE_BOSS_PCT	40
#define GH_NUKE_SELF_DMG	40
#define GH_MULTISCAN_COST	30
#define GH_MULTISCAN_CD		3000
#define GH_MULTISCAN_RADIUS	500
#define GH_MOVE_CANCEL		24
#define GH_DETECT_RANGE		400
#define GH_SWARM_MS		4000
#define GH_FLEE_SPEED		420
#define GH_WARN_MS		800
#define GH_HUD_NONE		0
#define GH_HUD_CLOAKED		1
#define GH_HUD_AMBUSH		2
#define GH_HUD_SCAN		3
#define GH_HUD_DETECTED		4
#define GH_HUD_DESIGNATING	5
#define GH_HUD_NUKE		6
#define GH_LOCK_LIGHT		( 40 | ( 230 << 8 ) | ( 255 << 16 ) | ( 200 << 24 ) )
#define GH_DET_LIGHT		( 255 | ( 30 << 8 ) | ( 20 << 16 ) | ( 180 << 24 ) )

static int gh_energy[MAX_CLIENTS];
static int gh_lastRegen[MAX_CLIENTS];
static int gh_empUntil[MAX_CLIENTS];
static int gh_stunUntil[MAX_CLIENTS];
static int gh_lockUntil[MAX_CLIENTS];
static int gh_lockCdUntil[MAX_CLIENTS];
static int gh_lockFlying[MAX_CLIENTS];
static int gh_lockPaid[MAX_CLIENTS];
static int gh_ambushUntil[MAX_CLIENTS];
static int gh_nukeCdUntil[MAX_CLIENTS];
static int gh_multiCdUntil[MAX_CLIENTS];
static int gh_paintUntil[MAX_CLIENTS];
static int gh_boomAt[MAX_CLIENTS];
static int gh_lastNukeSec[MAX_CLIENTS];
static int gh_lastLaser[MAX_CLIENTS];
static vec3_t gh_nukePos[MAX_CLIENTS];
static vec3_t gh_paintOrigin[MAX_CLIENTS];
static int gh_swarmUntil;
static int gh_coneStart[MAX_CLIENTS];
static int gh_inCone[MAX_CLIENTS];
static int gh_lastWarn[MAX_CLIENTS];
static int gh_turretWarn;
static int gh_turretLastThink;

/*
 * Per-wave playtest stats: one "GhostStats:" line per human Ghost in
 * games.log at every wave end (cleared / failed / victory), plus one
 * "GhostWave:" header. tools/ghost-stats.py turns them into a per-kit
 * balance table. The accounting helpers work on a ghStats_t so the
 * g_ghost_statstest probe can drive them headless.
 */
#define GH_AB_CLOAK		0
#define GH_AB_EMP		1
#define GH_AB_LOCK		2
#define GH_AB_NUKE		3
#define GH_AB_SCAN		4
#define GH_AB_COUNT		5

typedef struct {
	qboolean active;		/* counting this wave */
	int lastTime;			/* level.time of the last tick */
	int startTime;
	int loadout;
	int shots0, hits0;		/* accuracy baselines at wave start */
	int timeMs;
	int cloakMs;			/* time cloaked */
	int capMs;				/* time at max energy (regen wasted) */
	int energyMs;			/* sum of energy * ms, for the average */
	int energyMin;
	int kills, deaths;
	int ambush, ambushHits;	/* 2x shots fired / landed */
	int breaks[GH_BRK_COUNT];
	int casts[GH_AB_COUNT];
	int spent[GH_AB_COUNT];	/* energy, net of lockdown refunds */
	int lockHits, lockMiss;
	int empStuns;			/* bots stunned by this player's EMPs */
	int reveals;			/* detector reveals */
	int noEnergy;			/* ability presses refused for energy */
} ghStats_t;

static ghStats_t gh_stats[MAX_CLIENTS];
static int gh_statsWave;
static qboolean gh_waveOpen;

static const char *gh_brkNames[GH_BRK_COUNT] = {
	"manual", "shot", "dmg", "drain", "det", "abil", "other"
};
static const char *gh_abNames[GH_AB_COUNT] = { "cloak", "emp", "lock", "nuke", "scan" };

static void GH_StBegin( ghStats_t *s, int now, int loadout, int energy, int shots, int hits ) {
	memset( s, 0, sizeof( *s ) );
	s->active = qtrue;
	s->startTime = now;
	s->lastTime = now;
	s->loadout = loadout;
	s->energyMin = energy;
	s->shots0 = shots;
	s->hits0 = hits;
}

/* Advance the clocks to `now` with the state of the last interval. */
static void GH_StTick( ghStats_t *s, int now, int energy, int max, qboolean cloaked ) {
	int dt;
	if ( !s->active ) {
		return;
	}
	dt = now - s->lastTime;
	s->lastTime = now;
	if ( dt <= 0 ) {
		return;
	}
	s->timeMs += dt;
	s->energyMs += energy * dt;
	if ( cloaked ) {
		s->cloakMs += dt;
	}
	if ( energy >= max ) {
		s->capMs += dt;
	}
	if ( energy < s->energyMin ) {
		s->energyMin = energy;
	}
}

static void GH_StCast( ghStats_t *s, int ab, int cost ) {
	if ( !s->active ) return;
	s->casts[ab]++;
	s->spent[ab] += cost;
}

static void GH_StBreak( ghStats_t *s, int reason ) {
	if ( !s->active ) return;
	if ( reason < 0 || reason >= GH_BRK_COUNT ) reason = GH_BRK_OTHER;
	s->breaks[reason]++;
}

static ghStats_t *GH_St( int id ) {
	static ghStats_t dummy;	/* inactive sink for out-of-range ids */
	if ( id < 0 || id >= MAX_CLIENTS ) {
		dummy.active = qfalse;
		return &dummy;
	}
	return &gh_stats[id];
}

/* One key=value line; times in tenths of a second, energy average whole. */
static void GH_StFormat( const ghStats_t *s, int wave, const char *result, int client,
		int shots, int hits, char *out, int size ) {
	int i, avg;
	avg = s->timeMs > 0 ? s->energyMs / s->timeMs : s->energyMin;
	Com_sprintf( out, size,
		"wave=%i result=%s client=%i kit=%i time=%i t_cloak=%i t_cap=%i e_avg=%i e_min=%i "
		"kills=%i deaths=%i shots=%i hits=%i ambush=%i ambush_hits=%i "
		"emp_stuns=%i lock_hits=%i lock_miss=%i reveals=%i noenergy=%i",
		wave, result, client, s->loadout, s->timeMs / 100, s->cloakMs / 100, s->capMs / 100,
		avg, s->energyMin, s->kills, s->deaths, shots, hits, s->ambush, s->ambushHits,
		s->empStuns, s->lockHits, s->lockMiss, s->reveals, s->noEnergy );
	for ( i = 0; i < GH_AB_COUNT; i++ ) {
		Q_strcat( out, size, va( " %s=%i/%i", gh_abNames[i], s->casts[i], s->spent[i] ) );
	}
	for ( i = 0; i < GH_BRK_COUNT; i++ ) {
		Q_strcat( out, size, va( " brk_%s=%i", gh_brkNames[i], s->breaks[i] ) );
	}
}

static qboolean GH_CvarOn( void ) {
	char buf[8];
	trap_Cvar_VariableStringBuffer( "g_neonwave_ghost", buf, sizeof(buf) );
	return atoi( buf ) != 0;
}

qboolean NW_GhostActive( void ) {
	return ( g_gametype.integer == GT_NEONWAVE ) && GH_CvarOn();
}

qboolean NW_GhostSwarmActive( void ) {
	return gh_swarmUntil > level.time;
}

qboolean NW_GhostSeesInvis( gentity_t *viewer ) {
	if ( !NW_GhostActive() ) {
		return qfalse;
	}
	if ( gh_swarmUntil > level.time ) {
		return qtrue;
	}
	if ( !viewer || !viewer->client ) {
		return qfalse;
	}
	if ( viewer->client->pers.neonwaveDetector ) {
		return qtrue;
	}
	if ( viewer->client->pers.neonwaveBoss && NW_BossPhase() >= 2 ) {
		return qtrue;
	}
	return qfalse;
}

static int GH_Id( gentity_t *ent ) {
	return (int)( ent - g_entities );
}

static const char *GH_LoadoutName( int lo );
static void GH_SetLoadout( gentity_t *ent, int loadout );
static void GH_PrintKitHint( gentity_t *ent );

static void GH_Sound( gentity_t *ent, char *path ) {
	if ( !ent ) {
		return;
	}
	G_AddEvent( ent, EV_GENERAL_SOUND, G_SoundIndex( path ) );
}

static qboolean GH_Cloaked( gentity_t *ent ) {
	return ent->client && ent->client->ps.powerups[PW_INVIS] > level.time;
}

qboolean NW_GhostLocked( gentity_t *ent ) {
	int id;
	if ( !NW_GhostActive() || !ent || !ent->client ) {
		return qfalse;
	}
	id = GH_Id( ent );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return qfalse;
	}
	return gh_lockUntil[id] > level.time;
}

qboolean NW_GhostAmbush( gentity_t *ent ) {
	int id;
	if ( !NW_GhostActive() || !ent || !ent->client ) {
		return qfalse;
	}
	id = GH_Id( ent );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return qfalse;
	}
	if ( gh_ambushUntil[id] <= level.time ) {
		return qfalse;
	}
	gh_ambushUntil[id] = 0;
	GH_St( id )->ambush++;
	trap_SendServerCommand( id, "cp \"AMBUSH\n\"" );
	GH_Sound( ent, "sound/feedback/hit.wav" );
	return qtrue;
}

void NW_GhostBreakCloakBy( gentity_t *ent, int reason ) {
	int id;
	if ( !ent || !ent->client ) {
		return;
	}
	if ( !NW_GhostActive() ) {
		return;
	}
	id = GH_Id( ent );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return;
	}
	if ( GH_Cloaked( ent ) ) {
		GH_StBreak( GH_St( id ), reason );
		gh_ambushUntil[id] = level.time + GH_AMBUSH_MS;
		GH_Sound( ent, "sound/ghost_cloak_off.wav" );
	}
	ent->client->ps.powerups[PW_INVIS] = 0;
	if ( gh_paintUntil[id] > level.time ) {
		gh_paintUntil[id] = 0;
		trap_SendServerCommand( id, "cp \"NUKE CANCELLED\n\"" );
	}
}

void NW_GhostBreakCloak( gentity_t *ent ) {
	NW_GhostBreakCloakBy( ent, GH_BRK_OTHER );
}

void NW_GhostReset( void ) {
	gh_announced = qfalse;
}

static void GH_EmpCostAndCd( int loadout, int *cost, int *cd );
static int GH_LockCost( int loadout );
static void GH_StatsProbe( void );

/* Loadout starting energy, clamped to the server-side energy max. */
static int GH_LoadoutStartEnergy( int loadout ) {
	int energy;
	switch ( loadout ) {
		case GH_LOADOUT_INFILTRATOR: energy = 80; break;
		case GH_LOADOUT_SABOTEUR: energy = 70; break;
		case GH_LOADOUT_SPECTRE: energy = 90; break;
		default: energy = gh_cvar_start; break;
	}
	if ( energy > gh_cvar_max ) {
		energy = gh_cvar_max;
	}
	return energy;
}

void NW_GhostAnnounceKit( void ) {
	char buf[8];
	int lo, energy;

	if ( !NW_GhostActive() || gh_announced ) {
		return;
	}
	GH_ReadCvars();
	trap_Cvar_VariableStringBuffer( "g_ghost_loadout", buf, sizeof( buf ) );
	lo = atoi( buf );
	if ( lo < 0 || lo >= GH_LOADOUT_COUNT ) {
		lo = 0;
	}
	/* Headless runs never reach NW_GhostSpawn, so the cycle has to land here. */
	trap_Cvar_VariableStringBuffer( "g_ghost_cycletest", buf, sizeof( buf ) );
	if ( atoi( buf ) ) {
		lo = ( lo + 1 ) % GH_LOADOUT_COUNT;
		trap_Cvar_Set( "g_ghost_cycletest", "0" );
		trap_Cvar_Set( "g_ghost_loadout", va( "%i", lo ) );
		G_Printf( "Ghost: loadout set to %i (%s)\n", lo, GH_LoadoutName( lo ) );
	}
	energy = GH_LoadoutStartEnergy( lo );
	G_Printf( "Ghost: kit ENERGY=%i (loadout %i)\n", energy, lo );
	G_Printf( "Ghost: kit joined the Ghost team (loadout %i)\n", lo );
	G_Printf( "Ghost: kit drain=%i/s regen=%i/s max=%i\n", gh_cvar_drain, gh_cvar_regen, gh_cvar_max );
	/* Headless EMP-cost probe (the cast needs a live bolt, so probe here). */
	trap_Cvar_VariableStringBuffer( "g_ghost_emptest", buf, sizeof( buf ) );
	if ( atoi( buf ) ) {
		int emCost, emCd;
		GH_EmpCostAndCd( lo, &emCost, &emCd );
		trap_Cvar_Set( "g_ghost_emptest", "0" );
		G_Printf( "Ghost: EMP cost=%i cd=%i (loadout %i)\n", emCost, emCd, lo );
	}
	/* Headless lockdown-cost probe (the cast needs a live bolt). */
	trap_Cvar_VariableStringBuffer( "g_ghost_locktest", buf, sizeof( buf ) );
	if ( atoi( buf ) ) {
		trap_Cvar_Set( "g_ghost_locktest", "0" );
		G_Printf( "Ghost: LOCK cost=%i cd=%i (loadout %i)\n", GH_LockCost( lo ), GH_LOCK_CD, lo );
	}
	trap_Cvar_VariableStringBuffer( "g_ghost_statstest", buf, sizeof( buf ) );
	if ( atoi( buf ) ) {
		trap_Cvar_Set( "g_ghost_statstest", "0" );
		GH_StatsProbe();
	}
	if ( lo == GH_LOADOUT_SPECTRE ) {
		G_Printf( "Ghost: hint SPECTRE H emp  K lock  N nuke  M scan\n" );
	} else if ( lo == GH_LOADOUT_SABOTEUR ) {
		G_Printf( "Ghost: hint SABOTEUR J cloak  H emp  K lock\n" );
	} else {
		G_Printf( "Ghost: hint INFILTRATOR J cloak  H emp  K lock\n" );
	}
	gh_announced = qtrue;
}

void NW_GhostSpawn( gentity_t *ent ) {
	int id;
	char buf[8];
	if ( !ent || !ent->client ) {
		return;
	}
	if ( !NW_GhostActive() ) {
		return;
	}
	if ( ent->r.svFlags & SVF_BOT ) {
		return;
	}
	GH_ReadCvars();
	// Apply g_ghost_loadout cvar if set (0=Infiltrator, 1=Saboteur, 2=Spectre)
	trap_Cvar_VariableStringBuffer( "g_ghost_loadout", buf, sizeof( buf ) );
	if ( buf[0] ) {
		int lo = atoi( buf );
		if ( lo >= 0 && lo < GH_LOADOUT_COUNT ) {
			ent->client->pers.ghostLoadout = lo;
		}
	}
	trap_Cvar_VariableStringBuffer( "g_ghost_cycletest", buf, sizeof( buf ) );
	if ( atoi( buf ) ) {
		int lo = ( ent->client->pers.ghostLoadout + 1 ) % GH_LOADOUT_COUNT;
		trap_Cvar_Set( "g_ghost_cycletest", "0" );
		GH_SetLoadout( ent, lo );
	}
	id = GH_Id( ent );
	// Loadout-specific starting energy
	gh_energy[id] = GH_LoadoutStartEnergy( ent->client->pers.ghostLoadout );
	G_Printf( "Ghost: %s ENERGY=%i (loadout %i)\n", ent->client->pers.netname, gh_energy[id], ent->client->pers.ghostLoadout );
	gh_lastRegen[id] = level.time;
	gh_empUntil[id] = 0;
	gh_lockUntil[id] = 0;
	gh_lockCdUntil[id] = 0;
	gh_lockFlying[id] = 0;
	gh_lockPaid[id] = 0;
	gh_ambushUntil[id] = 0;
	gh_nukeCdUntil[id] = 0;
	gh_multiCdUntil[id] = 0;
	gh_paintUntil[id] = 0;
	gh_boomAt[id] = 0;
	gh_lastNukeSec[id] = 0;
	gh_coneStart[id] = 0;
	gh_inCone[id] = 0;
	ent->client->ps.powerups[PW_INVIS] = 0;
	ent->client->ps.stats[STAT_GHOST_ENERGY] = gh_energy[id];
	ent->client->ps.stats[STAT_GHOST_CDS] = 0;
	ent->client->ps.stats[STAT_GHOST_ST] = ( ent->client->pers.ghostLoadout << 16 );
	G_Printf( "Ghost: %s joined the Ghost team (loadout %i)\n", ent->client->pers.netname, ent->client->pers.ghostLoadout );
	GH_PrintKitHint( ent );
	/* Joined mid-wave: count from now. A respawn keeps the running stats. */
	if ( gh_waveOpen && !gh_stats[id].active ) {
		GH_StBegin( &gh_stats[id], level.time, ent->client->pers.ghostLoadout, gh_energy[id],
			ent->client->accuracy_shots, ent->client->accuracy_hits );
	}
}

void NW_GhostOnKill( gentity_t *attacker ) {
	int id;
	if ( !NW_GhostActive() ) {
		return;
	}
	if ( !attacker || !attacker->client ) {
		return;
	}
	if ( attacker->r.svFlags & SVF_BOT ) {
		return;
	}
	id = GH_Id( attacker );
	if ( GH_St( id )->active ) {
		GH_St( id )->kills++;
	}
	gh_energy[id] += GH_ENERGY_KILL;
	if ( gh_energy[id] > gh_cvar_max ) {
		gh_energy[id] = gh_cvar_max;
	}
}

static const char *GH_LoadoutName( int lo ) {
	if ( lo == GH_LOADOUT_SABOTEUR ) {
		return "SABOTEUR";
	}
	if ( lo == GH_LOADOUT_SPECTRE ) {
		return "SPECTRE";
	}
	return "INFILTRATOR";
}

static void GH_PrintKitHint( gentity_t *ent ) {
	int id, lo;
	const char *name;
	const char *keys;
	if ( !ent || !ent->client ) {
		return;
	}
	id = GH_Id( ent );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return;
	}
	lo = ent->client->pers.ghostLoadout;
	name = GH_LoadoutName( lo );
	if ( lo == GH_LOADOUT_SPECTRE ) {
		keys = "H emp  K lock  N nuke  M scan";
	} else {
		keys = "J cloak  H emp  K lock";
	}
	G_Printf( "Ghost: hint %s %s\n", name, keys );
	if ( ent->r.svFlags & SVF_BOT ) {
		return;
	}
	trap_SendServerCommand( id, va( "cp \"GHOST: %s\n%s\nL kit  RMB zoom\n\"", name, keys ) );
}

static void GH_SetLoadout( gentity_t *ent, int loadout ) {
	int id;
	const char *name;
	id = GH_Id( ent );
	if ( id < 0 || id >= MAX_CLIENTS || !ent->client ) {
		return;
	}
	if ( loadout < 0 || loadout >= GH_LOADOUT_COUNT ) {
		return;
	}
	ent->client->pers.ghostLoadout = loadout;
	trap_Cvar_Set( "g_ghost_loadout", va( "%i", loadout ) );
	name = GH_LoadoutName( loadout );
	G_Printf( "Ghost: loadout set to %i (%s)\n", loadout, name );
	trap_SendServerCommand( id, va( "print \"Ghost loadout set to: %s  (L next kit)\\n\"", name ) );
	GH_PrintKitHint( ent );
}

static int GH_SecLeft( int until ) {
	int ms;
	ms = until - level.time;
	if ( ms <= 0 ) {
		return 0;
	}
	ms = ( ms + 999 ) / 1000;
	if ( ms > 255 ) {
		ms = 255;
	}
	return ms;
}

static void GH_SyncHud( gentity_t *ent ) {
	int id, cloakLeft, empCd, nukeCd, lockCd, empS, lockS, nukeS, cloakS;
	int st, nukeSec, multiS, loadout;
	id = GH_Id( ent );
	cloakLeft = 0;
	if ( GH_Cloaked( ent ) ) {
		cloakLeft = gh_energy[id] * 1000 / gh_cvar_drain;
		if ( cloakLeft < 1 ) {
			cloakLeft = 1;
		}
	}
	empCd = gh_empUntil[id] - level.time;
	if ( empCd < 0 ) empCd = 0;
	nukeCd = gh_nukeCdUntil[id] - level.time;
	if ( nukeCd < 0 ) nukeCd = 0;
	lockCd = gh_lockCdUntil[id] - level.time;
	if ( lockCd < 0 ) lockCd = 0;
	empS = GH_SecLeft( gh_empUntil[id] );
	lockS = GH_SecLeft( gh_lockCdUntil[id] );
	nukeS = GH_SecLeft( gh_nukeCdUntil[id] );
	cloakS = ( cloakLeft + 999 ) / 1000;
	if ( cloakS > 255 ) cloakS = 255;
	st = GH_HUD_NONE;
	nukeSec = 0;
	if ( gh_paintUntil[id] > level.time ) {
		st = GH_HUD_DESIGNATING;
		trap_Cvar_Set( "g_ghost_status", "DESIGNATING" );
	} else if ( gh_boomAt[id] > level.time ) {
		nukeSec = GH_SecLeft( gh_boomAt[id] );
		st = GH_HUD_NUKE;
		trap_Cvar_Set( "g_ghost_status", va( "NUKE %i", nukeSec ) );
	} else if ( gh_swarmUntil > level.time ) {
		st = GH_HUD_DETECTED;
		trap_Cvar_Set( "g_ghost_status", "DETECTED" );
	} else if ( gh_inCone[id] ) {
		st = GH_HUD_SCAN;
		trap_Cvar_Set( "g_ghost_status", "SCANNING" );
	} else if ( cloakLeft > 0 ) {
		st = GH_HUD_CLOAKED;
		trap_Cvar_Set( "g_ghost_status", "CLOAKED" );
	} else if ( gh_ambushUntil[id] > level.time ) {
		st = GH_HUD_AMBUSH;
		trap_Cvar_Set( "g_ghost_status", "AMBUSH" );
	} else {
		trap_Cvar_Set( "g_ghost_status", "" );
	}
	multiS = GH_SecLeft( gh_multiCdUntil[id] );
	loadout = ent->client->pers.ghostLoadout;
	if ( loadout < 0 ) {
		loadout = 0;
	}
	if ( loadout > 255 ) {
		loadout = 255;
	}
	ent->client->ps.stats[STAT_GHOST_ENERGY] = gh_energy[id];
	ent->client->ps.stats[STAT_GHOST_CDS] = empS | ( lockS << 8 ) | ( nukeS << 16 ) | ( cloakS << 24 );
	ent->client->ps.stats[STAT_GHOST_ST] = st | ( nukeSec << 8 ) | ( loadout << 16 ) | ( multiS << 24 );
	trap_Cvar_Set( "g_ghost_energy", va( "%i", gh_energy[id] ) );
	trap_Cvar_Set( "g_ghost_cloakms", va( "%i", cloakLeft ) );
	trap_Cvar_Set( "g_ghost_empcd", va( "%i", empCd ) );
	trap_Cvar_Set( "g_ghost_nukecd", va( "%i", nukeCd ) );
	trap_Cvar_Set( "g_ghost_lockcd", va( "%i", lockCd ) );
}

static void GH_LockBeam( gentity_t *bot ) {
	gentity_t *tent;
	vec3_t top;
	VectorCopy( bot->r.currentOrigin, top );
	top[2] += 96;
	tent = G_TempEntity( bot->r.currentOrigin, EV_RAILTRAIL );
	VectorCopy( top, tent->s.origin2 );
	tent->s.eventParm = 255;
	tent->s.clientNum = bot->s.number;
}

static void GH_WarnLaser( gentity_t *det, gentity_t *hum, int *lastWarn ) {
	gentity_t *tent;
	if ( !lastWarn ) {
		return;
	}
	if ( level.time - *lastWarn < 200 ) {
		return;
	}
	*lastWarn = level.time;
	tent = G_TempEntity( hum->r.currentOrigin, EV_RAILTRAIL );
	VectorCopy( det->r.currentOrigin, tent->s.origin2 );
	tent->s.eventParm = 255;
	tent->s.clientNum = det->s.number;
}

static void GH_NukeLaser( int id ) {
	gentity_t *tent;
	vec3_t sky;
	if ( level.time - gh_lastLaser[id] < 200 ) {
		return;
	}
	gh_lastLaser[id] = level.time;
	VectorCopy( gh_nukePos[id], sky );
	sky[2] += 1024;
	tent = G_TempEntity( gh_nukePos[id], EV_RAILTRAIL );
	VectorCopy( sky, tent->s.origin2 );
	tent->s.eventParm = 255;
	tent->s.clientNum = id;
}

static void GH_FleeBots( int id ) {
	int i;
	gentity_t *bot;
	vec3_t dir;
	float dist;
	for ( i = 0; i < level.maxclients; i++ ) {
		bot = &g_entities[i];
		if ( !bot->inuse || !bot->client ) continue;
		if ( !( bot->r.svFlags & SVF_BOT ) ) continue;
		if ( bot->health <= 0 ) continue;
		if ( gh_lockUntil[i] > level.time ) continue;
		VectorSubtract( bot->r.currentOrigin, gh_nukePos[id], dir );
		dist = VectorLength( dir );
		if ( dist < 8.0f ) {
			dir[0] = 1;
			dir[1] = 0;
			dir[2] = 0;
			dist = 1;
		}
		if ( dist > GH_NUKE_RADIUS + 192 ) {
			continue;
		}
		VectorNormalize( dir );
		VectorScale( dir, GH_FLEE_SPEED, bot->client->ps.velocity );
		bot->client->ps.velocity[2] += 60;
	}
}

static void GH_StunBot( gentity_t *bot, int ms ) {
	int id;
	id = GH_Id( bot );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return;
	}
	gh_stunUntil[id] = level.time + ms;
	VectorClear( bot->client->ps.velocity );
	bot->client->ps.pm_time = ms;
	bot->client->ps.pm_flags |= PMF_TIME_KNOCKBACK;
}

void NW_GhostEmpBurst( vec3_t origin, gentity_t *owner ) {
	int i;
	gentity_t *bot;
	gentity_t *tent;
	vec3_t d, up;
	float dist;

	tent = G_TempEntity( origin, EV_MISSILE_MISS );
	tent->s.weapon = WP_PLASMAGUN;
	VectorSet( up, 0, 0, 1 );
	tent->s.eventParm = DirToByte( up );
	if ( owner ) {
		G_AddEvent( owner, EV_GENERAL_SOUND, G_SoundIndex( "sound/weapons/plasma/plasmx1a.wav" ) );
	}

	for ( i = 0; i < level.maxclients; i++ ) {
		bot = &g_entities[i];
		if ( !bot->inuse || !bot->client ) continue;
		if ( !( bot->r.svFlags & SVF_BOT ) ) continue;
		if ( bot->health <= 0 ) continue;
		VectorSubtract( bot->r.currentOrigin, origin, d );
		dist = VectorLength( d );
		if ( dist > GH_EMP_RADIUS ) continue;
		bot->client->ps.stats[STAT_ARMOR] = 0;
		GH_StunBot( bot, GH_EMP_STUN );
		if ( owner && owner->client ) {
			GH_St( GH_Id( owner ) )->empStuns++;
		}
	}
}

static void GH_EmpThink( gentity_t *ent ) {
	NW_GhostEmpBurst( ent->r.currentOrigin, ent->parent );
	ent->classname = "ghost_emp_x";
	G_FreeEntity( ent );
}

void Cmd_GhostCloak_f( gentity_t *ent ) {
	int id;
	if ( !NW_GhostActive() ) {
		trap_SendServerCommand( ent - g_entities, "print \"Ghost kit off (g_neonwave_ghost 0)\n\"" );
		return;
	}
	if ( !ent->client || ent->health <= 0 ) {
		return;
	}
	id = GH_Id( ent );
	// Loadout check: Spectre has no cloak
	if ( ent->client->pers.ghostLoadout == GH_LOADOUT_SPECTRE ) {
		trap_SendServerCommand( id, "cp \"CLOAK NOT AVAILABLE\n\"" );
		return;
	}
	if ( GH_Cloaked( ent ) ) {
		NW_GhostBreakCloakBy( ent, GH_BRK_MANUAL );
		trap_SendServerCommand( id, "cp \"DECLOAKED\n\"" );
		return;
	}
	if ( gh_energy[id] < GH_CLOAK_COST ) {
		GH_St( id )->noEnergy++;
		trap_SendServerCommand( id, "print \"Not enough energy for cloak\n\"" );
		return;
	}
	gh_energy[id] -= GH_CLOAK_COST;
	GH_StCast( GH_St( id ), GH_AB_CLOAK, GH_CLOAK_COST );
	gh_lastRegen[id] = level.time;
	ent->client->ps.powerups[PW_INVIS] = level.time + 3600000;
	trap_SendServerCommand( id, "cp \"CLOAKED\n\"" );
	GH_Sound( ent, "sound/ghost_cloak_on.wav" );
}

/* EMP cost and cooldown per loadout — shared by the cast path and tests. */
static void GH_EmpCostAndCd( int loadout, int *cost, int *cd ) {
	if ( loadout == GH_LOADOUT_SABOTEUR ) {
		*cost = GH_EMP_COST - 10;
		*cd = GH_EMP_CD - 3000;
	} else {
		*cost = GH_EMP_COST;
		*cd = GH_EMP_CD;
	}
}

void Cmd_GhostEmp_f( gentity_t *ent ) {
	int id;
	int cost, cd;
	vec3_t forward, right, up, muzzle;
	gentity_t *bolt;
	if ( !NW_GhostActive() ) {
		trap_SendServerCommand( ent - g_entities, "print \"Ghost kit off (g_neonwave_ghost 0)\n\"" );
		return;
	}
	if ( !ent->client || ent->health <= 0 ) {
		return;
	}
	id = GH_Id( ent );
	// Loadout-specific EMP: Saboteur has lower cost and shorter CD
	GH_EmpCostAndCd( ent->client->pers.ghostLoadout, &cost, &cd );
	if ( gh_empUntil[id] > level.time ) {
		return;
	}
	if ( gh_energy[id] < cost ) {
		GH_St( id )->noEnergy++;
		trap_SendServerCommand( id, "print \"Not enough energy for EMP\n\"" );
		return;
	}
	gh_energy[id] -= cost;
	GH_StCast( GH_St( id ), GH_AB_EMP, cost );
	gh_empUntil[id] = level.time + cd;
	G_Printf( "Ghost: EMP cast cost=%i cd=%i (loadout %i)\n", cost, cd, ent->client->pers.ghostLoadout );
	NW_GhostBreakCloakBy( ent, GH_BRK_ABILITY );
	AngleVectors( ent->client->ps.viewangles, forward, right, up );
	CalcMuzzlePoint( ent, forward, right, up, muzzle );
	bolt = fire_plasma( ent, muzzle, forward );
	bolt->classname = "ghost_emp";
	bolt->damage = 0;
	bolt->splashDamage = 0;
	bolt->splashRadius = 0;
	bolt->think = GH_EmpThink;
	bolt->nextthink = level.time + 3000;
	VectorScale( forward, GH_EMP_SPEED, bolt->s.pos.trDelta );
	SnapVector( bolt->s.pos.trDelta );
	trap_SendServerCommand( id, "cp \"EMP\n\"" );
	GH_Sound( ent, "sound/ghost_emp.wav" );
}

/* Lockdown cost per loadout — shared by cast, miss-refund and tests. */
static int GH_LockCost( int loadout ) {
	if ( loadout == GH_LOADOUT_SABOTEUR ) {
		return GH_LOCK_COST - 15;
	}
	return GH_LOCK_COST;
}

static void GH_LockRefund( gentity_t *owner ) {
	int id;
	if ( !owner || !owner->client ) {
		return;
	}
	id = GH_Id( owner );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return;
	}
	if ( !gh_lockFlying[id] ) {
		return;
	}
	gh_lockFlying[id] = 0;
	{
		int back = gh_lockPaid[id] ? gh_lockPaid[id] : GH_LOCK_COST;
		ghStats_t *st = GH_St( id );
		gh_energy[id] += back;
		if ( st->active ) {
			st->lockMiss++;
			st->spent[GH_AB_LOCK] -= back;
		}
	}
	gh_lockPaid[id] = 0;
	if ( gh_energy[id] > gh_cvar_max ) {
		gh_energy[id] = gh_cvar_max;
	}
	trap_SendServerCommand( id, "print \"Lockdown missed\n\"" );
}

static qboolean GH_IsTurret( gentity_t *ent ) {
	return ent && ent->inuse && ent->classname
		&& !Q_stricmp( ent->classname, "ghost_detector_turret" );
}

static void GH_LockTarget( gentity_t *owner, gentity_t *targ ) {
	int oid, tid;
	oid = GH_Id( owner );
	if ( GH_St( oid )->active ) {
		GH_St( oid )->lockHits++;
	}
	gh_lockFlying[oid] = 0;
	gh_lockPaid[oid] = 0;
	gh_lockCdUntil[oid] = level.time + GH_LOCK_CD;
	targ->s.constantLight = GH_LOCK_LIGHT;
	GH_LockBeam( targ );
	trap_SendServerCommand( -1, "cp \"LOCKED\n\"" );
	GH_Sound( owner, "sound/ghost_lock.wav" );
	if ( GH_IsTurret( targ ) ) {
		targ->timestamp = level.time + GH_LOCK_MS;
		G_Printf( "Ghost: lockdown on Detector Turret\n" );
		return;
	}
	tid = GH_Id( targ );
	gh_lockUntil[tid] = level.time + GH_LOCK_MS;
	VectorClear( targ->client->ps.velocity );
	targ->client->ps.pm_time = GH_LOCK_MS;
	targ->client->ps.pm_flags |= PMF_TIME_KNOCKBACK;
	targ->client->ps.weaponTime = GH_LOCK_MS;
	G_Printf( "Ghost: lockdown on %s\n", targ->client->pers.netname );
}

static void GH_LockThink( gentity_t *ent ) {
	GH_LockRefund( ent->parent );
	ent->classname = "ghost_lock_x";
	G_FreeEntity( ent );
}

void NW_GhostLockImpact( gentity_t *bolt, gentity_t *other ) {
	gentity_t *owner;
	qboolean mech;
	owner = bolt->parent;
	mech = qfalse;
	if ( GH_IsTurret( other ) && other->health > 0 ) {
		mech = qtrue;
	} else if ( other && other->inuse && other->client && other->health > 0
			&& ( other->r.svFlags & SVF_BOT )
			&& ( other->client->pers.neonwaveBoss || other->client->pers.neonwaveDetector ) ) {
		mech = qtrue;
	}
	if ( mech && owner && owner->client ) {
		GH_LockTarget( owner, other );
	} else {
		GH_LockRefund( owner );
	}
}

void Cmd_GhostLockdown_f( gentity_t *ent ) {
	int id;
	int cost;
	vec3_t forward, right, up, muzzle;
	gentity_t *bolt;
	if ( !NW_GhostActive() ) {
		trap_SendServerCommand( ent - g_entities, "print \"Ghost kit off (g_neonwave_ghost 0)\n\"" );
		return;
	}
	if ( !ent->client || ent->health <= 0 ) {
		return;
	}
	id = GH_Id( ent );
	// Loadout-specific Lockdown cost (shared with the miss-refund)
	cost = GH_LockCost( ent->client->pers.ghostLoadout );
	if ( gh_lockCdUntil[id] > level.time ) {
		return;
	}
	if ( gh_lockFlying[id] ) {
		return;
	}
	if ( gh_energy[id] < cost ) {
		GH_St( id )->noEnergy++;
		trap_SendServerCommand( id, "print \"Not enough energy for lockdown\n\"" );
		return;
	}
	gh_energy[id] -= cost;
	GH_StCast( GH_St( id ), GH_AB_LOCK, cost );
	gh_lockFlying[id] = 1;
	gh_lockPaid[id] = cost;
	NW_GhostBreakCloakBy( ent, GH_BRK_ABILITY );
	AngleVectors( ent->client->ps.viewangles, forward, right, up );
	CalcMuzzlePoint( ent, forward, right, up, muzzle );
	bolt = fire_rocket( ent, muzzle, forward );
	bolt->classname = "ghost_lock";
	bolt->damage = 0;
	bolt->splashDamage = 0;
	bolt->splashRadius = 0;
	bolt->think = GH_LockThink;
	bolt->nextthink = level.time + 2500;
	VectorScale( forward, GH_LOCK_SPEED, bolt->s.pos.trDelta );
	SnapVector( bolt->s.pos.trDelta );
	trap_SendServerCommand( id, "cp \"LOCKDOWN\n\"" );
	GH_Sound( ent, "sound/weapons/rocket/rocklf1a.wav" );
}

void Cmd_GhostNuke_f( gentity_t *ent ) {
	int id;
	vec3_t forward, right, up, muzzle, end;
	trace_t tr;
	if ( !NW_GhostActive() ) {
		trap_SendServerCommand( ent - g_entities, "print \"Ghost kit off (g_neonwave_ghost 0)\n\"" );
		return;
	}
	if ( !ent->client || ent->health <= 0 ) {
		return;
	}
	id = GH_Id( ent );
	// Loadout check: only Spectre has nuke
	if ( ent->client->pers.ghostLoadout != GH_LOADOUT_SPECTRE ) {
		trap_SendServerCommand( id, "cp \"NUKE NOT AVAILABLE\n\"" );
		return;
	}
	if ( gh_paintUntil[id] > level.time || gh_boomAt[id] > level.time ) {
		return;
	}
	if ( gh_nukeCdUntil[id] > level.time ) {
		return;
	}
	if ( gh_energy[id] < GH_NUKE_COST ) {
		GH_St( id )->noEnergy++;
		trap_SendServerCommand( id, "print \"Not enough energy for nuke (need 85)\n\"" );
		return;
	}
	gh_energy[id] -= GH_NUKE_COST;
	GH_StCast( GH_St( id ), GH_AB_NUKE, GH_NUKE_COST );
	AngleVectors( ent->client->ps.viewangles, forward, right, up );
	VectorCopy( ent->s.pos.trBase, muzzle );
	muzzle[2] += ent->client->ps.viewheight;
	VectorMA( muzzle, 8192, forward, end );
	trap_Trace( &tr, muzzle, NULL, NULL, end, ent->s.number, MASK_SHOT );
	VectorCopy( tr.endpos, gh_nukePos[id] );
	VectorCopy( ent->r.currentOrigin, gh_paintOrigin[id] );
	gh_paintUntil[id] = level.time + GH_NUKE_PAINT;
	gh_lastNukeSec[id] = 0;
	gh_lastLaser[id] = 0;
	trap_SendServerCommand( -1, "cp \"DESIGNATING — STAND STILL\n\"" );
	GH_Sound( ent, "sound/ghost_nuke.wav" );
}

static void GH_Detonate( gentity_t *ent, int id ) {
	gentity_t *tent;
	gentity_t *targ;
	vec3_t dir, up;
	int i, dmg;
	float dist;

	tent = G_TempEntity( gh_nukePos[id], EV_MISSILE_MISS );
	tent->s.weapon = WP_BFG;
	VectorSet( up, 0, 0, 1 );
	tent->s.eventParm = DirToByte( up );
	G_AddEvent( ent, EV_GENERAL_SOUND, G_SoundIndex( "sound/weapons/bfg/bfg_hum.wav" ) );

	for ( i = 0; i < level.num_entities; i++ ) {
		targ = &g_entities[i];
		if ( !targ->inuse || !targ->takedamage ) continue;
		if ( !targ->client ) continue;
		VectorSubtract( targ->r.currentOrigin, gh_nukePos[id], dir );
		dist = VectorLength( dir );
		if ( dist > GH_NUKE_RADIUS ) continue;
		if ( targ->r.svFlags & SVF_BOT ) {
			if ( targ->client->pers.neonwaveBoss ) {
				dmg = targ->client->pers.maxHealth * GH_NUKE_BOSS_PCT / 100;
				if ( dmg < 1 ) dmg = 1;
			} else {
				dmg = 10000;
			}
		} else {
			dmg = GH_NUKE_SELF_DMG;
		}
		G_Damage( targ, ent, ent, dir, gh_nukePos[id], dmg, DAMAGE_RADIUS, MOD_BFG );
	}
	trap_SendServerCommand( -1, "cp \"NUCLEAR STRIKE\n\"" );
	G_Printf( "Ghost: nuke detonated by %s\n", ent->client->pers.netname );
}

static void GH_ScanCloak( gentity_t *det, vec3_t fwd, int *lastWarn ) {
	int h;
	gentity_t *hum;
	vec3_t toH;
	float dist, cone;

	for ( h = 0; h < level.maxclients; h++ ) {
		hum = &g_entities[h];
		if ( !hum->inuse || !hum->client ) continue;
		if ( hum->r.svFlags & SVF_BOT ) continue;
		if ( hum->health <= 0 ) continue;
		if ( hum->client->ps.powerups[PW_INVIS] <= level.time ) continue;
		VectorSubtract( hum->r.currentOrigin, det->r.currentOrigin, toH );
		dist = VectorLength( toH );
		if ( dist > GH_DETECT_RANGE ) continue;
		if ( dist < 8.0f ) {
			cone = 1.0f;
		} else {
			VectorNormalize( toH );
			cone = DotProduct( fwd, toH );
		}
		if ( cone < 0.76f ) continue;
		if ( !gh_inCone[h] && gh_coneStart[h] == 0 ) {
			gh_coneStart[h] = level.time;
			trap_SendServerCommand( h, "cp \"SCANNING\n\"" );
			GH_Sound( hum, "sound/ghost_scan.wav" );
		}
		gh_inCone[h] = 1;
		GH_WarnLaser( det, hum, lastWarn );
		if ( level.time - gh_coneStart[h] >= GH_WARN_MS ) {
			NW_GhostBreakCloakBy( hum, GH_BRK_DETECTOR );
			if ( gh_stats[h].active ) {
				gh_stats[h].reveals++;
			}
			gh_swarmUntil = level.time + GH_SWARM_MS;
			gh_inCone[h] = 0;
			gh_coneStart[h] = 0;
			trap_SendServerCommand( -1, "cp \"DETECTED\n\"" );
			G_Printf( "Ghost: detector revealed client %i\n", h );
		}
	}
}

static void GH_TurretDie( gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int meansOfDeath ) {
	G_Printf( "Ghost: detector turret destroyed\n" );
	self->takedamage = qfalse;
	self->r.contents = 0;
	self->s.constantLight = 0;
	self->think = G_FreeEntity;
	self->nextthink = level.time + 50;
	self->classname = "ghost_detector_turret_x";
}

static void GH_TurretPickOrigin( vec3_t out ) {
	gentity_t *spot, *hum, *best;
	float bestMin, nearest, d;
	vec3_t delta;
	int h;

	best = NULL;
	bestMin = -1.0f;
	spot = NULL;
	while ( ( spot = G_Find( spot, FOFS( classname ), "info_player_deathmatch" ) ) != NULL ) {
		nearest = 999999.0f;
		for ( h = 0; h < level.maxclients; h++ ) {
			hum = &g_entities[h];
			if ( !hum->inuse || !hum->client ) continue;
			if ( hum->r.svFlags & SVF_BOT ) continue;
			if ( hum->health <= 0 ) continue;
			VectorSubtract( spot->s.origin, hum->r.currentOrigin, delta );
			d = VectorLength( delta );
			if ( d < nearest ) {
				nearest = d;
			}
		}
		if ( nearest > bestMin ) {
			bestMin = nearest;
			best = spot;
		}
	}
	if ( best ) {
		VectorCopy( best->s.origin, out );
		out[2] += 8.0f;
	} else {
		VectorSet( out, 0, 0, 48 );
	}
}

void NW_GhostSpawnTurret( int wave ) {
	gentity_t *t, *old;
	vec3_t org;

	if ( !NW_GhostActive() || wave < 8 ) {
		return;
	}
	old = NULL;
	while ( ( old = G_Find( old, FOFS( classname ), "ghost_detector_turret" ) ) != NULL ) {
		old->classname = "ghost_detector_turret_x";
		old->think = G_FreeEntity;
		old->nextthink = level.time + 1;
		old->r.contents = 0;
		trap_UnlinkEntity( old );
	}
	GH_TurretPickOrigin( org );
	t = G_Spawn();
	t->classname = "ghost_detector_turret";
	t->s.eType = ET_GENERAL;
	t->s.modelindex = G_ModelIndex( "models/weapons2/rocketl/rocketl.md3" );
	t->s.constantLight = GH_DET_LIGHT;
	VectorCopy( org, t->s.origin );
	VectorCopy( org, t->r.currentOrigin );
	VectorCopy( org, t->s.pos.trBase );
	t->s.pos.trType = TR_STATIONARY;
	VectorSet( t->r.mins, -16, -16, 0 );
	VectorSet( t->r.maxs, 16, 16, 40 );
	t->r.contents = CONTENTS_BODY;
	t->clipmask = MASK_SOLID;
	t->takedamage = qtrue;
	t->health = 120;
	t->die = GH_TurretDie;
	t->timestamp = 0;
	trap_LinkEntity( t );
	G_Printf( "NeonWave: DETECTOR turret (wave %i)\n", wave );
}

static void GH_DetectorThink( void ) {
	int i, h;
	int delta;
	gentity_t *det;
	vec3_t fwd, right, up;

	delta = level.time - gh_turretLastThink;
	if ( delta <= 0 || delta > 200 ) {
		delta = 50;
	}
	gh_turretLastThink = level.time;

	for ( h = 0; h < level.maxclients; h++ ) {
		gh_inCone[h] = 0;
	}
	for ( i = 0; i < level.maxclients; i++ ) {
		det = &g_entities[i];
		if ( !det->inuse || !det->client ) continue;
		if ( !det->client->pers.neonwaveDetector ) continue;
		if ( det->health <= 0 ) continue;
		if ( gh_lockUntil[i] > level.time ) continue;
		det->s.constantLight = GH_DET_LIGHT;
		AngleVectors( det->client->ps.viewangles, fwd, right, up );
		GH_ScanCloak( det, fwd, &gh_lastWarn[i] );
	}
	for ( i = MAX_CLIENTS; i < level.num_entities; i++ ) {
		det = &g_entities[i];
		if ( !GH_IsTurret( det ) ) continue;
		if ( det->health <= 0 ) continue;
		if ( det->timestamp > level.time ) {
			det->s.constantLight = GH_LOCK_LIGHT;
			if ( ( level.time % 200 ) < 50 ) {
				GH_LockBeam( det );
			}
			continue;
		}
		det->s.angles[YAW] += 0.04f * delta;
		if ( det->s.angles[YAW] > 360.0f ) {
			det->s.angles[YAW] -= 360.0f;
		}
		VectorCopy( det->s.angles, det->s.apos.trBase );
		det->s.constantLight = GH_DET_LIGHT;
		AngleVectors( det->s.angles, fwd, right, up );
		GH_ScanCloak( det, fwd, &gh_turretWarn );
	}
	for ( h = 0; h < level.maxclients; h++ ) {
		if ( !gh_inCone[h] ) {
			gh_coneStart[h] = 0;
		}
	}
}

void NW_GhostFrame( void ) {
	int i, id, sec;
	gentity_t *ent;
	float moved;
	vec3_t d;
	qboolean cloaked;
	if ( !NW_GhostActive() ) {
		return;
	}
	GH_DetectorThink();
	for ( i = 0; i < level.maxclients; i++ ) {
		ent = &g_entities[i];
		if ( !ent->inuse || !ent->client ) continue;
		if ( ent->r.svFlags & SVF_BOT ) {
			if ( gh_stunUntil[i] > level.time || gh_lockUntil[i] > level.time ) {
				VectorClear( ent->client->ps.velocity );
				ent->client->ps.pm_flags |= PMF_TIME_KNOCKBACK;
				if ( ent->client->ps.pm_time < 50 ) {
					ent->client->ps.pm_time = 50;
				}
				if ( gh_lockUntil[i] > level.time ) {
					ent->client->ps.weaponTime = 80;
					ent->s.constantLight = GH_LOCK_LIGHT;
					if ( ( level.time % 200 ) < 50 ) {
						GH_LockBeam( ent );
					}
				}
			}
			continue;
		}
		if ( ent->client->pers.connected != CON_CONNECTED ) continue;
		id = i;
		if ( gh_lastRegen[id] == 0 ) {
			gh_lastRegen[id] = level.time;
		}
		cloaked = GH_Cloaked( ent );
		/* stats: the interval since the last frame had this state */
		GH_StTick( &gh_stats[id], level.time, gh_energy[id], gh_cvar_max, cloaked );
		if ( level.time - gh_lastRegen[id] >= GH_REGEN_MS ) {
			if ( cloaked ) {
				int drained = gh_energy[id] < gh_cvar_drain ? gh_energy[id] : gh_cvar_drain;
				gh_energy[id] -= gh_cvar_drain;
				if ( gh_stats[id].active ) {
					gh_stats[id].spent[GH_AB_CLOAK] += drained;
				}
				if ( gh_energy[id] <= 0 ) {
					gh_energy[id] = 0;
					NW_GhostBreakCloakBy( ent, GH_BRK_DRAIN );
					cloaked = qfalse;
					trap_SendServerCommand( id, "cp \"DECLOAKED\n\"" );
				}
			} else {
				gh_energy[id] += gh_cvar_regen;
				if ( gh_energy[id] > gh_cvar_max ) {
					gh_energy[id] = gh_cvar_max;
				}
			}
			gh_lastRegen[id] = level.time;
		}
		if ( gh_paintUntil[id] > 0 ) {
			VectorSubtract( ent->r.currentOrigin, gh_paintOrigin[id], d );
			moved = VectorLength( d );
			if ( ent->health <= 0 || moved > GH_MOVE_CANCEL ) {
				gh_paintUntil[id] = 0;
				trap_SendServerCommand( id, "cp \"NUKE CANCELLED\n\"" );
			} else if ( level.time >= gh_paintUntil[id] ) {
				gh_paintUntil[id] = 0;
				gh_boomAt[id] = level.time + GH_NUKE_INBOUND;
				gh_nukeCdUntil[id] = level.time + GH_NUKE_CD;
				gh_lastNukeSec[id] = 5;
				trap_SendServerCommand( -1, "cp \"NUKE INBOUND\n\"" );
			} else {
				GH_NukeLaser( id );
			}
		}
		if ( gh_boomAt[id] > level.time ) {
			sec = ( gh_boomAt[id] - level.time + 999 ) / 1000;
			if ( sec != gh_lastNukeSec[id] && sec > 0 ) {
				gh_lastNukeSec[id] = sec;
				trap_SendServerCommand( -1, va( "cp \"NUKE %i\n\"", sec ) );
			}
			GH_NukeLaser( id );
			GH_FleeBots( id );
		} else if ( gh_boomAt[id] > 0 && level.time >= gh_boomAt[id] ) {
			gh_boomAt[id] = 0;
			GH_Detonate( ent, id );
		}
		GH_SyncHud( ent );
	}
}

void Cmd_GhostLoadout_f( gentity_t *ent ) {
	int id;
	int loadout;
	const char *name;
	char arg[8];
	if ( !NW_GhostActive() || !ent || !ent->client ) {
		return;
	}
	id = GH_Id( ent );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return;
	}
	if ( trap_Argc() < 2 ) {
		name = GH_LoadoutName( ent->client->pers.ghostLoadout );
		trap_SendServerCommand( id, va( "print \"Current Ghost loadout: %s\\n\"", name ) );
		trap_SendServerCommand( id, "print \"Usage: loadout next | loadout <0|1|2>  (L cycles)\\n\"" );
		GH_PrintKitHint( ent );
		return;
	}
	trap_Argv( 1, arg, sizeof( arg ) );
	if ( !Q_stricmp( arg, "next" ) || !Q_stricmp( arg, "cycle" ) ) {
		GH_SetLoadout( ent, ( ent->client->pers.ghostLoadout + 1 ) % GH_LOADOUT_COUNT );
		return;
	}
	loadout = atoi( arg );
	if ( loadout < 0 || loadout >= GH_LOADOUT_COUNT ) {
		trap_SendServerCommand( id, "print \"Invalid loadout. Use next, 0, 1, or 2.\\n\"" );
		return;
	}
	GH_SetLoadout( ent, loadout );
}

void Cmd_GhostMultiScan_f( gentity_t *ent ) {
	int id;
	int i;
	vec3_t pos;
	if ( !NW_GhostActive() || !ent || !ent->client ) {
		return;
	}
	id = GH_Id( ent );
	if ( id < 0 || id >= MAX_CLIENTS ) {
		return;
	}
	// Loadout check: only Spectre has multiscan
	if ( ent->client->pers.ghostLoadout != GH_LOADOUT_SPECTRE ) {
		trap_SendServerCommand( id, "cp \"MULTI-SCAN NOT AVAILABLE\n\"" );
		return;
	}
	if ( gh_multiCdUntil[id] > level.time ) {
		trap_SendServerCommand( id, va( "cp \"MULTI-SCAN READY IN %i\n\"", ( gh_multiCdUntil[id] - level.time + 999 ) / 1000 ) );
		return;
	}
	if ( gh_energy[id] < GH_MULTISCAN_COST ) {
		GH_St( id )->noEnergy++;
		trap_SendServerCommand( id, "cp \"NOT ENOUGH ENERGY\n\"" );
		return;
	}
	gh_energy[id] -= GH_MULTISCAN_COST;
	GH_StCast( GH_St( id ), GH_AB_SCAN, GH_MULTISCAN_COST );
	gh_multiCdUntil[id] = level.time + GH_MULTISCAN_CD;
	VectorCopy( ent->r.currentOrigin, pos );
	// Reveal all cloaked units in radius
	for ( i = 0; i < level.num_entities; i++ ) {
		gentity_t *target = &g_entities[i];
		if ( !target->inuse || !target->client ) continue;
		if ( target == ent ) continue;
		if ( Distance( pos, target->r.currentOrigin ) > GH_MULTISCAN_RADIUS ) continue;
		// Reveal cloaked units
		if ( target->client->ps.powerups[PW_INVIS] > level.time ) {
			target->client->ps.powerups[PW_INVIS] = 0;
			trap_SendServerCommand( -1, va( "cp \"%s DETECTED\n\"", target->client->pers.netname ) );
		}
	}
	// Grant damage bonus for 2 seconds
	ent->client->pers.ghostMultiScan = level.time + 2000;
	trap_SendServerCommand( id, "cp \"MULTI-SCAN ACTIVE\n\"" );
	G_AddEvent( ent, EV_GENERAL_SOUND, G_SoundIndex( "sound/weapons/railgun/railgf1a.wav" ) );
}

/* ---- per-wave stats: hooks from g_neonwave.c / g_combat.c / g_weapon.c ---- */

static qboolean GH_IsHumanGhost( gentity_t *ent ) {
	return ent && ent->inuse && ent->client && !( ent->r.svFlags & SVF_BOT )
		&& ent->client->pers.connected == CON_CONNECTED;
}

void NW_GhostWaveStart( int wave ) {
	int i;
	gentity_t *ent;
	if ( !NW_GhostActive() ) {
		return;
	}
	gh_statsWave = wave;
	gh_waveOpen = qtrue;
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		gh_stats[i].active = qfalse;
		ent = &g_entities[i];
		if ( i >= level.maxclients || !GH_IsHumanGhost( ent ) ) continue;
		GH_StBegin( &gh_stats[i], level.time, ent->client->pers.ghostLoadout, gh_energy[i],
			ent->client->accuracy_shots, ent->client->accuracy_hits );
	}
}

/* result: "cleared", "failed" or "victory". Logs once per open wave. */
void NW_GhostWaveEnd( const char *result ) {
	int i, n;
	gentity_t *ent;
	char line[640];
	if ( !NW_GhostActive() || !gh_waveOpen ) {
		return;
	}
	gh_waveOpen = qfalse;
	n = 0;
	for ( i = 0; i < level.maxclients; i++ ) {
		ghStats_t *st = &gh_stats[i];
		if ( !st->active ) continue;
		ent = &g_entities[i];
		if ( GH_IsHumanGhost( ent ) ) {
			GH_StTick( st, level.time, gh_energy[i], gh_cvar_max, GH_Cloaked( ent ) );
			GH_StFormat( st, gh_statsWave, result, i,
				ent->client->accuracy_shots - st->shots0, ent->client->accuracy_hits - st->hits0,
				line, sizeof( line ) );
			G_LogPrintf( "GhostStats: %s\n", line );
			n++;
		}
		st->active = qfalse;
	}
	G_LogPrintf( "GhostWave: wave=%i result=%s ghosts=%i\n", gh_statsWave, result, n );
}

void NW_GhostOnDeath( gentity_t *ent ) {
	int id;
	if ( !NW_GhostActive() || !ent || !ent->client ) {
		return;
	}
	id = GH_Id( ent );
	if ( GH_St( id )->active ) {
		GH_St( id )->deaths++;
	}
}

/* An ambush (2x) rail shot hit something. */
void NW_GhostAmbushHit( gentity_t *ent ) {
	if ( !NW_GhostActive() || !ent || !ent->client ) {
		return;
	}
	if ( GH_St( GH_Id( ent ) )->active ) {
		GH_St( GH_Id( ent ) )->ambushHits++;
	}
}

/*
 * Headless probe (g_ghost_statstest 1): a fixed, scripted wave through the
 * same accounting and format code the live hooks use. Test 127 pins the
 * line, so a change to the counters or the format shows up there.
 */
static void GH_StatsProbe( void ) {
	ghStats_t st;
	char line[640];
	GH_StBegin( &st, 10000, GH_LOADOUT_SABOTEUR, 70, 5, 2 );
	GH_StTick( &st, 12000, 70, 100, qfalse );		/* 2 s at 70 */
	GH_StCast( &st, GH_AB_CLOAK, GH_CLOAK_COST );
	GH_StTick( &st, 15000, 45, 100, qtrue );		/* 3 s cloaked at 45 */
	st.spent[GH_AB_CLOAK] += 15;					/* 3 s of drain at 5/s */
	GH_StBreak( &st, GH_BRK_SHOT );
	st.ambush++;
	st.ambushHits++;
	st.kills += 2;
	GH_StCast( &st, GH_AB_EMP, 25 );
	st.empStuns += 3;
	GH_StBreak( &st, GH_BRK_DETECTOR );
	st.reveals++;
	GH_StCast( &st, GH_AB_LOCK, 35 );
	st.lockMiss++;
	st.spent[GH_AB_LOCK] -= 35;					/* missed: refunded */
	st.noEnergy++;
	GH_StTick( &st, 20000, 0, 100, qfalse );		/* 5 s at 0 */
	GH_StTick( &st, 21000, 100, 100, qfalse );		/* 1 s at the cap */
	st.deaths++;
	GH_StFormat( &st, 3, "cleared", 0, 4, 3, line, sizeof( line ) );
	G_Printf( "GhostStats: %s\n", line );
}

#endif
