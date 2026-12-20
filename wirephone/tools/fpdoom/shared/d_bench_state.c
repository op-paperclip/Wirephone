/*
 * Canonical, ABI-independent gameplay-state CRC for the pinned
 * FPDoom/Linux Doom source tree.
 */

#include "d_bench_state.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "doomstat.h"
#include "d_event.h"
#include "p_local.h"

#define BENCH_BODY_QUEUE_SIZE   32
#define BENCH_LINE_SPECIALS     64
#define BENCH_DI_NODIR          8
#define BENCH_MAX_THINKERS      1048576u
#define BENCH_KIND_MASK(kind)   (UINT32_C(1) << (unsigned)(kind))

/* Globals which the pinned tree does not expose in a public header. */
extern int prndindex;
extern boolean secretexit;
extern skill_t d_skill;
extern int d_episode;
extern int d_map;
extern mobj_t *bodyque[BENCH_BODY_QUEUE_SIZE];
extern short numlinespecials;
extern line_t *linespeciallist[BENCH_LINE_SPECIALS];
extern void T_FireFlicker(fireflicker_t *flick);

typedef struct
{
    uint32_t value;
    const char *error;
} bench_writer_t;

typedef enum
{
    BENCH_TH_MOBJ = 1,
    BENCH_TH_CEILING = 2,
    BENCH_TH_DOOR = 3,
    BENCH_TH_FLOOR = 4,
    BENCH_TH_PLAT = 5,
    BENCH_TH_FIREFLICKER = 6,
    BENCH_TH_FLASH = 7,
    BENCH_TH_STROBE = 8,
    BENCH_TH_GLOW = 9
} bench_thinker_kind_t;

static boolean Bench_Fail(bench_writer_t *w, const char *code)
{
    if (w->error == NULL)
        w->error = code;
    return false;
}

static void Bench_PutU8(bench_writer_t *w, uint8_t value)
{
    uint32_t c;
    int i;

    c = (w->value ^ (uint32_t)value) & UINT32_C(0xff);
    for (i = 0; i < 8; ++i)
        c = (c >> 1) ^ ((UINT32_C(0) - (c & UINT32_C(1)))
                        & UINT32_C(0xedb88320));
    w->value = (w->value >> 8) ^ c;
}

static void Bench_PutU16(bench_writer_t *w, uint16_t value)
{
    Bench_PutU8(w, (uint8_t)(value & UINT16_C(0xff)));
    Bench_PutU8(w, (uint8_t)(value >> 8));
}

static void Bench_PutU32(bench_writer_t *w, uint32_t value)
{
    Bench_PutU8(w, (uint8_t)(value & UINT32_C(0xff)));
    Bench_PutU8(w, (uint8_t)((value >> 8) & UINT32_C(0xff)));
    Bench_PutU8(w, (uint8_t)((value >> 16) & UINT32_C(0xff)));
    Bench_PutU8(w, (uint8_t)(value >> 24));
}

static void Bench_PutS32(bench_writer_t *w, int32_t value)
{
    Bench_PutU32(w, (uint32_t)value);
}

static void Bench_PutS16(bench_writer_t *w, int16_t value)
{
    Bench_PutU16(w, (uint16_t)value);
}

static void Bench_PutS8(bench_writer_t *w, int8_t value)
{
    Bench_PutU8(w, (uint8_t)value);
}

static void Bench_PutTag(bench_writer_t *w, uint32_t tag)
{
    Bench_PutU32(w, tag);
}

static boolean Bench_PutBoolean(bench_writer_t *w, int value,
                                const char *code)
{
    if (value != 0 && value != 1)
        return Bench_Fail(w, code);
    Bench_PutU8(w, (uint8_t)value);
    return true;
}

static void Bench_PutTruthy(bench_writer_t *w, int value)
{
    Bench_PutU8(w, value != 0 ? UINT8_C(1) : UINT8_C(0));
}

static boolean Bench_MapRoots(bench_writer_t *w)
{
    if (numvertexes < 0 || numsectors < 0 || numsides < 0 || numlines < 0
        || numsubsectors < 0)
        return Bench_Fail(w, "INVALID:map-count");
    if ((numvertexes != 0 && vertexes == NULL)
        || (numsectors != 0 && sectors == NULL)
        || (numsides != 0 && sides == NULL)
        || (numlines != 0 && lines == NULL)
        || (numsubsectors != 0 && subsectors == NULL))
        return Bench_Fail(w, "INVALID:map-root");
    if (bmapwidth < 0 || bmapheight < 0)
        return Bench_Fail(w, "INVALID:block-count");
    if (bmapwidth != 0
        && (uint32_t)bmapheight > UINT32_MAX / (uint32_t)bmapwidth)
        return Bench_Fail(w, "INVALID:block-count");
    if (bmapwidth != 0 && bmapheight != 0 && blocklinks == NULL)
        return Bench_Fail(w, "INVALID:block-root");
    return true;
}

static boolean Bench_VertexRef(bench_writer_t *w, const vertex_t *ptr,
                               boolean nullable)
{
    int i;

    if (ptr == NULL)
    {
        if (!nullable)
            return Bench_Fail(w, "INVALID:vertex-ref");
        Bench_PutU32(w, UINT32_C(0));
        return true;
    }
    for (i = 0; i < numvertexes; ++i)
    {
        if (ptr == &vertexes[i])
        {
            Bench_PutU32(w, (uint32_t)i + UINT32_C(1));
            return true;
        }
    }
    return Bench_Fail(w, "INVALID:vertex-ref");
}

static boolean Bench_SectorRef(bench_writer_t *w, const sector_t *ptr,
                               boolean nullable)
{
    int i;

    if (ptr == NULL)
    {
        if (!nullable)
            return Bench_Fail(w, "INVALID:sector-ref");
        Bench_PutU32(w, UINT32_C(0));
        return true;
    }
    for (i = 0; i < numsectors; ++i)
    {
        if (ptr == &sectors[i])
        {
            Bench_PutU32(w, (uint32_t)i + UINT32_C(1));
            return true;
        }
    }
    return Bench_Fail(w, "INVALID:sector-ref");
}

