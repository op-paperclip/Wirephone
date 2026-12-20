/*
 * ABI-independent canonical gameplay-state CRC for the pinned Retro-Go
 * PrBoom 2.5.0 component. Pointer values, allocator state, rendering caches,
 * audio state, and padding are intentionally excluded.
 */

#include "d_bench_state.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "doomstat.h"
#include "g_game.h"
#include "info.h"
#include "m_random.h"
#include "p_mobj.h"
#include "p_setup.h"
#include "p_spec.h"
#include "p_tick.h"
#include "r_state.h"

#define BENCH_MAX_THINKERS UINT32_C(1048576)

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
    BENCH_TH_GLOW = 9,
    BENCH_TH_ELEVATOR = 10,
    BENCH_TH_SCROLL = 11,
    BENCH_TH_FRICTION = 12,
    BENCH_TH_PUSHER = 13
} bench_thinker_kind_t;

static boolean Bench_Fail(bench_writer_t *writer, const char *error)
{
    if (writer->error == NULL)
        writer->error = error;
    return false;
}

static void Bench_U8(bench_writer_t *writer, uint8_t value)
{
    uint32_t c = (writer->value ^ value) & UINT32_C(0xff);
    int bit;

    for (bit = 0; bit < 8; ++bit)
        c = (c >> 1)
            ^ ((UINT32_C(0) - (c & UINT32_C(1))) & UINT32_C(0xedb88320));
    writer->value = (writer->value >> 8) ^ c;
}

static void Bench_U16(bench_writer_t *writer, uint16_t value)
{
    Bench_U8(writer, (uint8_t)value);
    Bench_U8(writer, (uint8_t)(value >> 8));
}

static void Bench_U32(bench_writer_t *writer, uint32_t value)
{
    Bench_U16(writer, (uint16_t)value);
    Bench_U16(writer, (uint16_t)(value >> 16));
}

static void Bench_U64(bench_writer_t *writer, uint64_t value)
{
    Bench_U32(writer, (uint32_t)value);
    Bench_U32(writer, (uint32_t)(value >> 32));
}

static void Bench_S16(bench_writer_t *writer, int16_t value)
{
    Bench_U16(writer, (uint16_t)value);
}

static void Bench_S32(bench_writer_t *writer, int32_t value)
{
    Bench_U32(writer, (uint32_t)value);
}

static void Bench_Tag(bench_writer_t *writer, uint32_t tag)
{
    Bench_U32(writer, tag);
}

static uint32_t Bench_SectorId(bench_writer_t *writer, const sector_t *sector,
                               boolean nullable)
{
    int i;

    if (sector == NULL)
    {
        if (!nullable)
            Bench_Fail(writer, "STATE_SECTOR_REF");
        return 0;
    }
    for (i = 0; i < numsectors; ++i)
        if (sector == &sectors[i])
            return (uint32_t)i + 1u;
    Bench_Fail(writer, "STATE_SECTOR_REF");
    return 0;
}

static uint32_t Bench_StateId(bench_writer_t *writer, const state_t *state,
                              boolean nullable)
{
    int i;

    if (state == NULL)
    {
        if (!nullable)
            Bench_Fail(writer, "STATE_STATE_REF");
        return 0;
    }
    for (i = 0; i < NUMSTATES; ++i)
        if (state == &states[i])
            return (uint32_t)i + 1u;
    Bench_Fail(writer, "STATE_STATE_REF");
    return 0;
}

static boolean Bench_Tombstone(const thinker_t *thinker)
{
    return thinker->function == (actionf_t)P_RemoveThinkerDelayed;
}