static boolean Bench_LineRef(bench_writer_t *w, const line_t *ptr,
                             boolean nullable)
{
    int i;

    if (ptr == NULL)
    {
        if (!nullable)
            return Bench_Fail(w, "INVALID:line-ref");
        Bench_PutU32(w, UINT32_C(0));
        return true;
    }
    for (i = 0; i < numlines; ++i)
    {
        if (ptr == &lines[i])
        {
            Bench_PutU32(w, (uint32_t)i + UINT32_C(1));
            return true;
        }
    }
    return Bench_Fail(w, "INVALID:line-ref");
}

static boolean Bench_SubsectorRef(bench_writer_t *w,
                                  const subsector_t *ptr,
                                  boolean nullable)
{
    int i;

    if (ptr == NULL)
    {
        if (!nullable)
            return Bench_Fail(w, "INVALID:subsector-ref");
        Bench_PutU32(w, UINT32_C(0));
        return true;
    }
    for (i = 0; i < numsubsectors; ++i)
    {
        if (ptr == &subsectors[i])
        {
            Bench_PutU32(w, (uint32_t)i + UINT32_C(1));
            return true;
        }
    }
    return Bench_Fail(w, "INVALID:subsector-ref");
}

static boolean Bench_StateRef(bench_writer_t *w, const state_t *ptr,
                              boolean nullable)
{
    int i;

    if (ptr == NULL)
    {
        if (!nullable)
            return Bench_Fail(w, "INVALID:state-ref");
        Bench_PutU32(w, UINT32_C(0));
        return true;
    }
    for (i = 0; i < NUMSTATES; ++i)
    {
        if (ptr == &states[i])
        {
            Bench_PutU32(w, (uint32_t)i + UINT32_C(1));
            return true;
        }
    }
    return Bench_Fail(w, "INVALID:state-ref");
}

static boolean Bench_PlayerRef(bench_writer_t *w, const player_t *ptr,
                               boolean nullable)
{
    int i;

    if (ptr == NULL)
    {
        if (!nullable)
            return Bench_Fail(w, "INVALID:player-ref");
        Bench_PutU32(w, UINT32_C(0));
        return true;
    }
    for (i = 0; i < MAXPLAYERS; ++i)
    {
        if (ptr == &players[i])
        {
            if (!playeringame[i])
                return Bench_Fail(w, "INVALID:inactive-player-ref");
            Bench_PutU32(w, (uint32_t)i + UINT32_C(1));
            return true;
        }
    }
    return Bench_Fail(w, "INVALID:player-ref");
}

static int Bench_CeilingRegistryMatches(const thinker_t *th)
{
    int i;
    int matches;

    matches = 0;
    for (i = 0; i < MAXCEILINGS; ++i)
        if ((const thinker_t *)activeceilings[i] == th)
            ++matches;
    return matches;
}

static int Bench_PlatRegistryMatches(const thinker_t *th)
{
    int i;
    int matches;

    matches = 0;
    for (i = 0; i < MAXPLATS; ++i)
        if ((const thinker_t *)activeplats[i] == th)
            ++matches;
    return matches;
}

static boolean Bench_NullThinkerKind(bench_writer_t *w,
                                     const thinker_t *th,
                                     bench_thinker_kind_t *kind)
{
    int ceiling_matches;
    int plat_matches;

    ceiling_matches = Bench_CeilingRegistryMatches(th);
    plat_matches = Bench_PlatRegistryMatches(th);

    if (ceiling_matches == 1 && plat_matches == 0)
    {
        *kind = BENCH_TH_CEILING;
        return true;
    }
    if (plat_matches == 1 && ceiling_matches == 0)
    {
        *kind = BENCH_TH_PLAT;
        return true;
    }
    if (ceiling_matches != 0 || plat_matches != 0)
        return Bench_Fail(w, "UNSUPPORTED:thinker-ambiguous");
    return Bench_Fail(w, "UNSUPPORTED:thinker-null");
}

/* Lazy-delete nodes have no future callback or payload semantics.  They are
 * omitted; live thinker IDs retain their relative intrusive-list order. */
static boolean Bench_IsTombstone(const thinker_t *th)
{
    return th->function.acv == (actionf_v)(-1);
}

static boolean Bench_ThinkerKind(bench_writer_t *w, const thinker_t *th,
                                 bench_thinker_kind_t *kind,
                                 boolean *running)
{
    int matches;
    bench_thinker_kind_t found;

    if (th->function.acv == (actionf_v)NULL)
    {
        *running = false;
        return Bench_NullThinkerKind(w, th, kind);
    }

    matches = 0;
    found = BENCH_TH_MOBJ;
#define BENCH_MATCH_FUNCTION(fn, value)                                      \
    do                                                                       \
    {                                                                        \
        if (th->function.acp1 == (actionf_p1)(fn))                           \
        {                                                                    \
            found = (value);                                                 \
            ++matches;                                                       \
        }                                                                    \
    } while (0)
    BENCH_MATCH_FUNCTION(P_MobjThinker, BENCH_TH_MOBJ);
    BENCH_MATCH_FUNCTION(T_MoveCeiling, BENCH_TH_CEILING);
    BENCH_MATCH_FUNCTION(T_VerticalDoor, BENCH_TH_DOOR);
    BENCH_MATCH_FUNCTION(T_MoveFloor, BENCH_TH_FLOOR);
    BENCH_MATCH_FUNCTION(T_PlatRaise, BENCH_TH_PLAT);
    BENCH_MATCH_FUNCTION(T_LightFlash, BENCH_TH_FLASH);
    BENCH_MATCH_FUNCTION(T_StrobeFlash, BENCH_TH_STROBE);
    BENCH_MATCH_FUNCTION(T_Glow, BENCH_TH_GLOW);
    BENCH_MATCH_FUNCTION(T_FireFlicker, BENCH_TH_FIREFLICKER);
#undef BENCH_MATCH_FUNCTION

    if (matches == 0)
        return Bench_Fail(w, "UNSUPPORTED:thinker-func");
    if (matches != 1)
        return Bench_Fail(w, "UNSUPPORTED:thinker-ambiguous");
    *kind = found;
    *running = true;
    return true;
}