static boolean Bench_ThinkerKind(bench_writer_t *writer, const thinker_t *thinker,
                                 bench_thinker_kind_t *kind)
{
#define BENCH_KIND(function_name, kind_name)                                    \
    if (thinker->function == (actionf_t)(function_name))                        \
    {                                                                            \
        *kind = (kind_name);                                                      \
        return true;                                                             \
    }
    BENCH_KIND(P_MobjThinker, BENCH_TH_MOBJ)
    BENCH_KIND(T_MoveCeiling, BENCH_TH_CEILING)
    BENCH_KIND(T_VerticalDoor, BENCH_TH_DOOR)
    BENCH_KIND(T_MoveFloor, BENCH_TH_FLOOR)
    BENCH_KIND(T_PlatRaise, BENCH_TH_PLAT)
    BENCH_KIND(T_FireFlicker, BENCH_TH_FIREFLICKER)
    BENCH_KIND(T_LightFlash, BENCH_TH_FLASH)
    BENCH_KIND(T_StrobeFlash, BENCH_TH_STROBE)
    BENCH_KIND(T_Glow, BENCH_TH_GLOW)
    BENCH_KIND(T_MoveElevator, BENCH_TH_ELEVATOR)
    BENCH_KIND(T_Scroll, BENCH_TH_SCROLL)
    BENCH_KIND(T_Friction, BENCH_TH_FRICTION)
    BENCH_KIND(T_Pusher, BENCH_TH_PUSHER)
#undef BENCH_KIND

    return Bench_Fail(writer, thinker->function == NULL
                                  ? "STATE_NULL_THINKER"
                                  : "STATE_UNKNOWN_THINKER");
}

static uint32_t Bench_ThinkerId(bench_writer_t *writer, const thinker_t *wanted,
                                boolean nullable)
{
    const thinker_t *thinker;
    uint32_t id = 1;
    uint32_t scanned = 0;

    if (wanted == NULL)
    {
        if (!nullable)
            Bench_Fail(writer, "STATE_THINKER_REF");
        return 0;
    }
    for (thinker = thinkercap.next; thinker != &thinkercap; thinker = thinker->next)
    {
        if (thinker == NULL || ++scanned > BENCH_MAX_THINKERS)
        {
            Bench_Fail(writer, "STATE_THINKER_LIST");
            return 0;
        }
        if (!Bench_Tombstone(thinker))
        {
            if (thinker == wanted)
                return id;
            ++id;
        }
    }
    Bench_Fail(writer, "STATE_THINKER_REF");
    return 0;
}

static uint32_t Bench_RawThinkerId(bench_writer_t *writer,
                                   const thinker_t *wanted)
{
    const thinker_t *thinker;
    uint32_t id = 1;
    uint32_t scanned = 0;

    if (wanted == NULL)
    {
        Bench_Fail(writer, "STATE_THINKER_REF");
        return 0;
    }
    for (thinker = thinkercap.next; thinker != &thinkercap; thinker = thinker->next)
    {
        if (thinker == NULL || ++scanned > BENCH_MAX_THINKERS)
        {
            Bench_Fail(writer, "STATE_THINKER_LIST");
            return 0;
        }
        if (thinker == wanted)
            return id;
        ++id;
    }
    Bench_Fail(writer, "STATE_THINKER_REF");
    return 0;
}

static uint32_t Bench_MobjId(bench_writer_t *writer, const mobj_t *mobj,
                             boolean nullable)
{
    return Bench_ThinkerId(writer, (const thinker_t *)mobj, nullable);
}

static uint32_t Bench_PlayerId(bench_writer_t *writer, const player_t *player,
                               boolean nullable)
{
    int i;

    if (player == NULL)
    {
        if (!nullable)
            Bench_Fail(writer, "STATE_PLAYER_REF");
        return 0;
    }
    for (i = 0; i < MAXPLAYERS; ++i)
        if (player == &players[i] && playeringame[i])
            return (uint32_t)i + 1u;
    Bench_Fail(writer, "STATE_PLAYER_REF");
    return 0;
}

static void Bench_MapThing(bench_writer_t *writer, const mapthing_t *thing)
{
    Bench_S16(writer, (int16_t)thing->x);
    Bench_S16(writer, (int16_t)thing->y);
    Bench_S16(writer, (int16_t)thing->angle);
    Bench_S16(writer, (int16_t)thing->type);
    Bench_S16(writer, (int16_t)thing->options);
}