static boolean Bench_ValidateThinkers(bench_writer_t *w, uint32_t *count)
{
    const thinker_t *th;
    const thinker_t *previous;
    uint32_t n;
    uint32_t scanned;
    bench_thinker_kind_t kind;
    boolean running;

    if (thinkercap.next == NULL || thinkercap.prev == NULL)
        return Bench_Fail(w, "INVALID:thinker-list");

    previous = &thinkercap;
    th = thinkercap.next;
    n = 0;
    scanned = 0;
    while (th != &thinkercap)
    {
        if (th == NULL || th->prev != previous || th->next == NULL)
            return Bench_Fail(w, "INVALID:thinker-list");
        if (scanned == BENCH_MAX_THINKERS)
            return Bench_Fail(w, "UNSUPPORTED:thinker-count");
        ++scanned;
        if (!Bench_IsTombstone(th))
        {
            if (!Bench_ThinkerKind(w, th, &kind, &running))
                return false;
            ++n;
        }
        previous = th;
        th = th->next;
    }
    if (thinkercap.prev != previous)
        return Bench_Fail(w, "INVALID:thinker-list");
    *count = n;
    return true;
}

static boolean Bench_ThinkerRef(bench_writer_t *w, const thinker_t *ptr,
                                uint32_t allowed_kinds,
                                boolean nullable)
{
    const thinker_t *th;
    uint32_t id;
    uint32_t scanned;
    bench_thinker_kind_t kind;
    boolean running;

    if (ptr == NULL)
    {
        if (!nullable)
            return Bench_Fail(w, "INVALID:thinker-ref");
        Bench_PutU32(w, UINT32_C(0));
        return true;
    }

    id = UINT32_C(1);
    scanned = UINT32_C(0);
    for (th = thinkercap.next; th != &thinkercap; th = th->next)
    {
        if (scanned == BENCH_MAX_THINKERS)
            return Bench_Fail(w, "INVALID:thinker-list");
        ++scanned;
        if (th == ptr)
        {
            if (Bench_IsTombstone(th))
                return Bench_Fail(w, "INVALID:tombstone-ref");
            if (!Bench_ThinkerKind(w, th, &kind, &running))
                return false;
            if (allowed_kinds != UINT32_C(0)
                && (allowed_kinds & BENCH_KIND_MASK(kind)) == UINT32_C(0))
                return Bench_Fail(w, "INVALID:thinker-type");
            Bench_PutU32(w, id);
            return true;
        }
        if (!Bench_IsTombstone(th))
            ++id;
    }
    return Bench_Fail(w, "INVALID:thinker-ref");
}

static boolean Bench_MobjRef(bench_writer_t *w, const mobj_t *ptr,
                             boolean nullable)
{
    return Bench_ThinkerRef(w, (const thinker_t *)ptr,
                            BENCH_KIND_MASK(BENCH_TH_MOBJ), nullable);
}

static boolean Bench_SectorSpecialData(bench_writer_t *w,
                                       const sector_t *sector)
{
    const thinker_t *th;
    const sector_t *owner;
    bench_thinker_kind_t kind;
    boolean running;

    th = (const thinker_t *)sector->specialdata;
    if (!Bench_ThinkerRef(
            w, th,
            BENCH_KIND_MASK(BENCH_TH_CEILING)
                | BENCH_KIND_MASK(BENCH_TH_DOOR)
                | BENCH_KIND_MASK(BENCH_TH_FLOOR)
                | BENCH_KIND_MASK(BENCH_TH_PLAT),
            true))
        return false;
    if (th == NULL)
        return true;
    if (!Bench_ThinkerKind(w, th, &kind, &running))
        return false;

    switch (kind)
    {
    case BENCH_TH_CEILING:
        owner = ((const ceiling_t *)th)->sector;
        break;
    case BENCH_TH_DOOR:
        owner = ((const vldoor_t *)th)->sector;
        break;
    case BENCH_TH_FLOOR:
        owner = ((const floormove_t *)th)->sector;
        break;
    case BENCH_TH_PLAT:
        owner = ((const plat_t *)th)->sector;
        break;
    default:
        return Bench_Fail(w, "INVALID:sector-specialdata");
    }
    if (owner != sector)
        return Bench_Fail(w, "INVALID:specialdata-sector");
    return true;
}

static boolean Bench_SoundOriginRef(bench_writer_t *w, const mobj_t *ptr)
{
    int i;

    if (ptr == NULL)
        return Bench_Fail(w, "INVALID:soundorg-ref");
    for (i = 0; i < numsectors; ++i)
    {
        if ((const void *)ptr == (const void *)&sectors[i].soundorg)
        {
            Bench_PutU32(w, (uint32_t)i + UINT32_C(1));
            return true;
        }
    }
    return Bench_Fail(w, "INVALID:soundorg-ref");
}

static void Bench_PutMapThing(bench_writer_t *w, const mapthing_t *thing)
{
    Bench_PutS16(w, (int16_t)thing->x);
    Bench_PutS16(w, (int16_t)thing->y);
    Bench_PutS16(w, (int16_t)thing->angle);
    Bench_PutS16(w, (int16_t)thing->type);
    Bench_PutS16(w, (int16_t)thing->options);
}