static boolean Bench_GlobalBasics(bench_writer_t *writer)
{
    Bench_S32(writer, (int32_t)gamestate);
    Bench_S32(writer, (int32_t)gameaction);
    Bench_S32(writer, (int32_t)gamemode);
    Bench_S32(writer, (int32_t)gamemission);
    Bench_S32(writer, (int32_t)gameskill);
    Bench_S32(writer, gameepisode);
    Bench_S32(writer, gamemap);
    Bench_S32(writer, gametic);
    Bench_S32(writer, basetic);
    Bench_S32(writer, leveltime);
    Bench_S32(writer, totalkills);
    Bench_S32(writer, totalitems);
    Bench_S32(writer, totalsecret);
    Bench_S32(writer, consoleplayer);
    Bench_S32(writer, compatibility_level);
    Bench_S32(writer, deathmatch);
    Bench_S32(writer, respawnmonsters);
    Bench_S32(writer, fastparm);
    Bench_S32(writer, nomonsters);
    Bench_S32(writer, netgame);
    Bench_S32(writer, paused);
    Bench_S32(writer, demoplayback);
    return writer->error == NULL;
}

static boolean Bench_GlobalRng(bench_writer_t *writer)
{
    int i;

    Bench_U32(writer, NUMPRCLASS);
    for (i = 0; i < NUMPRCLASS; ++i)
        Bench_U32(writer, (uint32_t)rng.seed[i]);
    Bench_S32(writer, rng.rndindex);
    Bench_S32(writer, rng.prndindex);
    return writer->error == NULL;
}

static boolean Bench_GlobalCompat(bench_writer_t *writer)
{
    int i;

    Bench_U32(writer, COMP_TOTAL);
    for (i = 0; i < COMP_TOTAL; ++i)
        Bench_S32(writer, comp[i]);
    return writer->error == NULL;
}

static boolean Bench_Globals(bench_writer_t *writer)
{
    Bench_Tag(writer, UINT32_C(0x424f4c47)); /* GLOB */
    return Bench_GlobalBasics(writer) && Bench_GlobalRng(writer) &&
           Bench_GlobalCompat(writer);
}