static boolean Bench_SerializeGlobals(bench_writer_t *w)
{
    int i;
    int dm_count;

    Bench_PutTag(w, UINT32_C(0x424f4c47)); /* GLOB */
    if (gameaction < ga_nothing || gameaction > ga_screenshot)
        return Bench_Fail(w, "INVALID:gameaction");
    if (gameaction == ga_loadgame || gameaction == ga_playdemo)
        return Bench_Fail(w, "UNSUPPORTED:pending-gameaction");
    Bench_PutS32(w, (int32_t)gameaction);
    Bench_PutS32(w, (int32_t)gamestate);
    Bench_PutS32(w, (int32_t)gamemode);
    Bench_PutS32(w, (int32_t)gamemission);
    Bench_PutS32(w, (int32_t)gameskill);
    Bench_PutS32(w, (int32_t)gameepisode);
    Bench_PutS32(w, (int32_t)gamemap);
    Bench_PutS32(w, (int32_t)gametic);
    Bench_PutS32(w, (int32_t)levelstarttic);
    Bench_PutS32(w, (int32_t)leveltime);
    Bench_PutS32(w, (int32_t)totalkills);
    Bench_PutS32(w, (int32_t)totalitems);
    Bench_PutS32(w, (int32_t)totalsecret);
    Bench_PutS32(w, (int32_t)consoleplayer);
    Bench_PutS32(w, (int32_t)skyflatnum);

    if (consoleplayer < 0 || consoleplayer >= MAXPLAYERS)
        return Bench_Fail(w, "INVALID:console-player");
    if (!playeringame[consoleplayer])
        return Bench_Fail(w, "INVALID:console-inactive");
    if (prndindex < 0 || prndindex > 255)
        return Bench_Fail(w, "INVALID:play-rng");
    Bench_PutU8(w, (uint8_t)prndindex);

    if (deathmatch < 0 || deathmatch > 2)
        return Bench_Fail(w, "INVALID:deathmatch");
    Bench_PutS32(w, (int32_t)deathmatch);
    if (!Bench_PutBoolean(w, netgame, "INVALID:netgame")
        || !Bench_PutBoolean(w, respawnmonsters, "INVALID:respawn")
        || !Bench_PutBoolean(w, respawnparm, "INVALID:respawn-parm")
        || !Bench_PutBoolean(w, fastparm, "INVALID:fast-parm")
        || !Bench_PutBoolean(w, nomonsters, "INVALID:nomonsters")
        || !Bench_PutBoolean(w, paused, "INVALID:paused")
        || !Bench_PutBoolean(w, menuactive, "INVALID:menuactive")
        || !Bench_PutBoolean(w, demoplayback, "INVALID:demoplayback")
        || !Bench_PutBoolean(w, levelTimer, "INVALID:level-timer"))
        return false;
    if (!Bench_PutBoolean(w,
                          gameaction == ga_completed ? secretexit : false,
                          "INVALID:secret-exit"))
        return false;
    Bench_PutS32(w, levelTimer ? (int32_t)levelTimeCount : INT32_C(0));

    if (gameaction == ga_newgame)
    {
        Bench_PutU8(w, UINT8_C(1));
        Bench_PutS32(w, (int32_t)d_skill);
        Bench_PutS32(w, (int32_t)d_episode);
        Bench_PutS32(w, (int32_t)d_map);
    }
    else
    {
        Bench_PutU8(w, UINT8_C(0));
    }

    /* G_InitNew mutates this otherwise-static gameplay definition subset. */
    Bench_PutU32(w, (uint32_t)S_SARG_RUN1);
    Bench_PutU32(w, (uint32_t)(S_SARG_PAIN2 - S_SARG_RUN1 + 1));
    for (i = S_SARG_RUN1; i <= S_SARG_PAIN2; ++i)
    {
        int32_t state_tics;

        state_tics = (int32_t)states[i].tics;
        if (states[i].tics != state_tics)
            return Bench_Fail(w, "UNSUPPORTED:state-tics");
        Bench_PutS32(w, state_tics);
    }
    Bench_PutS32(w, (int32_t)mobjinfo[MT_BRUISERSHOT].speed);
    Bench_PutS32(w, (int32_t)mobjinfo[MT_HEADSHOT].speed);
    Bench_PutS32(w, (int32_t)mobjinfo[MT_TROOPSHOT].speed);

    Bench_PutU32(w, (uint32_t)MAXPLAYERS);
    for (i = 0; i < MAXPLAYERS; ++i)
        Bench_PutMapThing(w, &playerstarts[i]);

    dm_count = -1;
    for (i = 0; i <= MAX_DM_STARTS; ++i)
    {
        if (deathmatch_p == &deathmatchstarts[i])
        {
            dm_count = i;
            break;
        }
    }
    if (dm_count < 0)
        return Bench_Fail(w, "INVALID:deathmatch-starts");
    Bench_PutU32(w, (uint32_t)dm_count);
    for (i = 0; i < dm_count; ++i)
        Bench_PutMapThing(w, &deathmatchstarts[i]);

    return true;
}

static boolean Bench_SerializePlayer(bench_writer_t *w, int playernum)
{
    const player_t *p;
    int i;

    p = &players[playernum];
    Bench_PutU32(w, (uint32_t)playernum);
    if (!Bench_MobjRef(w, p->mo, true))
        return false;
    if (p->mo != NULL && p->mo->player != p)
        return Bench_Fail(w, "INVALID:player-mobj");
    if (p->playerstate < PST_LIVE || p->playerstate > PST_REBORN)
        return Bench_Fail(w, "INVALID:player-state");
    Bench_PutS32(w, (int32_t)p->playerstate);

    Bench_PutS8(w, (int8_t)p->cmd.forwardmove);
    Bench_PutS8(w, (int8_t)p->cmd.sidemove);
    Bench_PutS16(w, (int16_t)p->cmd.angleturn);
    Bench_PutS16(w, (int16_t)p->cmd.consistancy);
    Bench_PutU8(w, (uint8_t)p->cmd.chatchar);
    Bench_PutU8(w, (uint8_t)p->cmd.buttons);

    Bench_PutS32(w, (int32_t)p->viewz);
    Bench_PutS32(w, (int32_t)p->viewheight);
    Bench_PutS32(w, (int32_t)p->deltaviewheight);
    Bench_PutS32(w, (int32_t)p->bob);
    Bench_PutS32(w, (int32_t)p->health);
    Bench_PutS32(w, (int32_t)p->armorpoints);
    Bench_PutS32(w, (int32_t)p->armortype);

    for (i = 0; i < NUMPOWERS; ++i)
        Bench_PutS32(w, (int32_t)p->powers[i]);
    for (i = 0; i < NUMCARDS; ++i)
        Bench_PutTruthy(w, p->cards[i]);
    Bench_PutTruthy(w, p->backpack);

    for (i = 0; i < MAXPLAYERS; ++i)
        Bench_PutS32(w, (int32_t)p->frags[i]);
    if (p->readyweapon < wp_fist || p->readyweapon >= NUMWEAPONS
        || p->pendingweapon < wp_fist || p->pendingweapon > wp_nochange)
        return Bench_Fail(w, "INVALID:player-weapon-state");
    Bench_PutS32(w, (int32_t)p->readyweapon);
    Bench_PutS32(w, (int32_t)p->pendingweapon);
    for (i = 0; i < NUMWEAPONS; ++i)
        Bench_PutTruthy(w, p->weaponowned[i]);
    for (i = 0; i < NUMAMMO; ++i)
        Bench_PutS32(w, (int32_t)p->ammo[i]);
    for (i = 0; i < NUMAMMO; ++i)
        Bench_PutS32(w, (int32_t)p->maxammo[i]);

    Bench_PutS32(w, (int32_t)p->attackdown);
    Bench_PutS32(w, (int32_t)p->usedown);
    Bench_PutS32(w, (int32_t)p->cheats);
    Bench_PutS32(w, (int32_t)p->refire);
    Bench_PutS32(w, (int32_t)p->killcount);
    Bench_PutS32(w, (int32_t)p->itemcount);
    Bench_PutS32(w, (int32_t)p->secretcount);
    /* p->message is UI-only and is intentionally not serialized. */
    Bench_PutS32(w, (int32_t)p->damagecount);
    Bench_PutS32(w, (int32_t)p->bonuscount);
    if (!Bench_MobjRef(w, p->attacker, true))
        return false;
    Bench_PutS32(w, (int32_t)p->extralight);
    Bench_PutS32(w, (int32_t)p->fixedcolormap);
    Bench_PutS32(w, (int32_t)p->colormap);

    for (i = 0; i < NUMPSPRITES; ++i)
    {
        if (!Bench_StateRef(w, p->psprites[i].state, true))
            return false;
        Bench_PutS32(w, (int32_t)p->psprites[i].tics);
        Bench_PutS32(w, (int32_t)p->psprites[i].sx);
        Bench_PutS32(w, (int32_t)p->psprites[i].sy);
    }
    Bench_PutTruthy(w, p->didsecret);
    return true;
}

static boolean Bench_SerializePlayers(bench_writer_t *w)
{
    int i;
    uint32_t active;

    Bench_PutTag(w, UINT32_C(0x52594c50)); /* PLYR */
    active = 0;
    for (i = 0; i < MAXPLAYERS; ++i)
    {
        if (playeringame[i] != false && playeringame[i] != true)
            return Bench_Fail(w, "INVALID:player-active");
        if (playeringame[i])
            ++active;
    }
    Bench_PutU32(w, (uint32_t)MAXPLAYERS);
    Bench_PutU32(w, active);
    for (i = 0; i < MAXPLAYERS; ++i)
    {
        Bench_PutU8(w, playeringame[i] ? UINT8_C(1) : UINT8_C(0));
        if (playeringame[i] && !Bench_SerializePlayer(w, i))
            return false;
    }
    return true;
}

static boolean Bench_SerializeMap(bench_writer_t *w)
{
    int i;
    int j;
    uint32_t cells;
    uint32_t cell;
    const sector_t *sec;
    const side_t *side;
    const line_t *line;
    const subsector_t *subsector;

    Bench_PutTag(w, UINT32_C(0x2050414d)); /* MAP  */

    Bench_PutU32(w, (uint32_t)numvertexes);
    for (i = 0; i < numvertexes; ++i)
    {
        Bench_PutS32(w, (int32_t)vertexes[i].x);
        Bench_PutS32(w, (int32_t)vertexes[i].y);
    }

    Bench_PutU32(w, (uint32_t)numsectors);
    for (i = 0; i < numsectors; ++i)
    {
        sec = &sectors[i];
        Bench_PutS32(w, (int32_t)sec->floorheight);
        Bench_PutS32(w, (int32_t)sec->ceilingheight);
        Bench_PutS16(w, (int16_t)sec->floorpic);
        Bench_PutS16(w, (int16_t)sec->ceilingpic);
        Bench_PutS16(w, (int16_t)sec->lightlevel);
        Bench_PutS16(w, (int16_t)sec->special);
        Bench_PutS16(w, (int16_t)sec->tag);
        Bench_PutS32(w, (int32_t)sec->soundtraversed);
        if (!Bench_MobjRef(w, sec->soundtarget, true))
            return false;
        for (j = 0; j < 4; ++j)
            Bench_PutS32(w, (int32_t)sec->blockbox[j]);
        Bench_PutS32(w, (int32_t)sec->soundorg.x);
        Bench_PutS32(w, (int32_t)sec->soundorg.y);
        Bench_PutS32(w, (int32_t)sec->soundorg.z);
        /* validcount is a render/game traversal cache, not durable state. */
        if (!Bench_MobjRef(w, sec->thinglist, true))
            return false;
        if (!Bench_SectorSpecialData(w, sec))
            return false;
        if (sec->linecount < 0 || (sec->linecount != 0 && sec->lines == NULL))
            return Bench_Fail(w, "INVALID:sector-lines");
        Bench_PutU32(w, (uint32_t)sec->linecount);
        for (j = 0; j < sec->linecount; ++j)
            if (!Bench_LineRef(w, sec->lines[j], false))
                return false;
    }

    Bench_PutU32(w, (uint32_t)numsides);
    for (i = 0; i < numsides; ++i)
    {
        side = &sides[i];
        Bench_PutS32(w, (int32_t)side->textureoffset);
        Bench_PutS32(w, (int32_t)side->rowoffset);
        Bench_PutS16(w, (int16_t)side->toptexture);
        Bench_PutS16(w, (int16_t)side->bottomtexture);
        Bench_PutS16(w, (int16_t)side->midtexture);
        if (!Bench_SectorRef(w, side->sector, false))
            return false;
    }

    Bench_PutU32(w, (uint32_t)numlines);
    for (i = 0; i < numlines; ++i)
    {
        line = &lines[i];
        if (!Bench_VertexRef(w, line->v1, false)
            || !Bench_VertexRef(w, line->v2, false))
            return false;
        Bench_PutS32(w, (int32_t)line->dx);
        Bench_PutS32(w, (int32_t)line->dy);
        Bench_PutS16(w, (int16_t)line->flags);
        Bench_PutS16(w, (int16_t)line->special);
        Bench_PutS16(w, (int16_t)line->tag);
        for (j = 0; j < 2; ++j)
        {
            if (line->sidenum[j] < -1 || line->sidenum[j] >= numsides
                || (j == 0 && line->sidenum[j] == -1))
                return Bench_Fail(w, "INVALID:line-side");
            Bench_PutS32(w, (int32_t)line->sidenum[j]);
        }
        for (j = 0; j < 4; ++j)
            Bench_PutS32(w, (int32_t)line->bbox[j]);
        Bench_PutS32(w, (int32_t)line->slopetype);
        if (!Bench_SectorRef(w, line->frontsector, false)
            || !Bench_SectorRef(w, line->backsector, true))
            return false;
        /* line->validcount is the same non-durable traversal cache. */
        if (line->specialdata != NULL)
            return Bench_Fail(w, "INVALID:line-specialdata");
        Bench_PutU32(w, UINT32_C(0));
    }

    Bench_PutU32(w, (uint32_t)numsubsectors);
    for (i = 0; i < numsubsectors; ++i)
    {
        subsector = &subsectors[i];
        if (!Bench_SectorRef(w, subsector->sector, false))
            return false;
        Bench_PutS16(w, (int16_t)subsector->numlines);
        Bench_PutS16(w, (int16_t)subsector->firstline);
    }

    Bench_PutS32(w, (int32_t)bmaporgx);
    Bench_PutS32(w, (int32_t)bmaporgy);
    Bench_PutU32(w, (uint32_t)bmapwidth);
    Bench_PutU32(w, (uint32_t)bmapheight);
    cells = (uint32_t)bmapwidth * (uint32_t)bmapheight;
    Bench_PutU32(w, cells);
    for (cell = UINT32_C(0); cell < cells; ++cell)
        if (!Bench_MobjRef(w, blocklinks[cell], true))
            return false;

    return true;
}