static boolean Bench_Players(bench_writer_t *writer)
{
    int i;
    int j;

    Bench_Tag(writer, UINT32_C(0x52594c50)); /* PLYR */
    Bench_U32(writer, MAXPLAYERS);
    for (i = 0; i < MAXPLAYERS; ++i)
    {
        const player_t *player = &players[i];
        Bench_U8(writer, playeringame[i] ? 1u : 0u);
        if (!playeringame[i])
            continue;

        Bench_U32(writer, Bench_MobjId(writer, player->mo, false));
        Bench_S32(writer, player->playerstate);
        Bench_U8(writer, (uint8_t)player->cmd.forwardmove);
        Bench_U8(writer, (uint8_t)player->cmd.sidemove);
        Bench_S16(writer, player->cmd.angleturn);
        Bench_S16(writer, player->cmd.consistancy);
        Bench_U8(writer, player->cmd.chatchar);
        Bench_U8(writer, player->cmd.buttons);
        Bench_S32(writer, player->viewz);
        Bench_S32(writer, player->viewheight);
        Bench_S32(writer, player->deltaviewheight);
        Bench_S32(writer, player->bob);
        Bench_S32(writer, player->momx);
        Bench_S32(writer, player->momy);
        Bench_S32(writer, player->health);
        Bench_S32(writer, player->armorpoints);
        Bench_S32(writer, player->armortype);
        for (j = 0; j < NUMPOWERS; ++j)
            Bench_S32(writer, player->powers[j]);
        for (j = 0; j < NUMCARDS; ++j)
            Bench_U8(writer, player->cards[j] ? 1u : 0u);
        Bench_U8(writer, player->backpack ? 1u : 0u);
        for (j = 0; j < MAXPLAYERS; ++j)
            Bench_S32(writer, player->frags[j]);
        Bench_S32(writer, player->readyweapon);
        Bench_S32(writer, player->pendingweapon);
        for (j = 0; j < NUMWEAPONS; ++j)
            Bench_U8(writer, player->weaponowned[j] ? 1u : 0u);
        for (j = 0; j < NUMAMMO; ++j)
            Bench_S32(writer, player->ammo[j]);
        for (j = 0; j < NUMAMMO; ++j)
            Bench_S32(writer, player->maxammo[j]);
        Bench_S32(writer, player->attackdown);
        Bench_S32(writer, player->usedown);
        Bench_S32(writer, player->cheats);
        Bench_S32(writer, player->refire);
        Bench_S32(writer, player->killcount);
        Bench_S32(writer, player->itemcount);
        Bench_S32(writer, player->secretcount);
        Bench_S32(writer, player->damagecount);
        Bench_S32(writer, player->bonuscount);
        Bench_U32(writer, Bench_MobjId(writer, player->attacker, true));
        Bench_S32(writer, player->extralight);
        Bench_S32(writer, player->fixedcolormap);
        Bench_S32(writer, player->colormap);
        for (j = 0; j < NUMPSPRITES; ++j)
        {
            Bench_U32(writer, Bench_StateId(writer, player->psprites[j].state, true));
            Bench_S32(writer, player->psprites[j].tics);
            Bench_S32(writer, player->psprites[j].sx);
            Bench_S32(writer, player->psprites[j].sy);
        }
        Bench_U8(writer, player->didsecret ? 1u : 0u);
    }
    return writer->error == NULL;
}

static boolean Bench_Map(bench_writer_t *writer)
{
    int i;

    if (numsectors < 0 || numlines < 0 || numsides < 0
        || (numsectors != 0 && sectors == NULL)
        || (numlines != 0 && lines == NULL)
        || (numsides != 0 && sides == NULL))
        return Bench_Fail(writer, "STATE_MAP_ROOT");

    Bench_Tag(writer, UINT32_C(0x2050414d)); /* MAP  */
    Bench_U32(writer, (uint32_t)numsectors);
    for (i = 0; i < numsectors; ++i)
    {
        const sector_t *sector = &sectors[i];
        Bench_S32(writer, sector->floorheight);
        Bench_S32(writer, sector->ceilingheight);
        Bench_S32(writer, sector->soundtraversed);
        Bench_U32(writer, Bench_MobjId(writer, sector->soundtarget, true));
        Bench_U32(writer, Bench_MobjId(writer, sector->thinglist, true));
        Bench_S32(writer, sector->friction);
        Bench_S32(writer, sector->movefactor);
        Bench_S32(writer, sector->stairlock);
        Bench_S32(writer, sector->prevsec);
        Bench_S32(writer, sector->nextsec);
        Bench_S32(writer, sector->heightsec);
        Bench_S32(writer, sector->bottommap);
        Bench_S32(writer, sector->midmap);
        Bench_S32(writer, sector->topmap);
        Bench_S32(writer, sector->sky);
        Bench_S32(writer, sector->floor_xoffs);
        Bench_S32(writer, sector->floor_yoffs);
        Bench_S32(writer, sector->ceiling_xoffs);
        Bench_S32(writer, sector->ceiling_yoffs);
        Bench_S32(writer, sector->floorlightsec);
        Bench_S32(writer, sector->ceilinglightsec);
        Bench_S16(writer, sector->floorpic);
        Bench_S16(writer, sector->ceilingpic);
        Bench_S16(writer, sector->lightlevel);
        Bench_S16(writer, sector->special);
        Bench_S16(writer, sector->oldspecial);
        Bench_S16(writer, sector->tag);
    }

    Bench_U32(writer, (uint32_t)numsides);
    for (i = 0; i < numsides; ++i)
    {
        Bench_S32(writer, sides[i].textureoffset);
        Bench_S32(writer, sides[i].rowoffset);
        Bench_S16(writer, sides[i].toptexture);
        Bench_S16(writer, sides[i].bottomtexture);
        Bench_S16(writer, sides[i].midtexture);
        Bench_U32(writer, Bench_SectorId(writer, sides[i].sector, false));
        Bench_S32(writer, sides[i].special);
    }

    Bench_U32(writer, (uint32_t)numlines);
    for (i = 0; i < numlines; ++i)
    {
        Bench_U16(writer, lines[i].flags);
        Bench_S16(writer, lines[i].special);
        Bench_S16(writer, lines[i].tag);
        Bench_S16(writer, lines[i].tranlump);
    }
    return writer->error == NULL;
}