static boolean Bench_SerializeMobj(bench_writer_t *w, const mobj_t *mo)
{
    int type;

    Bench_PutS32(w, (int32_t)mo->x);
    Bench_PutS32(w, (int32_t)mo->y);
    Bench_PutS32(w, (int32_t)mo->z);
    if (!Bench_MobjRef(w, mo->snext, true)
        || !Bench_MobjRef(w, mo->sprev, true))
        return false;
    Bench_PutU32(w, (uint32_t)mo->angle);
    if ((int)mo->sprite < 0 || (int)mo->sprite >= NUMSPRITES)
        return Bench_Fail(w, "INVALID:mobj-sprite");
    Bench_PutS32(w, (int32_t)mo->sprite);
    Bench_PutS32(w, (int32_t)mo->frame);
    if (!Bench_MobjRef(w, mo->bnext, true)
        || !Bench_MobjRef(w, mo->bprev, true)
        || !Bench_SubsectorRef(w, mo->subsector, false))
        return false;
    Bench_PutS32(w, (int32_t)mo->floorz);
    Bench_PutS32(w, (int32_t)mo->ceilingz);
    Bench_PutS32(w, (int32_t)mo->radius);
    Bench_PutS32(w, (int32_t)mo->height);
    Bench_PutS32(w, (int32_t)mo->momx);
    Bench_PutS32(w, (int32_t)mo->momy);
    Bench_PutS32(w, (int32_t)mo->momz);
    /* mo->validcount is unused in this pinned engine. */

    type = (int)mo->type;
    if (type < 0 || type >= NUMMOBJTYPES)
        return Bench_Fail(w, "INVALID:mobj-type");
    if (mo->info != &mobjinfo[type])
        return Bench_Fail(w, "INVALID:mobj-info");
    Bench_PutS32(w, (int32_t)type);
    Bench_PutU32(w, (uint32_t)type + UINT32_C(1));
    Bench_PutS32(w, (int32_t)mo->tics);
    if (!Bench_StateRef(w, mo->state, false))
        return false;
    Bench_PutS32(w, (int32_t)mo->flags);
    Bench_PutS32(w, (int32_t)mo->health);
    if (mo->movedir < 0 || mo->movedir > BENCH_DI_NODIR)
        return Bench_Fail(w, "INVALID:mobj-movedir");
    Bench_PutS32(w, (int32_t)mo->movedir);
    Bench_PutS32(w, (int32_t)mo->movecount);
    if (!Bench_MobjRef(w, mo->target, true))
        return false;
    Bench_PutS32(w, (int32_t)mo->reactiontime);
    Bench_PutS32(w, (int32_t)mo->threshold);
    if (mo->player != NULL && type != MT_PLAYER)
        return Bench_Fail(w, "INVALID:mobj-player");
    if (!Bench_PlayerRef(w, mo->player, true))
        return false;
    if (mo->lastlook < 0 || mo->lastlook >= MAXPLAYERS)
        return Bench_Fail(w, "INVALID:mobj-lastlook");
    Bench_PutS32(w, (int32_t)mo->lastlook);
    Bench_PutMapThing(w, &mo->spawnpoint);
    if (!Bench_MobjRef(w, mo->tracer, true))
        return false;
    return true;
}

static boolean Bench_SerializeThinker(bench_writer_t *w,
                                      const thinker_t *th,
                                      bench_thinker_kind_t kind,
                                      boolean running)
{
    const ceiling_t *ceiling;
    const vldoor_t *door;
    const floormove_t *floor;
    const plat_t *plat;
    const lightflash_t *flash;
    const strobe_t *strobe;
    const glow_t *glow;
    const fireflicker_t *flicker;

    Bench_PutU8(w, (uint8_t)kind);
    Bench_PutU8(w, running ? UINT8_C(1) : UINT8_C(0));

    switch (kind)
    {
    case BENCH_TH_MOBJ:
        return Bench_SerializeMobj(w, (const mobj_t *)th);

    case BENCH_TH_CEILING:
        ceiling = (const ceiling_t *)th;
        if (Bench_CeilingRegistryMatches(th) != 1)
            return Bench_Fail(w, "INVALID:ceiling-registry");
        Bench_PutS32(w, (int32_t)ceiling->type);
        if (!Bench_SectorRef(w, ceiling->sector, false))
            return false;
        if (ceiling->sector->specialdata != (void *)ceiling)
            return Bench_Fail(w, "INVALID:ceiling-sector");
        Bench_PutS32(w, (int32_t)ceiling->bottomheight);
        Bench_PutS32(w, (int32_t)ceiling->topheight);
        Bench_PutS32(w, (int32_t)ceiling->speed);
        Bench_PutTruthy(w, ceiling->crush);
        Bench_PutS32(w, (int32_t)ceiling->direction);
        Bench_PutS32(w, (int32_t)ceiling->tag);
        Bench_PutS32(w, (int32_t)ceiling->olddirection);
        return true;

    case BENCH_TH_DOOR:
        door = (const vldoor_t *)th;
        Bench_PutS32(w, (int32_t)door->type);
        if (!Bench_SectorRef(w, door->sector, false))
            return false;
        if (door->sector->specialdata != (void *)door)
            return Bench_Fail(w, "INVALID:door-sector");
        Bench_PutS32(w, (int32_t)door->topheight);
        Bench_PutS32(w, (int32_t)door->speed);
        Bench_PutS32(w, (int32_t)door->direction);
        Bench_PutS32(w, (int32_t)door->topwait);
        Bench_PutS32(w, (int32_t)door->topcountdown);
        return true;

    case BENCH_TH_FLOOR:
        floor = (const floormove_t *)th;
        Bench_PutS32(w, (int32_t)floor->type);
        Bench_PutTruthy(w, floor->crush);
        if (!Bench_SectorRef(w, floor->sector, false))
            return false;
        if (floor->sector->specialdata != (void *)floor)
            return Bench_Fail(w, "INVALID:floor-sector");
        Bench_PutS32(w, (int32_t)floor->direction);
        Bench_PutS32(w, (int32_t)floor->newspecial);
        Bench_PutS16(w, (int16_t)floor->texture);
        Bench_PutS32(w, (int32_t)floor->floordestheight);
        Bench_PutS32(w, (int32_t)floor->speed);
        return true;

    case BENCH_TH_PLAT:
        plat = (const plat_t *)th;
        if (Bench_PlatRegistryMatches(th) != 1)
            return Bench_Fail(w, "INVALID:plat-registry");
        if (!Bench_SectorRef(w, plat->sector, false))
            return false;
        if (plat->sector->specialdata != (void *)plat)
            return Bench_Fail(w, "INVALID:plat-sector");
        Bench_PutS32(w, (int32_t)plat->speed);
        Bench_PutS32(w, (int32_t)plat->low);
        Bench_PutS32(w, (int32_t)plat->high);
        Bench_PutS32(w, (int32_t)plat->wait);
        Bench_PutS32(w, (int32_t)plat->count);
        Bench_PutS32(w, (int32_t)plat->status);
        Bench_PutS32(w, (int32_t)plat->oldstatus);
        Bench_PutTruthy(w, plat->crush);
        Bench_PutS32(w, (int32_t)plat->tag);
        Bench_PutS32(w, (int32_t)plat->type);
        return true;

    case BENCH_TH_FLASH:
        flash = (const lightflash_t *)th;
        if (!Bench_SectorRef(w, flash->sector, false))
            return false;
        Bench_PutS32(w, (int32_t)flash->count);
        Bench_PutS32(w, (int32_t)flash->maxlight);
        Bench_PutS32(w, (int32_t)flash->minlight);
        Bench_PutS32(w, (int32_t)flash->maxtime);
        Bench_PutS32(w, (int32_t)flash->mintime);
        return true;

    case BENCH_TH_STROBE:
        strobe = (const strobe_t *)th;
        if (!Bench_SectorRef(w, strobe->sector, false))
            return false;
        Bench_PutS32(w, (int32_t)strobe->count);
        Bench_PutS32(w, (int32_t)strobe->minlight);
        Bench_PutS32(w, (int32_t)strobe->maxlight);
        Bench_PutS32(w, (int32_t)strobe->darktime);
        Bench_PutS32(w, (int32_t)strobe->brighttime);
        return true;

    case BENCH_TH_GLOW:
        glow = (const glow_t *)th;
        if (!Bench_SectorRef(w, glow->sector, false))
            return false;
        Bench_PutS32(w, (int32_t)glow->minlight);
        Bench_PutS32(w, (int32_t)glow->maxlight);
        Bench_PutS32(w, (int32_t)glow->direction);
        return true;

    case BENCH_TH_FIREFLICKER:
        flicker = (const fireflicker_t *)th;
        if (!Bench_SectorRef(w, flicker->sector, false))
            return false;
        Bench_PutS32(w, (int32_t)flicker->count);
        Bench_PutS32(w, (int32_t)flicker->maxlight);
        Bench_PutS32(w, (int32_t)flicker->minlight);
        return true;
    }

    return Bench_Fail(w, "UNSUPPORTED:thinker-kind");
}

static boolean Bench_SerializeThinkers(bench_writer_t *w, uint32_t count)
{
    const thinker_t *th;
    uint32_t id;
    bench_thinker_kind_t kind;
    boolean running;

    Bench_PutTag(w, UINT32_C(0x4b4e4854)); /* THNK */
    Bench_PutU32(w, count);
    id = UINT32_C(1);
    for (th = thinkercap.next; th != &thinkercap; th = th->next)
    {
        if (Bench_IsTombstone(th))
            continue;
        if (!Bench_ThinkerKind(w, th, &kind, &running))
            return false;
        Bench_PutU32(w, id);
        if (!Bench_SerializeThinker(w, th, kind, running))
            return false;
        ++id;
    }
    return true;
}