static boolean Bench_SpatialChains(bench_writer_t *writer)
{
    int sector_index;
    size_t block_count;
    size_t block_index;

    Bench_Tag(writer, UINT32_C(0x4e484353)); /* SCHN */
    Bench_U32(writer, (uint32_t)numsectors);
    for (sector_index = 0; sector_index < numsectors; ++sector_index)
    {
        mobj_t *mobj;
        mobj_t **expected_sprev = &sectors[sector_index].thinglist;
        const msecnode_t *node;
        const msecnode_t *previous_node = NULL;
        uint32_t count = 0;

        for (mobj = sectors[sector_index].thinglist; mobj; mobj = mobj->snext)
        {
            if (++count > BENCH_MAX_THINKERS || mobj->sprev != expected_sprev)
                return Bench_Fail(writer, "STATE_SECTOR_THING_CHAIN");
            expected_sprev = &mobj->snext;
        }
        Bench_U32(writer, count);
        for (mobj = sectors[sector_index].thinglist; mobj; mobj = mobj->snext)
            Bench_U32(writer, Bench_MobjId(writer, mobj, false));

        count = 0;
        for (node = sectors[sector_index].touching_thinglist;
             node; node = node->m_snext)
        {
            if (++count > BENCH_MAX_THINKERS || node->m_sprev != previous_node ||
                node->m_sector != &sectors[sector_index] || node->m_thing == NULL)
                return Bench_Fail(writer, "STATE_SECTOR_TOUCH_CHAIN");
            previous_node = node;
        }
        Bench_U32(writer, count);
        for (node = sectors[sector_index].touching_thinglist;
             node; node = node->m_snext)
            Bench_U32(writer, Bench_MobjId(writer, node->m_thing, false));
    }

    if (bmapwidth < 0 || bmapheight < 0 ||
        (bmapheight != 0 && (size_t)bmapwidth > SIZE_MAX / (size_t)bmapheight))
        return Bench_Fail(writer, "STATE_BLOCKMAP_ROOT");
    block_count = (size_t)bmapwidth * (size_t)bmapheight;
    if (block_count != 0 && blocklinks == NULL)
        return Bench_Fail(writer, "STATE_BLOCKMAP_ROOT");
    Bench_U32(writer, (uint32_t)bmapwidth);
    Bench_U32(writer, (uint32_t)bmapheight);
    for (block_index = 0; block_index < block_count; ++block_index)
    {
        mobj_t *mobj;
        mobj_t **expected_bprev = &blocklinks[block_index];
        uint32_t count = 0;
        for (mobj = blocklinks[block_index]; mobj; mobj = mobj->bnext)
        {
            if (++count > BENCH_MAX_THINKERS || mobj->bprev != expected_bprev)
                return Bench_Fail(writer, "STATE_BLOCK_CHAIN");
            expected_bprev = &mobj->bnext;
        }
        Bench_U32(writer, count);
        for (mobj = blocklinks[block_index]; mobj; mobj = mobj->bnext)
            Bench_U32(writer, Bench_MobjId(writer, mobj, false));
    }
    return writer->error == NULL;
}