static boolean Bench_SerializeActiveRegistries(bench_writer_t *w)
{
    int i;
    int used;
    int index;
    int queue_count;
    button_t *button;

    Bench_PutTag(w, UINT32_C(0x53474552)); /* REGS */

    Bench_PutU32(w, (uint32_t)MAXCEILINGS);
    for (i = 0; i < MAXCEILINGS; ++i)
        if (!Bench_ThinkerRef(w, (const thinker_t *)activeceilings[i],
                              BENCH_KIND_MASK(BENCH_TH_CEILING), true))
            return false;

    Bench_PutU32(w, (uint32_t)MAXPLATS);
    for (i = 0; i < MAXPLATS; ++i)
        if (!Bench_ThinkerRef(w, (const thinker_t *)activeplats[i],
                              BENCH_KIND_MASK(BENCH_TH_PLAT), true))
            return false;

    Bench_PutU32(w, (uint32_t)MAXBUTTONS);
    for (i = 0; i < MAXBUTTONS; ++i)
    {
        button = &buttonlist[i];
        if (button->btimer < 0)
            return Bench_Fail(w, "INVALID:button-time");
        if (button->btimer == 0)
        {
            Bench_PutU8(w, UINT8_C(0));
            continue;
        }
        Bench_PutU8(w, UINT8_C(1));
        if (button->where < top || button->where > bottom)
            return Bench_Fail(w, "INVALID:button-where");
        if (!Bench_LineRef(w, button->line, false))
            return false;
        Bench_PutS32(w, (int32_t)button->where);
        Bench_PutS32(w, (int32_t)button->btexture);
        Bench_PutS32(w, (int32_t)button->btimer);
        if (!Bench_SoundOriginRef(w, button->soundorg))
            return false;
    }

    if (bodyqueslot < 0)
        return Bench_Fail(w, "INVALID:bodyqueue-slot");
    used = bodyqueslot < BENCH_BODY_QUEUE_SIZE
               ? bodyqueslot : BENCH_BODY_QUEUE_SIZE;
    Bench_PutS32(w, bodyqueslot < BENCH_BODY_QUEUE_SIZE
                         ? (int32_t)bodyqueslot
                         : (int32_t)(BENCH_BODY_QUEUE_SIZE
                                     + bodyqueslot % BENCH_BODY_QUEUE_SIZE));
    Bench_PutU32(w, (uint32_t)used);
    for (i = 0; i < used; ++i)
    {
        Bench_PutU32(w, (uint32_t)i);
        if (!Bench_MobjRef(w, bodyque[i], false))
            return false;
    }

    if (iquehead < 0 || iquehead >= ITEMQUESIZE
        || iquetail < 0 || iquetail >= ITEMQUESIZE)
        return Bench_Fail(w, "INVALID:itemqueue-index");
    queue_count = (iquehead - iquetail) & (ITEMQUESIZE - 1);
    Bench_PutU32(w, (uint32_t)iquehead);
    Bench_PutU32(w, (uint32_t)iquetail);
    Bench_PutU32(w, (uint32_t)queue_count);
    index = iquetail;
    for (i = 0; i < queue_count; ++i)
    {
        Bench_PutU32(w, (uint32_t)index);
        Bench_PutMapThing(w, &itemrespawnque[index]);
        Bench_PutS32(w, (int32_t)itemrespawntime[index]);
        index = (index + 1) & (ITEMQUESIZE - 1);
    }

    if (numbraintargets < 0 || numbraintargets > MAXBRAINTARGETS)
        return Bench_Fail(w, "INVALID:brain-count");
    if ((numbraintargets == 0 && braintargeton != 0)
        || (numbraintargets != 0
            && (braintargeton < 0 || braintargeton >= numbraintargets)))
        return Bench_Fail(w, "INVALID:brain-index");
    if (brainspitphase != 0 && brainspitphase != 1)
        return Bench_Fail(w, "INVALID:brain-phase");
    Bench_PutU8(w, (uint8_t)brainspitphase);
    Bench_PutU32(w, (uint32_t)numbraintargets);
    Bench_PutU32(w, (uint32_t)braintargeton);
    for (i = 0; i < numbraintargets; ++i)
    {
        int j;

        if (!Bench_MobjRef(w, braintargets[i], false))
            return false;
        if (braintargets[i]->type != MT_BOSSTARGET)
            return Bench_Fail(w, "INVALID:brain-target");
        for (j = 0; j < i; ++j)
            if (braintargets[j] == braintargets[i])
                return Bench_Fail(w, "INVALID:brain-duplicate");
    }

    if (numlinespecials < 0 || numlinespecials > BENCH_LINE_SPECIALS)
        return Bench_Fail(w, "INVALID:linespecial-count");
    Bench_PutU32(w, (uint32_t)numlinespecials);
    for (i = 0; i < numlinespecials; ++i)
        if (!Bench_LineRef(w, linespeciallist[i], false))
            return false;

    return true;
}

boolean D_BenchmarkStateCRC(uint32_t *crc, const char **error)
{
    bench_writer_t w;
    uint32_t thinker_count = UINT32_C(0);

    if (error != NULL)
        *error = NULL;
    if (crc == NULL)
    {
        if (error != NULL)
            *error = "INVALID:crc-out";
        return false;
    }

    w.value = UINT32_C(0xffffffff);
    w.error = NULL;

    if (CHAR_BIT != 8 || sizeof(int) != 4 || sizeof(short) != 2
        || INT_MIN != INT32_MIN || INT_MAX != INT32_MAX
        || UINT_MAX != UINT32_MAX || SHRT_MIN != INT16_MIN
        || SHRT_MAX != INT16_MAX || USHRT_MAX != UINT16_MAX
        || sizeof(fixed_t) != 4 || sizeof(angle_t) != 4
        || sizeof(savebool_t) != 4)
    {
        if (error != NULL)
            *error = "UNSUPPORTED:integer-abi";
        return false;
    }
    if (gamestate != GS_LEVEL)
    {
        if (error != NULL)
            *error = "UNSUPPORTED:not-level";
        return false;
    }

    if (!Bench_MapRoots(&w)
        || !Bench_ValidateThinkers(&w, &thinker_count))
        goto failed;

    Bench_PutTag(&w, UINT32_C(0x43534244)); /* DBSC */
    Bench_PutU32(&w, (uint32_t)D_BENCHMARK_STATE_CRC_FORMAT);

    if (!Bench_SerializeGlobals(&w)
        || !Bench_SerializePlayers(&w)
        || !Bench_SerializeMap(&w)
        || !Bench_SerializeThinkers(&w, thinker_count)
        || !Bench_SerializeActiveRegistries(&w))
        goto failed;

    *crc = w.value ^ UINT32_C(0xffffffff);
    if (error != NULL)
        *error = NULL;
    return true;

failed:
    if (error != NULL)
        *error = w.error != NULL ? w.error : "INVALID:state";
    return false;
}