static boolean Bench_Mobj(bench_writer_t *writer, const mobj_t *mobj)
{
    int type = (int)mobj->type;

    if (type < 0 || type >= NUMMOBJTYPES || mobj->info != &mobjinfo[type])
        return Bench_Fail(writer, "STATE_MOBJ_TYPE");
    Bench_S32(writer, mobj->x);
    Bench_S32(writer, mobj->y);
    Bench_S32(writer, mobj->z);
    Bench_U32(writer, mobj->angle);
    Bench_S32(writer, mobj->sprite);
    Bench_S32(writer, mobj->frame);
    Bench_S32(writer, mobj->floorz);
    Bench_S32(writer, mobj->ceilingz);
    Bench_S32(writer, mobj->dropoffz);
    Bench_S32(writer, mobj->radius);
    Bench_S32(writer, mobj->height);
    Bench_S32(writer, mobj->momx);
    Bench_S32(writer, mobj->momy);
    Bench_S32(writer, mobj->momz);
    Bench_S32(writer, type);
    Bench_S32(writer, mobj->tics);
    Bench_U32(writer, Bench_StateId(writer, mobj->state, false));
    Bench_U64(writer, (uint64_t)mobj->flags);
    Bench_S32(writer, mobj->intflags);
    Bench_S32(writer, mobj->health);
    Bench_S16(writer, mobj->movedir);
    Bench_S16(writer, mobj->movecount);
    Bench_S16(writer, mobj->strafecount);
    Bench_U32(writer, Bench_MobjId(writer, mobj->target, true));
    Bench_S16(writer, mobj->reactiontime);
    Bench_S16(writer, mobj->threshold);
    Bench_S16(writer, mobj->pursuecount);
    Bench_S16(writer, mobj->gear);
    Bench_U32(writer, Bench_PlayerId(writer, mobj->player, true));
    Bench_S16(writer, mobj->lastlook);
    Bench_MapThing(writer, &mobj->spawnpoint);
    Bench_U32(writer, Bench_MobjId(writer, mobj->tracer, true));
    Bench_U32(writer, Bench_MobjId(writer, mobj->lastenemy, true));
    Bench_S32(writer, mobj->friction);
    Bench_S32(writer, mobj->movefactor);
    {
        const msecnode_t *node;
        const msecnode_t *previous = NULL;
        uint32_t count = 0;
        for (node = mobj->touching_sectorlist; node; node = node->m_tnext)
        {
            if (++count > BENCH_MAX_THINKERS || node->m_tprev != previous ||
                node->m_thing != mobj || node->m_sector == NULL)
                return Bench_Fail(writer, "STATE_MOBJ_TOUCH_CHAIN");
            previous = node;
        }
        Bench_U32(writer, count);
        for (node = mobj->touching_sectorlist; node; node = node->m_tnext)
            Bench_U32(writer, Bench_SectorId(writer, node->m_sector, false));
    }
    return writer->error == NULL;
}

static boolean Bench_ThinkerPayload(bench_writer_t *writer,
                                    const thinker_t *thinker,
                                    bench_thinker_kind_t kind)
{
#define SECTOR_ID(value) Bench_U32(writer, Bench_SectorId(writer, (value), false))
#define S32(value) Bench_S32(writer, (int32_t)(value))
    switch (kind)
    {
    case BENCH_TH_MOBJ:
        return Bench_Mobj(writer, (const mobj_t *)thinker);
    case BENCH_TH_CEILING:
    {
        const ceiling_t *v = (const ceiling_t *)thinker;
        S32(v->type); SECTOR_ID(v->sector); S32(v->bottomheight); S32(v->topheight);
        S32(v->speed); S32(v->oldspeed); S32(v->crush); S32(v->newspecial);
        S32(v->oldspecial); S32(v->texture); S32(v->direction); S32(v->tag);
        S32(v->olddirection); return writer->error == NULL;
    }
    case BENCH_TH_DOOR:
    {
        const vldoor_t *v = (const vldoor_t *)thinker;
        S32(v->type); SECTOR_ID(v->sector); S32(v->topheight); S32(v->speed);
        S32(v->direction); S32(v->topwait); S32(v->topcountdown);
        S32(v->lighttag); return writer->error == NULL;
    }
    case BENCH_TH_FLOOR:
    {
        const floormove_t *v = (const floormove_t *)thinker;
        S32(v->type); S32(v->crush); SECTOR_ID(v->sector); S32(v->direction);
        S32(v->newspecial); S32(v->oldspecial); S32(v->texture);
        S32(v->floordestheight); S32(v->speed); return writer->error == NULL;
    }
    case BENCH_TH_PLAT:
    {
        const plat_t *v = (const plat_t *)thinker;
        SECTOR_ID(v->sector); S32(v->speed); S32(v->low); S32(v->high);
        S32(v->wait); S32(v->count); S32(v->status); S32(v->oldstatus);
        S32(v->crush); S32(v->tag); S32(v->type); return writer->error == NULL;
    }
    case BENCH_TH_FIREFLICKER:
    {
        const fireflicker_t *v = (const fireflicker_t *)thinker;
        SECTOR_ID(v->sector); S32(v->count); S32(v->maxlight); S32(v->minlight);
        return writer->error == NULL;
    }
    case BENCH_TH_FLASH:
    {
        const lightflash_t *v = (const lightflash_t *)thinker;
        SECTOR_ID(v->sector); S32(v->count); S32(v->maxlight); S32(v->minlight);
        S32(v->maxtime); S32(v->mintime); return writer->error == NULL;
    }
    case BENCH_TH_STROBE:
    {
        const strobe_t *v = (const strobe_t *)thinker;
        SECTOR_ID(v->sector); S32(v->count); S32(v->minlight); S32(v->maxlight);
        S32(v->darktime); S32(v->brighttime); return writer->error == NULL;
    }
    case BENCH_TH_GLOW:
    {
        const glow_t *v = (const glow_t *)thinker;
        SECTOR_ID(v->sector); S32(v->minlight); S32(v->maxlight); S32(v->direction);
        return writer->error == NULL;
    }
    case BENCH_TH_ELEVATOR:
    {
        const elevator_t *v = (const elevator_t *)thinker;
        S32(v->type); SECTOR_ID(v->sector); S32(v->direction);
        S32(v->floordestheight); S32(v->ceilingdestheight); S32(v->speed);
        return writer->error == NULL;
    }
    case BENCH_TH_SCROLL:
    {
        const scroll_t *v = (const scroll_t *)thinker;
        S32(v->dx); S32(v->dy); S32(v->affectee); S32(v->control);
        S32(v->last_height); S32(v->vdx); S32(v->vdy); S32(v->accel); S32(v->type);
        return true;
    }
    case BENCH_TH_FRICTION:
    {
        const friction_t *v = (const friction_t *)thinker;
        S32(v->friction); S32(v->movefactor); S32(v->affectee); return true;
    }
    case BENCH_TH_PUSHER:
    {
        const pusher_t *v = (const pusher_t *)thinker;
        S32(v->type); Bench_U32(writer, Bench_MobjId(writer, v->source, true));
        S32(v->x_mag); S32(v->y_mag); S32(v->magnitude); S32(v->radius);
        S32(v->x); S32(v->y); S32(v->affectee); return writer->error == NULL;
    }
    }
#undef S32
#undef SECTOR_ID
    return Bench_Fail(writer, "STATE_THINKER_KIND");
}

static boolean Bench_ThinkerClasses(bench_writer_t *writer)
{
    int class_index;

    Bench_Tag(writer, UINT32_C(0x53414c43)); /* CLASS */
    Bench_U32(writer, NUMTHCLASS);
    for (class_index = 0; class_index < NUMTHCLASS; ++class_index)
    {
        const thinker_t *cap = &thinkerclasscap[class_index];
        const thinker_t *thinker;
        const thinker_t *previous = cap;
        uint32_t count = 0;

        if (cap->cnext == NULL || cap->cprev == NULL)
            return Bench_Fail(writer, "STATE_THINKER_CLASS");
        for (thinker = cap->cnext; thinker != cap; thinker = thinker->cnext)
        {
            if (thinker == NULL || thinker->cprev != previous ||
                ++count > BENCH_MAX_THINKERS)
                return Bench_Fail(writer, "STATE_THINKER_CLASS");
            previous = thinker;
        }
        if (cap->cprev != previous)
            return Bench_Fail(writer, "STATE_THINKER_CLASS");
        Bench_U32(writer, count);
        for (thinker = cap->cnext; thinker != cap; thinker = thinker->cnext)
            Bench_U32(writer, Bench_RawThinkerId(writer, thinker));
    }
    return writer->error == NULL;
}

static boolean Bench_Thinkers(bench_writer_t *writer)
{
    const thinker_t *thinker;
    const thinker_t *previous = &thinkercap;
    uint32_t count = 0;
    uint32_t scanned = 0;
    bench_thinker_kind_t kind;

    if (thinkercap.next == NULL || thinkercap.prev == NULL)
        return Bench_Fail(writer, "STATE_THINKER_LIST");
    for (thinker = thinkercap.next; thinker != &thinkercap; thinker = thinker->next)
    {
        if (thinker == NULL || thinker->prev != previous || ++scanned > BENCH_MAX_THINKERS)
            return Bench_Fail(writer, "STATE_THINKER_LIST");
        if (!Bench_Tombstone(thinker))
        {
            if (!Bench_ThinkerKind(writer, thinker, &kind))
                return false;
            ++count;
        }
        previous = thinker;
    }
    if (thinkercap.prev != previous)
        return Bench_Fail(writer, "STATE_THINKER_LIST");

    Bench_Tag(writer, UINT32_C(0x4b4e4854)); /* THNK */
    Bench_U32(writer, count);
    count = 0;
    for (thinker = thinkercap.next; thinker != &thinkercap; thinker = thinker->next)
    {
        if (Bench_Tombstone(thinker))
            continue;
        if (!Bench_ThinkerKind(writer, thinker, &kind))
            return false;
        Bench_U32(writer, ++count);
        Bench_U8(writer, (uint8_t)kind);
        if (!Bench_ThinkerPayload(writer, thinker, kind))
            return false;
    }
    return Bench_ThinkerClasses(writer);
}

boolean D_BenchmarkStateCRC(uint32_t *crc, const char **error)
{
    bench_writer_t writer;

    if (error != NULL)
        *error = NULL;
    if (crc == NULL)
    {
        if (error != NULL)
            *error = "STATE_CRC_OUT";
        return false;
    }
    if (CHAR_BIT != 8 || sizeof(int) != 4 || sizeof(short) != 2
        || sizeof(fixed_t) != 4 || sizeof(angle_t) != 4)
    {
        if (error != NULL)
            *error = "STATE_INTEGER_ABI";
        return false;
    }
    if (gamestate != GS_LEVEL)
    {
        if (error != NULL)
            *error = "STATE_NOT_LEVEL";
        return false;
    }

    writer.value = UINT32_C(0xffffffff);
    writer.error = NULL;
    Bench_Tag(&writer, UINT32_C(0x43534250)); /* PBSC */
    Bench_U32(&writer, D_BENCHMARK_STATE_CRC_FORMAT);
    if (!Bench_Globals(&writer) || !Bench_Players(&writer) ||
        !Bench_Map(&writer) || !Bench_SpatialChains(&writer) ||
        !Bench_Thinkers(&writer))
        goto invalid;

    *crc = writer.value ^ UINT32_C(0xffffffff);
    return true;

invalid:
    if (error != NULL)
        *error = writer.error != NULL ? writer.error : "STATE_INVALID";
    return false;
}
