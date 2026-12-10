/*
 ** native-events.cpp
 **
 ** Native versions of the default RPG Maker VX Ace map character code
 ** (Game_CharacterBase, Game_Character, Game_Event, Game_Map, Sprite_Base,
 ** Sprite_Character and Spriteset_Map). With hundreds of events on a map,
 ** running these small methods in Ruby is most of a frame on the Vita.
 **
 ** How a game keeps its own behaviour:
 ** - A method is replaced only if the game's script section still holds the
 **   default text of that method (checked by launcher/native_events.rb right
 **   after the section ran, before any later script can alias it). Scripts
 **   that alias a default method and add to it then wrap the native one.
 ** - Inside native code, each call to another method (on the character, the
 **   map, the sprite, or an engine object) first checks that the object's
 **   class still resolves that name to the default or native method. If a
 **   game replaced it, the call goes through Ruby as before.
 ** - Arithmetic keeps Ruby's types: Integer stays Integer, Float stays
 **   Float, with Ruby's rounding and comparison rules. Anything that is not
 **   a plain Integer or Float goes through Ruby's own operators.
 **
 ** Set $hardrpg_native_events = false in a per-game shim to keep Ruby.
 */

#include "binding-util.h"

#include <cmath>
#include <chrono>
#include "sprite.h"
#include "viewport.h"
#include "etc.h"
#include "sharedstate.h"
#include "graphics.h"
#include <SDL.h>
#include <cstring>
#include <string>
#include <ruby/encoding.h>
#include <map>
#include <unordered_map>
#include <string>
#include <utility>
#include <array>
#include <vector>

extern "C" VALUE rb_gvar_get(ID);

/* ------------------------------------------------------------------ */
/* Engine method registry (filled by _rb_define_method & co.)          */

namespace {
struct RecordKey {
    VALUE klass;
    ID mid;
    bool operator<(const RecordKey &o) const {
        return klass < o.klass || (klass == o.klass && mid < o.mid);
    }
};
std::map<RecordKey, RubyMethod> &registry() {
    static std::map<RecordKey, RubyMethod> r;
    return r;
}
} // namespace

void bindingRecordMethod(VALUE klass, const char *name, RubyMethod func) {
    registry()[RecordKey{klass, rb_intern(name)}] = func;
}

static RubyMethod engineMethod(VALUE klass, ID mid) {
    auto it = registry().find(RecordKey{klass, mid});
    return it == registry().end() ? nullptr : it->second;
}

/* ------------------------------------------------------------------ */
/* Method resolution checks                                            */

static uint32_t g_epoch = 1;   /* bumped on any method definition/include */
static VALUE g_module = Qnil;  /* HardRPGNative */
static ID id_resolves, id_super_ok, id_instance_method;

/* Instance variable read with a per-call-site cache, as Ruby's own getinstancevariable does:
 * for a plain object (T_OBJECT) whose ivars live in a separate array, a name's position comes
 * from the class's index table and never changes for that table, so later reads are an array
 * load. Anything else (embedded objects, sprites, other types) uses rb_ivar_get. */
struct IvSite {
    VALUE klass[2];
    const void *tbl[2];
    uint32_t index[2];
    uint8_t next;
};
static inline VALUE ivFast(VALUE o, ID id, IvSite &s) {
    if (!RB_SPECIAL_CONST_P(o) && RB_BUILTIN_TYPE(o) == RUBY_T_OBJECT && !RB_FL_ANY_RAW(o, ROBJECT_EMBED)) {
        VALUE k = RBASIC(o)->klass;
        const void *t = ROBJECT(o)->as.heap.iv_index_tbl;
        for (int j = 0; j < 2; ++j) {
            if (s.klass[j] == k && s.tbl[j] == t) {
                uint32_t i = s.index[j];
                if (i < ROBJECT(o)->as.heap.numiv) {
                    VALUE v = ROBJECT(o)->as.heap.ivptr[i];
                    return v == Qundef ? Qnil : v;
                }
                return Qnil;
            }
        }
        st_data_t ent;
        if (t && st_lookup((st_table *)t, (st_data_t)id, &ent)) {
            int j = s.next++ & 1;
            s.klass[j] = k;
            s.tbl[j] = t;
            s.index[j] = *(const uint32_t *)ent; /* rb_iv_index_tbl_entry.index */
        }
    }
    return rb_ivar_get(o, id);
}
static inline void ivSetFast(VALUE o, ID id, VALUE val, IvSite &s) {
    if (!RB_SPECIAL_CONST_P(o) && RB_BUILTIN_TYPE(o) == RUBY_T_OBJECT && !RB_FL_ANY_RAW(o, ROBJECT_EMBED) &&
        !OBJ_FROZEN(o)) {
        VALUE k = RBASIC(o)->klass;
        const void *t = ROBJECT(o)->as.heap.iv_index_tbl;
        for (int j = 0; j < 2; ++j) {
            if (s.klass[j] == k && s.tbl[j] == t) {
                uint32_t i = s.index[j];
                if (i < ROBJECT(o)->as.heap.numiv) {
                    RB_OBJ_WRITE(o, &ROBJECT(o)->as.heap.ivptr[i], val);
                    return;
                }
                break;
            }
        }
        st_data_t ent;
        if (t && st_lookup((st_table *)t, (st_data_t)id, &ent)) {
            uint32_t i = *(const uint32_t *)ent;
            int j = s.next++ & 1;
            s.klass[j] = k;
            s.tbl[j] = t;
            s.index[j] = i;
            if (i < ROBJECT(o)->as.heap.numiv) {
                RB_OBJ_WRITE(o, &ROBJECT(o)->as.heap.ivptr[i], val);
                return;
            }
        }
    }
    rb_ivar_set(o, id, val);
}
/* SK_KNOWN: a script's own Ruby method whose text is known; only checked, always called through Ruby. */
enum SlotKind { SK_NONE, SK_NATIVE, SK_ENGINE, SK_ATTR, SK_KNOWN };

typedef VALUE (*NativeFn)(VALUE self, int argc, const VALUE *argv, bool fromRuby);

struct Slot {
    const char *owner_name;
    const char *name;
    ID mid;
    int kind;
    VALUE owner;
    VALUE expect;       /* UnboundMethod the name must resolve to */
    RubyMethod engine;  /* SK_ENGINE */
    ID ivar;            /* SK_ATTR */
    NativeFn native;    /* SK_NATIVE */
    int superSlot;      /* SK_NATIVE: slot its `super` must reach, or -1 */
    int superAlt;       /* another slot `super` may reach instead (a script's wrapper), or -1 */
    int superAlt2;      /* third slot `super` may reach instead (e.g. an included module), or -1 */
    int superFrom;      /* helper slot: the slot whose `super` its native method makes, or -1 */
    /* one-entry cache */
    VALUE cKlass;
    uint32_t cEpoch;
    bool cOk;
    /* super check cache (per receiver class, since modules resolve super in klass.ancestors) */
    VALUE sKlass;
    uint32_t sEpoch;
    bool sOk;
    int sWhich; /* the slot `super` reaches when sOk */
    /* one-entry altSlot cache */
    VALUE aKlass;
    uint32_t aEpoch;
    int aWhich;
    bool noArgs;        /* SK_NATIVE: its method takes no arguments */
    /* statistics */
    uint32_t direct, viaRuby, viaAlt;
};

enum SlotId {
    /* Game_CharacterBase */
    S_GCB_moving, S_GCB_jumping, S_GCB_stopping, S_GCB_real_move_speed, S_GCB_distance_per_frame,
    S_GCB_dash, S_GCB_object_character, S_GCB_shift_y, S_GCB_jump_height, S_GCB_screen_x,
    S_GCB_screen_y, S_GCB_screen_z, S_GCB_normal_priority, S_GCB_update, S_GCB_update_move,
    S_GCB_update_stop, S_GCB_update_animation, S_GCB_update_anime_count, S_GCB_update_anime_pattern,
    S_GCB_update_jump, S_GCB_update_bush_depth,
    /* attributes of Game_CharacterBase */
    S_GCB_tile_id, S_GCB_character_name, S_GCB_character_index, S_GCB_pattern, S_GCB_direction,
    S_GCB_opacity, S_GCB_blend_type, S_GCB_bush_depth, S_GCB_transparent, S_GCB_animation_id,
    S_GCB_balloon_id,
    /* Game_Character */
    S_GC_update_stop, S_GC_update_routine_move,
    /* Game_Event */
    S_GE_update, S_GE_update_stop, S_GE_update_self_movement, S_GE_near_the_screen,
    S_GE_stop_count_threshold, S_GE_check_event_trigger_auto, S_GE_move_type_random,
    S_GE_move_type_toward_player, S_GE_move_type_custom, S_GE_start,
    /* popular scripts: symbol encounter, CACAO off-screen movement, 8-direction movement,
     * kure region pass, MOG Anti Lag (and the alias names their wrappers call) */
    S_GC_update, S_GC_update_symbol_opacity, S_GE_update_symbol_opacity, S_GE_self_movable,
    S_GE_update_anti_lag, S_GE_anti_lag_on_screen, S_GE_can_update, S_GV_aref, S_GSW_aref, S_SW_stop_npc, S_GS_anti_lag,
    S_GM_display_x, S_GM_display_y, S_SC_check_can_update_sprite, S_SPR_visible,
    S_H_GE_update_symbol, S_H_GE_update_mog, S_H_GC_update_symbol, S_H_GE_usm_symbol,
    S_H_GCB_rms_8dir, S_H_SC_update_mog,
    /* CanariAlternate Multilayer, star aura effect, MOG Damage Popup, Random Add Animation, MINTO Light */
    S_SC_update_junction_sprite, S_SC_reset_sprite_origin, S_SC_dispose_junction_sprites,
    S_SC_multi_viewport, S_SC_valid_x, S_SC_valid_y, S_GM_floor_xy, S_GM_round_x, S_GM_round_y,
    S_GT_multi_viewport_accessor, S_GCB_current_floor, S_SPR_star_aura_effects_update,
    S_GC_star_aura_effect_update, S_SAE_update_aura_effect, S_SAE_aura_effect_data,
    S_SAE_aura_effect_data_delete_opacity_zero,
    S_SC_update_tile_src_rect, S_SC_update_animation, S_GM_reset_updating_event,
    S_GCB_update_current_floor, S_H_GCB_u_ml, S_H_SC_u_aura,
    S_H_SB_ani_rand, S_H_SB_u_mog_dmg, S_SB_update_damage_popup, S_SB_can_create_damage,
    S_GS_damage_popup_map, S_GCB_battler,
    S_ALS_update, S_ALS_dispose_light, S_AGEL_get_light_data, S_AGEL_update,
    /* Game_Map */
    S_GM_adjust_x, S_GM_adjust_y, S_GM_loop_horizontal, S_GM_loop_vertical, S_GM_width, S_GM_height,
    S_GM_screen_tile_x, S_GM_screen_tile_y, S_GM_update_events,
    /* passability (default texts) and what they read */
    S_GCB_passable, S_GCB_map_passable, S_GCB_debug_through, S_GCB_reverse_dir, S_GCB_cw_characters,
    S_GCB_cw_events, S_GCB_cw_vehicles, S_GCB_pos, S_GCB_pos_nt, S_GE_cw_characters, S_GE_cw_player,
    S_GP_map_passable, S_GP_debug_through, S_GP_collide, S_GM_passable, S_GM_check_passage, S_GM_all_tiles,
    S_GM_layered_tiles, S_GM_tile_id, S_GM_tile_events_xy, S_GM_tileset, S_GM_events_xy_nt, S_GM_valid,
    S_GM_round_x_wd, S_GM_round_y_wd, S_GM_boat, S_GM_ship, S_MAP_data, S_TS_flags, S_TBL_aref,
    S_HSH_values, S_ARY_select, S_ARY_collect, S_ARY_plus, S_SYM_eqq, S_GVH_pos,
    /* Game_Map autorun scan, Game_Vehicle, RPG::CommonEvent (engine Ruby), Enumerable#find on Array */
    S_GM_setup_autorun_common_event, S_GVH_screen_y, S_GVH_altitude, S_CE_autorun, S_ENUM_find,
    /* Galv's Region Effects wrappers, DMO screen_z wrapper (alias names), keyboard scripts on Input */
    S_H_GM_ue_galv, S_H_SM_uc_galv, S_H_GCB_sz_dmo, S_IN_update_hime, S_IN_update_zale,
    /* LonaRPG: CHS events, its keyboard Input.update; Game_Interpreter#running?; RPG page attributes */
    S_GE_cpc, S_GE_use_chs, S_GE_sex_mode, S_GE_character_index_lona, S_IN_update_lona, S_GI_running,
    S_PAGE_graphic, S_GRAPHIC_character_name, S_STR_include, S_SC_need_update, S_SC_update_tone, S_GE_deleted,
    S_GCB_screen_y_common, S_GCB_screen_y_sample, S_TONE_eq, S_GD_calculate_date,
    S_SC_update_other_ex, S_GCB_zoom_x, S_GCB_zoom_y, S_GCB_mirror, S_GCB_angle, S_GCB_animation,
    S_SPR_set_zoom_x, S_SPR_set_zoom_y, S_SPR_set_mirror, S_SPR_set_angle,
    S_GE_update_npc, S_GE_npc_disabled, S_GE_cet_region, S_GE_cet_over, S_GE_trigger_in, S_SEX_uas, S_GCB_ucee,
    S_H_GCB_uapcs, S_GE_update_npc_stop, S_GCB_turn_based, S_GCB_finish_turn, S_GM_turn_based,
    S_GE_szpr, S_GE_screen_z, S_GAS_aref, S_SS_aref, S_AS_get_stat, S_GBB_hidden, S_GBB_states, S_LS_refresh_xyh,
    S_GBB_exist, S_GPA_max_battle_members, S_GPA_all_members, S_GPA_battle_members, S_GPL_actor,
    S_GCB_forced_x, S_GCB_forced_y, S_GCB_tone, S_GE_backgroundEvent,
    S_CHS_chs_type, S_CHS_chs_need_update, S_CHS_set_char_block_height, S_CHS_set_char_block_width,
    S_GE_update_delete_frame, S_GE_update_npc_dodge_and_aggro, S_GE_update_npc_sensor,
    S_GE_sensor_stop_count_threshold, S_GE_update_dodge,
    S_NPC_action_state, S_NPC_alert_level, S_NPC_sensor_freq, S_NPC_is_fatigue,
    S_NPC_update_frame, S_NPC_update_state_frames, S_BS_update_stun,
    S_GM_isOverMap, S_NPC_target, S_NPC_ai_state,
    S_GE_normal_move_type, S_GE_update_anime_pattern,
    /* Victor Engine Character Control: its attributes, resting_pose (checked) and wrapper aliases */
    S_GCB_pose_sufix, S_GCB_idle_stance, S_GCB_resting_pose, S_H_GCB_uac_vic, S_H_GCB_uap_vic,
    S_H_GCB_us_vic, S_H_SC_gc_vic,
    S_FFI_call, S_DL_aref, S_DL_to_i, S_HSH_aref, S_HSH_aset, S_HSH_each_value, S_ARY_any,
    /* RPG data attributes (engine Ruby module) */
    S_MAP_scroll_type, S_MAP_width, S_MAP_height, S_EVENT_id,
    /* Sprite_Base */
    S_SB_update, S_SB_animation, S_SB_update_animation,
    /* Sprite_Character */
    S_SC_update, S_SC_update_bitmap, S_SC_graphic_changed, S_SC_update_src_rect, S_SC_update_position,
    S_SC_update_other, S_SC_update_balloon, S_SC_setup_new_effect, S_SC_move_animation,
    S_SC_set_tile_bitmap, S_SC_set_character_bitmap, S_SC_start_animation, S_SC_start_balloon,
    S_SC_sp1_orig,
    /* Spriteset_Map */
    S_SM_update_characters, S_SM_refresh_characters,
    /* engine */
    S_SPR_update, S_SPR_x, S_SPR_y, S_SPR_set_x, S_SPR_set_y, S_SPR_set_z, S_SPR_set_opacity,
    S_SPR_set_blend_type, S_SPR_set_bush_depth, S_SPR_set_visible, S_SPR_src_rect, S_RECT_set,
    S_SPR_set_ox, S_SPR_set_oy, S_SPR_set_viewport, S_SPR_opacity, S_ARY_each, S_ARY_delete_if,
    S_ARY_each_with_index,
    S_GFX_width, S_GFX_height, S_ARY_clear, S_STR_eq, S_STR_neq, S_ARY_aref, S_INT_zero,
    S_INT_truncate, S_FLO_truncate, S_INT_between, S_OBJ_is_a,
    S_COUNT
};

static_assert(S_COUNT <= 512, "slot key shift");
static Slot g_slots[S_COUNT];
static IvSite g_attrSites[S_COUNT];
static ID id_src_rect_iv;

static void slotDef(int id, const char *owner, const char *name) {
    Slot &s = g_slots[id];
    s = Slot();
    s.owner_name = owner;
    s.name = name;
    s.mid = rb_intern(name);
    s.kind = SK_NONE;
    s.owner = Qnil;
    s.expect = Qnil;
    s.superSlot = -1;
    s.superAlt = -1;
    s.superAlt2 = -1;
    s.superFrom = -1;
    s.sKlass = Qnil;
    s.aKlass = Qnil;
    s.aEpoch = 0;
    s.aWhich = -1;
}

static bool superOkFor(Slot &s, int id, VALUE klass, int &whichOut);

static bool computeOk(Slot &s, VALUE klass) {
    if (s.kind == SK_NONE || NIL_P(s.expect))
        return false;
    VALUE args[4] = {klass, ID2SYM(s.mid), s.owner, s.expect};
    return RTEST(rb_funcallv(g_module, id_resolves, 4, args));
}

/* Answers per (class, slot), valid until the next method change anywhere. A frame
 * walks events, vehicles, followers and the player, so each slot sees several classes. */
struct Memo {
    uint32_t epoch;
    bool ok;
};
static std::unordered_map<uint64_t, Memo> g_memo;
static uint32_t g_checks = 0; /* slow (Ruby-level) checks done */

static bool slotOkSlow(Slot &s, int id, VALUE klass) {
    uint64_t key = ((uint64_t)klass << 9) | (uint64_t)id;
    auto it = g_memo.find(key);
    if (it != g_memo.end() && it->second.epoch == g_epoch)
        return it->second.ok;
    g_checks++;
    bool ok = computeOk(s, klass);
    /* A native that calls `super` (or a helper running such a native) is only used directly
     * while that `super` reaches a default/native method too. */
    int sf = s.superFrom >= 0 ? s.superFrom : id;
    int dummy = -1;
    if (ok && s.kind == SK_NATIVE && g_slots[sf].superSlot >= 0)
        ok = superOkFor(g_slots[sf], sf, klass, dummy);
    g_memo[key] = Memo{g_epoch, ok};
    return ok;
}

/* Does `klass` resolve the slot's name to the default/native method? */
static inline bool slotOk(Slot &s, VALUE klass) {
    if (s.cKlass == klass && s.cEpoch == g_epoch)
        return s.cOk;
    bool ok = slotOkSlow(s, (int)(&s - g_slots), klass);
    s.cKlass = klass;
    s.cEpoch = g_epoch;
    s.cOk = ok;
    return ok;
}

/* Does `super` inside this slot's native method reach a default/native method for receiver class `klass`? */
struct SuperMemo {
    uint32_t epoch;
    bool ok;
    int which;
};
static std::unordered_map<uint64_t, SuperMemo> g_superMemo;

static bool superOkFor(Slot &s, int id, VALUE klass, int &whichOut) {
    if (s.sKlass == klass && s.sEpoch == g_epoch) {
        whichOut = s.sWhich;
        return s.sOk;
    }
    uint64_t key = ((uint64_t)klass << 9) | (uint64_t)id;
    auto it = g_superMemo.find(key);
    if (it != g_superMemo.end() && it->second.epoch == g_epoch) {
        s.sKlass = klass;
        s.sEpoch = g_epoch;
        s.sOk = it->second.ok;
        s.sWhich = it->second.which;
        whichOut = s.sWhich;
        return s.sOk;
    }
    bool ok = false;
    int which = -1;
    for (int ti : {s.superSlot, s.superAlt, s.superAlt2}) {
        if (ti < 0)
            continue;
        Slot &t = g_slots[ti];
        if (t.kind == SK_NONE || NIL_P(t.expect))
            continue;
        int subWhich = -1;
        if (t.kind == SK_NATIVE && t.superSlot >= 0 && !superOkFor(t, ti, klass, subWhich))
            continue;
        VALUE args[5] = {klass, s.owner, ID2SYM(s.mid), t.owner, t.expect};
        if (RTEST(rb_funcallv(g_module, id_super_ok, 5, args))) {
            ok = true;
            which = ti;
            break;
        }
    }
    g_superMemo[key] = SuperMemo{g_epoch, ok, which};
    s.sKlass = klass;
    s.sEpoch = g_epoch;
    s.sOk = ok;
    s.sWhich = which;
    whichOut = which;
    return ok;
}

/* Another slot of the same name whose native this class resolves to: a subclass's own default
 * method (the default Game_CharacterBase#update calls update_stop, which a Game_Event resolves to
 * Game_Event#update_stop). -1 when there is none. Only for calls without arguments. */
static std::unordered_map<uint64_t, Memo> g_altMemo;
static std::unordered_map<uint64_t, int> g_altWhich;
static int altSlot(int id, VALUE klass) {
    Slot &s = g_slots[id];
    if (s.aKlass == klass && s.aEpoch == g_epoch)
        return s.aWhich;
    uint64_t key = ((uint64_t)klass << 9) | (uint64_t)id;
    auto it = g_altMemo.find(key);
    int which = -1;
    if (it != g_altMemo.end() && it->second.epoch == g_epoch) {
        which = it->second.ok ? g_altWhich[key] : -1;
    } else {
        for (int j = 0; j < S_COUNT && which < 0; ++j) {
            Slot &t = g_slots[j];
            if (j != id && t.kind == SK_NATIVE && t.noArgs && t.mid == g_slots[id].mid && slotOk(t, klass))
                which = j;
        }
        g_altMemo[key] = Memo{g_epoch, which >= 0};
        g_altWhich[key] = which;
    }
    s.aKlass = klass;
    s.aEpoch = g_epoch;
    s.aWhich = which;
    return which;
}

/* The engine's own Sprite accessors that the natives use every frame, done on the C++ sprite as
 * their bindings do it (same argument rules, same return value), without the binding call. A
 * disposed sprite, or an argument the binding would convert or reject, takes the binding. */
static inline bool numToIntDirect(VALUE v, int &out) {
    if (FIXNUM_P(v)) {
        long l = FIX2LONG(v);
        if (l < INT_MIN || l > INT_MAX)
            return false;
        out = (int)l;
        return true;
    }
    if (RB_FLOAT_TYPE_P(v)) {
        double d = RFLOAT_VALUE(v);
        if (!std::isfinite(d) || d < -2147483648.0 || d >= 2147483648.0)
            return false;
        out = (int)d;
        return true;
    }
    return false;
}
static inline bool numToFloatDirect(VALUE v, float &out) {
    if (FIXNUM_P(v)) {
        out = (float)FIX2LONG(v);
        return true;
    }
    if (RB_FLOAT_TYPE_P(v)) {
        out = (float)RFLOAT_VALUE(v);
        return true;
    }
    return false;
}
static bool spriteDirect(int id, VALUE obj, int argc, const VALUE *argv, VALUE &ret) {
    switch (id) {
    case S_SPR_x: case S_SPR_y: case S_SPR_set_x: case S_SPR_set_y: case S_SPR_set_z:
    case S_SPR_set_opacity: case S_SPR_set_blend_type: case S_SPR_set_bush_depth: case S_SPR_set_visible:
    case S_SPR_set_zoom_x: case S_SPR_set_zoom_y: case S_SPR_set_mirror: case S_SPR_set_angle:
        break;
    default:
        return false;
    }
    Sprite *sp = getPrivateDataNoRaise<Sprite>(obj);
    if (!sp || sp->isDisposed())
        return false;
    if (id == S_SPR_x || id == S_SPR_y) {
        if (argc != 0)
            return false;
        ret = INT2FIX(id == S_SPR_x ? sp->getX() : sp->getY());
        return true;
    }
    if (argc != 1)
        return false;
    VALUE v = argv[0];
    if (id == S_SPR_set_visible || id == S_SPR_set_mirror) {
        bool b = RTEST(v);
        GFX_LOCK;
        if (id == S_SPR_set_visible)
            sp->setVisible(b);
        else
            sp->setMirror(b);
        GFX_UNLOCK;
        ret = b ? Qtrue : Qfalse;
        return true;
    }
    if (id == S_SPR_set_zoom_x || id == S_SPR_set_zoom_y || id == S_SPR_set_angle) {
        float f;
        if (!numToFloatDirect(v, f))
            return false;
        GFX_LOCK;
        if (id == S_SPR_set_zoom_x)
            sp->setZoomX(f);
        else if (id == S_SPR_set_zoom_y)
            sp->setZoomY(f);
        else
            sp->setAngle(f);
        GFX_UNLOCK;
        ret = v;
        return true;
    }
    int n;
    if (!numToIntDirect(v, n))
        return false;
    GFX_LOCK;
    switch (id) {
    case S_SPR_set_x: sp->setX(n); break;
    case S_SPR_set_y: sp->setY(n); break;
    case S_SPR_set_z: sp->setZ(n); break;
    case S_SPR_set_opacity: sp->setOpacity(n); break;
    case S_SPR_set_blend_type: sp->setBlendType(n); break;
    default: sp->setBushDepth(n); break;
    }
    GFX_UNLOCK;
    ret = v; /* the setters return their argument */
    return true;
}

/* Call `name` on obj: directly when it is still the default, else through Ruby. */
static VALUE callSlot(VALUE obj, int id, int argc, const VALUE *argv) {
    Slot &s = g_slots[id];
    VALUE klass = rb_class_of(obj);
    if (slotOk(s, klass)) {
        s.direct++;
        switch (s.kind) {
        case SK_ATTR:
            return ivFast(obj, s.ivar, g_attrSites[id]);
        case SK_ENGINE: {
            VALUE ret;
            if (spriteDirect(id, obj, argc, argv, ret))
                return ret;
            return s.engine(argc, const_cast<VALUE *>(argv), obj);
        }
        case SK_NATIVE:
            return s.native(obj, argc, argv, false);
        }
    }
    /* Attribute slots too: a subclass may override a reader with a native of its own
     * (LonaRPG's Game_Event#character_index, read by the sprite natives every frame). */
    if (argc == 0) {
        int j = altSlot(id, klass);
        if (j >= 0) {
            Slot &t = g_slots[j];
            s.viaAlt++;
            t.direct++;
            return t.native(obj, 0, nullptr, false);
        }
    }
    s.viaRuby++;
    return rb_funcallv(obj, s.mid, argc, argv);
}

static inline VALUE call0(VALUE obj, int id) { return callSlot(obj, id, 0, nullptr); }
static inline VALUE call1(VALUE obj, int id, VALUE a) { return callSlot(obj, id, 1, &a); }
static inline VALUE call2(VALUE obj, int id, VALUE a, VALUE b) {
    VALUE v[2] = {a, b};
    return callSlot(obj, id, 2, v);
}

/* `super` from inside the native method of slot `id`. */
static VALUE callSuper(VALUE self, int id, int argc, const VALUE *argv, bool fromRuby) {
    Slot &s = g_slots[id];
    int which = -1;
    if (superOkFor(s, id, rb_class_of(self), which)) {
        Slot &t = g_slots[which];
        t.direct++;
        switch (t.kind) {
        case SK_ENGINE:
            return t.engine(argc, const_cast<VALUE *>(argv), self);
        case SK_NATIVE:
            return t.native(self, argc, argv, false);
        case SK_ATTR:
            return rb_ivar_get(self, t.ivar);
        }
    }
    /* Only reached when called from Ruby (a direct call needs superOk). */
    (void)fromRuby;
    return rb_call_super(argc, argv);
}

/* The default Ruby body, kept under a private alias. */
static ID origId(int id) {
    std::string n = std::string("__nev_orig_") + g_slots[id].name;
    return rb_intern(n.c_str());
}
static ID g_orig[S_COUNT];
static inline VALUE callOrig(VALUE self, int id, int argc, const VALUE *argv) {
    return rb_funcallv(self, g_orig[id], argc, argv);
}

/* ------------------------------------------------------------------ */
/* Ruby arithmetic on Integer/Float with Ruby's results                */

static ID id_plus, id_minus, id_mul, id_div, id_mod, id_lt, id_gt, id_le, id_ge, id_eq, id_neq,
    id_uminus, id_pow, id_aref, id_max, id_min, id_running, id_setup, id_update, id_clear, id_abs;

static inline bool isFlo(VALUE v) { return RB_FLOAT_TYPE_P(v); }
static inline double fv(VALUE v) { return FIXNUM_P(v) ? (double)FIX2LONG(v) : RFLOAT_VALUE(v); }
static inline bool plain(VALUE v) { return FIXNUM_P(v) || isFlo(v); }

static VALUE nAdd(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return LONG2NUM(FIX2LONG(a) + FIX2LONG(b));
    if (plain(a) && plain(b) && (isFlo(a) || isFlo(b)))
        return DBL2NUM(fv(a) + fv(b));
    return rb_funcall(a, id_plus, 1, b);
}
static VALUE nSub(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return LONG2NUM(FIX2LONG(a) - FIX2LONG(b));
    if (plain(a) && plain(b) && (isFlo(a) || isFlo(b)))
        return DBL2NUM(fv(a) - fv(b));
    return rb_funcall(a, id_minus, 1, b);
}
static VALUE nMul(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return LL2NUM((long long)FIX2LONG(a) * (long long)FIX2LONG(b));
    if (plain(a) && plain(b) && (isFlo(a) || isFlo(b)))
        return DBL2NUM(fv(a) * fv(b));
    return rb_funcall(a, id_mul, 1, b);
}
static VALUE nDiv(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b) && FIX2LONG(b) != 0) {
        long x = FIX2LONG(a), y = FIX2LONG(b);
        long q = x / y;
        if ((x % y != 0) && ((x < 0) != (y < 0)))
            q -= 1;
        return LONG2NUM(q);
    }
    if (plain(a) && plain(b) && (isFlo(a) || isFlo(b)))
        return DBL2NUM(fv(a) / fv(b));
    return rb_funcall(a, id_div, 1, b);
}
static VALUE nMod(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b) && FIX2LONG(b) != 0) {
        long x = FIX2LONG(a), y = FIX2LONG(b);
        long r = x % y;
        if (r != 0 && ((r < 0) != (y < 0)))
            r += y;
        return LONG2NUM(r);
    }
    return rb_funcall(a, id_mod, 1, b);
}
static VALUE nNeg(VALUE a) {
    if (FIXNUM_P(a))
        return LONG2NUM(-FIX2LONG(a));
    if (isFlo(a))
        return DBL2NUM(-RFLOAT_VALUE(a));
    return rb_funcall(a, id_uminus, 0);
}
/* Comparisons return Ruby's truth value. */
static bool nLt(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return FIX2LONG(a) < FIX2LONG(b);
    if (plain(a) && plain(b))
        return fv(a) < fv(b);
    return RTEST(rb_funcall(a, id_lt, 1, b));
}
static bool nGt(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return FIX2LONG(a) > FIX2LONG(b);
    if (plain(a) && plain(b))
        return fv(a) > fv(b);
    return RTEST(rb_funcall(a, id_gt, 1, b));
}
static bool nLe(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return FIX2LONG(a) <= FIX2LONG(b);
    if (plain(a) && plain(b))
        return fv(a) <= fv(b);
    return RTEST(rb_funcall(a, id_le, 1, b));
}
static bool nGe(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return FIX2LONG(a) >= FIX2LONG(b);
    if (plain(a) && plain(b))
        return fv(a) >= fv(b);
    return RTEST(rb_funcall(a, id_ge, 1, b));
}
static bool nEq(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return a == b;
    if (plain(a) && plain(b))
        return fv(a) == fv(b);
    if (RB_TYPE_P(a, T_STRING) && RB_TYPE_P(b, T_STRING) && rb_class_of(a) == rb_cString &&
        slotOk(g_slots[S_STR_eq], rb_cString))
        return RTEST(rb_str_equal(a, b));
    if (NIL_P(a))
        return NIL_P(b);
    return RTEST(rb_funcall(a, id_eq, 1, b));
}
static bool nNe(VALUE a, VALUE b) {
    if ((FIXNUM_P(a) || isFlo(a) || NIL_P(a)) && (plain(b) || NIL_P(b)))
        return !nEq(a, b);
    if (RB_TYPE_P(a, T_STRING) && RB_TYPE_P(b, T_STRING) && rb_class_of(a) == rb_cString &&
        slotOk(g_slots[S_STR_neq], rb_cString) && slotOk(g_slots[S_STR_eq], rb_cString))
        return !RTEST(rb_str_equal(a, b));
    return RTEST(rb_funcall(a, id_neq, 1, b));
}
static inline bool nanv(VALUE v) { return isFlo(v) && std::isnan(RFLOAT_VALUE(v)); }
/* [a, b].max / [a, b].min: ties keep a. */
static VALUE nMax2(VALUE a, VALUE b) {
    if (plain(a) && plain(b) && !nanv(a) && !nanv(b))
        return nGt(b, a) ? b : a;
    return rb_funcall(rb_ary_new_from_args(2, a, b), id_max, 0);
}
static VALUE nMin2(VALUE a, VALUE b) {
    if (plain(a) && plain(b) && !nanv(a) && !nanv(b))
        return nLt(b, a) ? b : a;
    return rb_funcall(rb_ary_new_from_args(2, a, b), id_min, 0);
}
static inline VALUE rbool(bool b) { return b ? Qtrue : Qfalse; }

/* ------------------------------------------------------------------ */
/* Instance variable ids                                               */

static ID iv_real_x, iv_real_y, iv_x, iv_y, iv_jump_count, iv_jump_peak, iv_move_speed, iv_tile_id,
    iv_character_name, iv_priority_type, iv_locked, iv_stop_count, iv_anime_count, iv_walk_anime,
    iv_step_anime, iv_pattern, iv_original_pattern, iv_move_route_forcing, iv_move_type,
    iv_move_frequency, iv_trigger, iv_interpreter, iv_list, iv_event, iv_display_x, iv_display_y,
    iv_map, iv_events, iv_common_events, iv_animation, iv_character, iv_character_index, iv_cw,
    iv_ch, iv_balloon_duration, iv_balloon_sprite, iv_balloon_id, iv_character_sprites, iv_map_id,
    cv_ani_checker, cv_ani_spr_checker, iv_symbol_encount, iv_wait_count, iv_visibility_distance,
    iv_origin_opacity, iv_opacity, iv_uninhibited_movement, iv_region_z_pos, iv_first_z_pos,
    iv_anti_lag, iv_can_update, iv_data, iv_sprites_cash_size, iv_sprites_cash, iv_star_aura_last_x,
    iv_star_aura_last_y, iv_star_aura_effect_update, iv_star_aura_effect_keys, iv_star_aura_effect_sprites,
    iv_star_aura_effects_data, iv_map_group_id, iv_updating_event, iv_last_x, iv_last_y,
    iv_random_add_animations, iv_anti_animation_continue_by_random_add_animation,
    iv_damage_sprites, iv_battler, iv_damage, iv_damage_popup_map,
    iv_light_sprite, iv_light_visible, iv_call_light, iv_light_id, iv_last_page_light, iv_page;
static ID id_update_symbol_reaction, id_update_symbol_movement, id_zero, id_truncate, id_between,
    id_reset_sprite_effects, id_is_a, id_MOVE_CONTROL, id_DASH_PLUS, id_MOG_ANTI_LAG,
    id_UPDATE_OUT_SCREEN_RANGE, id_Game_Event, id_Game_Player, id_Calt, id_LAYER_UP_TILE, id_LAYER_DOWN_TILE,
    id_star_aura_effect, id_star_aura_effect_update_set, id_nev_aura_tail, id_autorun, id_switch_id,
    id_list, id_each, id_each_value, id_GetKeyboardState, id_DOWN_STATE_MASK, id_Keys_To_Check,
    id_th_update, id_Keys, id_AKEY, id_zale_update, iv_r_events, iv_region_sprites, iv_dmo_screen_z,
    iv_state, iv_any_key_pressed, iv_pressed, iv_triggers, iv_released, iv_timer, iv_pose_speed,
    iv_playing_pose, iv_pose_loop, iv_pose_sufix, id_change_pose, id_map_group_id, id_empty_p,
    id_light_set, iv_chs_configuration, iv_fiber, iv_triggered, iv_repeated, id_include, iv_sx, iv_sy,
    iv_last_tone, iv_deleted, id_tone, id_chs_need_update, id_get_chs_sex_pose, id_chs_type, id_forced_x,
    id_forced_y, id_sex_cell_y_adjust, id_cell_y_adjust, gv_chs_data, iv_date, iv_year, iv_month, iv_day,
    iv_timeShift, id_getTime, id_DATE_START, id_DAY_START, id_MONTH_START, id_YEAR_START, id_DAY_LENGTH,
    id_MONTH_LENGTH, id_YEAR_LENGTH, iv_balloon_age, id_chs_need_update_set, id_char_block_height_set,
    id_char_block_width_set, id_frame_data, iv_force_update, iv_over_trigger, iv_erased, iv_effects, iv_npc,
    iv_force_NpcAbleTrigger, iv_npc_detached, iv_turn_based, iv_overmapFollower, id_interpreter, id_ev_x, id_ev_y,
    id_sex_receiver, id_my_turn, gv_game_pause;
static VALUE g_toneClass = Qnil;
static VALUE g_str_sex_pos = Qnil, g_str_char = Qnil;
static ID gv_game_map, gv_data_animations, gv_game_variables, gv_game_system, gv_game_temp,
    gv_data_common_events, gv_game_switches;
static VALUE g_spriteBase = Qnil, g_graphics = Qnil;
static VALUE g_float_256 = Qnil;

#define IV(o, n) ({ static IvSite ivs_; ivFast((o), iv_##n, ivs_); })
#define SETIV(o, n, v) ({ static IvSite ivs_; ivSetFast((o), iv_##n, (v), ivs_); })

static inline VALUE gameMap() { return rb_gvar_get(gv_game_map); }

static void checkArity(int argc, int lo, int hi) {
    if (argc < lo || argc > hi)
        rb_error_arity(argc, lo, hi);
}

/* ------------------------------------------------------------------ */
/* Game_CharacterBase                                                  */

static VALUE gcb_moving(VALUE self, int, const VALUE *, bool) {
    return rbool(nNe(IV(self, real_x), IV(self, x)) || nNe(IV(self, real_y), IV(self, y)));
}
static VALUE gcb_jumping(VALUE self, int, const VALUE *, bool) {
    return rbool(nGt(IV(self, jump_count), INT2FIX(0)));
}
/* The same with `@jump_count != 0` (LonaRPG). */
static VALUE gcb_jumping_ne0(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, jump_count);
    if (FIXNUM_P(c))
        return rbool(c != INT2FIX(0));
    return rbool(RTEST(rb_funcall(c, id_neq, 1, INT2FIX(0))));
}
static VALUE gcb_stopping(VALUE self, int, const VALUE *, bool) {
    return rbool(!RTEST(call0(self, S_GCB_moving)) && !RTEST(call0(self, S_GCB_jumping)));
}
static VALUE gcb_dash(VALUE, int, const VALUE *, bool) { return Qfalse; }
static VALUE g_rmsSwitchId = INT2FIX(0);
static bool g_rmsSwitchExactTrue = false;
static VALUE g_rmsOnDash = INT2FIX(1), g_rmsOnWalk = INT2FIX(0);
static VALUE g_rmsOffDash = INT2FIX(1), g_rmsOffWalk = INT2FIX(0);
static VALUE gcb_real_move_speed_sw(VALUE self, int, const VALUE *, bool) {
    VALUE sw = call1(rb_gvar_get(gv_game_switches), S_GSW_aref, g_rmsSwitchId);
    bool on = g_rmsSwitchExactTrue ? (sw == Qtrue) : RTEST(sw);
    VALUE delta = RTEST(call0(self, S_GCB_dash)) ? (on ? g_rmsOnDash : g_rmsOffDash)
                                                 : (on ? g_rmsOnWalk : g_rmsOffWalk);
    return nAdd(IV(self, move_speed), delta);
}
static VALUE gcb_real_move_speed(VALUE self, int, const VALUE *, bool) {
    VALUE speed = IV(self, move_speed);
    return nAdd(speed, INT2FIX(RTEST(call0(self, S_GCB_dash)) ? 1 : 0));
}
static VALUE gcb_distance_per_frame(VALUE self, int, const VALUE *, bool) {
    VALUE s = call0(self, S_GCB_real_move_speed);
    if (FIXNUM_P(s) && FIX2LONG(s) >= 0 && FIX2LONG(s) <= 29)
        return DBL2NUM((double)(1L << FIX2LONG(s)) / 256.0);
    return rb_funcall(rb_funcall(INT2FIX(2), id_pow, 1, s), id_div, 1, g_float_256);
}
static VALUE gcb_object_character(VALUE self, int, const VALUE *, bool) {
    if (nGt(IV(self, tile_id), INT2FIX(0)))
        return Qtrue;
    VALUE name = IV(self, character_name);
    if (RB_TYPE_P(name, T_STRING) && rb_class_of(name) == rb_cString)
        return rbool(RSTRING_LEN(name) > 0 && RSTRING_PTR(name)[0] == '!');
    VALUE first = rb_funcall(name, id_aref, 2, INT2FIX(0), INT2FIX(1));
    return rbool(nEq(first, rb_str_new_cstr("!")));
}
static VALUE gcb_shift_y(VALUE self, int, const VALUE *, bool) {
    return RTEST(call0(self, S_GCB_object_character)) ? INT2FIX(0) : INT2FIX(4);
}
static VALUE gcb_jump_height(VALUE self, int, const VALUE *, bool) {
    VALUE p = IV(self, jump_peak), c = IV(self, jump_count);
    if (FIXNUM_P(p) && FIXNUM_P(c)) {
        long long pp = FIX2LONG(p), cc = FIX2LONG(c);
        long long d = cc - pp;
        if (d < 0) d = -d;
        long long n = pp * pp - d * d;
        long long q = n / 2;
        if ((n % 2 != 0) && n < 0) q -= 1;
        return LL2NUM(q);
    }
    return callOrig(self, S_GCB_jump_height, 0, nullptr);
}
/* Integer/Float values held in C while a position is worked out. Ruby's Float is a heap
 * object on the Vita (no flonum), so each Float step in Ruby allocates; here only the final
 * value becomes a Ruby object, or none when it goes straight to a sprite setter. The operations
 * give Ruby's results: Integer op Integer stays Integer, anything with a Float is a double op. */
struct Num {
    bool f;
    long long i;
    double d;
};
static inline Num NI(long long v) { return Num{false, v, 0.0}; }
static inline double dv(const Num &n) { return n.f ? n.d : (double)n.i; }
static inline bool toNum(VALUE v, Num &n) {
    if (FIXNUM_P(v)) { n = NI(FIX2LONG(v)); return true; }
    if (RB_FLOAT_TYPE_P(v)) { n = Num{true, 0, RFLOAT_VALUE(v)}; return true; }
    return false;
}
static inline VALUE fromNum(const Num &n) { return n.f ? DBL2NUM(n.d) : LL2NUM(n.i); }
static inline Num addN(const Num &a, const Num &b) {
    return (!a.f && !b.f) ? NI(a.i + b.i) : Num{true, 0, dv(a) + dv(b)};
}
static inline Num subN(const Num &a, const Num &b) {
    return (!a.f && !b.f) ? NI(a.i - b.i) : Num{true, 0, dv(a) - dv(b)};
}
static inline Num mulN(const Num &a, const Num &b) {
    return (!a.f && !b.f) ? NI(a.i * b.i) : Num{true, 0, dv(a) * dv(b)};
}
static inline bool ltN(const Num &a, const Num &b) {
    return (!a.f && !b.f) ? a.i < b.i : dv(a) < dv(b);
}
/* Argument for an engine int setter: the setter truncates a Float (NUM2LONG), so a Float in
 * range is passed as that Integer. */
static inline VALUE intArg(const Num &n) {
    if (!n.f)
        return LL2NUM(n.i);
    if (n.d > -1073741824.0 && n.d < 1073741824.0)
        return LONG2FIX((long)n.d);
    return DBL2NUM(n.d);
}

/* Game_Map#adjust_x/adjust_y body (default text), in C values. False: a value is not a plain
 * Integer/Float; the caller then takes the Ruby-value path. */
static bool adjustN(VALUE map, bool horiz, VALUE coord, Num &out) {
    Num x, disp;
    if (!toNum(coord, x) || !toNum(horiz ? IV(map, display_x) : IV(map, display_y), disp))
        return false;
    if (RTEST(call0(map, horiz ? S_GM_loop_horizontal : S_GM_loop_vertical))) {
        VALUE half = nDiv(nSub(call0(map, horiz ? S_GM_width : S_GM_height),
                               call0(map, horiz ? S_GM_screen_tile_x : S_GM_screen_tile_y)),
                          INT2FIX(2));
        Num h, size;
        if (!toNum(half, h))
            return false;
        if (ltN(x, subN(disp, h))) {
            if (!toNum(call0(IV(map, map), horiz ? S_MAP_width : S_MAP_height), size))
                return false;
            out = addN(subN(x, disp), size);
            return true;
        }
    }
    out = subN(x, disp);
    return true;
}
static VALUE gm_adjust_x(VALUE self, int argc, const VALUE *argv, bool);
static VALUE gm_adjust_y(VALUE self, int argc, const VALUE *argv, bool);
static VALUE gm_adjust_x_jitter(VALUE self, int argc, const VALUE *argv, bool);
static VALUE gm_adjust_y_jitter(VALUE self, int argc, const VALUE *argv, bool);
static VALUE gm_display_x_jitter(VALUE self, int, const VALUE *, bool);
static VALUE gm_display_y_jitter(VALUE self, int, const VALUE *, bool);
/* Event Jitter Fix's display_x/display_y, (@display_x * 32).floor.to_f / 32, as a double. */
static bool jitterDisplayD(VALUE d, double &out) {
    if (FIXNUM_P(d)) {
        out = (double)((long long)FIX2LONG(d) * 32) / 32.0;
        return true;
    }
    if (RB_FLOAT_TYPE_P(d)) {
        double v = RFLOAT_VALUE(d) * 32.0;
        if (!std::isfinite(v))
            return false;
        out = std::floor(v) / 32.0;
        return true;
    }
    return false;
}
/* Event Jitter Fix's adjust_x/adjust_y body in C values (no Float objects). Its display_x is
 * read once: the native display_x only reads state. False: take the Ruby-value path. */
static bool adjustNJitter(VALUE map, bool horiz, VALUE coord, Num &out) {
    Num x;
    if (!toNum(coord, x))
        return false;
    Slot &ds = g_slots[horiz ? S_GM_display_x : S_GM_display_y];
    if (!slotOk(ds, rb_class_of(map)) || ds.kind != SK_NATIVE ||
        ds.native != (horiz ? gm_display_x_jitter : gm_display_y_jitter))
        return false;
    double d;
    if (!jitterDisplayD(horiz ? IV(map, display_x) : IV(map, display_y), d))
        return false;
    Num dn{true, 0, d};
    if (RTEST(call0(map, horiz ? S_GM_loop_horizontal : S_GM_loop_vertical))) {
        ds.direct++;
        VALUE half = nDiv(nSub(call0(map, horiz ? S_GM_width : S_GM_height),
                               call0(map, horiz ? S_GM_screen_tile_x : S_GM_screen_tile_y)),
                          INT2FIX(2));
        Num h, size;
        if (!toNum(half, h))
            return false;
        if (ltN(x, subN(dn, h))) {
            if (!toNum(call0(IV(map, map), horiz ? S_MAP_width : S_MAP_height), size))
                return false;
            ds.direct++;
            out = addN(subN(x, dn), size);
            return true;
        }
    }
    ds.direct++;
    out = subN(x, dn);
    return true;
}
/* $game_map.adjust_x/y(v) as a C value, through the game's own method if it replaced it. */
static bool adjustCall(bool horiz, VALUE coord, Num &out) {
    VALUE map = gameMap();
    Slot &s = g_slots[horiz ? S_GM_adjust_x : S_GM_adjust_y];
    if (slotOk(s, rb_class_of(map)) && s.kind == SK_NATIVE) {
        s.direct++;
        /* Another native text (Event Jitter Fix): its own native, in C values when it can. */
        if (s.native != (horiz ? gm_adjust_x : gm_adjust_y)) {
            if (s.native == (horiz ? gm_adjust_x_jitter : gm_adjust_y_jitter) &&
                adjustNJitter(map, horiz, coord, out))
                return true;
            return toNum(s.native(map, 1, &coord, false), out);
        }
        if (adjustN(map, horiz, coord, out))
            return true;
        return toNum(callOrig(map, horiz ? S_GM_adjust_x : S_GM_adjust_y, 1, &coord), out);
    }
    return toNum(call1(map, horiz ? S_GM_adjust_x : S_GM_adjust_y, coord), out);
}
/* Bodies of the default screen_x / screen_y. */
static bool screenXCore(VALUE c, Num &out) {
    Num ax;
    if (!adjustCall(true, IV(c, real_x), ax))
        return false;
    out = addN(mulN(ax, NI(32)), NI(16));
    return true;
}
static bool screenYCore(VALUE c, Num &out) {
    Num ay, sh, jh;
    if (!adjustCall(false, IV(c, real_y), ay))
        return false;
    Num v = addN(mulN(ay, NI(32)), NI(32));
    if (!toNum(call0(c, S_GCB_shift_y), sh))
        return false;
    v = subN(v, sh);
    if (!toNum(call0(c, S_GCB_jump_height), jh))
        return false;
    out = subN(v, jh);
    return true;
}
/* $game_map.adjust_x/adjust_y only read state: the default native, or Event Jitter Fix's
 * native reading its native display_x/display_y. */
static bool adjustPure(bool horiz) {
    VALUE mk = rb_class_of(gameMap());
    Slot &a = g_slots[horiz ? S_GM_adjust_x : S_GM_adjust_y];
    if (!slotOk(a, mk) || a.kind != SK_NATIVE)
        return false;
    if (a.native == (horiz ? gm_adjust_x : gm_adjust_y))
        return true;
    if (a.native != (horiz ? gm_adjust_x_jitter : gm_adjust_y_jitter))
        return false;
    Slot &d = g_slots[horiz ? S_GM_display_x : S_GM_display_y];
    return slotOk(d, mk) && d.kind == SK_NATIVE && d.native == (horiz ? gm_display_x_jitter : gm_display_y_jitter);
}
static VALUE gcb_screen_x(VALUE self, int, const VALUE *, bool);
static VALUE gcb_screen_y(VALUE self, int, const VALUE *, bool);
static bool lonaScreenXN(VALUE c, Num &out);
static bool lonaScreenYN(VALUE c, Num &out);
static bool lonaScreenNative(VALUE c, bool horiz);
/* c.screen_x / c.screen_y as a VALUE-free number when they are the defaults. */
static bool screenCall(VALUE c, bool horiz, Num &out, VALUE &boxed, bool *pure = nullptr) {
    Slot &s = g_slots[horiz ? S_GCB_screen_x : S_GCB_screen_y];
    boxed = Qundef;
    if (pure)
        *pure = false;
    if (slotOk(s, rb_class_of(c)) && s.kind == SK_NATIVE && s.native == (horiz ? gcb_screen_x : gcb_screen_y)) {
        s.direct++;
        if (horiz ? screenXCore(c, out) : screenYCore(c, out)) {
            /* Only default code ran (adjust, shift_y and jump_height read state, change none). */
            if (pure)
                *pure = adjustPure(true) && adjustPure(false) &&
                        slotOk(g_slots[S_GCB_shift_y], rb_class_of(c)) &&
                        slotOk(g_slots[S_GCB_jump_height], rb_class_of(c)) &&
                        slotOk(g_slots[S_GCB_object_character], rb_class_of(c)) &&
                        slotOk(g_slots[S_GM_loop_horizontal], rb_class_of(gameMap())) &&
                        slotOk(g_slots[S_GM_loop_vertical], rb_class_of(gameMap()));
            return true;
        }
    }
    if (lonaScreenNative(c, horiz)) {
        s.direct++;
        if (horiz ? lonaScreenXN(c, out) : lonaScreenYN(c, out))
            return true;
    }
    boxed = horiz ? call0(c, S_GCB_screen_x) : call0(c, S_GCB_screen_y);
    return toNum(boxed, out);
}
static VALUE gcb_screen_x(VALUE self, int, const VALUE *, bool) {
    Num n;
    if (screenXCore(self, n))
        return fromNum(n);
    VALUE ax = call1(gameMap(), S_GM_adjust_x, IV(self, real_x));
    return nAdd(nMul(ax, INT2FIX(32)), INT2FIX(16));
}
static VALUE gcb_screen_y(VALUE self, int, const VALUE *, bool) {
    Num n;
    if (screenYCore(self, n))
        return fromNum(n);
    VALUE ay = call1(gameMap(), S_GM_adjust_y, IV(self, real_y));
    VALUE v = nAdd(nMul(ay, INT2FIX(32)), INT2FIX(32));
    v = nSub(v, call0(self, S_GCB_shift_y));
    return nSub(v, call0(self, S_GCB_jump_height));
}
static VALUE gcb_screen_z(VALUE self, int, const VALUE *, bool) {
    return nMul(IV(self, priority_type), INT2FIX(100));
}
static VALUE gcb_normal_priority(VALUE self, int, const VALUE *, bool) {
    return rbool(nEq(IV(self, priority_type), INT2FIX(1)));
}
static VALUE gcb_update_anime_count(VALUE self, int, const VALUE *, bool) {
    if (RTEST(call0(self, S_GCB_moving)) && RTEST(IV(self, walk_anime))) {
        VALUE v = nAdd(IV(self, anime_count), DBL2NUM(1.5));
        SETIV(self, anime_count, v);
        return v;
    }
    if (RTEST(IV(self, step_anime)) || nNe(IV(self, pattern), IV(self, original_pattern))) {
        VALUE v = nAdd(IV(self, anime_count), INT2FIX(1));
        SETIV(self, anime_count, v);
        return v;
    }
    return Qnil;
}
static VALUE gcb_update_anime_pattern(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(IV(self, step_anime)) && nGt(IV(self, stop_count), INT2FIX(0))) {
        VALUE v = IV(self, original_pattern);
        SETIV(self, pattern, v);
        return v;
    }
    VALUE v = nMod(nAdd(IV(self, pattern), INT2FIX(1)), INT2FIX(4));
    SETIV(self, pattern, v);
    return v;
}
static VALUE gcb_update_animation(VALUE self, int, const VALUE *, bool) {
    call0(self, S_GCB_update_anime_count);
    VALUE limit = nSub(INT2FIX(18), nMul(call0(self, S_GCB_real_move_speed), INT2FIX(2)));
    if (nGt(IV(self, anime_count), limit)) {
        call0(self, S_GCB_update_anime_pattern);
        SETIV(self, anime_count, INT2FIX(0));
        return INT2FIX(0);
    }
    return Qnil;
}
static VALUE gcb_update_move(VALUE self, int, const VALUE *, bool) {
    if (nLt(IV(self, x), IV(self, real_x)))
        SETIV(self, real_x, nMax2(nSub(IV(self, real_x), call0(self, S_GCB_distance_per_frame)), IV(self, x)));
    if (nGt(IV(self, x), IV(self, real_x)))
        SETIV(self, real_x, nMin2(nAdd(IV(self, real_x), call0(self, S_GCB_distance_per_frame)), IV(self, x)));
    if (nLt(IV(self, y), IV(self, real_y)))
        SETIV(self, real_y, nMax2(nSub(IV(self, real_y), call0(self, S_GCB_distance_per_frame)), IV(self, y)));
    if (nGt(IV(self, y), IV(self, real_y)))
        SETIV(self, real_y, nMin2(nAdd(IV(self, real_y), call0(self, S_GCB_distance_per_frame)), IV(self, y)));
    if (!RTEST(call0(self, S_GCB_moving)))
        return call0(self, S_GCB_update_bush_depth);
    return Qnil;
}
static VALUE gcb_update_stop(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, locked)))
        return Qnil;
    VALUE v = nAdd(IV(self, stop_count), INT2FIX(1));
    SETIV(self, stop_count, v);
    return v;
}
static VALUE gcb_update(VALUE self, int, const VALUE *, bool) {
    call0(self, S_GCB_update_animation);
    if (RTEST(call0(self, S_GCB_jumping)))
        return call0(self, S_GCB_update_jump);
    if (RTEST(call0(self, S_GCB_moving)))
        return call0(self, S_GCB_update_move);
    return call0(self, S_GCB_update_stop);
}

/* ------------------------------------------------------------------ */
/* Game_Character / Game_Event                                         */

static VALUE gc_update_stop(VALUE self, int, const VALUE *, bool fromRuby) {
    callSuper(self, S_GC_update_stop, 0, nullptr, fromRuby);
    if (RTEST(IV(self, move_route_forcing)))
        return call0(self, S_GC_update_routine_move);
    return Qnil;
}
static VALUE ge_update_stop(VALUE self, int, const VALUE *, bool fromRuby) {
    callSuper(self, S_GE_update_stop, 0, nullptr, fromRuby);
    if (!RTEST(IV(self, move_route_forcing)))
        return call0(self, S_GE_update_self_movement);
    return Qnil;
}
static VALUE gfxWidth() { return call0(g_graphics, S_GFX_width); }
static VALUE gfxHeight() { return call0(g_graphics, S_GFX_height); }

static VALUE ge_near_the_screen(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 0, 2);
    VALUE dx = argc > 0 ? argv[0] : INT2FIX(12);
    VALUE dy = argc > 1 ? argv[1] : INT2FIX(8);
    VALUE gm = gameMap();
    VALUE ax = nSub(call1(gm, S_GM_adjust_x, IV(self, real_x)), nDiv(nDiv(gfxWidth(), INT2FIX(2)), INT2FIX(32)));
    VALUE ay = nSub(call1(gm, S_GM_adjust_y, IV(self, real_y)), nDiv(nDiv(gfxHeight(), INT2FIX(2)), INT2FIX(32)));
    return rbool(nGe(ax, nNeg(dx)) && nLe(ax, dx) && nGe(ay, nNeg(dy)) && nLe(ay, dy));
}
/* The default near_the_screen? with other default margins in its def line (games that widened the
 * screen write `def near_the_screen?(dx = 15, dy = 10)`); native_events.rb passes them in. */
static VALUE g_nearDx = INT2FIX(12), g_nearDy = INT2FIX(8);
static VALUE ge_near_the_screen_margins(VALUE self, int argc, const VALUE *argv, bool fromRuby) {
    VALUE args[2] = {argc > 0 ? argv[0] : g_nearDx, argc > 1 ? argv[1] : g_nearDy};
    return ge_near_the_screen(self, 2, args, fromRuby);
}
static VALUE ge_stop_count_threshold(VALUE self, int, const VALUE *, bool) {
    return nMul(INT2FIX(30), nSub(INT2FIX(5), IV(self, move_frequency)));
}
/* The default with its near_the_screen? check taken out (events also move off screen):
 *   if @stop_count > stop_count_threshold
 *     case @move_type when 1; move_type_random when 2; move_type_toward_player when 3; move_type_custom end
 *   end */
static VALUE ge_update_self_movement_always(VALUE self, int, const VALUE *, bool) {
    if (nGt(IV(self, stop_count), call0(self, S_GE_stop_count_threshold))) {
        VALUE t = IV(self, move_type);
        if (nEq(INT2FIX(1), t)) return call0(self, S_GE_move_type_random);
        if (nEq(INT2FIX(2), t)) return call0(self, S_GE_move_type_toward_player);
        if (nEq(INT2FIX(3), t)) return call0(self, S_GE_move_type_custom);
    }
    return Qnil;
}
static VALUE ge_update_self_movement(VALUE self, int, const VALUE *, bool) {
    /* A fixed event (move type 0, or any type but 1-3) does nothing here. near_the_screen? and
     * stop_count_threshold only compute when they are natives, so they need not run. */
    VALUE mt = IV(self, move_type);
    if (FIXNUM_P(mt) && (FIX2LONG(mt) < 1 || FIX2LONG(mt) > 3) && FIXNUM_P(IV(self, stop_count))) {
        VALUE k = rb_class_of(self);
        Slot &n = g_slots[S_GE_near_the_screen], &th = g_slots[S_GE_stop_count_threshold];
        if (slotOk(n, k) && n.kind == SK_NATIVE && slotOk(th, k) && th.kind == SK_NATIVE) {
            n.direct++;
            return Qnil;
        }
    }
    if (RTEST(call0(self, S_GE_near_the_screen)) &&
        nGt(IV(self, stop_count), call0(self, S_GE_stop_count_threshold))) {
        VALUE t = IV(self, move_type);
        if (nEq(INT2FIX(1), t)) return call0(self, S_GE_move_type_random);
        if (nEq(INT2FIX(2), t)) return call0(self, S_GE_move_type_toward_player);
        if (nEq(INT2FIX(3), t)) return call0(self, S_GE_move_type_custom);
    }
    return Qnil;
}
static VALUE ge_check_event_trigger_auto(VALUE self, int, const VALUE *, bool) {
    if (nEq(IV(self, trigger), INT2FIX(3)))
        return call0(self, S_GE_start);
    return Qnil;
}
static VALUE ge_update(VALUE self, int, const VALUE *, bool fromRuby) {
    callSuper(self, S_GE_update, 0, nullptr, fromRuby);
    call0(self, S_GE_check_event_trigger_auto);
    VALUE interp = IV(self, interpreter);
    if (!RTEST(interp))
        return Qnil;
    if (!RTEST(rb_funcall(interp, id_running, 0)))
        rb_funcall(interp, id_setup, 2, IV(self, list), call0(IV(self, event), S_EVENT_id));
    return rb_funcall(interp, id_update, 0);
}

/* ------------------------------------------------------------------ */
/* Game_Map                                                            */

/* @map.scroll_type == a || @map.scroll_type == b: read once when it is the plain attribute
 * holding an Integer (the second read gives the same value). */
static bool scrollTypeIs(VALUE m, long a, long b) {
    Slot &s = g_slots[S_MAP_scroll_type];
    if (!RB_SPECIAL_CONST_P(m) && slotOk(s, rb_class_of(m)) && s.kind == SK_ATTR) {
        VALUE t = call0(m, S_MAP_scroll_type);
        if (FIXNUM_P(t))
            return FIX2LONG(t) == a || FIX2LONG(t) == b;
        return nEq(t, LONG2FIX(a)) || nEq(call0(m, S_MAP_scroll_type), LONG2FIX(b));
    }
    return nEq(call0(m, S_MAP_scroll_type), LONG2FIX(a)) || nEq(call0(m, S_MAP_scroll_type), LONG2FIX(b));
}
static VALUE gm_loop_horizontal(VALUE self, int, const VALUE *, bool) {
    return rbool(scrollTypeIs(IV(self, map), 2, 3));
}
static VALUE gm_loop_vertical(VALUE self, int, const VALUE *, bool) {
    return rbool(scrollTypeIs(IV(self, map), 1, 3));
}
static VALUE gm_width(VALUE self, int, const VALUE *, bool) { return call0(IV(self, map), S_MAP_width); }
static VALUE gm_height(VALUE self, int, const VALUE *, bool) { return call0(IV(self, map), S_MAP_height); }
static VALUE gm_screen_tile_x(VALUE, int, const VALUE *, bool) { return nDiv(gfxWidth(), INT2FIX(32)); }
static VALUE gm_screen_tile_y(VALUE, int, const VALUE *, bool) { return nDiv(gfxHeight(), INT2FIX(32)); }
static VALUE gm_adjust_x(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE x = argv[0];
    if (RTEST(call0(self, S_GM_loop_horizontal))) {
        VALUE half = nDiv(nSub(call0(self, S_GM_width), call0(self, S_GM_screen_tile_x)), INT2FIX(2));
        if (nLt(x, nSub(IV(self, display_x), half)))
            return nAdd(nSub(x, IV(self, display_x)), call0(IV(self, map), S_MAP_width));
    }
    return nSub(x, IV(self, display_x));
}
static VALUE gm_adjust_y(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE y = argv[0];
    if (RTEST(call0(self, S_GM_loop_vertical))) {
        VALUE half = nDiv(nSub(call0(self, S_GM_height), call0(self, S_GM_screen_tile_y)), INT2FIX(2));
        if (nLt(y, nSub(IV(self, display_y), half)))
            return nAdd(nSub(y, IV(self, display_y)), call0(IV(self, map), S_MAP_height));
    }
    return nSub(y, IV(self, display_y));
}
static int updateEachEvent(VALUE, VALUE value, VALUE) {
    call0(value, S_GE_update);
    return ST_CONTINUE;
}
static VALUE gm_update_events(VALUE self, int, const VALUE *, bool) {
    VALUE events = IV(self, events);
    VALUE common = IV(self, common_events);
    /* A Hash and an Array as the default scripts make them; anything else runs the Ruby body. */
    if (!(RB_TYPE_P(events, T_HASH) && rb_class_of(events) == rb_cHash &&
          RB_TYPE_P(common, T_ARRAY) && rb_class_of(common) == rb_cArray))
        return callOrig(self, S_GM_update_events, 0, nullptr);
    rb_hash_foreach(events, updateEachEvent, Qnil);
    /* Array#each reads the length again after every element. */
    for (long i = 0; i < RARRAY_LEN(common); ++i)
        rb_funcall(RARRAY_AREF(common, i), id_update, 0);
    return common;
}

/* Default Game_Map#setup_autorun_common_event:
 *   event = $data_common_events.find do |event|
 *     event && event.autorun? && $game_switches[event.switch_id]
 *   end
 *   @interpreter.setup(event.list) if event
 *   event
 * Runs every frame the map interpreter is idle and walks every common event; nearly all fail
 * at autorun?, which is the engine's `@trigger == 1`. */
/* ------------------------------------------------------------------ */
/* Passability: the default VX Ace texts of passable? and what it runs.
 * Every step a character takes and every node a pathfinder opens asks
 * passable? (Ao Oni's chaser search: ~250 asks, 35-90 us each in Ruby). */

static ID iv_through, iv_tile_events, iv_tileset_id, iv_vehicle_type, iv_vehicles, gv_data_tilesets,
    gv_game_player, gv_test, id_band, id_lshift, id_press, id_boat_passable, id_ship_passable, id_Input,
    id_collide, id_followers, id_tile_id, id_collect, id_plus_ary, id_select, id_events_xy_nt;
static VALUE sym_boat, sym_ship, sym_airship, sym_ctrl;

static inline bool builtinOk(int id, VALUE recv);
static inline VALUE call3(VALUE obj, int id, VALUE a, VALUE b, VALUE c) {
    VALUE v[3] = {a, b, c};
    return callSlot(obj, id, 3, v);
}
/* obj's own method `name` is either slot a's (the base class default) or slot b's (a subclass default). */
static VALUE callEither(VALUE obj, int a, int b, int argc, const VALUE *argv) {
    return callSlot(obj, slotOk(g_slots[b], rb_class_of(obj)) ? b : a, argc, argv);
}
static inline bool builtinOkK(int id, VALUE klass) {
    Slot &s = g_slots[id];
    return s.kind != SK_NONE && slotOk(s, klass);
}
static inline bool plainAry(VALUE a) { return RB_TYPE_P(a, T_ARRAY) && rb_class_of(a) == rb_cArray; }
static VALUE nAnd(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b))
        return LONG2FIX(FIX2LONG(a) & FIX2LONG(b));
    return rb_funcall(a, id_band, 1, b);
}
static VALUE nShl(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b) && FIX2LONG(a) == 1 && FIX2LONG(b) >= 0 && FIX2LONG(b) < 30)
        return LONG2FIX(1L << FIX2LONG(b));
    return rb_funcall(a, id_lshift, 1, b);
}

/* def pos?(x, y); @x == x && @y == y; end */
static VALUE gcb_pos(VALUE self, int, const VALUE *argv, bool) {
    return rbool(nEq(IV(self, x), argv[0]) && nEq(IV(self, y), argv[1]));
}
/* Game_Vehicle: def pos?(x, y); @map_id == $game_map.map_id && super(x, y); end */
static ID id_map_id;
static VALUE gvh_pos(VALUE self, int argc, const VALUE *argv, bool fromRuby) {
    if (!nEq(IV(self, map_id), rb_funcall(gameMap(), id_map_id, 0)))
        return Qfalse;
    return callSuper(self, S_GVH_pos, argc, argv, fromRuby);
}
/* def pos_nt?(x, y); pos?(x, y) && !@through; end */
static VALUE gcb_pos_nt(VALUE self, int, const VALUE *argv, bool) {
    VALUE p = callEither(self, S_GCB_pos, S_GVH_pos, 2, argv);
    return RTEST(p) ? rbool(!RTEST(IV(self, through))) : p;
}
/* pos_nt? of a character whose pos_nt? and pos? are both the default natives, without calls. */
static inline int posNtFast(VALUE ev, VALUE x, VALUE y) {
    VALUE k = rb_class_of(ev);
    if (!slotOk(g_slots[S_GCB_pos_nt], k) || g_slots[S_GCB_pos_nt].kind != SK_NATIVE ||
        !slotOk(g_slots[S_GCB_pos], k) || g_slots[S_GCB_pos].kind != SK_NATIVE)
        return -1;
    return nEq(IV(ev, x), x) && nEq(IV(ev, y), y) && !RTEST(IV(ev, through));
}
static VALUE gcb_debug_through(VALUE, int, const VALUE *, bool) { return Qfalse; }
static VALUE gcb_reverse_dir(VALUE, int, const VALUE *argv, bool) { return nSub(INT2FIX(10), argv[0]); }
/* def map_passable?(x, y, d); $game_map.passable?(x, y, d); end */
static VALUE gcb_map_passable(VALUE, int, const VALUE *argv, bool) {
    return callSlot(gameMap(), S_GM_passable, 3, argv);
}
/* def passable?(x, y, d)
 *   x2 = $game_map.round_x_with_direction(x, d)
 *   y2 = $game_map.round_y_with_direction(y, d)
 *   return false unless $game_map.valid?(x2, y2)
 *   return true if @through || debug_through?
 *   return false unless map_passable?(x, y, d)
 *   return false unless map_passable?(x2, y2, reverse_dir(d))
 *   return false if collide_with_characters?(x2, y2)
 *   return true */
static VALUE gcb_passable(VALUE self, int, const VALUE *argv, bool) {
    VALUE x = argv[0], y = argv[1], d = argv[2];
    VALUE x2 = call2(gameMap(), S_GM_round_x_wd, x, d);
    VALUE y2 = call2(gameMap(), S_GM_round_y_wd, y, d);
    if (!RTEST(call2(gameMap(), S_GM_valid, x2, y2)))
        return Qfalse;
    if (RTEST(IV(self, through)) || RTEST(callEither(self, S_GCB_debug_through, S_GP_debug_through, 0, nullptr)))
        return Qtrue;
    if (!RTEST(callEither(self, S_GCB_map_passable, S_GP_map_passable, 3, argv)))
        return Qfalse;
    VALUE back[3] = {x2, y2, call1(self, S_GCB_reverse_dir, d)};
    if (!RTEST(callEither(self, S_GCB_map_passable, S_GP_map_passable, 3, back)))
        return Qfalse;
    VALUE xy[2] = {x2, y2};
    if (RTEST(callEither(self, S_GCB_cw_characters, S_GE_cw_characters, 2, xy)))
        return Qfalse;
    return Qtrue;
}
/* def collide_with_characters?(x, y); collide_with_events?(x, y) || collide_with_vehicles?(x, y); end */
static VALUE gcb_cw_characters(VALUE self, int, const VALUE *argv, bool) {
    VALUE v = callSlot(self, S_GCB_cw_events, 2, argv);
    return RTEST(v) ? v : callSlot(self, S_GCB_cw_vehicles, 2, argv);
}

/* While a pathfinding search runs nothing on the map moves (HardRPGJetPath's premise): the
 * events that are not pass-through, by tile, in @events order, built once per search. */
struct EventIndex {
    VALUE map = Qnil, events = Qnil, tileEvents = Qnil;
    std::unordered_map<uint64_t, std::vector<VALUE>> at, tileAt;
};
static EventIndex g_evIndex;
static inline uint64_t tileKey(long x, long y) { return ((uint64_t)(uint32_t)x << 32) | (uint32_t)y; }
/* HardRPGNative.event_index(map or nil): index map's events for a search (nil stops). Returns
 * whether it is on; off when an event's pos_nt? is not the default native or a position is not
 * an Integer. */
static VALUE nev_event_index(VALUE, VALUE map) {
    g_evIndex.map = g_evIndex.events = g_evIndex.tileEvents = Qnil;
    g_evIndex.at.clear();
    g_evIndex.tileAt.clear();
    if (NIL_P(map))
        return Qfalse;
    VALUE evs = IV(map, events);
    if (!RB_TYPE_P(evs, T_HASH) || rb_class_of(evs) != rb_cHash)
        return Qfalse;
    struct Ctx { std::unordered_map<uint64_t, std::vector<VALUE>> *at; bool bad; } c{&g_evIndex.at, false};
    rb_hash_foreach(evs, [](VALUE, VALUE ev, VALUE arg) -> int {
        Ctx &c = *(Ctx *)arg;
        VALUE k = rb_class_of(ev);
        VALUE x = IV(ev, x), y = IV(ev, y);
        if (!slotOk(g_slots[S_GCB_pos_nt], k) || g_slots[S_GCB_pos_nt].kind != SK_NATIVE ||
            !slotOk(g_slots[S_GCB_pos], k) || g_slots[S_GCB_pos].kind != SK_NATIVE || !FIXNUM_P(x) || !FIXNUM_P(y)) {
            c.bad = true;
            return ST_STOP;
        }
        if (!RTEST(IV(ev, through)))
            (*c.at)[tileKey(FIX2LONG(x), FIX2LONG(y))].push_back(ev);
        return ST_CONTINUE;
    }, (VALUE)&c);
    if (c.bad) {
        g_evIndex.at.clear();
        return Qfalse;
    }
    g_evIndex.map = map;
    g_evIndex.events = evs;
    /* @tile_events too (tile_events_xy), the same way. */
    VALUE te = IV(map, tile_events);
    if (plainAry(te)) {
        bool ok = true;
        for (long i = 0; i < RARRAY_LEN(te) && ok; ++i) {
            VALUE ev = RARRAY_AREF(te, i), k = rb_class_of(ev);
            VALUE x = IV(ev, x), y = IV(ev, y);
            ok = slotOk(g_slots[S_GCB_pos_nt], k) && g_slots[S_GCB_pos_nt].kind == SK_NATIVE &&
                 slotOk(g_slots[S_GCB_pos], k) && g_slots[S_GCB_pos].kind == SK_NATIVE && FIXNUM_P(x) && FIXNUM_P(y);
            if (ok && !RTEST(IV(ev, through)))
                g_evIndex.tileAt[tileKey(FIX2LONG(x), FIX2LONG(y))].push_back(ev);
        }
        if (ok)
            g_evIndex.tileEvents = te;
        else
            g_evIndex.tileAt.clear();
    }
    return Qtrue;
}

/* The events of $game_map.events_xy_nt(x, y), in order, into buf, while the default
 * events_xy_nt (@events.values.select { pos_nt? }) and every event's pos_nt? are natives:
 * then nothing runs but those reads. -1 when that is not so (or more than cap). */
static int eventsXyNt(VALUE map, VALUE x, VALUE y, VALUE *buf, int cap) {
    VALUE mk = rb_class_of(map);
    if (!slotOk(g_slots[S_GM_events_xy_nt], mk) || g_slots[S_GM_events_xy_nt].kind != SK_NATIVE)
        return -1;
    VALUE evs = IV(map, events);
    if (!RB_TYPE_P(evs, T_HASH) || rb_class_of(evs) != rb_cHash || !builtinOkK(S_HSH_values, rb_cHash) ||
        !builtinOkK(S_ARY_select, rb_cArray))
        return -1;
    if (map == g_evIndex.map && evs == g_evIndex.events && FIXNUM_P(x) && FIXNUM_P(y)) {
        auto it = g_evIndex.at.find(tileKey(FIX2LONG(x), FIX2LONG(y)));
        if (it == g_evIndex.at.end())
            return 0;
        if ((int)it->second.size() > cap)
            return -1;
        for (size_t i = 0; i < it->second.size(); ++i)
            buf[i] = it->second[i];
        return (int)it->second.size();
    }
    struct Ctx { VALUE x, y, *buf; int cap, n; bool bad; } c{x, y, buf, cap, 0, false};
    rb_hash_foreach(evs, [](VALUE, VALUE ev, VALUE arg) -> int {
        Ctx &c = *(Ctx *)arg;
        int p = posNtFast(ev, c.x, c.y);
        if (p < 0 || (p && c.n == c.cap)) {
            c.bad = true;
            return ST_STOP;
        }
        if (p)
            c.buf[c.n++] = ev;
        return ST_CONTINUE;
    }, (VALUE)&c);
    return c.bad ? -1 : c.n;
}
/* def events_xy_nt(x, y); @events.values.select {|event| event.pos_nt?(x, y) }; end */
static VALUE gm_events_xy_nt(VALUE self, int, const VALUE *argv, bool) {
    VALUE buf[32];
    int n = eventsXyNt(self, argv[0], argv[1], buf, 32);
    if (n < 0)
        return callOrig(self, S_GM_events_xy_nt, 2, argv);
    return rb_ary_new_from_values(n, buf);
}
static VALUE gameEventClass() { return rb_const_get(rb_cObject, id_Game_Event); }
/* def collide_with_events?(x, y)
 *   $game_map.events_xy_nt(x, y).any? do |event|
 *     event.normal_priority? || self.is_a?(Game_Event) */
static VALUE gcb_cw_events(VALUE self, int, const VALUE *argv, bool) {
    VALUE map = gameMap();
    VALUE buf[32];
    int n = eventsXyNt(map, argv[0], argv[1], buf, 32);
    if (n >= 0 && builtinOkK(S_ARY_any, rb_cArray)) {
        for (int i = 0; i < n; ++i) {
            if (RTEST(call0(buf[i], S_GCB_normal_priority)))
                return Qtrue;
            if (builtinOk(S_OBJ_is_a, self) ? RTEST(rb_obj_is_kind_of(self, gameEventClass()))
                                            : RTEST(rb_funcall(self, id_is_a, 1, gameEventClass())))
                return Qtrue;
        }
        return Qfalse;
    }
    /* Something there is not the default: the default Ruby body (eventsXyNt only read). */
    return callOrig(self, S_GCB_cw_events, 2, argv);
}
/* def collide_with_vehicles?(x, y); $game_map.boat.pos_nt?(x, y) || $game_map.ship.pos_nt?(x, y); end */
static VALUE gcb_cw_vehicles(VALUE, int, const VALUE *argv, bool) {
    VALUE v = callSlot(call0(gameMap(), S_GM_boat), S_GCB_pos_nt, 2, argv);
    return RTEST(v) ? v : callSlot(call0(gameMap(), S_GM_ship), S_GCB_pos_nt, 2, argv);
}
/* Game_Event: def collide_with_characters?(x, y); super || collide_with_player_characters?(x, y); end */
static VALUE ge_cw_characters(VALUE self, int argc, const VALUE *argv, bool fromRuby) {
    VALUE v = callSuper(self, S_GE_cw_characters, argc, argv, fromRuby);
    return RTEST(v) ? v : callSlot(self, S_GE_cw_player, 2, argv);
}
/* def collide_with_player_characters?(x, y); normal_priority? && $game_player.collide?(x, y); end */
static VALUE ge_cw_player(VALUE self, int, const VALUE *argv, bool) {
    VALUE v = call0(self, S_GCB_normal_priority);
    return RTEST(v) ? callSlot(rb_gvar_get(gv_game_player), S_GP_collide, 2, argv) : v;
}
/* Game_Player: def collide?(x, y); !@through && (pos?(x, y) || followers.collide?(x, y)); end */
static VALUE gp_collide(VALUE self, int, const VALUE *argv, bool) {
    if (RTEST(IV(self, through)))
        return Qfalse;
    VALUE v = callSlot(self, S_GCB_pos, 2, argv);
    return RTEST(v) ? v : rb_funcallv(rb_funcall(self, id_followers, 0), id_collide, 2, argv);
}
/* def debug_through?; $TEST && Input.press?(:CTRL); end */
static VALUE gp_debug_through(VALUE, int, const VALUE *, bool) {
    VALUE t = rb_gvar_get(gv_test);
    return RTEST(t) ? rb_funcall(rb_const_get(rb_cObject, id_Input), id_press, 1, sym_ctrl) : t;
}
/* def map_passable?(x, y, d)
 *   case @vehicle_type
 *   when :boat then $game_map.boat_passable?(x, y)
 *   when :ship then $game_map.ship_passable?(x, y)
 *   when :airship then true
 *   else super */
static VALUE gp_map_passable(VALUE self, int argc, const VALUE *argv, bool fromRuby) {
    VALUE vt = IV(self, vehicle_type);
    if (!builtinOkK(S_SYM_eqq, rb_cSymbol))
        return callOrig(self, S_GP_map_passable, argc, argv);
    /* Symbol#=== is identity for any other object. */
    if (vt == sym_boat)
        return rb_funcall(gameMap(), id_boat_passable, 2, argv[0], argv[1]);
    if (vt == sym_ship)
        return rb_funcall(gameMap(), id_ship_passable, 2, argv[0], argv[1]);
    if (vt == sym_airship)
        return Qtrue;
    return callSuper(self, S_GP_map_passable, argc, argv, fromRuby);
}

/* Game_Map */
/* def boat; @vehicles[0]; end   def ship; @vehicles[1]; end */
static VALUE vehicleAt(VALUE self, long i) {
    VALUE v = IV(self, vehicles);
    if (plainAry(v) && builtinOk(S_ARY_aref, v))
        return rb_ary_entry(v, i);
    return rb_funcall(v, id_aref, 1, LONG2FIX(i));
}
static VALUE gm_boat(VALUE self, int, const VALUE *, bool) { return vehicleAt(self, 0); }
static VALUE gm_ship(VALUE self, int, const VALUE *, bool) { return vehicleAt(self, 1); }
/* def valid?(x, y); x >= 0 && x < width && y >= 0 && y < height; end */
static VALUE gm_valid(VALUE self, int, const VALUE *argv, bool) {
    VALUE x = argv[0], y = argv[1];
    return rbool(nGe(x, INT2FIX(0)) && nLt(x, call0(self, S_GM_width)) && nGe(y, INT2FIX(0)) &&
                 nLt(y, call0(self, S_GM_height)));
}
/* def round_x(x); loop_horizontal? ? (x + width) % width : x; end (and round_y) */
static VALUE gm_round_x(VALUE self, int, const VALUE *argv, bool) {
    if (!RTEST(call0(self, S_GM_loop_horizontal)))
        return argv[0];
    VALUE s = nAdd(argv[0], call0(self, S_GM_width));
    return nMod(s, call0(self, S_GM_width));
}
static VALUE gm_round_y(VALUE self, int, const VALUE *argv, bool) {
    if (!RTEST(call0(self, S_GM_loop_vertical)))
        return argv[0];
    VALUE s = nAdd(argv[0], call0(self, S_GM_height));
    return nMod(s, call0(self, S_GM_height));
}
/* def round_x_with_direction(x, d); round_x(x + (d == 6 ? 1 : d == 4 ? -1 : 0)); end */
static VALUE gm_round_x_wd(VALUE self, int, const VALUE *argv, bool) {
    VALUE d = argv[1];
    long o = nEq(d, INT2FIX(6)) ? 1 : nEq(d, INT2FIX(4)) ? -1 : 0;
    return call1(self, S_GM_round_x, nAdd(argv[0], LONG2FIX(o)));
}
/* def round_y_with_direction(y, d); round_y(y + (d == 2 ? 1 : d == 8 ? -1 : 0)); end */
static VALUE gm_round_y_wd(VALUE self, int, const VALUE *argv, bool) {
    VALUE d = argv[1];
    long o = nEq(d, INT2FIX(2)) ? 1 : nEq(d, INT2FIX(8)) ? -1 : 0;
    return call1(self, S_GM_round_y, nAdd(argv[0], LONG2FIX(o)));
}
/* def passable?(x, y, d); check_passage(x, y, (1 << (d / 2 - 1)) & 0x0f); end */
static VALUE gm_passable(VALUE self, int, const VALUE *argv, bool) {
    VALUE bit = nAnd(nShl(INT2FIX(1), nSub(nDiv(argv[2], INT2FIX(2)), INT2FIX(1))), INT2FIX(0x0f));
    return call3(self, S_GM_check_passage, argv[0], argv[1], bit);
}
/* def tileset; $data_tilesets[@tileset_id]; end */
static VALUE gm_tileset(VALUE self, int, const VALUE *, bool) {
    VALUE a = rb_gvar_get(gv_data_tilesets), i = IV(self, tileset_id);
    if (plainAry(a) && FIXNUM_P(i) && builtinOk(S_ARY_aref, a))
        return rb_ary_entry(a, FIX2LONG(i));
    return rb_funcall(a, id_aref, 1, i);
}
/* def tile_id(x, y, z); @map.data[x, y, z] || 0; end */
static VALUE gm_tile_id(VALUE self, int, const VALUE *argv, bool) {
    VALUE v = callSlot(call0(IV(self, map), S_MAP_data), S_TBL_aref, 3, argv);
    return RTEST(v) ? v : INT2FIX(0);
}
/* def layered_tiles(x, y); [2, 1, 0].collect {|z| tile_id(x, y, z) }; end */
static VALUE gm_layered_tiles(VALUE self, int, const VALUE *argv, bool) {
    if (!builtinOkK(S_ARY_collect, rb_cArray))
        return callOrig(self, S_GM_layered_tiles, 2, argv);
    VALUE t[3];
    for (int z = 2; z >= 0; --z)
        t[2 - z] = call3(self, S_GM_tile_id, argv[0], argv[1], INT2FIX(z));
    return rb_ary_new_from_values(3, t);
}
/* def tile_events_xy(x, y); @tile_events.select {|event| event.pos_nt?(x, y) }; end */
static VALUE gm_tile_events_xy(VALUE self, int, const VALUE *argv, bool) {
    VALUE te = IV(self, tile_events);
    if (!plainAry(te) || !builtinOkK(S_ARY_select, rb_cArray))
        return callOrig(self, S_GM_tile_events_xy, 2, argv);
    if (self == g_evIndex.map && te == g_evIndex.tileEvents && FIXNUM_P(argv[0]) && FIXNUM_P(argv[1])) {
        auto it = g_evIndex.tileAt.find(tileKey(FIX2LONG(argv[0]), FIX2LONG(argv[1])));
        if (it == g_evIndex.tileAt.end())
            return rb_ary_new();
        return rb_ary_new_from_values((long)it->second.size(), it->second.data());
    }
    VALUE out = rb_ary_new();
    for (long i = 0; i < RARRAY_LEN(te); ++i) {
        VALUE ev = RARRAY_AREF(te, i);
        int p = posNtFast(ev, argv[0], argv[1]);
        if (p < 0 ? RTEST(callSlot(ev, S_GCB_pos_nt, 2, argv)) : p)
            rb_ary_push(out, ev);
    }
    return out;
}
/* def all_tiles(x, y); tile_events_xy(x, y).collect {|ev| ev.tile_id } + layered_tiles(x, y); end */
static VALUE gm_all_tiles(VALUE self, int, const VALUE *argv, bool) {
    VALUE te = callSlot(self, S_GM_tile_events_xy, 2, argv);
    VALUE ids;
    if (plainAry(te) && builtinOkK(S_ARY_collect, rb_cArray)) {
        long n = RARRAY_LEN(te);
        ids = rb_ary_new_capa(n);
        for (long i = 0; i < RARRAY_LEN(te); ++i)
            rb_ary_push(ids, call0(RARRAY_AREF(te, i), S_GCB_tile_id));
    } else {
        ids = rb_block_call(te, id_collect, 0, nullptr,
                            [](RB_BLOCK_CALL_FUNC_ARGLIST(ev, _)) -> VALUE { return rb_funcall(ev, id_tile_id, 0); },
                            Qnil);
    }
    VALUE lay = callSlot(self, S_GM_layered_tiles, 2, argv);
    if (plainAry(ids) && builtinOkK(S_ARY_plus, rb_cArray))
        return rb_ary_plus(ids, lay);
    return rb_funcall(ids, id_plus_ary, 1, lay);
}
/* def check_passage(x, y, bit)
 *   all_tiles(x, y).each do |tile_id|
 *     flag = tileset.flags[tile_id]
 *     next if flag & 0x10 != 0
 *     return true if flag & bit == 0
 *     return false if flag & bit == bit
 *   end
 *   return false */
struct PassCtx { VALUE self, bit, result; };
/* One tile of check_passage: Qundef to go on, else the answer. */
static VALUE passTile(VALUE self, VALUE tid, VALUE bit) {
    VALUE flag = call1(call0(call0(self, S_GM_tileset), S_TS_flags), S_TBL_aref, tid);
    if (nNe(nAnd(flag, INT2FIX(0x10)), INT2FIX(0)))
        return Qundef;
    if (nEq(nAnd(flag, bit), INT2FIX(0)))
        return Qtrue;
    if (nEq(nAnd(flag, bit), bit))
        return Qfalse;
    return Qundef;
}
/* check_passage without building all_tiles' arrays, while all_tiles, tile_events_xy, layered_tiles,
 * tile_id and each tile event's pos_nt?/pos?/tile_id are the defaults (natives and an attr reader)
 * and x, y are Integers: then nothing it skips reading can raise or change anything. Qundef when
 * that is not so. */
static VALUE checkPassageFast(VALUE self, VALUE x, VALUE y, VALUE bit) {
    VALUE mk = rb_class_of(self);
    for (int id : {S_GM_all_tiles, S_GM_tile_events_xy, S_GM_layered_tiles, S_GM_tile_id})
        if (!slotOk(g_slots[id], mk) || g_slots[id].kind != SK_NATIVE)
            return Qundef;
    if (!FIXNUM_P(x) || !FIXNUM_P(y) || !builtinOkK(S_ARY_collect, rb_cArray) || !builtinOkK(S_ARY_plus, rb_cArray) ||
        !builtinOkK(S_ARY_select, rb_cArray) || !builtinOkK(S_ARY_each, rb_cArray))
        return Qundef;
    VALUE te = IV(self, tile_events);
    if (!plainAry(te))
        return Qundef;
    VALUE evs[16];
    int n = 0;
    if (self == g_evIndex.map && te == g_evIndex.tileEvents) {
        auto it = g_evIndex.tileAt.find(tileKey(FIX2LONG(x), FIX2LONG(y)));
        if (it != g_evIndex.tileAt.end()) {
            if (it->second.size() > 16)
                return Qundef;
            for (VALUE ev : it->second)
                evs[n++] = ev;
        }
    } else {
        for (long i = 0; i < RARRAY_LEN(te); ++i) {
            VALUE ev = RARRAY_AREF(te, i);
            int p = posNtFast(ev, x, y);
            if (p < 0 || (p && n == 16))
                return Qundef;
            if (p)
                evs[n++] = ev;
        }
    }
    Slot &tid = g_slots[S_GCB_tile_id];
    for (int i = 0; i < n; ++i)
        if (tid.kind != SK_ATTR || !slotOk(tid, rb_class_of(evs[i])))
            return Qundef;
    for (int i = 0; i < n; ++i) {
        VALUE r = passTile(self, call0(evs[i], S_GCB_tile_id), bit);
        if (r != Qundef)
            return r;
    }
    for (int z = 2; z >= 0; --z) {
        VALUE r = passTile(self, call3(self, S_GM_tile_id, x, y, INT2FIX(z)), bit);
        if (r != Qundef)
            return r;
    }
    return Qfalse;
}
static VALUE gm_check_passage(VALUE self, int, const VALUE *argv, bool) {
    VALUE fast = checkPassageFast(self, argv[0], argv[1], argv[2]);
    if (fast != Qundef)
        return fast;
    VALUE tiles = call2(self, S_GM_all_tiles, argv[0], argv[1]);
    VALUE bit = argv[2];
    if (RB_TYPE_P(tiles, T_ARRAY) && builtinOkK(S_ARY_each, rb_class_of(tiles))) {
        for (long i = 0; i < RARRAY_LEN(tiles); ++i) {
            VALUE r = passTile(self, RARRAY_AREF(tiles, i), bit);
            if (r != Qundef)
                return r;
        }
        return Qfalse;
    }
    PassCtx c{self, bit, Qfalse};
    rb_block_call(tiles, id_each, 0, nullptr,
                  [](RB_BLOCK_CALL_FUNC_ARGLIST(tid, arg)) -> VALUE {
                      PassCtx &c = *(PassCtx *)arg;
                      VALUE r = passTile(c.self, tid, c.bit);
                      if (r != Qundef) {
                          c.result = r;
                          rb_iter_break();
                      }
                      return Qnil;
                  },
                  (VALUE)&c);
    return c.result;
}

static VALUE gm_setup_autorun_common_event(VALUE self, int, const VALUE *, bool) {
    VALUE list = rb_gvar_get(gv_data_common_events);
    /* find is Enumerable's on a plain Array, walking it with Array#each. */
    if (!(RB_TYPE_P(list, T_ARRAY) && rb_class_of(list) == rb_cArray &&
          slotOk(g_slots[S_ENUM_find], rb_cArray) && slotOk(g_slots[S_ARY_each], rb_cArray)))
        return callOrig(self, S_GM_setup_autorun_common_event, 0, nullptr);
    VALUE event = Qnil;
    /* Array#each reads the length again after every element. */
    for (long i = 0; i < RARRAY_LEN(list); ++i) {
        VALUE ev = RARRAY_AREF(list, i);
        if (!RTEST(ev))
            continue;
        Slot &a = g_slots[S_CE_autorun];
        bool autorun;
        if (slotOk(a, rb_class_of(ev))) {
            a.direct++;
            autorun = nEq(rb_ivar_get(ev, iv_trigger), INT2FIX(1));
        } else {
            a.viaRuby++;
            autorun = RTEST(rb_funcall(ev, id_autorun, 0));
        }
        if (!autorun)
            continue;
        VALUE sid = rb_funcall(ev, id_switch_id, 0);
        if (RTEST(rb_funcall(rb_gvar_get(gv_game_switches), id_aref, 1, sid))) {
            event = ev;
            break;
        }
    }
    if (RTEST(event))
        rb_funcall(IV(self, interpreter), id_setup, 1, rb_funcall(event, id_list, 0));
    return event;
}

/* Default Game_Vehicle#screen_y: super - altitude */
static VALUE gvh_screen_y(VALUE self, int, const VALUE *, bool fromRuby) {
    VALUE sy = callSuper(self, S_GVH_screen_y, 0, nullptr, fromRuby);
    return nSub(sy, call0(self, S_GVH_altitude));
}

/* Event Jitter Fix: Game_Map#display_x / display_y are (@display_x * 32).floor.to_f / 32, and
 * adjust_x / adjust_y read them through those methods. */
static bool jitterDisplay(VALUE d, VALUE &out) {
    if (FIXNUM_P(d)) {
        long long v = (long long)FIX2LONG(d) * 32; /* Integer#floor is itself; to_f; / 32 */
        out = DBL2NUM((double)v / 32.0);
        return true;
    }
    if (isFlo(d)) {
        double v = RFLOAT_VALUE(d) * 32.0;
        if (!std::isfinite(v)) /* Float#floor raises FloatDomainError */
            return false;
        out = DBL2NUM(std::floor(v) / 32.0);
        return true;
    }
    return false;
}
static VALUE gm_display_x_jitter(VALUE self, int, const VALUE *, bool) {
    VALUE out;
    if (jitterDisplay(IV(self, display_x), out))
        return out;
    return callOrig(self, S_GM_display_x, 0, nullptr);
}
static VALUE gm_display_y_jitter(VALUE self, int, const VALUE *, bool) {
    VALUE out;
    if (jitterDisplay(IV(self, display_y), out))
        return out;
    return callOrig(self, S_GM_display_y, 0, nullptr);
}
/*   if loop_horizontal? && x < display_x - (width - screen_tile_x) / 2
 *     x - display_x + @map.width
 *   else
 *     x - display_x
 *   end                                                                */
static VALUE gm_adjust_x_jitter(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE x = argv[0];
    if (RTEST(call0(self, S_GM_loop_horizontal))) {
        VALUE d = call0(self, S_GM_display_x);
        VALUE w = call0(self, S_GM_width);
        VALUE half = nDiv(nSub(w, call0(self, S_GM_screen_tile_x)), INT2FIX(2));
        if (nLt(x, nSub(d, half))) {
            VALUE v = nSub(x, call0(self, S_GM_display_x));
            return nAdd(v, call0(IV(self, map), S_MAP_width));
        }
    }
    return nSub(x, call0(self, S_GM_display_x));
}
static VALUE gm_adjust_y_jitter(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE y = argv[0];
    if (RTEST(call0(self, S_GM_loop_vertical))) {
        VALUE d = call0(self, S_GM_display_y);
        VALUE h = call0(self, S_GM_height);
        VALUE half = nDiv(nSub(h, call0(self, S_GM_screen_tile_y)), INT2FIX(2));
        if (nLt(y, nSub(d, half))) {
            VALUE v = nSub(y, call0(self, S_GM_display_y));
            return nAdd(v, call0(IV(self, map), S_MAP_height));
        }
    }
    return nSub(y, call0(self, S_GM_display_y));
}

/* Yanfly Ace Core Engine's Game_Event#near_the_screen?:
 *   dx = [Graphics.width, $game_map.width * 256].min/32 - 5 if dx.nil?
 *   dy = [Graphics.height, $game_map.height * 256].min/32 - 5 if dy.nil?
 *   ax = $game_map.adjust_x(@real_x) - Graphics.width / 2 / 32
 *   ay = $game_map.adjust_y(@real_y) - Graphics.height / 2 / 32
 *   ax >= -dx && ax <= dx && ay >= -dy && ay <= dy                     */
static VALUE ge_near_the_screen_yanfly(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 0, 2);
    VALUE dx = argc > 0 ? argv[0] : Qnil;
    VALUE dy = argc > 1 ? argv[1] : Qnil;
    if (NIL_P(dx)) {
        VALUE gw = gfxWidth();
        VALUE mw = nMul(call0(gameMap(), S_GM_width), INT2FIX(256));
        dx = nSub(nDiv(nMin2(gw, mw), INT2FIX(32)), INT2FIX(5));
    }
    if (NIL_P(dy)) {
        VALUE gh = gfxHeight();
        VALUE mh = nMul(call0(gameMap(), S_GM_height), INT2FIX(256));
        dy = nSub(nDiv(nMin2(gh, mh), INT2FIX(32)), INT2FIX(5));
    }
    VALUE adx = call1(gameMap(), S_GM_adjust_x, IV(self, real_x));
    VALUE ax = nSub(adx, nDiv(nDiv(gfxWidth(), INT2FIX(2)), INT2FIX(32)));
    VALUE ady = call1(gameMap(), S_GM_adjust_y, IV(self, real_y));
    VALUE ay = nSub(ady, nDiv(nDiv(gfxHeight(), INT2FIX(2)), INT2FIX(32)));
    return rbool(nGe(ax, nNeg(dx)) && nLe(ax, dx) && nGe(ay, nNeg(dy)) && nLe(ay, dy));
}

/* LISA's Game_CharacterBase#shift_y: object_character? ? 0 : 0 */
static VALUE gcb_shift_y_lisa(VALUE self, int, const VALUE *, bool) {
    call0(self, S_GCB_object_character);
    return INT2FIX(0);
}

/* DMO Parallax Animation's Game_CharacterBase#screen_z (alias dmo_al_screen_z):
 *   return dmo_al_screen_z if !value && !@dmo_screen_z
 *   @dmo_screen_z || (value && @dmo_screen_z = value)
 *   return @dmo_screen_z                                               */
static VALUE gcb_screen_z_dmo(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 0, 1);
    VALUE value = argc > 0 ? argv[0] : Qnil;
    if (!RTEST(value) && !RTEST(IV(self, dmo_screen_z)))
        return call0(self, S_H_GCB_sz_dmo);
    if (!RTEST(IV(self, dmo_screen_z)) && RTEST(value))
        SETIV(self, dmo_screen_z, value);
    return IV(self, dmo_screen_z);
}

/* Victor Engine Character Control (poses). Each native below has the script's exact text; a
 * wrapper's alias must still be the default native (see WRAPS in launcher/native_events.rb).
 *
 * update_animation (overwrite):
 *   update_anime_count
 *   if (@pose_speed != 0 && @anime_count > @pose_speed) ||
 *      (@pose_speed == 0 && @anime_count > 18 - real_move_speed * 2)
 *     update_anime_pattern
 *     @anime_count = 0
 *     change_pose(idle_stance) if @pattern == 0 && @playing_pose && !@pose_loop
 *   end                                                                 */
static VALUE gcb_update_animation_vic(VALUE self, int, const VALUE *, bool) {
    call0(self, S_GCB_update_anime_count);
    VALUE ps = IV(self, pose_speed);
    bool go;
    if (nNe(ps, INT2FIX(0)))
        go = nGt(IV(self, anime_count), ps);
    else
        go = false;
    if (!go && nEq(IV(self, pose_speed), INT2FIX(0)))
        go = nGt(IV(self, anime_count), nSub(INT2FIX(18), nMul(call0(self, S_GCB_real_move_speed), INT2FIX(2))));
    if (!go)
        return Qnil;
    call0(self, S_GCB_update_anime_pattern);
    SETIV(self, anime_count, INT2FIX(0));
    if (nEq(IV(self, pattern), INT2FIX(0)) && RTEST(IV(self, playing_pose)) && !RTEST(IV(self, pose_loop)))
        return rb_funcall(self, id_change_pose, 1, call0(self, S_GCB_idle_stance));
    return Qnil;
}
/* update_anime_count: @playing_pose ? @anime_count += 1.5 : update_anime_count_ve_character_control */
static VALUE gcb_update_anime_count_vic(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, playing_pose))) {
        VALUE v = nAdd(IV(self, anime_count), DBL2NUM(1.5));
        SETIV(self, anime_count, v);
        return v;
    }
    return call0(self, S_H_GCB_uac_vic);
}
/* update_anime_pattern: a playing pose runs the script's own body (rare). */
static VALUE gcb_update_anime_pattern_vic(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, playing_pose)))
        return callOrig(self, S_H_GCB_uap_vic, 0, nullptr);
    return call0(self, S_H_GCB_uap_vic);
}
/* update_stop: update_stop_ve_character_control; resting_pose
 *   resting_pose: return if @stop_count <= 1 || @playing_pose
 *                 change_pose(idle_stance) if pose_sufix != idle_stance   */
static VALUE gcb_update_stop_vic(VALUE self, int, const VALUE *, bool) {
    call0(self, S_H_GCB_us_vic);
    Slot &k = g_slots[S_GCB_resting_pose];
    if (k.kind != SK_KNOWN || !slotOk(k, rb_class_of(self))) {
        k.viaRuby++;
        return rb_funcall(self, k.mid, 0);
    }
    k.direct++;
    if (nLe(IV(self, stop_count), INT2FIX(1)) || RTEST(IV(self, playing_pose)))
        return Qnil;
    if (nNe(call0(self, S_GCB_pose_sufix), call0(self, S_GCB_idle_stance)))
        return rb_funcall(self, id_change_pose, 1, call0(self, S_GCB_idle_stance));
    return Qnil;
}
/* Sprite_Character#graphic_changed?:
 *   graphic_changed_ve_character_control? || @pose_sufix != @character.pose_sufix */
static VALUE sc_graphic_changed_vic(VALUE self, int, const VALUE *, bool) {
    VALUE r = call0(self, S_H_SC_gc_vic);
    if (RTEST(r))
        return r;
    return rbool(nNe(IV(self, pose_sufix), call0(IV(self, character), S_GCB_pose_sufix)));
}

/* ------------------------------------------------------------------ */
/* Keyboard scripts on Input (Vita: user32 key calls read SDL state)   */

int hardrpgMiniFFIKeyKind(VALUE obj);
bool hardrpgVitaKeyPressed(unsigned int key);
unsigned char *hardrpgDLData(VALUE obj, size_t *size);

static bool ffiKey(VALUE obj, int kind) {
    return slotOk(g_slots[S_FFI_call], rb_class_of(obj)) && hardrpgMiniFFIKeyKind(obj) == kind;
}
static inline bool plainHash(VALUE h) { return RB_TYPE_P(h, T_HASH) && rb_class_of(h) == rb_cHash; }
static inline bool plainArray(VALUE a) { return RB_TYPE_P(a, T_ARRAY) && rb_class_of(a) == rb_cArray; }
/* a == b for true/false/nil/Integer as Ruby answers it (identity), else through Ruby. */
static inline bool eqImm(VALUE a, VALUE b) {
    return RB_SPECIAL_CONST_P(a) ? a == b : RTEST(rb_funcall(a, id_eq, 1, b));
}

/* Hime's Any Key Pressed Check, Input.update:
 *   th_any_key_pressed_check_update
 *   GetKeyboardState.call(@state.to_i)
 *   @any_key_pressed = Keys_To_Check.any?{|key| @state[key] & DOWN_STATE_MASK == DOWN_STATE_MASK} */
static VALUE in_update_hime(VALUE self, int, const VALUE *, bool) {
    if (!(rb_const_defined_at(self, id_GetKeyboardState) && rb_const_defined_at(self, id_DOWN_STATE_MASK) &&
          rb_const_defined_at(self, id_Keys_To_Check)))
        return callOrig(self, S_IN_update_hime, 0, nullptr);
    VALUE gks = rb_const_get_at(self, id_GetKeyboardState);
    VALUE mask = rb_const_get_at(self, id_DOWN_STATE_MASK);
    VALUE keys = rb_const_get_at(self, id_Keys_To_Check);
    VALUE state = rb_ivar_get(self, iv_state);
    size_t size = 0;
    unsigned char *data = hardrpgDLData(state, &size);
    bool ok = data && size >= 256 && FIXNUM_P(mask) && ffiKey(gks, 2) &&
              slotOk(g_slots[S_DL_aref], rb_class_of(state)) && slotOk(g_slots[S_DL_to_i], rb_class_of(state)) &&
              plainArray(keys) && slotOk(g_slots[S_ARY_any], rb_cArray);
    for (long i = 0; ok && i < RARRAY_LEN(keys); ++i) {
        VALUE k = RARRAY_AREF(keys, i);
        ok = FIXNUM_P(k) && FIX2LONG(k) >= 0 && (size_t)FIX2LONG(k) < size;
    }
    if (!ok)
        return callOrig(self, S_IN_update_hime, 0, nullptr);
    rb_funcall(self, id_th_update, 0);
    for (unsigned int k = 0; k < 256; ++k)
        data[k] = hardrpgVitaKeyPressed(k) ? 0x80 : 0;
    long m = FIX2LONG(mask);
    bool any = false;
    for (long i = 0; i < RARRAY_LEN(keys); ++i)
        if (((long)data[FIX2LONG(RARRAY_AREF(keys, i))] & m) == m) {
            any = true;
            break;
        }
    VALUE r = rbool(any);
    rb_ivar_set(self, iv_any_key_pressed, r);
    return r;
}

/* LonaRPG's keyboard Input.update (1000_Hime_AllKey.rb):
 *   GetKeyboardState.call(@state.to_i)
 *   0.upto(255) do |key|
 *     if @state[key] & DOWN_STATE_MASK == DOWN_STATE_MASK
 *       @released[key] = false
 *       @pressed[key]  = true if (@triggered[key] = !@pressed[key])
 *       @repeated[key] < 17 ? @repeated[key] += 1 : @repeated[key] = 15
 *     elsif !@released[key] and @pressed[key]
 *       @triggered[key] = false; @pressed[key] = false; @repeated[key] = 0; @released[key] = true
 *     else
 *       @released[key] = false
 *     end
 *   end
 * 256 keys a frame were ~2000 Ruby calls. */
static VALUE in_update_lona(VALUE self, int, const VALUE *, bool) {
    if (!(rb_const_defined_at(self, id_GetKeyboardState) && rb_const_defined_at(self, id_DOWN_STATE_MASK)))
        return callOrig(self, S_IN_update_lona, 0, nullptr);
    VALUE gks = rb_const_get_at(self, id_GetKeyboardState);
    VALUE mask = rb_const_get_at(self, id_DOWN_STATE_MASK);
    VALUE state = rb_ivar_get(self, iv_state);
    VALUE rel = rb_ivar_get(self, iv_released), pre = rb_ivar_get(self, iv_pressed);
    VALUE tri = rb_ivar_get(self, iv_triggered), rep = rb_ivar_get(self, iv_repeated);
    size_t size = 0;
    unsigned char *data = hardrpgDLData(state, &size);
    bool ok = data && size >= 256 && FIXNUM_P(mask) && ffiKey(gks, 2) &&
              slotOk(g_slots[S_DL_aref], rb_class_of(state)) && slotOk(g_slots[S_DL_to_i], rb_class_of(state)) &&
              plainArray(rel) && plainArray(pre) && plainArray(tri) && plainArray(rep) &&
              !OBJ_FROZEN(rel) && !OBJ_FROZEN(pre) && !OBJ_FROZEN(tri) && !OBJ_FROZEN(rep) &&
              slotOk(g_slots[S_ARY_aref], rb_cArray);
    if (!ok)
        return callOrig(self, S_IN_update_lona, 0, nullptr);
    const long m = FIX2LONG(mask);
    unsigned char down[256];
    for (unsigned int k = 0; k < 256; ++k) {
        down[k] = hardrpgVitaKeyPressed(k) ? 0x80 : 0;
        /* A held key adds to its @repeated count: only an Integer below 2**30 is done here. */
        if ((((long)down[k]) & m) == m) {
            VALUE r = rb_ary_entry(rep, k);
            if (!FIXNUM_P(r) || FIX2LONG(r) > (1L << 29))
                return callOrig(self, S_IN_update_lona, 0, nullptr);
        }
    }
    memcpy(data, down, 256); /* what GetKeyboardState writes on the Vita */
    for (long k = 0; k < 256; ++k) {
        if ((((long)down[k]) & m) == m) {
            rb_ary_store(rel, k, Qfalse);
            bool t = !RTEST(rb_ary_entry(pre, k));
            rb_ary_store(tri, k, t ? Qtrue : Qfalse);
            if (t)
                rb_ary_store(pre, k, Qtrue);
            long r = FIX2LONG(rb_ary_entry(rep, k));
            rb_ary_store(rep, k, r < 17 ? LONG2FIX(r + 1) : INT2FIX(15));
        } else if (!RTEST(rb_ary_entry(rel, k)) && RTEST(rb_ary_entry(pre, k))) {
            rb_ary_store(tri, k, Qfalse);
            rb_ary_store(pre, k, Qfalse);
            rb_ary_store(rep, k, INT2FIX(0));
            rb_ary_store(rel, k, Qtrue);
        } else {
            rb_ary_store(rel, k, Qfalse);
        }
    }
    return INT2FIX(0); /* 0.upto(255) returns 0 */
}

/* LonaRPG CHS events. Game_Event#current_page_charset?:
 *   return false if @page.nil?
 *   @page.graphic.character_name.include?("-char-".freeze) */
static VALUE ge_cpc_lona(VALUE self, int, const VALUE *, bool) {
    VALUE page = IV(self, page);
    if (NIL_P(page))
        return Qfalse;
    VALUE name = call0(call0(page, S_PAGE_graphic), S_GRAPHIC_character_name);
    if (RB_TYPE_P(name, T_STRING) && rb_class_of(name) == rb_cString && slotOk(g_slots[S_STR_include], rb_cString)) {
        /* An ASCII needle: a byte match is a character match in these encodings. */
        int e = rb_enc_get_index(name);
        if (e == rb_utf8_encindex() || e == rb_usascii_encindex() || e == rb_ascii8bit_encindex()) {
            const char *p = RSTRING_PTR(name);
            long n = RSTRING_LEN(name);
            return rbool(n >= 6 && memmem(p, (size_t)n, "-char-", 6) != nullptr);
        }
    }
    return rb_funcall(name, id_include, 1, g_str_char);
}
/* Game_Event#use_chs?:  current_page_charset? */
static VALUE ge_use_chs_lona(VALUE self, int, const VALUE *, bool) {
    return call0(self, S_GE_cpc);
}
/* Game_Event#sex_mode?:
 *   return false if !use_chs?
 *   @chs_configuration["sex_pos"] != -1 */
static VALUE ge_sex_mode_lona(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_GE_use_chs)))
        return Qfalse;
    VALUE cfg = IV(self, chs_configuration);
    VALUE v = plainHash(cfg) && slotOk(g_slots[S_HSH_aref], rb_cHash)
                  ? rb_hash_aref(cfg, g_str_sex_pos)
                  : rb_funcall(cfg, id_aref, 1, rb_str_new_cstr("sex_pos"));
    if (FIXNUM_P(v))
        return rbool(v != INT2FIX(-1));
    if (NIL_P(v) || v == Qfalse || v == Qtrue)
        return Qtrue;
    return rb_funcall(v, id_neq, 1, INT2FIX(-1));
}
/* Game_Event#character_index:
 *   return @character_index if !use_chs?
 *   return 0 if sex_mode?
 *   return @character_index */
static VALUE ge_character_index_lona(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_GE_use_chs)))
        return IV(self, character_index);
    if (RTEST(call0(self, S_GE_sex_mode)))
        return INT2FIX(0);
    return IV(self, character_index);
}
/* Game_Interpreter#running? (default):  @fiber != nil */
static VALUE gi_running(VALUE self, int, const VALUE *, bool) {
    VALUE f = rb_ivar_get(self, iv_fiber);
    if (NIL_P(f))
        return Qfalse;
    if (RTEST(rb_obj_is_fiber(f)))
        return Qtrue;
    return rb_funcall(f, id_neq, 1, Qnil);
}

/* Comparable#between? for plain numbers (no NaN); anything else through Ruby. */
static bool nBetween(VALUE x, VALUE lo, VALUE hi) {
    if (plain(x) && plain(lo) && plain(hi) && !nanv(x) && !nanv(lo) && !nanv(hi))
        return !nLt(x, lo) && !nGt(x, hi);
    return RTEST(rb_funcall(x, id_between, 2, lo, hi));
}
/* LonaRPG Sprite_Character#need_update? (its anti-lag check; @sx/@sy set by its update):
 *   return true if graphic_changed?
 *   return true if @character.animation_id > 0
 *   return true if @balloon_sprite
 *   return true if @character.balloon_id != 0
 *   w = Graphics.width; h = Graphics.height
 *   cw = @cw || 32; ch = @ch || 32
 *   @sx.between?(-cw,w+cw) && @sy.between?(0,h+ch) */
static VALUE sc_need_update_lona(VALUE self, int, const VALUE *, bool) {
    if (RTEST(call0(self, S_SC_graphic_changed)))
        return Qtrue;
    VALUE c = IV(self, character);
    if (nGt(call0(c, S_GCB_animation_id), INT2FIX(0)))
        return Qtrue;
    if (RTEST(IV(self, balloon_sprite)))
        return Qtrue;
    if (nNe(call0(c, S_GCB_balloon_id), INT2FIX(0)))
        return Qtrue;
    VALUE w = call0(g_graphics, S_GFX_width), h = call0(g_graphics, S_GFX_height);
    VALUE cw = IV(self, cw), ch = IV(self, ch);
    if (!RTEST(cw))
        cw = INT2FIX(32);
    if (!RTEST(ch))
        ch = INT2FIX(32);
    return rbool(nBetween(IV(self, sx), nNeg(cw), nAdd(w, cw)) && nBetween(IV(self, sy), INT2FIX(0), nAdd(h, ch)));
}
#define LID(n) ([]() { static const ID i_ = rb_intern(n); return i_; }())
#define LIV(o, n) ({ static IvSite ivs_; ivFast((o), LID(n), ivs_); })
#define SETLIV(o, n, v) ({ static IvSite ivs_; ivSetFast((o), LID(n), (v), ivs_); })

static inline bool lonaSymEq(VALUE v, const char *name, ID sid) {
    (void)name;
    VALUE s = ID2SYM(sid);
    if (v == s) return true;
    if (SYMBOL_P(v) || NIL_P(v) || v == Qtrue || v == Qfalse || FIXNUM_P(v)) return false;
    return RTEST(rb_funcall(v, id_eq, 1, s));
}

static inline bool nativeIs(int id, VALUE klass, NativeFn fn) {
    Slot &s = g_slots[id];
    return slotOk(s, klass) && s.kind == SK_NATIVE && s.native == fn;
}

/* LonaRPG Sprite_Character#graphic_changed?: the default three checks || @character.chs_need_update */
static VALUE sc_graphic_changed_lona(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    if (nNe(IV(self, tile_id), call0(c, S_GCB_tile_id)) ||
        nNe(IV(self, character_name), call0(c, S_GCB_character_name)) ||
        nNe(IV(self, character_index), call0(c, S_GCB_character_index)))
        return Qtrue;
    return call0(c, S_CHS_chs_need_update);
}
/* LonaRPG Sprite_Character#update_tone:
 *   target_tone = @character.tone || Tone.new(0, 0, 0, 0)
 *   return if @last_tone && @last_tone == target_tone
 *   self.tone.set(...); @last_tone = target_tone.clone
 * The usual case (no change) without a new Tone each frame; a change runs the script. */
static VALUE sc_update_tone_lona(VALUE self, int, const VALUE *, bool) {
    VALUE t = call0(IV(self, character), S_GCB_tone);
    VALUE lt = rb_ivar_get(self, iv_last_tone);
    if (!NIL_P(lt) && rb_class_of(lt) == g_toneClass && slotOk(g_slots[S_TONE_eq], g_toneClass)) {
        Tone *l = getPrivateDataNoRaise<Tone>(lt);
        if (l) {
            if (!RTEST(t)) {
                if (*l == Tone())
                    return Qnil;
            } else if (rb_class_of(t) == g_toneClass) {
                Tone *n = getPrivateDataNoRaise<Tone>(t);
                if (n && *l == *n)
                    return Qnil;
            }
        }
    }
    return callOrig(self, S_SC_update_tone, 0, nullptr);
}

/* LonaRPG Game_Date#calculateDate(debug=false) (123_Game_Date.rb). Its three loops take one
 * DAY_LENGTH, MONTH_LENGTH, YEAR_LENGTH off per pass, and every Game_Date#date read runs it
 * (thousands a frame in the pause menu). Same loops as divisions, on Integers:
 *   dateShift=@date-DATE_START; day=DAY_START; year=YEAR_START; month=MONTH_START
 *   while dateShift>=DAY_LENGTH: day+=1; dateShift-=DAY_LENGTH
 *   while day>MONTH_LENGTH: month+=1; day-=MONTH_LENGTH
 *   while month>YEAR_LENGTH: year+=1; month-=YEAR_LENGTH
 *   dateShift=getTime(dateShift); @year,@month,@day,@timeShift = year,month,day,dateShift
 * Anything else (debug print, non-Integer values, lengths below 1) runs the game's own body. */
static bool gdConst(VALUE klass, ID id, long long &out) {
    VALUE v = rb_const_get(klass, id);
    if (!FIXNUM_P(v))
        return false;
    out = FIX2LONG(v);
    return true;
}
static VALUE gd_calculate_date_lona(VALUE self, int argc, const VALUE *argv, bool) {
    VALUE date = rb_ivar_get(self, iv_date);
    VALUE klass = rb_obj_class(self);
    long long ds0, d0, m0, y0, dl, ml, yl;
    if ((argc > 0 && RTEST(argv[0])) || !FIXNUM_P(date) || !gdConst(klass, id_DATE_START, ds0) ||
        !gdConst(klass, id_DAY_START, d0) || !gdConst(klass, id_MONTH_START, m0) ||
        !gdConst(klass, id_YEAR_START, y0) || !gdConst(klass, id_DAY_LENGTH, dl) ||
        !gdConst(klass, id_MONTH_LENGTH, ml) || !gdConst(klass, id_YEAR_LENGTH, yl) || dl < 1 || ml < 1 ||
        yl < 1)
        return callOrig(self, S_GD_calculate_date, argc, argv);
    long long shift = (long long)FIX2LONG(date) - ds0, day = d0, month = m0, year = y0;
    if (shift >= dl) {
        long long k = shift / dl;
        day += k;
        shift -= k * dl;
    }
    if (day > ml) {
        long long k = (day - 1) / ml;
        month += k;
        day -= k * ml;
    }
    if (month > yl) {
        long long k = (month - 1) / yl;
        year += k;
        month -= k * yl;
    }
    VALUE t = rb_funcall(self, id_getTime, 1, LL2NUM(shift));
    rb_ivar_set(self, iv_year, LL2NUM(year));
    rb_ivar_set(self, iv_month, LL2NUM(month));
    rb_ivar_set(self, iv_day, LL2NUM(day));
    rb_ivar_set(self, iv_timeShift, t);
    return t;
}
/* LonaRPG Game_Event#deleted?:  @deleted */
static VALUE ge_deleted_lona(VALUE self, int, const VALUE *, bool) { return IV(self, deleted); }
/* LonaRPG Game_CharacterBase#screen_x:  $game_map.adjust_x(@real_x) * 32 + 16 + forced_x */
static VALUE gcb_screen_x_lona(VALUE self, int, const VALUE *, bool);
static VALUE gcb_screen_y_lona(VALUE self, int, const VALUE *, bool);
static VALUE gcb_screen_y_sample_lona(VALUE self, int, const VALUE *, bool);
static VALUE gcb_screen_y_common_lona(VALUE self, int, const VALUE *, bool);
static bool lonaScreenNative(VALUE c, bool horiz) {
    return nativeIs(horiz ? S_GCB_screen_x : S_GCB_screen_y, rb_class_of(c),
                    horiz ? gcb_screen_x_lona : gcb_screen_y_lona);
}
static inline bool numOf(VALUE v, Num &out) { return toNum(v, out); }
static bool lonaScreenXN(VALUE c, Num &out) {
    Num ax, fx;
    if (!adjustCall(true, IV(c, real_x), ax) || !numOf(call0(c, S_GCB_forced_x), fx))
        return false;
    out = addN(addN(mulN(ax, NI(32)), NI(16)), fx);
    return true;
}
static bool lonaSampleN(VALUE c, Num &out) {
    if (!nativeIs(S_GCB_screen_y_sample, rb_class_of(c), gcb_screen_y_sample_lona))
        return numOf(call0(c, S_GCB_screen_y_sample), out);
    Num ay;
    if (!adjustCall(false, IV(c, real_y), ay))
        return false;
    out = addN(mulN(ay, NI(32)), NI(32));
    return true;
}
static bool lonaCommonN(VALUE c, Num &out) {
    if (!nativeIs(S_GCB_screen_y_common, rb_class_of(c), gcb_screen_y_common_lona))
        return numOf(call0(c, S_GCB_screen_y_common), out);
    Num v, fy, sh, jh;
    if (!lonaSampleN(c, v) || !numOf(call0(c, S_GCB_forced_y), fy))
        return false;
    v = addN(v, fy);
    if (!numOf(call0(c, S_GCB_shift_y), sh))
        return false;
    v = subN(v, sh);
    if (!numOf(call0(c, S_GCB_jump_height), jh))
        return false;
    out = subN(v, jh);
    return true;
}
static bool lonaScreenYN(VALUE c, Num &out) {
    if (!RTEST(call0(c, S_GE_use_chs)))
        return lonaCommonN(c, out);
    Num a, b;
    VALUE chsData = rb_gvar_get(gv_chs_data);
    VALUE ct = call0(c, S_CHS_chs_type);
    VALUE d = plainHash(chsData) && builtinOk(S_HSH_aref, chsData) ? rb_hash_aref(chsData, ct)
                                                                   : rb_funcall(chsData, id_aref, 1, ct);
    if (RTEST(call0(c, S_GE_sex_mode))) {
        VALUE av = rb_funcall(rb_funcall(d, id_sex_cell_y_adjust, 0), id_aref, 1, rb_funcall(c, id_get_chs_sex_pose, 0));
        if (!numOf(av, a) || !lonaSampleN(c, b))
            return false;
        out = addN(a, b);
        return true;
    }
    VALUE av = rb_funcall(d, id_cell_y_adjust, 0);
    if (!numOf(av, a) || !lonaCommonN(c, b))
        return false;
    out = addN(a, b);
    return true;
}
static VALUE gcb_screen_x_lona(VALUE self, int, const VALUE *, bool) {
    Num n;
    if (lonaScreenXN(self, n))
        return fromNum(n);
    VALUE ax = call1(gameMap(), S_GM_adjust_x, IV(self, real_x));
    return nAdd(nAdd(nMul(ax, INT2FIX(32)), INT2FIX(16)), call0(self, S_GCB_forced_x));
}
/* screen_y_sample:  $game_map.adjust_y(@real_y) * 32 + 32 */
static VALUE gcb_screen_y_sample_lona(VALUE self, int, const VALUE *, bool) {
    Num n;
    if (lonaSampleN(self, n))
        return fromNum(n);
    VALUE ay = call1(gameMap(), S_GM_adjust_y, IV(self, real_y));
    return nAdd(nMul(ay, INT2FIX(32)), INT2FIX(32));
}
/* screen_y_common:  screen_y_sample + forced_y - shift_y - jump_height */
static VALUE gcb_screen_y_common_lona(VALUE self, int, const VALUE *, bool) {
    Num n;
    if (lonaCommonN(self, n))
        return fromNum(n);
    VALUE v = nAdd(call0(self, S_GCB_screen_y_sample), call0(self, S_GCB_forced_y));
    v = nSub(v, call0(self, S_GCB_shift_y));
    return nSub(v, call0(self, S_GCB_jump_height));
}
/* screen_y:
 *   return screen_y_common if !use_chs?
 *   return $chs_data[chs_type].sex_cell_y_adjust[self.get_chs_sex_pose] + screen_y_sample if sex_mode?
 *   return $chs_data[chs_type].cell_y_adjust + screen_y_common */
static VALUE gcb_screen_y_lona(VALUE self, int, const VALUE *, bool) {
    Num n;
    if (lonaScreenYN(self, n))
        return fromNum(n);
    if (!RTEST(call0(self, S_GE_use_chs)))
        return call0(self, S_GCB_screen_y_common);
    VALUE d = rb_funcall(rb_gvar_get(gv_chs_data), id_aref, 1, call0(self, S_CHS_chs_type));
    if (RTEST(call0(self, S_GE_sex_mode))) {
        VALUE a = rb_funcall(rb_funcall(d, id_sex_cell_y_adjust, 0), id_aref, 1, rb_funcall(self, id_get_chs_sex_pose, 0));
        return nAdd(a, call0(self, S_GCB_screen_y_sample));
    }
    return nAdd(rb_funcall(d, id_cell_y_adjust, 0), call0(self, S_GCB_screen_y_common));
}

/* -- LonaRPG event update chain (39_Game_Event, 33_Game_CharacterBase, 220_MOG_CharacterEffect,
 *    206_DB_Animation, Modules/Sex). Each native takes the usual case (a still, plain event) itself
 *    and runs the game's own body (callOrig) for anything else. The checks it skips first
 *    (Game_Interpreter#running?, Game_Message#busy?, Game_Map#turn_based?) only read state. -- */

/* Game_Event#update:
 *   return if ($game_map.interpreter.running? || $game_pause) && !@force_update
 *   update_npc; super
 *   tmpNpc_disabled = npc_disabled?
 *   check_event_trigger_auto if !tmpNpc_disabled; check_event_trigger_region if !tmpNpc_disabled
 *   check_event_trigger_over(self.x,self.y) if !npc_disabled? || @over_trigger==1
 *   update_animation_synced
 *   return unless @interpreter
 *   @interpreter.setup(@list, @event.id) unless @interpreter.running?
 *   @interpreter.update */
static VALUE ge_update_lona(VALUE self, int, const VALUE *, bool fromRuby) {
    if (!RTEST(IV(self, force_update))) {
        VALUE gi = IV(gameMap(), interpreter);
        if (RTEST(call0(gi, S_GI_running)) || RTEST(rb_gvar_get(gv_game_pause)))
            return Qnil;
    }
    call0(self, S_GE_update_npc);
    callSuper(self, S_GE_update, 0, nullptr, fromRuby);
    bool dis = RTEST(call0(self, S_GE_npc_disabled));
    if (!dis) {
        call0(self, S_GE_check_event_trigger_auto);
        call0(self, S_GE_cet_region);
    }
    if (!dis || nEq(IV(self, over_trigger), INT2FIX(1))) {
        Slot &o = g_slots[S_GE_cet_over];
        if (slotOk(o, rb_class_of(self)) && o.kind == SK_NATIVE && !RTEST(IV(self, over_trigger)))
            o.direct++; /* its first check returns at once; self.x/self.y are plain reads */
        else
            call2(self, S_GE_cet_over, IV(self, x), IV(self, y));
    }
    call0(self, S_SEX_uas);
    VALUE interp = IV(self, interpreter);
    if (!RTEST(interp))
        return Qnil;
    if (!RTEST(call0(interp, S_GI_running)))
        rb_funcall(interp, id_setup, 2, IV(self, list), call0(IV(self, event), S_EVENT_id));
    return rb_funcall(interp, id_update, 0);
}
/* Game_CharacterBase#update:
 *   update_character_ex_effects; update_animation
 *   return update_jump if jumping?; return update_move if moving?; return update_stop */
static VALUE gcb_update_lona(VALUE self, int, const VALUE *, bool) {
    call0(self, S_GCB_ucee);
    call0(self, S_GCB_update_animation);
    if (RTEST(call0(self, S_GCB_jumping)))
        return call0(self, S_GCB_update_jump);
    if (RTEST(call0(self, S_GCB_moving)))
        return call0(self, S_GCB_update_move);
    return call0(self, S_GCB_update_stop);
}
/* MOG Character EX update_character_ex_effects:
 *   return if @erased or @effects[0] == ""   (then its effect case) */
static VALUE gcb_ucee_lona(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, erased)))
        return Qnil;
    VALUE e = IV(self, effects);
    if (RB_TYPE_P(e, T_ARRAY) && rb_class_of(e) == rb_cArray && RARRAY_LEN(e) > 0) {
        VALUE n = RARRAY_AREF(e, 0);
        if (RB_TYPE_P(n, T_STRING) && rb_class_of(n) == rb_cString && RSTRING_LEN(n) == 0)
            return Qnil;
    }
    return callOrig(self, S_GCB_ucee, 0, nullptr);
}
/* DB charset animation, update_animation (aliased update_animation_pre_charset_system):
 *   return if sex_mode? && !sex_receiver?
 *   if @animation ... end      (the game's body)
 *   update_animation_pre_charset_system */
static VALUE gcb_update_animation_lona(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, animation)))
        return callOrig(self, S_H_GCB_uapcs, 0, nullptr);
    if (RTEST(call0(self, S_GE_sex_mode)) && !RTEST(rb_funcall(self, id_sex_receiver, 0)))
        return Qnil;
    return call0(self, S_H_GCB_uapcs);
}
/* Game_Event#update_delete_frame:
 *   return @delete_frame -= 1 if @delete_frame > 0
 *   if @delete_frame == 0 ... end */
static VALUE ge_update_delete_frame_lona(VALUE self, int, const VALUE *, bool) {
    VALUE df = LIV(self, "@delete_frame");
    if (FIXNUM_P(df)) {
        long v = FIX2LONG(df);
        if (v < 0)
            return Qnil;
        if (v > 0) {
            VALUE nv = LONG2FIX(v - 1);
            SETLIV(self, "@delete_frame", nv);
            return nv;
        }
    }
    return callOrig(self, S_GE_update_delete_frame, 0, nullptr);
}
/* Game_Event#update_dodge:
 *   return if @dodge_frame==0; @dodge_frame-=1; if @dodge_frame==0 ... end */
static VALUE ge_update_dodge_lona(VALUE self, int, const VALUE *, bool) {
    VALUE df = LIV(self, "@dodge_frame");
    if (df == INT2FIX(0))
        return Qnil;
    if (FIXNUM_P(df)) {
        long v = FIX2LONG(df) - 1;
        if (v != 0) {
            SETLIV(self, "@dodge_frame", LONG2FIX(v));
            return Qnil;
        }
    }
    return callOrig(self, S_GE_update_dodge, 0, nullptr);
}
/* Game_Event#update_npc_dodge_and_aggro:  update_dodge; @npc.update_frame */
static VALUE ge_update_npc_dodge_and_aggro_lona(VALUE self, int, const VALUE *, bool) {
    call0(self, S_GE_update_dodge);
    return call0(IV(self, npc), S_NPC_update_frame);
}
/* Game_Event#sensor_stop_count_threshold:
 *   return @npc.sensor_freq if @npc && @npc.alert_level> 0
 *   return @sensor_freq if @npc && @sensor_freq
 *   return stop_count_threshold */
static VALUE ge_sensor_stop_count_threshold_lona(VALUE self, int, const VALUE *, bool) {
    VALUE npc = IV(self, npc);
    if (RTEST(npc)) {
        VALUE al = call0(npc, S_NPC_alert_level);
        if (nGt(al, INT2FIX(0)))
            return call0(npc, S_NPC_sensor_freq);
        VALUE sf = LIV(self, "@sensor_freq");
        if (RTEST(sf))
            return sf;
    }
    return call0(self, S_GE_stop_count_threshold);
}
/* Game_Event#update_npc_sensor:
 *   if turn_based?: return if !my_turn?
 *   else: return if (@sensor_stop_count+=1) < sensor_stop_count_threshold
 *   end
 *   return if @npc.action_state==:sex || @npc.action_state==:stun
 *   @npc.sense_target(self,1); @sensor_stop_count=0 */
static VALUE ge_update_npc_sensor_lona(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_GCB_turn_based))) {
        VALUE sc = LIV(self, "@sensor_stop_count");
        if (FIXNUM_P(sc)) {
            VALUE nsc = LONG2FIX(FIX2LONG(sc) + 1);
            SETLIV(self, "@sensor_stop_count", nsc);
            VALUE thr = call0(self, S_GE_sensor_stop_count_threshold);
            if (FIXNUM_P(thr) && FIX2LONG(nsc) < FIX2LONG(thr))
                return Qnil;
            VALUE npc = IV(self, npc);
            VALUE as = call0(npc, S_NPC_action_state);
            if (as == ID2SYM(LID("sex")) || as == ID2SYM(LID("stun")))
                return Qnil;
            rb_funcall(npc, LID("sense_target"), 2, self, INT2FIX(1));
            SETLIV(self, "@sensor_stop_count", INT2FIX(0));
            return INT2FIX(0);
        }
    }
    return callOrig(self, S_GE_update_npc_sensor, 0, nullptr);
}
/* Game_NonPlayerCharacter#is_fatigue?:  @stat.get_stat("sta") <= 0 */
static VALUE npc_is_fatigue_lona(VALUE self, int, const VALUE *, bool) {
    static VALUE sSta = Qundef;
    if (sSta == Qundef) {
        sSta = rb_str_freeze(rb_str_new_cstr("sta"));
        rb_gc_register_mark_object(sSta);
    }
    VALUE v = call1(LIV(self, "@stat"), S_AS_get_stat, sSta);
    return rbool(nLe(v, INT2FIX(0)));
}
/* Game_NonPlayerCharacter#update_frame:
 *   return if [:skill,:sex,:stun].include?(@action_state)
 *   if @aggro_frame != 0: @aggro_frame -= 1; process_target_lost if ... end */
static VALUE npc_update_frame_lona(VALUE self, int, const VALUE *, bool) {
    VALUE as = LIV(self, "@action_state");
    if (as == ID2SYM(LID("skill")) || as == ID2SYM(LID("sex")) || as == ID2SYM(LID("stun")))
        return Qnil;
    if (SYMBOL_P(as) || NIL_P(as)) {
        VALUE af = LIV(self, "@aggro_frame");
        if (af == INT2FIX(0))
            return Qnil;
        if (FIXNUM_P(af)) {
            long v = FIX2LONG(af) - 1;
            if (v > 0) {
                VALUE t = LIV(self, "@target");
                if (!NIL_P(t)) {
                    VALUE a = rb_funcall(t, LID("actor"), 0);
                    if (RTEST(a) && call0(a, S_NPC_action_state) != ID2SYM(LID("death"))) {
                        SETLIV(self, "@aggro_frame", LONG2FIX(v));
                        return Qnil;
                    }
                }
            }
        }
    }
    return callOrig(self, S_NPC_update_frame, 0, nullptr);
}
/* Game_NonPlayerCharacter#update_state_frames:  fast return when @states is empty */
static VALUE npc_update_state_frames_lona(VALUE self, int, const VALUE *, bool) {
    VALUE st = LIV(self, "@states");
    if (plainArray(st) && RARRAY_LEN(st) == 0 && slotOk(g_slots[S_GBB_states], rb_class_of(self))) {
        g_slots[S_GBB_states].direct++;
        return Qnil;
    }
    return callOrig(self, S_NPC_update_state_frames, 0, nullptr);
}
/* Battle_System#update_stun:
 *   return unless @action_state==:stun; @stun_count -=1; remove_stun_effect if @stun_count==0 */
static VALUE bs_update_stun_lona(VALUE self, int, const VALUE *, bool) {
    VALUE as = LIV(self, "@action_state");
    if (NIL_P(as) || (SYMBOL_P(as) && as != ID2SYM(LID("stun"))))
        return Qnil;
    if (as == ID2SYM(LID("stun"))) {
        VALUE sc = LIV(self, "@stun_count");
        if (FIXNUM_P(sc)) {
            long v = FIX2LONG(sc) - 1;
            if (v != 0) {
                SETLIV(self, "@stun_count", LONG2FIX(v));
                return Qnil;
            }
        }
    }
    return callOrig(self, S_BS_update_stun, 0, nullptr);
}
/* CHS#char_block_height= / width=:  @char_block_height = val / @char_block_width = val */
static VALUE chs_set_char_block_height_lona(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    SETLIV(self, "@char_block_height", argv[0]);
    return argv[0];
}
static VALUE chs_set_char_block_width_lona(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    SETLIV(self, "@char_block_width", argv[0]);
    return argv[0];
}
/* Game_Event#update_npc:
 *   return if $game_map.interpreter.running? || $game_message.busy?
 *   return if !@npc || erased?
 *   return update_npc_skill if @combo_original_move_route && @npc.action_state == :skill
 *   return if !@force_update_actor
 *   setup_npc_effect if @npc.action_changed?
 *   update_delete_frame; return if @npc_detached
 *   case @npc.action_state ... else (idle/normal NPC) end */
static VALUE ge_update_npc_lona(VALUE self, int, const VALUE *, bool) {
    VALUE npc = IV(self, npc);
    if (!RTEST(npc))
        return Qnil;
    if (RTEST(call0(IV(gameMap(), interpreter), S_GI_running)))
        return Qnil;
    VALUE msg = rb_gv_get("$game_message");
    if (!NIL_P(msg) && RTEST(rb_funcall(msg, LID("busy?"), 0)))
        return Qnil;
    if (RTEST(IV(self, erased)))
        return Qnil;
    VALUE as = call0(npc, S_NPC_action_state);
    if (RTEST(LIV(self, "@combo_original_move_route")) && as == ID2SYM(LID("skill")))
        return callOrig(self, S_GE_update_npc, 0, nullptr);
    if (!RTEST(LIV(self, "@force_update_actor")))
        return Qnil;
    /* Check @npc.action_changed? (plain ivar @action_state_changed on Game_NonPlayerCharacter) */
    if (RTEST(LIV(npc, "@action_state_changed")))
        return callOrig(self, S_GE_update_npc, 0, nullptr);
    call0(self, S_GE_update_delete_frame);
    if (RTEST(IV(self, npc_detached)))
        return Qnil;
    as = call0(npc, S_NPC_action_state);
    if (as == ID2SYM(LID("death")) || as == ID2SYM(LID("sex")) || as == ID2SYM(LID("skill")) ||
        as == ID2SYM(LID("grabber")) || as == ID2SYM(LID("grabbed")) ||
        (!NIL_P(as) && !SYMBOL_P(as)))
        return callOrig(self, S_GE_update_npc, 0, nullptr);
    /* else branch: normal idle/roaming NPC */
    if (RTEST(LIV(self, "@player_control_mode_timer")))
        rb_funcall(self, LID("update_npc_control_mode"), 0);
    if (RTEST(call0(self, S_GE_sex_mode)) && !RTEST(LIV(self, "@eventSexMode")) && !RTEST(LIV(self, "@story_mode_sex")))
        rb_funcall(self, LID("unset_chs_sex"), 0);
    call0(npc, S_NPC_update_state_frames);
    call0(npc, S_BS_update_stun);
    call0(self, S_GE_update_npc_sensor);
    return call0(self, S_GE_update_npc_dodge_and_aggro);
}
/* Game_Event#npc_disabled?:  return false if @npc.nil? || @force_NpcAbleTrigger  (then the NPC checks) */
/* Game_Event#trigger_in?(triggers):  triggers.include?(@trigger) */
static VALUE ge_trigger_in_lona(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    return rb_funcall(argv[0], id_include, 1, IV(self, trigger));
}
/* Game_Event#check_event_trigger_region:
 *   return unless trigger_in?([1,2])   (then the region check) */
static VALUE ge_cet_region_lona(VALUE self, int, const VALUE *, bool) {
    VALUE t = IV(self, trigger);
    Slot &ti = g_slots[S_GE_trigger_in];
    if (FIXNUM_P(t) && t != INT2FIX(1) && t != INT2FIX(2) && slotOk(ti, rb_class_of(self)) && ti.kind == SK_NATIVE) {
        ti.direct++;
        return Qnil;
    }
    return callOrig(self, S_GE_cet_region, 0, nullptr);
}
/* Game_Event#check_event_trigger_over(x,y):
 *   return if $game_map.interpreter.running?
 *   if @over_trigger && ... end */
static VALUE ge_cet_over_lona(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 2, 2);
    if (!RTEST(IV(self, over_trigger)))
        return Qnil;
    return callOrig(self, S_GE_cet_over, argc, argv);
}
/* Sex#update_animation_synced:  return if !sex_mode? || !sex_receiver?  (then the partners' frames) */
static VALUE sex_uas_lona(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_GE_sex_mode)))
        return Qnil;
    return callOrig(self, S_SEX_uas, 0, nullptr);
}
/* Game_Event#normal_move_type? (LonaRPG):
 *   [0,1,2,3,9,10,11,:companion_chase_character_ext,:companion_chase_character_back,
 *    :companion_chase_character_front,:move_toward_player_no_rng,:move_away_from_player].include?(@move_type) */
static VALUE ge_normal_move_type_lona(VALUE self, int, const VALUE *, bool) {
    VALUE mt = IV(self, move_type);
    if (FIXNUM_P(mt)) {
        long v = FIX2LONG(mt);
        return rbool((v >= 0 && v <= 3) || (v >= 9 && v <= 11));
    }
    if (SYMBOL_P(mt)) {
        return rbool(mt == ID2SYM(LID("companion_chase_character_ext")) ||
                     mt == ID2SYM(LID("companion_chase_character_back")) ||
                     mt == ID2SYM(LID("companion_chase_character_front")) ||
                     mt == ID2SYM(LID("move_toward_player_no_rng")) ||
                     mt == ID2SYM(LID("move_away_from_player")));
    }
    if (NIL_P(mt) || mt == Qtrue || mt == Qfalse)
        return Qfalse;
    return callOrig(self, S_GE_normal_move_type, 0, nullptr);
}
/* Game_Event#update_anime_pattern (LonaRPG):
 *   if !@step_anime && @stop_count > 0: @pattern = 1 if @walk_anime
 *   else: @pattern = (@pattern + 1) % 4 end */
static VALUE ge_update_anime_pattern_lona(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(IV(self, step_anime)) && nGt(IV(self, stop_count), INT2FIX(0))) {
        if (RTEST(IV(self, walk_anime))) {
            SETIV(self, pattern, INT2FIX(1));
            return INT2FIX(1);
        }
        return Qnil;
    }
    VALUE p = IV(self, pattern);
    VALUE np = FIXNUM_P(p) ? LONG2FIX((FIX2LONG(p) + 1) & 3) : nMod(nAdd(p, INT2FIX(1)), INT2FIX(4));
    SETIV(self, pattern, np);
    return np;
}
/* Game_CharacterBase#update_move (LonaRPG):
 *   @real_x = [@real_x - distance_per_frame, @x].max if @x < @real_x
 *   @real_x = [@real_x + distance_per_frame, @x].min if @x > @real_x
 *   @real_y = [@real_y - distance_per_frame, @y].max if @y < @real_y
 *   @real_y = [@real_y + distance_per_frame, @y].min if @y > @real_y
 *   update_bush_depth unless moving?
 *   unless moving?: update_bush_depth; on_movement_finished end */
static VALUE gcb_update_move_lona(VALUE self, int, const VALUE *, bool) {
    VALUE x = IV(self, x), rx = IV(self, real_x);
    if (nLt(x, rx))
        SETIV(self, real_x, nMax2(nSub(rx, call0(self, S_GCB_distance_per_frame)), x));
    x = IV(self, x); rx = IV(self, real_x);
    if (nGt(x, rx))
        SETIV(self, real_x, nMin2(nAdd(rx, call0(self, S_GCB_distance_per_frame)), x));
    VALUE y = IV(self, y), ry = IV(self, real_y);
    if (nLt(y, ry))
        SETIV(self, real_y, nMax2(nSub(ry, call0(self, S_GCB_distance_per_frame)), y));
    y = IV(self, y); ry = IV(self, real_y);
    if (nGt(y, ry))
        SETIV(self, real_y, nMin2(nAdd(ry, call0(self, S_GCB_distance_per_frame)), y));
    if (!RTEST(call0(self, S_GCB_moving))) {
        call0(self, S_GCB_update_bush_depth);
        if (!RTEST(call0(self, S_GCB_moving))) {
            call0(self, S_GCB_update_bush_depth);
            return rb_funcall(self, LID("on_movement_finished"), 0);
        }
    }
    return Qnil;
}
/* Game_Event#update_npc_stop:  return if !@npc || @npc_detached  (then the NPC's fatigue pose) */
static VALUE ge_update_npc_stop_lona(VALUE self, int, const VALUE *, bool) {
    VALUE npc = IV(self, npc);
    if (!RTEST(npc) || RTEST(IV(self, npc_detached)))
        return Qnil;
    if (RTEST(LIV(self, "@missile")))
        return callOrig(self, S_GE_update_npc_stop, 0, nullptr);
    if (!RTEST(call0(self, S_GE_use_chs)))
        return Qnil;
    /* Common case: NPC is not fatigued and does not have Fatigue state (14) */
    bool fat = RTEST(call0(npc, S_NPC_is_fatigue));
    VALUE st = LIV(npc, "@states");
    if (plainArray(st)) {
        bool has14 = false;
        const long n = RARRAY_LEN(st);
        for (long i = 0; i < n; ++i) {
            if (RARRAY_AREF(st, i) == INT2FIX(14)) {
                has14 = true;
                break;
            }
        }
        if (fat == has14)
            return Qnil;
    }
    return callOrig(self, S_GE_update_npc_stop, 0, nullptr);
}
/* Game_Event#update_self_movement:
 *   return if @move_type == 0; return if stop_count_threshold > @stop_count; case @move_type ... */
static VALUE ge_update_self_movement_lona(VALUE self, int, const VALUE *, bool) {
    VALUE mt = IV(self, move_type);
    if (mt == INT2FIX(0) || NIL_P(mt))
        return Qnil;
    VALUE thr = call0(self, S_GE_stop_count_threshold);
    if (nGt(thr, IV(self, stop_count)))
        return Qnil;
    return callOrig(self, S_GE_update_self_movement, 0, nullptr);
}
/* Game_Map#turn_based?:  @turn_based */
static VALUE gm_turn_based_lona(VALUE self, int, const VALUE *, bool) { return IV(self, turn_based); }
/* Game_CharacterBase#turn_based?:  $game_map.turn_based? */
static VALUE gcb_turn_based_lona(VALUE, int, const VALUE *, bool) { return call0(gameMap(), S_GM_turn_based); }
/* Game_CharacterBase#finish_turn:  return unless turn_based?  (then the turn hand-over) */
static VALUE gcb_finish_turn_lona(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_GCB_turn_based)))
        return Qnil;
    return callOrig(self, S_GCB_finish_turn, 0, nullptr);
}
/* Game_Event#update_stop:
 *   if !turn_based? || my_turn? || @overmapFollower
 *     update_npc_stop; @stop_count += 1 unless @locked
 *     update_routine_move if @move_route_forcing; update_self_movement; finish_turn
 *   end */
static VALUE ge_update_stop_lona(VALUE self, int, const VALUE *, bool) {
    if (RTEST(call0(self, S_GCB_turn_based)) && !RTEST(rb_funcall(self, id_my_turn, 0)) &&
        !RTEST(IV(self, overmapFollower)))
        return Qnil;
    call0(self, S_GE_update_npc_stop);
    if (!RTEST(IV(self, locked)))
        SETIV(self, stop_count, nAdd(IV(self, stop_count), INT2FIX(1)));
    if (RTEST(IV(self, move_route_forcing)))
        call0(self, S_GC_update_routine_move);
    call0(self, S_GE_update_self_movement);
    return call0(self, S_GCB_finish_turn);
}

/* Zale's Keyboard Manager, Input.update (class << self):
 *   zale_keyman_input_update_CIO223cjcivoa
 *   Keys.each_value{ |key|
 *     @pressed[key]  == nil ? @pressed[key]  = false : nil   (and @triggers, @released; @timer = 30)
 *     (@pressed[key] == false && AKEY.call(key) != 0) ? @triggers[key] = true : @triggers[key] = false
 *     (AKEY.call(key) != 0) ? @pressed[key] = true : @pressed[key] = false
 *     (@pressed[key] == true && AKEY.call(key) == 0) ? @released[key] = true : @released[key] = false
 *   }
 * AKEY reads the key state SDL keeps, which nothing changes during the loop. */
struct ZaleKeys {
    VALUE p, t, r, m;
};
static int zaleKey(VALUE, VALUE key, VALUE arg) {
    ZaleKeys &z = *(ZaleKeys *)arg;
    if (eqImm(rb_hash_aref(z.p, key), Qnil)) rb_hash_aset(z.p, key, Qfalse);
    if (eqImm(rb_hash_aref(z.t, key), Qnil)) rb_hash_aset(z.t, key, Qfalse);
    if (eqImm(rb_hash_aref(z.r, key), Qnil)) rb_hash_aset(z.r, key, Qfalse);
    if (eqImm(rb_hash_aref(z.m, key), Qnil)) rb_hash_aset(z.m, key, INT2FIX(30));
    bool down = hardrpgVitaKeyPressed((unsigned int)FIX2LONG(key));
    bool wasUp = eqImm(rb_hash_aref(z.p, key), Qfalse);
    rb_hash_aset(z.t, key, (wasUp && down) ? Qtrue : Qfalse);
    rb_hash_aset(z.p, key, down ? Qtrue : Qfalse);
    bool held = eqImm(rb_hash_aref(z.p, key), Qtrue);
    rb_hash_aset(z.r, key, (held && !down) ? Qtrue : Qfalse);
    return ST_CONTINUE;
}
static int zaleCheckKey(VALUE, VALUE key, VALUE arg) {
    if (!(FIXNUM_P(key) && FIX2LONG(key) >= 0)) {
        *(bool *)arg = false;
        return ST_STOP;
    }
    return ST_CONTINUE;
}
static VALUE in_update_zale(VALUE self, int, const VALUE *, bool) {
    VALUE sing = rb_singleton_class(self);
    /* Constant lookup from `class << self` in module Input: the singleton class, Input, then the
     * singleton class's ancestors (Zale::Keyboard_Manager is included there). */
    if (rb_const_defined_at(sing, id_Keys) || rb_const_defined_at(self, id_Keys) || !rb_const_defined(sing, id_Keys) ||
        rb_const_defined_at(sing, id_AKEY) || !rb_const_defined_at(self, id_AKEY))
        return callOrig(self, S_IN_update_zale, 0, nullptr);
    VALUE keys = rb_const_get(sing, id_Keys);
    VALUE akey = rb_const_get_at(self, id_AKEY);
    ZaleKeys z{rb_ivar_get(self, iv_pressed), rb_ivar_get(self, iv_triggers), rb_ivar_get(self, iv_released),
               rb_ivar_get(self, iv_timer)};
    bool ok = plainHash(keys) && plainHash(z.p) && plainHash(z.t) && plainHash(z.r) && plainHash(z.m) &&
              slotOk(g_slots[S_HSH_each_value], rb_cHash) && slotOk(g_slots[S_HSH_aref], rb_cHash) &&
              slotOk(g_slots[S_HSH_aset], rb_cHash) && ffiKey(akey, 1);
    if (ok)
        rb_hash_foreach(keys, zaleCheckKey, (VALUE)&ok);
    if (!ok)
        return callOrig(self, S_IN_update_zale, 0, nullptr);
    rb_funcall(self, id_zale_update, 0);
    rb_hash_foreach(keys, zaleKey, (VALUE)&z);
    return keys;
}

/* ------------------------------------------------------------------ */
/* Sprite_Base / Sprite_Character / Spriteset_Map                      */

static void clearArray(VALUE a) {
    if (RB_TYPE_P(a, T_ARRAY) && rb_class_of(a) == rb_cArray && slotOk(g_slots[S_ARY_clear], rb_cArray))
        rb_ary_clear(a);
    else
        rb_funcall(a, id_clear, 0);
}
/* The class whose @@ani_checker the default Sprite_Base#update clears: Sprite_Base, as the swapped
 * method's owner (games that eval their scripts never set g_spriteBase from a section hook). */
static VALUE spriteBaseClass() {
    if (NIL_P(g_spriteBase))
        g_spriteBase = NIL_P(g_slots[S_SB_update].owner) ? rb_const_get(rb_cObject, rb_intern("Sprite_Base"))
                                                         : g_slots[S_SB_update].owner;
    return g_spriteBase;
}
static VALUE sb_animation(VALUE self, int, const VALUE *, bool) {
    return rbool(!NIL_P(IV(self, animation)));
}
static VALUE sb_update_animation(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_SB_animation)))
        return Qnil;
    return callOrig(self, S_SB_update_animation, 0, nullptr);
}
static VALUE sb_update(VALUE self, int, const VALUE *, bool fromRuby) {
    callSuper(self, S_SB_update, 0, nullptr, fromRuby);
    call0(self, S_SB_update_animation);
    VALUE k = spriteBaseClass();
    clearArray(rb_cvar_get(k, cv_ani_checker));
    VALUE b = rb_cvar_get(k, cv_ani_spr_checker);
    clearArray(b);
    return b;
}
static VALUE sc_graphic_changed(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    return rbool(nNe(IV(self, tile_id), call0(c, S_GCB_tile_id)) ||
                 nNe(IV(self, character_name), call0(c, S_GCB_character_name)) ||
                 nNe(IV(self, character_index), call0(c, S_GCB_character_index)));
}
static VALUE sc_update_bitmap(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_SC_graphic_changed)))
        return Qnil;
    VALUE c = IV(self, character);
    SETIV(self, tile_id, call0(c, S_GCB_tile_id));
    SETIV(self, character_name, call0(c, S_GCB_character_name));
    SETIV(self, character_index, call0(c, S_GCB_character_index));
    if (nGt(IV(self, tile_id), INT2FIX(0)))
        return call0(self, S_SC_set_tile_bitmap);
    return call0(self, S_SC_set_character_bitmap);
}
static VALUE setSrcRect(VALUE self, VALUE *args);
static VALUE sc_update_src_rect(VALUE self, int, const VALUE *, bool) {
    if (!nEq(IV(self, tile_id), INT2FIX(0)))
        return Qnil;
    VALUE c = IV(self, character);
    VALUE index = call0(c, S_GCB_character_index);
    VALUE pattern = nLt(call0(c, S_GCB_pattern), INT2FIX(3)) ? call0(c, S_GCB_pattern) : INT2FIX(1);
    VALUE sx = nMul(nAdd(nMul(nMod(index, INT2FIX(4)), INT2FIX(3)), pattern), IV(self, cw));
    VALUE sy = nMul(nAdd(nMul(nDiv(index, INT2FIX(4)), INT2FIX(4)),
                         nDiv(nSub(call0(c, S_GCB_direction), INT2FIX(2)), INT2FIX(2))),
                    IV(self, ch));
    VALUE args[4] = {sx, sy, IV(self, cw), IV(self, ch)};
    return setSrcRect(self, args);
}
/* self.src_rect.set(*args). Sprite#src_rect and Rect#set as the engine does them: the sprite's
 * hidden src_rect object, then Rect::set with the four Integers (the binding's "iiii" conversion). */
static VALUE setSrcRect(VALUE self, VALUE *args) {
    Slot &g = g_slots[S_SPR_src_rect], &st = g_slots[S_RECT_set];
    Sprite *sp = getPrivateDataNoRaise<Sprite>(self);
    if (sp && !sp->isDisposed() && slotOk(g, rb_class_of(self)) && g.kind == SK_ENGINE) {
        g.direct++;
        VALUE rect = rb_ivar_get(self, id_src_rect_iv);
        if (FIXNUM_P(args[0]) && FIXNUM_P(args[1]) && FIXNUM_P(args[2]) && FIXNUM_P(args[3]) &&
            !RB_SPECIAL_CONST_P(rect) && slotOk(st, rb_class_of(rect)) && st.kind == SK_ENGINE) {
            Rect *r = getPrivateDataNoRaise<Rect>(rect);
            if (r) {
                st.direct++;
                r->set(FIX2INT(args[0]), FIX2INT(args[1]), FIX2INT(args[2]), FIX2INT(args[3]));
                return rect;
            }
        }
        return callSlot(rect, S_RECT_set, 4, args);
    }
    VALUE rect = call0(self, S_SPR_src_rect);
    return callSlot(rect, S_RECT_set, 4, args);
}
/* Sprite setter from a C value; through Ruby (boxed) if the screen value was not plain. */
static inline void setFromNum(VALUE self, int slot, bool ok, const Num &n, VALUE boxed) {
    call1(self, slot, ok ? intArg(n) : boxed);
}
static VALUE sc_update_position_jp(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    Num n;
    VALUE boxed;
    bool ok = screenCall(c, true, n, boxed);
    setFromNum(self, S_SPR_set_x, ok, n, boxed);
    ok = screenCall(c, false, n, boxed);
    setFromNum(self, S_SPR_set_y, ok, n, boxed);
    VALUE z = call0(c, S_GCB_screen_z);
    call1(self, S_SPR_set_z, z);
    return z;
}
/* move_animation(screen_x - x, screen_y - y): the default move_animation does nothing without
 * an animation, so the differences only become Ruby values when they are used. Returns true
 * when only default code ran (no animation, default screen_x/screen_y), with the two screen
 * values in sx/sy: then nothing changed and update_position may use them again. */
static bool moveAnimationBy(VALUE self, VALUE c, Num &sx, Num &sy) {
    Num x, y;
    VALUE bx, by;
    bool px, py;
    bool okx = screenCall(c, true, sx, bx, &px);
    VALUE vx = call0(self, S_SPR_x);
    bool oky = screenCall(c, false, sy, by, &py);
    VALUE vy = call0(self, S_SPR_y);
    Slot &m = g_slots[S_SC_move_animation];
    if (slotOk(m, rb_class_of(self)) && m.kind == SK_NATIVE && !RTEST(IV(self, animation))) {
        m.direct++;
        return okx && oky && px && py && slotOk(g_slots[S_SPR_x], rb_class_of(self)) &&
               slotOk(g_slots[S_SPR_y], rb_class_of(self));
    }
    VALUE dx = (okx && toNum(vx, x)) ? fromNum(subN(sx, x)) : nSub(okx ? fromNum(sx) : bx, vx);
    VALUE dy = (oky && toNum(vy, y)) ? fromNum(subN(sy, y)) : nSub(oky ? fromNum(sy) : by, vy);
    call2(self, S_SC_move_animation, dx, dy);
    return false;
}
/* The Japanese default body with screen_x/screen_y already worked out. */
static VALUE positionWith(VALUE self, VALUE c, const Num &sx, const Num &sy) {
    call1(self, S_SPR_set_x, intArg(sx));
    call1(self, S_SPR_set_y, intArg(sy));
    VALUE z = call0(c, S_GCB_screen_z);
    call1(self, S_SPR_set_z, z);
    return z;
}
static VALUE sc_update_position_en(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    Num sx, sy;
    if (moveAnimationBy(self, c, sx, sy))
        return positionWith(self, c, sx, sy);
    return sc_update_position_jp(self, 0, nullptr, false);
}
/* Enterbrain's VXAce_SP1 patch: aliases the default (Japanese) update_position as
 * vxace_sp1_update_position and wraps it with move_animation. */
static VALUE sc_update_position_sp1(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    Num sx, sy;
    bool same = moveAnimationBy(self, c, sx, sy);
    Slot &h = g_slots[S_SC_sp1_orig];
    if (same && slotOk(h, rb_class_of(self)) && h.kind == SK_NATIVE) {
        h.direct++;
        return positionWith(self, c, sx, sy);
    }
    return call0(self, S_SC_sp1_orig);
}
static VALUE sc_move_animation(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 2, 2);
    if (!RTEST(IV(self, animation)))
        return Qnil;
    return callOrig(self, S_SC_move_animation, argc, argv);
}
static VALUE sc_update_other(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    call1(self, S_SPR_set_opacity, call0(c, S_GCB_opacity));
    call1(self, S_SPR_set_blend_type, call0(c, S_GCB_blend_type));
    call1(self, S_SPR_set_bush_depth, call0(c, S_GCB_bush_depth));
    VALUE v = rbool(!RTEST(call0(c, S_GCB_transparent)));
    call1(self, S_SPR_set_visible, v);
    return v;
}
static VALUE sc_update_balloon(VALUE self, int, const VALUE *, bool) {
    if (!nGt(IV(self, balloon_duration), INT2FIX(0)))
        return Qnil;
    return callOrig(self, S_SC_update_balloon, 0, nullptr);
}
static VALUE sc_setup_new_effect(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    if (!RTEST(call0(self, S_SB_animation)) && nGt(call0(c, S_GCB_animation_id), INT2FIX(0))) {
        VALUE anim = rb_funcall(rb_gvar_get(gv_data_animations), id_aref, 1, call0(c, S_GCB_animation_id));
        call1(self, S_SC_start_animation, anim);
    }
    if (!RTEST(IV(self, balloon_sprite)) && nGt(call0(c, S_GCB_balloon_id), INT2FIX(0))) {
        SETIV(self, balloon_id, call0(c, S_GCB_balloon_id));
        return call0(self, S_SC_start_balloon);
    }
    return Qnil;
}
static VALUE sc_update(VALUE self, int, const VALUE *, bool fromRuby) {
    callSuper(self, S_SC_update, 0, nullptr, fromRuby);
    call0(self, S_SC_update_bitmap);
    call0(self, S_SC_update_src_rect);
    call0(self, S_SC_update_position);
    call0(self, S_SC_update_other);
    call0(self, S_SC_update_balloon);
    return call0(self, S_SC_setup_new_effect);
}
/* ---- LonaRPG's Sprite_Character (44_Sprite_Character.rb) and Sprite_Base#update (43_Sprite_Base.rb) ----
 * Sprite_Base#update (Teravisor: no super, the sprites use no flash or wave):
 *   update_animation; @@ani_checker.clear; @@ani_spr_checker.clear */
static VALUE sb_update_lona(VALUE self, int, const VALUE *, bool) {
    call0(self, S_SB_update_animation);
    VALUE k = spriteBaseClass();
    clearArray(rb_cvar_get(k, cv_ani_checker));
    VALUE b = rb_cvar_get(k, cv_ani_spr_checker);
    clearArray(b);
    return b;
}
/* update_bitmap:
 *   if graphic_changed? (the default body) end
 *   @character.chs_need_update=false */
static VALUE sc_update_bitmap_lona(VALUE self, int, const VALUE *, bool) {
    if (RTEST(call0(self, S_SC_graphic_changed))) {
        VALUE c = IV(self, character);
        SETIV(self, tile_id, call0(c, S_GCB_tile_id));
        SETIV(self, character_name, call0(c, S_GCB_character_name));
        SETIV(self, character_index, call0(c, S_GCB_character_index));
        if (nGt(IV(self, tile_id), INT2FIX(0)))
            call0(self, S_SC_set_tile_bitmap);
        else
            call0(self, S_SC_set_character_bitmap);
    }
    rb_funcall(IV(self, character), id_chs_need_update_set, 1, Qfalse);
    return Qfalse;
}
/* update_src_rect:
 *   if @character.animation: (frame cells) -> the script's own body
 *   elsif @tile_id == 0: the default sx/sy; @character.char_block_height=@ch; ...width=@cw;
 *     self.src_rect.set(sx, sy, @cw, @ch) */
static VALUE sc_update_src_rect_lona(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    if (RTEST(call0(c, S_GCB_animation)))
        return callOrig(self, S_SC_update_src_rect, 0, nullptr);
    if (!nEq(IV(self, tile_id), INT2FIX(0)))
        return Qnil;
    VALUE index = call0(c, S_GCB_character_index);
    VALUE pattern = nLt(call0(c, S_GCB_pattern), INT2FIX(3)) ? call0(c, S_GCB_pattern) : INT2FIX(1);
    VALUE sx = nMul(nAdd(nMul(nMod(index, INT2FIX(4)), INT2FIX(3)), pattern), IV(self, cw));
    VALUE sy = nMul(nAdd(nMul(nDiv(index, INT2FIX(4)), INT2FIX(4)),
                         nDiv(nSub(call0(c, S_GCB_direction), INT2FIX(2)), INT2FIX(2))),
                    IV(self, ch));
    call1(c, S_CHS_set_char_block_height, IV(self, ch));
    call1(c, S_CHS_set_char_block_width, IV(self, cw));
    VALUE args[4] = {sx, sy, IV(self, cw), IV(self, ch)};
    return setSrcRect(self, args);
}
/* update_position:
 *   self.x = @sx; self.y = @sy; self.z = @character.screen_z
 *   if @character.animation: self.x += frame_data[3] || 0; self.y += frame_data[4] || 0 */
static VALUE sc_update_position_lona(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    call1(self, S_SPR_set_x, IV(self, sx));
    call1(self, S_SPR_set_y, IV(self, sy));
    call1(self, S_SPR_set_z, call0(c, S_GCB_screen_z));
    VALUE anim = call0(IV(self, character), S_GCB_animation);
    if (!RTEST(anim))
        return Qnil;
    VALUE x = call0(self, S_SPR_x);
    VALUE dx = rb_funcall(rb_funcall(anim, id_frame_data, 0), id_aref, 1, INT2FIX(3));
    call1(self, S_SPR_set_x, nAdd(x, RTEST(dx) ? dx : INT2FIX(0)));
    VALUE y = call0(self, S_SPR_y);
    anim = call0(IV(self, character), S_GCB_animation);
    VALUE dy = rb_funcall(rb_funcall(anim, id_frame_data, 0), id_aref, 1, INT2FIX(4));
    VALUE ny = nAdd(y, RTEST(dy) ? dy : INT2FIX(0));
    call1(self, S_SPR_set_y, ny);
    return ny;
}
/* update_other_ex (with MOG Character Effects' attributes):
 *   self.zoom_x = @character.zoom_x; zoom_y; mirror; angle */
static VALUE sc_update_other_ex_lona(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    call1(self, S_SPR_set_zoom_x, call0(c, S_GCB_zoom_x));
    c = IV(self, character);
    call1(self, S_SPR_set_zoom_y, call0(c, S_GCB_zoom_y));
    c = IV(self, character);
    call1(self, S_SPR_set_mirror, call0(c, S_GCB_mirror));
    c = IV(self, character);
    VALUE a = call0(c, S_GCB_angle);
    call1(self, S_SPR_set_angle, a);
    return a;
}
/* update_other: the default four lines, then update_other_ex */
static VALUE sc_update_other_lona(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    call1(self, S_SPR_set_opacity, call0(c, S_GCB_opacity));
    call1(self, S_SPR_set_blend_type, call0(c, S_GCB_blend_type));
    call1(self, S_SPR_set_bush_depth, call0(c, S_GCB_bush_depth));
    call1(self, S_SPR_set_visible, rbool(!RTEST(call0(c, S_GCB_transparent))));
    return call0(self, S_SC_update_other_ex);
}
/* update_balloon: return if @balloon_age < 0 || @character.nil?  (then the script's body) */
static VALUE sc_update_balloon_lona(VALUE self, int, const VALUE *, bool) {
    if (nLt(IV(self, balloon_age), INT2FIX(0)) || NIL_P(IV(self, character)))
        return Qnil;
    return callOrig(self, S_SC_update_balloon, 0, nullptr);
}
/* setup_new_effect: if !@balloon_sprite && @character.balloon_id > 0 (then the script's body) */
static VALUE sc_setup_new_effect_lona(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, balloon_sprite)) || !nGt(call0(IV(self, character), S_GCB_balloon_id), INT2FIX(0)))
        return Qnil;
    return callOrig(self, S_SC_setup_new_effect, 0, nullptr);
}
/* update:
 *   return if @character.nil?
 *   @sx = @character.screen_x; @sy = @character.screen_y
 *   if !need_update?: self.visible = false; return
 *   super; update_bitmap; update_src_rect; update_position; update_other; update_balloon;
 *   update_tone; setup_new_effect */
static VALUE sc_update_lona(VALUE self, int, const VALUE *, bool fromRuby) {
    VALUE c = IV(self, character);
    if (NIL_P(c))
        return Qnil;
    SETIV(self, sx, call0(c, S_GCB_screen_x));
    SETIV(self, sy, call0(IV(self, character), S_GCB_screen_y));
    if (!RTEST(call0(self, S_SC_need_update))) {
        call1(self, S_SPR_set_visible, Qfalse);
        return Qnil;
    }
    callSuper(self, S_SC_update, 0, nullptr, fromRuby);
    call0(self, S_SC_update_bitmap);
    call0(self, S_SC_update_src_rect);
    call0(self, S_SC_update_position);
    call0(self, S_SC_update_other);
    call0(self, S_SC_update_balloon);
    call0(self, S_SC_update_tone);
    return call0(self, S_SC_setup_new_effect);
}
/* Off-screen character sprites (option offscreen_skip, set by vxace_map_speedups.rb when the game
 * uses the default Sprite_Character#update). A sprite is left as it is while both where it was last
 * drawn and where its character is now lie more than a whole screen beyond the screen's edges, and it
 * has no animation or balloon running or waiting: it draws nothing there. Big maps keep most of their
 * events far away (A New Game's field: 116 sprites, 8 on screen). */
static bool g_offscreenSkip = false;
static bool g_parkGuardAura = false;
static bool g_parkGuardMintoLight = false;
static VALUE g_spriteCharacterClass = Qnil;
static VALUE g_gamePlayerClass = Qnil;
static inline bool emptyAryFast(VALUE v) {
    return RB_TYPE_P(v, T_ARRAY) && rb_class_of(v) == rb_cArray && RARRAY_LEN(v) == 0;
}
static inline bool plainHashFast(VALUE v) {
    return RB_TYPE_P(v, T_HASH) && rb_class_of(v) == rb_cHash;
}
struct SingleHashEq {
    VALUE key, val;
    bool ok;
};
static int singleHashEqCb(VALUE k, VALUE v, VALUE arg) {
    SingleHashEq *s = (SingleHashEq *)arg;
    s->ok = (k == s->key && v == s->val);
    return ST_STOP;
}
/* Check h[key] == val without invoking Kernel#hash in the common 1-entry {self => @page} case. */
static inline bool hashHasExactPair(VALUE h, VALUE key, VALUE val) {
    if (!plainHashFast(h))
        return false;
    if (RHASH_SIZE(h) == 1 && slotOk(g_slots[S_HSH_aref], rb_cHash)) {
        SingleHashEq s{key, val, false};
        rb_hash_foreach(h, singleHashEqCb, (VALUE)&s);
        return s.ok;
    }
    return rb_hash_aref(h, key) == val;
}
static bool farOut(VALUE vx, VALUE vy, double w, double h) {
    if (!(FIXNUM_P(vx) || RB_FLOAT_TYPE_P(vx)) || !(FIXNUM_P(vy) || RB_FLOAT_TYPE_P(vy)))
        return false;
    double x = NUM2DBL(vx), y = NUM2DBL(vy);
    return x < -w || x > 2 * w || y < -h || y > 2 * h;
}
/* Hudell's Character Effects (option park_guard_hudell): its update_other moves the character
 * when the character's origin changed and plays then clears a flash. A sprite is parked only while
 * neither is pending, so skipping its update changes nothing. */
static bool g_parkGuardHudell = false;
/* Option hudell_direct (an Array of classes): for exactly these classes the three readers resolve to
 * Hudell's own text, which returns the instance variable (0 for nil). */
static bool g_hudellDirect = false;
static VALUE g_hudellClasses = Qnil;
static bool hudellDirectClass(VALUE k) {
    for (long i = 0; i < RARRAY_LEN(g_hudellClasses); ++i)
        if (RARRAY_AREF(g_hudellClasses, i) == k)
            return true;
    return false;
}
static bool hudellParkable(VALUE spr, VALUE c) {
    static ID ivx = rb_intern("@origin_x"), ivy = rb_intern("@origin_y"), ox = rb_intern("origin_x"),
              oy = rb_intern("origin_y"), fd = rb_intern("flash_duration");
    VALUE sx = rb_ivar_get(spr, ivx), sy = rb_ivar_get(spr, ivy);
    if (NIL_P(sx)) sx = INT2FIX(0);
    if (NIL_P(sy)) sy = INT2FIX(0);
    VALUE cx, cy, f;
    if (g_hudellDirect && hudellDirectClass(rb_class_of(c))) {
        /* origin_x / origin_y / flash_duration are the script's own readers (nil reads as 0) */
        static ID iox = rb_intern("@origin_x"), ioy = rb_intern("@origin_y"), ifd = rb_intern("@flash_duration");
        cx = rb_ivar_get(c, iox); cy = rb_ivar_get(c, ioy); f = rb_ivar_get(c, ifd);
        if (NIL_P(cx)) cx = INT2FIX(0);
        if (NIL_P(cy)) cy = INT2FIX(0);
        if (NIL_P(f)) f = INT2FIX(0);
    } else {
        cx = rb_funcall(c, ox, 0); cy = rb_funcall(c, oy, 0); f = rb_funcall(c, fd, 0);
    }
    return FIXNUM_P(sx) && sx == cx && FIXNUM_P(sy) && sy == cy && FIXNUM_P(f) && FIX2LONG(f) <= 0;
}
static bool positive(VALUE v) {
    return FIXNUM_P(v) ? FIX2LONG(v) > 0 : (RB_FLOAT_TYPE_P(v) && NUM2DBL(v) > 0);
}
/* c.screen_y is the default native and everything it calls only reads state. */
static bool nativeOk(int id, VALUE klass) {
    Slot &s = g_slots[id];
    return slotOk(s, klass) && s.kind == SK_NATIVE;
}
static bool screenYPure(VALUE c) {
    VALUE k = rb_class_of(c), gm = gameMap(), mk = rb_class_of(gm);
    VALUE map = IV(gm, map);
    return nativeOk(S_GCB_screen_y, k) && g_slots[S_GCB_screen_y].native == gcb_screen_y &&
           nativeOk(S_GCB_shift_y, k) && nativeOk(S_GCB_jump_height, k) && nativeOk(S_GCB_object_character, k) &&
           adjustPure(false) &&
           nativeOk(S_GM_loop_vertical, mk) && nativeOk(S_GM_height, mk) && nativeOk(S_GM_screen_tile_y, mk) &&
           !RB_SPECIAL_CONST_P(map) && slotOk(g_slots[S_MAP_scroll_type], rb_class_of(map)) &&
           slotOk(g_slots[S_MAP_height], rb_class_of(map)) && slotOk(g_slots[S_GFX_height], rb_class_of(g_graphics));
}
/* The anchor test below (x, y more than a screen out) only proves a sprite draws nothing there when
 * its picture reaches at most one screen from that anchor point. Whole-map images shown as event
 * graphics (A New Game's "@am08" overlay at tile 0,0: 2560x1920) have their anchor far out while
 * they cover the screen; parking froze them in place on screen, so they moved with the camera. */
static bool drawnWithinScreen(VALUE spr, double w, double h) {
    Sprite *sp = getPrivateDataNoRaise<Sprite>(spr);
    if (!sp || sp->isDisposed() || sp->getWaveAmp() != 0 || std::fmod(sp->getAngle(), 360.0f) != 0)
        return false;
    const Rect &r = sp->getSrcRect();
    double zx = std::fabs(sp->getZoomX()), zy = std::fabs(sp->getZoomY());
    double ox = sp->getOX(), oy = sp->getOY();
    double sw = r.width, sh = r.height;
    if (sw < 0 || sh < 0)
        return false;
    return ox * zx <= w && (sw - ox) * zx <= w && -ox * zx <= w &&
           oy * zy <= h && (sh - oy) * zy <= h && -oy * zy <= h;
}
static inline bool sameGraphic(VALUE spr, VALUE c) {
    VALUE sn = IV(spr, character_name), cn = IV(c, character_name);
    if (!RB_TYPE_P(sn, T_STRING) || !RB_TYPE_P(cn, T_STRING) || !rb_str_equal(sn, cn))
        return false;
    return IV(spr, tile_id) == IV(c, tile_id) && IV(spr, character_index) == IV(c, character_index);
}
static bool parkedOffscreen(VALUE spr, double w, double h) {
    if (rb_obj_class(spr) != g_spriteCharacterClass)
        return false;
    VALUE c = IV(spr, character);
    if (NIL_P(c) || RTEST(IV(spr, animation)) || RTEST(IV(spr, balloon_sprite)) ||
        positive(IV(spr, balloon_duration)))
        return false;
    /* A new graphic may be larger: update once, then the size check sees it. */
    if (!sameGraphic(spr, c) || !drawnWithinScreen(spr, w, h))
        return false;
    if (positive(call0(c, S_GCB_animation_id)) || positive(call0(c, S_GCB_balloon_id)))
        return false;
    if (!farOut(call0(spr, S_SPR_x), call0(spr, S_SPR_y), w, h))
        return false;
    /* Far out sideways already decides it; screen_y need not run when it only reads state.
     * Use screenCall so Float coordinates on the Vita never allocate Ruby Float objects. */
    Num sxN, syN;
    VALUE sxB, syB;
    if (!screenCall(c, true, sxN, sxB))
        return false;
    double cx = dv(sxN);
    bool sideways = screenYPure(c) && (cx < -w || cx > 2 * w);
    if (!sideways) {
        if (!screenCall(c, false, syN, syB))
            return false;
        double cy = dv(syN);
        if (!(cx < -w || cx > 2 * w || cy < -h || cy > 2 * h))
            return false;
    }
    /* Multilayer junction sprites, Random Add Animation, MOG Damage Popup: never park while active. */
    if (RTEST(IV(spr, sprites_cash)))
        return false;
    VALUE ra = IV(spr, random_add_animations);
    if (RTEST(ra) && !emptyAryFast(ra))
        return false;
    VALUE ds = IV(spr, damage_sprites);
    if (RTEST(ds) && !emptyAryFast(ds))
        return false;
    VALUE cd = IV(c, damage);
    if (RTEST(cd) && !emptyAryFast(cd))
        return false;
    if (RTEST(IV(c, battler)))
        return false;
    if (g_parkGuardAura) {
        if (!emptyAryFast(IV(spr, star_aura_effect_keys)) ||
            !emptyAryFast(IV(spr, star_aura_effect_sprites)) ||
            RTEST(IV(spr, star_aura_effect_update)) ||
            RTEST(IV(c, star_aura_effect_update)))
            return false;
        VALUE aed = IV(c, star_aura_effects_data);
        if (RTEST(aed) && !emptyAryFast(aed))
            return false;
    }
    if (g_parkGuardMintoLight) {
        if (RTEST(IV(spr, light_sprite)) || IV(c, light_visible) != Qfalse)
            return false;
        if (NIL_P(g_gamePlayerClass) || rb_obj_is_kind_of(c, g_gamePlayerClass))
            return false;
        VALUE lpl = IV(c, last_page_light);
        if (!hashHasExactPair(lpl, c, IV(c, page)))
            return false;
    }
    return !g_parkGuardHudell || hudellParkable(spr, c);
}
/* Unchanged character sprites (option steady_skip, set by vxace_map_speedups.rb HardRPGSteadySprites
 * when every method a Sprite_Character update runs is the default or a known script's). Such an
 * update reads only: the sprite's own instance variables and engine state, a fixed list of its
 * character's instance variables, the map's scroll position and tiles, and the screen size. When an
 * update left all of those exactly as they were before it (it changed nothing), and none has changed
 * since, the next update would change nothing too: it is skipped. Animations, balloons and the Tall
 * Sprite Fix's upper copy in use keep a sprite updating. A skipped sprite still runs the engine's
 * Sprite#update (flash, wave phase) and clears the animation checkers, as the chain's super calls do. */
static bool g_steadySkip = false;
static uint32_t g_steadyEpoch = 0;
static bool g_steadyOk = false;
static std::vector<ID> g_steadyCharIvars;
static VALUE g_steadyCharClasses = Qnil; /* Array of the exact classes a character may be */
static VALUE g_spriteClass = Qnil;
static ID id_steady_ok, iv_upper_area_sprite, iv_set_upper_area_sprite; /* iv_tileset_id, gv_data_tilesets: above */
struct SteadySnap {
    VALUE chr;
    std::vector<uint32_t> w;
};
/* Sprites that keep changing are checked less often (only costs time: such a sprite is updated). */
struct SteadyWait {
    uint32_t until, step;
};
static std::unordered_map<VALUE, SteadyWait> g_steadyWait;
static uint32_t g_steadyFrame = 0;
static bool g_steadyGlobalSame = false;
static std::unordered_map<VALUE, SteadySnap> g_steady;
static VALUE g_steadyList = Qnil;
static std::vector<uint32_t> g_steadyGlobal;
static void snapPush(std::vector<uint32_t> &w, VALUE v) {
    if (RB_SPECIAL_CONST_P(v)) {
        w.push_back((uint32_t)v);
    } else if (RB_FLOAT_TYPE_P(v)) {
        double d = RFLOAT_VALUE(v);
        uint32_t b[2];
        memcpy(b, &d, sizeof b);
        w.push_back(0xF10A7u);
        w.push_back(b[0]);
        w.push_back(b[1]);
    } else if (RB_TYPE_P(v, T_STRING)) {
        w.push_back((uint32_t)v);
        w.push_back((uint32_t)RSTRING_LEN(v));
        w.push_back((uint32_t)rb_str_hash(v));
    } else {
        w.push_back((uint32_t)v);
    }
}
static int snapIvar(ID key, VALUE val, st_data_t arg) {
    std::vector<uint32_t> &w = *(std::vector<uint32_t> *)arg;
    w.push_back((uint32_t)key);
    snapPush(w, val);
    return ST_CONTINUE;
}
static void steadyGlobals(VALUE gw, VALUE gh) {
    static std::vector<uint32_t> last;
    std::vector<uint32_t> &w = g_steadyGlobal;
    last.swap(w);
    w.clear();
    g_steadyFrame++;
    VALUE gm = gameMap();
    snapPush(w, gw);
    snapPush(w, gh);
    snapPush(w, gm);
    snapPush(w, rb_ivar_get(gm, iv_display_x));
    snapPush(w, rb_ivar_get(gm, iv_display_y));
    snapPush(w, rb_ivar_get(gm, iv_map));
    snapPush(w, rb_ivar_get(gm, iv_tileset_id));
    snapPush(w, rb_gvar_get(gv_data_tilesets));
    /* While the map scrolls every sprite moves: nothing can be skipped, so nothing is compared. */
    g_steadyGlobalSame = w == last;
}
/* The words an update of spr reads, or false when spr may not be skipped at all. */
static uint32_t g_steadyWhy[6];
static bool steadySnap(VALUE spr, VALUE c, std::vector<uint32_t> &w) {
    w.clear();
    if (rb_class_of(spr) != g_spriteCharacterClass || NIL_P(c) || RB_SPECIAL_CONST_P(c))
        return g_steadyWhy[0]++, false;
    VALUE ck = rb_class_of(c);
    bool known = false;
    for (long i = 0; i < RARRAY_LEN(g_steadyCharClasses); ++i)
        known = known || RARRAY_AREF(g_steadyCharClasses, i) == ck;
    if (!known)
        return g_steadyWhy[1]++, false;
    if (RTEST(IV(spr, animation)) || RTEST(IV(spr, balloon_sprite)) || positive(IV(spr, balloon_duration)))
        return g_steadyWhy[2]++, false;
    /* The Tall Sprite Fix's upper copy: while it is not in use an update only hides it. */
    VALUE upper = rb_ivar_get(spr, iv_upper_area_sprite);
    Sprite *up = nullptr;
    if (RTEST(rb_ivar_get(spr, iv_set_upper_area_sprite)) ||
        (RTEST(upper) && (rb_class_of(upper) != g_spriteClass || !(up = getPrivateDataNoRaise<Sprite>(upper)) ||
                          up->isDisposed())))
        return g_steadyWhy[3]++, false;
    Sprite *sp = getPrivateDataNoRaise<Sprite>(spr);
    /* The engine's own Sprite#update (flash and wave) still runs for a skipped sprite. */
    if (!sp || sp->isDisposed())
        return g_steadyWhy[4]++, false;
    w.insert(w.end(), g_steadyGlobal.begin(), g_steadyGlobal.end());
    w.push_back(up ? (uint32_t)up->getVisible() : 2u);
    rb_ivar_foreach(spr, snapIvar, (st_data_t)&w);
    const Rect &r = sp->getSrcRect();
    float zx = sp->getZoomX(), zy = sp->getZoomY(), an = sp->getAngle();
    uint32_t f[3];
    memcpy(&f[0], &zx, 4);
    memcpy(&f[1], &zy, 4);
    memcpy(&f[2], &an, 4);
    uint32_t e[] = {(uint32_t)(uintptr_t)sp->getBitmap(), (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width,
                    (uint32_t)r.height, (uint32_t)sp->getX(), (uint32_t)sp->getY(), (uint32_t)sp->getZ(),
                    (uint32_t)sp->getOX(), (uint32_t)sp->getOY(), (uint32_t)sp->getOpacity(),
                    (uint32_t)sp->getBlendType(), (uint32_t)sp->getBushDepth(), (uint32_t)sp->getVisible(),
                    f[0], f[1], f[2]};
    w.insert(w.end(), e, e + sizeof e / sizeof *e);
    for (ID id : g_steadyCharIvars)
        snapPush(w, rb_ivar_get(c, id));
    return true;
}
static bool steadyOn() {
    if (!g_steadySkip)
        return false;
    if (g_steadyEpoch != g_epoch) {
        /* Something was (re)defined: the Ruby side checks its methods are still the ones it found. */
        g_steadyOk = RTEST(rb_funcall(rb_path2class("HardRPGSteadySprites"), id_steady_ok, 0));
        g_steadyEpoch = g_epoch;
        if (!g_steadyOk)
            g_steady.clear();
    }
    return g_steadyOk;
}
static uint32_t g_steadySkipped = 0, g_steadyUpdated = 0, g_steadyFirstDiff = 0;
/* Update one sprite of the list, or skip it when it is steady. */
static void steadyUpdate(VALUE spr) {
    static std::vector<uint32_t> pre, post;
    VALUE c = IV(spr, character);
    if (!g_steadyGlobalSame) {
        g_steady.erase(spr);
        g_steadyUpdated++;
        call0(spr, S_SC_update);
        return;
    }
    auto wait = g_steadyWait.find(spr);
    if (wait != g_steadyWait.end() && (int32_t)(g_steadyFrame - wait->second.until) < 0) {
        g_steadyUpdated++;
        call0(spr, S_SC_update);
        return;
    }
    bool can = steadySnap(spr, c, pre);
    if (can) {
        auto it = g_steady.find(spr);
        if (it != g_steady.end() && it->second.chr == c && it->second.w == pre) {
            g_steadySkipped++;
            getPrivateDataNoRaise<Sprite>(spr)->update();
            clearArray(rb_cvar_get(spriteBaseClass(), cv_ani_checker));
            clearArray(rb_cvar_get(spriteBaseClass(), cv_ani_spr_checker));
            return;
        }
    }
    g_steadyUpdated++;
    call0(spr, S_SC_update);
    if (can && steadySnap(spr, IV(spr, character), post) && post == pre) {
        g_steady[spr] = SteadySnap{c, post};
        g_steadyWait.erase(spr);
    } else {
        SteadyWait &sw = g_steadyWait[spr];
        sw.step = sw.step ? (sw.step < 8 ? sw.step * 2 : 8) : 1;
        sw.until = g_steadyFrame + sw.step;
        if (can && post.size() == pre.size()) {
            /* which word changed (harness diagnostics) */
            for (size_t i = 0; i < pre.size(); ++i)
                if (pre[i] != post[i]) { g_steadyFirstDiff = (uint32_t)i; break; }
        }
        g_steadyWhy[5] += can;
        g_steady.erase(spr);
    }
}
static VALUE nev_steady_stats(VALUE) {
    VALUE why = rb_ary_new();
    for (uint32_t &n : g_steadyWhy) {
        rb_ary_push(why, UINT2NUM(n));
        n = 0;
    }
    rb_ary_push(why, UINT2NUM(g_steadyFirstDiff));
    VALUE a = rb_ary_new_from_args(4, UINT2NUM(g_steadySkipped), UINT2NUM(g_steadyUpdated), UINT2NUM(g_steady.size()), why);
    g_steadySkipped = g_steadyUpdated = 0;
    return a;
}
/* HardRPGNative.steady_debug(sprite): [label, words] of what a skip compares (harness diagnostics). */
static VALUE wordsAry(const std::vector<uint32_t> &w) {
    VALUE a = rb_ary_new();
    for (uint32_t x : w) rb_ary_push(a, UINT2NUM(x));
    return a;
}
static int debugIvar(ID key, VALUE val, st_data_t arg) {
    std::vector<uint32_t> w;
    snapPush(w, val);
    rb_ary_push((VALUE)arg, rb_assoc_new(rb_id2str(key), wordsAry(w)));
    return ST_CONTINUE;
}
static VALUE nev_steady_debug(VALUE, VALUE spr) {
    VALUE out = rb_ary_new();
    std::vector<uint32_t> all;
    VALUE c = IV(spr, character);
    rb_ary_push(out, rb_assoc_new(rb_str_new_cstr("ok"), steadySnap(spr, c, all) ? Qtrue : Qfalse));
    rb_ary_push(out, rb_assoc_new(rb_str_new_cstr("global"), wordsAry(g_steadyGlobal)));
    rb_ivar_foreach(spr, debugIvar, (st_data_t)out);
    VALUE cv = rb_ary_new();
    for (ID id : g_steadyCharIvars) {
        std::vector<uint32_t> w;
        snapPush(w, rb_ivar_get(c, id));
        rb_ary_push(cv, rb_assoc_new(rb_id2str(id), wordsAry(w)));
    }
    rb_ary_push(out, rb_assoc_new(rb_str_new_cstr("char"), cv));
    rb_ary_push(out, rb_assoc_new(rb_str_new_cstr("all"), wordsAry(all)));
    return out;
}
/* The sprites now taken as steady (for the harness's check). */
static VALUE nev_steady_sprites(VALUE) {
    VALUE a = rb_ary_new();
    for (auto &kv : g_steady)
        rb_ary_push(a, kv.first);
    return a;
}
/* HardRPGNative.steady_setup([character classes], [character ivar names]) */
static VALUE nev_steady_setup(VALUE, VALUE classes, VALUE ivars) {
    Check_Type(classes, T_ARRAY);
    Check_Type(ivars, T_ARRAY);
    g_steadyCharClasses = rb_ary_dup(classes);
    g_spriteClass = rb_path2class("Sprite");
    g_steadyCharIvars.clear();
    g_steadyWait.clear();
    for (long i = 0; i < RARRAY_LEN(ivars); ++i)
        g_steadyCharIvars.push_back(rb_intern_str(rb_String(RARRAY_AREF(ivars, i))));
    g_steady.clear();
    g_steadyEpoch = 0;
    return Qtrue;
}

/* Galv's shadow sprites (option shadow_park, with offscreen_skip): a shadow whose last drawn place and
 * whose character both lie more than a screen beyond the edges draws nothing; its update is skipped as a
 * parked character sprite's is. The engine's Sprite#update (flash, wave phase) and Sprite_Base's
 * animation checker clears still run. Called by HardRPGNative::SpriteScripts::GalvShadowPark#update. */
extern bool (*hardrpgShadowParkHook)(VALUE);
static VALUE g_shadowClass = Qnil;
static bool parkShadow(VALUE spr) {
    if (!g_offscreenSkip || NIL_P(g_shadowClass) || rb_class_of(spr) != g_shadowClass)
        return false;
    VALUE c = IV(spr, character);
    if (NIL_P(c) || RTEST(IV(spr, animation)))
        return false;
    VALUE gw = gfxWidth(), gh = gfxHeight();
    if (!FIXNUM_P(gw) || !FIXNUM_P(gh))
        return false;
    double w = FIX2LONG(gw), h = FIX2LONG(gh);
    if (!farOut(call0(spr, S_SPR_x), call0(spr, S_SPR_y), w, h) ||
        !farOut(call0(c, S_GCB_screen_x), call0(c, S_GCB_screen_y), w, h))
        return false;
    Sprite *sp = getPrivateDataNoRaise<Sprite>(spr);
    if (!sp || sp->isDisposed())
        return false;
    sp->update();
    clearArray(rb_cvar_get(spriteBaseClass(), cv_ani_checker));
    clearArray(rb_cvar_get(spriteBaseClass(), cv_ani_spr_checker));
    return true;
}
static VALUE sm_update_characters(VALUE self, int, const VALUE *, bool) {
    if (nNe(IV(self, map_id), rb_funcall(gameMap(), rb_intern("map_id"), 0)))
        call0(self, S_SM_refresh_characters);
    VALUE list = IV(self, character_sprites);
    if (RB_TYPE_P(list, T_ARRAY) && rb_class_of(list) == rb_cArray) {
        bool skip = g_offscreenSkip && !NIL_P(g_spriteCharacterClass);
        double w = 0, h = 0;
        if (skip) {
            VALUE gw = gfxWidth(), gh = gfxHeight();
            skip = FIXNUM_P(gw) && FIXNUM_P(gh);
            if (skip) { w = FIX2LONG(gw); h = FIX2LONG(gh); }
        }
        bool steady = skip && steadyOn();
        if (steady) {
            if (list != g_steadyList) {
                g_steady.clear();
                g_steadyWait.clear();
                g_steadyList = list;
            }
            steadyGlobals(INT2FIX((long)w), INT2FIX((long)h));
        }
        for (long i = 0; i < RARRAY_LEN(list); ++i) {
            VALUE spr = RARRAY_AREF(list, i);
            if (skip && parkedOffscreen(spr, w, h))
                continue;
            if (steady)
                steadyUpdate(spr);
            else
                call0(spr, S_SC_update);
        }
        return list;
    }
    return callOrig(self, S_SM_update_characters, 0, nullptr);
}

/* Galv's Region Effects wrappers:
 *   Game_Map#update_events:       @r_events.each_value {|event| event.update }
 *                                 galv_region_effects_gm_update_events
 *   Spriteset_Map#update_characters: galv_region_effect_sm_sb_update_characters
 *                                 @region_sprites.each { |sprite| sprite.update }    */
static VALUE updateEventBlock(RB_BLOCK_CALL_FUNC_ARGLIST(ev, arg)) {
    (void)arg;
    return call0(ev, S_GE_update);
}
static VALUE updateSpriteBlock(RB_BLOCK_CALL_FUNC_ARGLIST(spr, arg)) {
    (void)arg;
    return call0(spr, S_SC_update);
}
static VALUE gm_update_events_galv(VALUE self, int, const VALUE *, bool) {
    VALUE r = IV(self, r_events);
    if (plainHash(r) && slotOk(g_slots[S_HSH_each_value], rb_cHash))
        rb_hash_foreach(r, updateEachEvent, Qnil);
    else
        rb_block_call(r, id_each_value, 0, nullptr, updateEventBlock, Qnil);
    return call0(self, S_H_GM_ue_galv);
}
static VALUE sm_update_characters_galv(VALUE self, int, const VALUE *, bool) {
    call0(self, S_H_SM_uc_galv);
    VALUE list = IV(self, region_sprites);
    if (plainArray(list) && slotOk(g_slots[S_ARY_each], rb_cArray)) {
        for (long i = 0; i < RARRAY_LEN(list); ++i)
            call0(RARRAY_AREF(list, i), S_SC_update);
        return list;
    }
    return rb_block_call(list, id_each, 0, nullptr, updateSpriteBlock, Qnil);
}


/* ------------------------------------------------------------------ */
/* Popular scripts                                                     */
/*                                                                     */
/* Each native below matches one exact script text (see STOCK in       */
/* launcher/native_events.rb). A wrapper (`alias old new; def new ...   */
/* old ... end`) calls the method it aliased through a helper slot,    */
/* which runs the native that alias points to while the alias still    */
/* resolves to it. Rare branches run the script's own Ruby body.        */

/* Call `name` on self through whichever of two slots (same name, different owners) the
 * object's class resolves to; through Ruby when neither. */
static VALUE callEither(VALUE self, int a, int b) {
    VALUE k = rb_class_of(self);
    for (int id : {a, b}) {
        Slot &s = g_slots[id];
        if (s.kind == SK_NATIVE && slotOk(s, k)) {
            s.direct++;
            return s.native(self, 0, nullptr, false);
        }
    }
    g_slots[a].viaRuby++;
    return rb_funcall(self, g_slots[a].mid, 0);
}
/* A builtin method still in place for this receiver's class (checked, never called). */
static inline bool builtinOk(int id, VALUE recv) {
    Slot &s = g_slots[id];
    return s.kind != SK_NONE && slotOk(s, rb_class_of(recv));
}
static VALUE truncV(VALUE v) {
    if (FIXNUM_P(v) && builtinOk(S_INT_truncate, v))
        return v;
    if (isFlo(v) && builtinOk(S_FLO_truncate, v)) {
        double d = RFLOAT_VALUE(v);
        if (std::isfinite(d) && std::fabs(d) < 1e9)
            return LONG2FIX((long)std::trunc(d));
    }
    return rb_funcall(v, id_truncate, 0);
}
static bool betweenV(VALUE v, VALUE lo, VALUE hi) {
    if (FIXNUM_P(v) && FIXNUM_P(lo) && FIXNUM_P(hi) && builtinOk(S_INT_between, v))
        return FIX2LONG(lo) <= FIX2LONG(v) && FIX2LONG(v) <= FIX2LONG(hi);
    return RTEST(rb_funcall(v, id_between, 2, lo, hi));
}
static bool isA(VALUE obj, VALUE klass) {
    if (builtinOk(S_OBJ_is_a, obj))
        return RTEST(rb_obj_is_kind_of(obj, klass));
    return RTEST(rb_funcall(obj, id_is_a, 1, klass));
}

/* -- symbol encounter (シンボルエンカウント補助) -- */

/* Game_Character: alias _symbol_opacity_update update
 *   def update; _symbol_opacity_update; update_symbol_opacity; end */
static VALUE gc_update_symbol(VALUE self, int, const VALUE *, bool) {
    call0(self, S_H_GC_update_symbol);
    return callEither(self, S_GE_update_symbol_opacity, S_GC_update_symbol_opacity);
}
/* Game_Character#update_symbol_opacity: empty. */
static VALUE gc_update_symbol_opacity(VALUE, int, const VALUE *, bool) { return Qnil; }
/* Game_Event#update_symbol_opacity */
static VALUE ge_update_symbol_opacity(VALUE self, int, const VALUE *, bool) {
    VALUE vd = IV(self, visibility_distance);
    bool zero = FIXNUM_P(vd) && builtinOk(S_INT_zero, vd) ? vd == INT2FIX(0) : RTEST(rb_funcall(vd, id_zero, 0));
    if (!zero)
        return callOrig(self, S_GE_update_symbol_opacity, 0, nullptr);
    VALUE o = IV(self, origin_opacity);
    SETIV(self, opacity, o);
    return o;
}
/* Game_Event: alias _update_with_symbol update
 *   def update
 *     update_symbol_reaction if @symbol_encount && @wait_count <= 0 && !@move_route_forcing
 *     _update_with_symbol
 *   end */
static VALUE ge_update_symbol(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, symbol_encount)) && nLe(IV(self, wait_count), INT2FIX(0)) &&
        !RTEST(IV(self, move_route_forcing)))
        rb_funcall(self, id_update_symbol_reaction, 0);
    return call0(self, S_H_GE_update_symbol);
}
/* Game_Event: alias _update_self_movement_with_symbol update_self_movement
 *   def update_self_movement
 *     if @symbol_encount
 *       update_symbol_movement if near_the_screen? && @stop_count > stop_count_threshold
 *     else
 *       _update_self_movement_with_symbol
 *     end
 *   end */
static VALUE ge_update_self_movement_symbol(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, symbol_encount))) {
        if (RTEST(call0(self, S_GE_near_the_screen)) &&
            nGt(IV(self, stop_count), call0(self, S_GE_stop_count_threshold)))
            return rb_funcall(self, id_update_symbol_movement, 0);
        return Qnil;
    }
    return call0(self, S_H_GE_usm_symbol);
}

/* -- CACAO off-screen movement (画面外の自律移動) -- */

static VALUE ge_update_self_movement_cacao(VALUE self, int, const VALUE *, bool) {
    if (RTEST(call0(self, S_GE_self_movable))) {
        VALUE t = IV(self, move_type);
        if (nEq(INT2FIX(1), t)) return call0(self, S_GE_move_type_random);
        if (nEq(INT2FIX(2), t)) return call0(self, S_GE_move_type_toward_player);
        if (nEq(INT2FIX(3), t)) return call0(self, S_GE_move_type_custom);
    }
    return Qnil;
}
static VALUE ge_self_movable_cacao(VALUE self, int, const VALUE *, bool) {
    if (!(RTEST(IV(self, uninhibited_movement)) || RTEST(call0(self, S_GE_near_the_screen))))
        return Qfalse;
    if (!nGt(IV(self, stop_count), call0(self, S_GE_stop_count_threshold)))
        return Qfalse;
    return Qtrue;
}

/* -- 8-direction movement (星潟): real_move_speed with MOVE_CONTROL::DASH_PLUS -- */

/* Game_Variables#[]: @data[variable_id] || 0 */
static VALUE gv_aref(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE d = IV(self, data), v;
    if (FIXNUM_P(argv[0]) && RB_TYPE_P(d, T_ARRAY) && rb_class_of(d) == rb_cArray && builtinOk(S_ARY_aref, d))
        v = rb_ary_entry(d, FIX2LONG(argv[0]));
    else
        v = rb_funcall(d, id_aref, 1, argv[0]);
    return RTEST(v) ? v : INT2FIX(0);
}
/* Game_Switches#[]:  @data[switch_id] || false */
static VALUE gsw_aref(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE d = IV(self, data), v;
    if (FIXNUM_P(argv[0]) && RB_TYPE_P(d, T_ARRAY) && rb_class_of(d) == rb_cArray && builtinOk(S_ARY_aref, d))
        v = rb_ary_entry(d, FIX2LONG(argv[0]));
    else
        v = rb_funcall(d, id_aref, 1, argv[0]);
    return RTEST(v) ? v : Qfalse;
}
/* Yanfly's Stop All Movement:
 *   module Switch
 *     def self.stop_npc_movement
 *       return $game_switches[YEA::UTILITY::STOP_NPC_MOVEMENT_SWITCH]
 *   class Game_Event: alias game_event_update_self_movement_sam update_self_movement
 *     def update_self_movement
 *       return if Switch.stop_npc_movement
 *       game_event_update_self_movement_sam */
static ID id_YEA, id_UTILITY, id_STOP_NPC, id_Switch, id_usm_sam;
static VALUE sw_stop_npc_yanfly(VALUE self, int, const VALUE *, bool) {
    VALUE yea = rb_const_get(self, id_YEA); /* from inside module Switch */
    VALUE id = rb_const_get_from(rb_const_get_from(yea, id_UTILITY), id_STOP_NPC);
    return call1(rb_gvar_get(gv_game_switches), S_GSW_aref, id);
}
static VALUE ge_update_self_movement_yanfly(VALUE self, int, const VALUE *, bool) {
    VALUE sw = rb_const_get(g_slots[S_GE_update_self_movement].owner, id_Switch);
    if (RTEST(call0(sw, S_SW_stop_npc)))
        return Qnil;
    return rb_funcall(self, id_usm_sam, 0);
}
/* Game_CharacterBase: alias real_move_speed_8direction real_move_speed
 *   def real_move_speed
 *     if $game_variables[MOVE_CONTROL::DASH_PLUS] > 0 ... else real_move_speed_8direction end
 *   end */
static VALUE gcb_real_move_speed_8dir(VALUE self, int, const VALUE *, bool) {
    VALUE mc = rb_const_get(g_slots[S_GCB_real_move_speed].owner, id_MOVE_CONTROL);
    VALUE k = rb_const_get_from(mc, id_DASH_PLUS);
    VALUE v = call1(rb_gvar_get(gv_game_variables), S_GV_aref, k);
    if (nGt(v, INT2FIX(0)))
        return callOrig(self, S_H_GCB_rms_8dir, 0, nullptr); /* the script's own body */
    return call0(self, S_H_GCB_rms_8dir);
}

/* -- kure region pass (リージョン通行設定): screen_z -- */

static VALUE gcb_screen_z_kure(VALUE self, int, const VALUE *, bool) {
    VALUE v = IV(self, region_z_pos);
    if (RTEST(v))
        return v;
    v = IV(self, first_z_pos);
    if (RTEST(v))
        return v;
    return nMul(IV(self, priority_type), INT2FIX(100));
}

/* -- MOG Anti Lag -- */

/* Game_Event: alias mog_anti_lag_update update
 *   def update; update_anti_lag unless !@anti_lag; return if !@can_update; mog_anti_lag_update; end */
static VALUE ge_update_mog(VALUE self, int, const VALUE *, bool) {
    if (RTEST(IV(self, anti_lag)))
        call0(self, S_GE_update_anti_lag);
    if (!RTEST(IV(self, can_update)))
        return Qnil;
    return call0(self, S_H_GE_update_mog);
}
static VALUE ge_update_anti_lag(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(rb_gvar_get(gv_game_system), S_GS_anti_lag))) {
        SETIV(self, can_update, Qtrue);
        return Qnil;
    }
    return call0(self, S_GE_anti_lag_on_screen);
}
static VALUE ge_anti_lag_event_on_screen(VALUE self, int, const VALUE *, bool) {
    SETIV(self, can_update, Qfalse);
    VALUE mod = rb_const_get(g_slots[S_GE_anti_lag_on_screen].owner, id_MOG_ANTI_LAG);
    VALUE out = rb_const_get_from(mod, id_UPDATE_OUT_SCREEN_RANGE);
    VALUE gm = gameMap();
    VALUE px = truncV(call0(gm, S_GM_display_x));
    VALUE py = truncV(call0(gm, S_GM_display_y));
    VALUE dx = nSub(IV(self, x), px);
    VALUE dy = nSub(IV(self, y), py);
    if (betweenV(dx, nSub(INT2FIX(0), out), nAdd(INT2FIX(20), out)) &&
        betweenV(dy, nSub(INT2FIX(0), out), nAdd(INT2FIX(15), out))) {
        SETIV(self, can_update, Qtrue);
        return Qtrue;
    }
    return Qnil;
}
static VALUE sc_check_can_update_sprite(VALUE self, int, const VALUE *, bool) {
    VALUE c = IV(self, character);
    if (RTEST(call0(self, S_SPR_visible)) && !RTEST(call0(c, S_GE_can_update)))
        rb_funcall(self, id_reset_sprite_effects, 0);
    VALUE v = call0(c, S_GE_can_update);
    call1(self, S_SPR_set_visible, v);
    return v;
}
/* Sprite_Character: alias mog_anti_lag_update update
 *   def update
 *     if $game_system.anti_lag and @character.is_a?(Game_Event)
 *       check_can_update_sprite
 *       return unless self.visible
 *     end
 *     mog_anti_lag_update
 *   end */
static VALUE sc_update_mog(VALUE self, int, const VALUE *, bool) {
    if (RTEST(call0(rb_gvar_get(gv_game_system), S_GS_anti_lag)) &&
        isA(IV(self, character), rb_const_get(g_slots[S_SC_update].owner, id_Game_Event))) {
        call0(self, S_SC_check_can_update_sprite);
        if (!RTEST(call0(self, S_SPR_visible)))
            return Qnil;
    }
    return call0(self, S_H_SC_update_mog);
}

/* -- CanariAlternate Multilayer -- */

/* With Calt::LAYER_UP_TILE and LAYER_DOWN_TILE both nil, Game_Map#floor_xy returns the floor it
 * is given, so update_junction_sprite never splits a sprite: after the screen checks it resets
 * the origin, sets the viewport of the character's floor and disposes junction sprites. The
 * rest of it only calls methods without side effects (floor_xy, round_x/y, display_x/y, valid_x?/y?,
 * width, height) while they are the known ones, so it is left out then. */
static bool mlShortOk(VALUE self) {
    if (!rb_const_defined(rb_cObject, id_Calt))
        return false;
    VALUE calt = rb_const_get(rb_cObject, id_Calt);
    if (!NIL_P(rb_const_get(calt, id_LAYER_UP_TILE)) || !NIL_P(rb_const_get(calt, id_LAYER_DOWN_TILE)))
        return false;
    VALUE gk = rb_class_of(gameMap());
    for (int id : {S_GM_floor_xy, S_GM_round_x, S_GM_round_y, S_GM_display_x, S_GM_display_y, S_GM_width,
                   S_GM_height})
        if (!slotOk(g_slots[id], gk))
            return false;
    VALUE sk = rb_class_of(self);
    return slotOk(g_slots[S_SC_valid_x], sk) && slotOk(g_slots[S_SC_valid_y], sk);
}
static VALUE sc_update_junction_sprite_ml(VALUE self, int argc, const VALUE *argv, bool) {
    if (!mlShortOk(self))
        return callOrig(self, S_SC_update_junction_sprite, argc, argv);
    SETIV(self, sprites_cash_size, INT2FIX(0));
    VALUE c = IV(self, character);
    Num sxN, syN;
    VALUE sxB, syB;
    VALUE cw = IV(self, cw);
    VALUE gw = call0(g_graphics, S_GFX_width);
    if (screenCall(c, true, sxN, sxB) && FIXNUM_P(cw) && FIXNUM_P(gw)) {
        double sx = dv(sxN), dcw = (double)FIX2LONG(cw), dgw = (double)FIX2LONG(gw);
        if (sx < -dcw || dgw + dcw < sx)
            return call0(self, S_SC_dispose_junction_sprites);
    } else {
        VALUE sx = sxB != Qundef ? sxB : fromNum(sxN);
        if (nLt(sx, nNeg(cw)) || nLt(nAdd(gw, cw), sx))
            return call0(self, S_SC_dispose_junction_sprites);
    }
    VALUE ch = IV(self, ch);
    VALUE gh = call0(g_graphics, S_GFX_height);
    if (screenCall(c, false, syN, syB) && FIXNUM_P(ch) && FIXNUM_P(gh)) {
        double sy = dv(syN), dch = (double)FIX2LONG(ch), dgh = (double)FIX2LONG(gh);
        if (sy < 0.0 || dgh + dch < sy)
            return call0(self, S_SC_dispose_junction_sprites);
    } else {
        VALUE sy = syB != Qundef ? syB : fromNum(syN);
        if (nLt(sy, INT2FIX(0)) || nLt(nAdd(gh, ch), sy))
            return call0(self, S_SC_dispose_junction_sprites);
    }
    if (!RTEST(call0(self, S_SPR_visible)))
        return call0(self, S_SC_dispose_junction_sprites);
    call0(self, S_SC_reset_sprite_origin);
    VALUE floor = call0(c, S_GCB_current_floor);
    VALUE vps = call0(self, S_SC_multi_viewport);
    VALUE vp = (RB_TYPE_P(vps, T_ARRAY) && rb_class_of(vps) == rb_cArray && FIXNUM_P(floor) &&
                slotOk(g_slots[S_ARY_aref], rb_cArray))
                   ? rb_ary_entry(vps, FIX2LONG(floor))
                   : rb_funcall(vps, id_aref, 1, floor);
    call1(self, S_SPR_set_viewport, vp);
    return call0(self, S_SC_dispose_junction_sprites);
}
/* def reset_sprite_origin; self.ox = @cw / 2; self.oy = @ch; end */
static VALUE sc_reset_sprite_origin_ml(VALUE self, int, const VALUE *, bool) {
    call1(self, S_SPR_set_ox, nDiv(IV(self, cw), INT2FIX(2)));
    VALUE ch = IV(self, ch);
    call1(self, S_SPR_set_oy, ch);
    return ch;
}
/* def dispose_junction_sprites; return unless @sprites_cash; ... */
static VALUE sc_dispose_junction_sprites_ml(VALUE self, int argc, const VALUE *argv, bool) {
    if (!RTEST(IV(self, sprites_cash)))
        return Qnil;
    return callOrig(self, S_SC_dispose_junction_sprites, argc, argv);
}
/* def multi_viewport; return $game_temp.multi_viewport_accessor; end */
static VALUE sc_multi_viewport_ml(VALUE, int, const VALUE *, bool) {
    return call0(rb_gvar_get(gv_game_temp), S_GT_multi_viewport_accessor);
}

/* -- star aura effect (Sprite#star_aura_effects_update) -- */

/* The common case is a sprite with no aura: no effect keys, no effect sprites and no effect
 * data. Then everything after the key update does nothing but create the target's empty data
 * list, and the method returns the (empty) effect sprite list. Otherwise the rest runs in Ruby
 * (__nev_aura_tail, the same text). */
static inline bool emptyAry(VALUE v) {
    return RB_TYPE_P(v, T_ARRAY) && rb_class_of(v) == rb_cArray && RARRAY_LEN(v) == 0;
}
static VALUE spr_star_aura_effects_update(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE t = argv[0];
    if (!RTEST(t))
        return callOrig(self, S_SPR_star_aura_effects_update, argc, argv);
    if (!RTEST(IV(self, star_aura_last_x)))
        SETIV(self, star_aura_last_x, call0(self, S_SPR_x));
    if (!RTEST(IV(self, star_aura_last_y)))
        SETIV(self, star_aura_last_y, call0(self, S_SPR_y));
    if (nNe(IV(self, star_aura_last_x), call0(self, S_SPR_x)) ||
        nNe(IV(self, star_aura_last_y), call0(self, S_SPR_y))) {
        SETIV(self, star_aura_last_x, call0(self, S_SPR_x));
        SETIV(self, star_aura_last_y, call0(self, S_SPR_y));
    }
    if (RTEST(call0(t, S_GC_star_aura_effect_update)) || RTEST(IV(self, star_aura_effect_update))) {
        VALUE e = rb_funcall(t, id_star_aura_effect, 0);
        rb_funcall(t, id_star_aura_effect_update_set, 1, Qfalse);
        SETIV(self, star_aura_effect_update, Qfalse);
        SETIV(self, star_aura_effect_keys, e);
    }
    VALUE sprites = IV(self, star_aura_effect_sprites);
    VALUE tk = rb_class_of(t), sk = rb_class_of(self);
    bool quiet = emptyAry(IV(self, star_aura_effect_keys)) && emptyAry(sprites) &&
                 slotOk(g_slots[S_SPR_visible], sk) && slotOk(g_slots[S_SPR_opacity], sk) &&
                 slotOk(g_slots[S_ARY_each], rb_cArray) && slotOk(g_slots[S_ARY_each_with_index], rb_cArray) &&
                 slotOk(g_slots[S_ARY_delete_if], rb_cArray) &&
                 slotOk(g_slots[S_SAE_update_aura_effect], tk) &&
                 slotOk(g_slots[S_SAE_aura_effect_data_delete_opacity_zero], tk);
    /* aura_effect_data is `@star_aura_effects_data ||= []`: the first thing update_aura_effect does. */
    if (quiet) {
        VALUE data;
        if (slotOk(g_slots[S_SAE_aura_effect_data], tk)) {
            g_slots[S_SAE_aura_effect_data].direct++;
            data = IV(t, star_aura_effects_data);
            if (!RTEST(data)) {
                data = rb_ary_new();
                SETIV(t, star_aura_effects_data, data);
            }
        } else {
            data = call0(t, S_SAE_aura_effect_data);
        }
        if (emptyAry(data))
            return sprites;
    }
    return rb_funcall(self, id_nev_aura_tail, 1, t);
}

/* -- CanariAlternate Multilayer: map/character/sprite update loops -- */

static VALUE sm_update_characters_ml(VALUE self, int, const VALUE *, bool) {
    if (nNe(IV(self, map_group_id), rb_funcall(gameMap(), id_map_group_id, 0)))
        call0(self, S_SM_refresh_characters);
    VALUE list = IV(self, character_sprites);
    if (RB_TYPE_P(list, T_ARRAY) && rb_class_of(list) == rb_cArray) {
        bool skip = g_offscreenSkip && !NIL_P(g_spriteCharacterClass);
        double w = 0, h = 0;
        if (skip) {
            VALUE gw = gfxWidth(), gh = gfxHeight();
            skip = FIXNUM_P(gw) && FIXNUM_P(gh);
            if (skip) { w = FIX2LONG(gw); h = FIX2LONG(gh); }
        }
        for (long i = 0; i < RARRAY_LEN(list); ++i) {
            VALUE spr = RARRAY_AREF(list, i);
            if (skip && parkedOffscreen(spr, w, h))
                continue;
            call0(spr, S_SC_update);
        }
        return list;
    }
    return callOrig(self, S_SM_update_characters, 0, nullptr);
}
static VALUE sc_update_ml(VALUE self, int, const VALUE *, bool fromRuby) {
    callSuper(self, S_SC_update, 0, nullptr, fromRuby);
    call0(self, S_SC_update_bitmap);
    call0(self, S_SC_update_src_rect);
    call0(self, S_SC_update_tile_src_rect);
    call0(self, S_SC_update_position);
    call0(self, S_SC_update_other);
    call0(self, S_SC_update_junction_sprite);
    call0(self, S_SC_update_balloon);
    return call0(self, S_SC_setup_new_effect);
}
static VALUE sc_update_aura(VALUE self, int, const VALUE *, bool) {
    call0(self, S_H_SC_u_aura);
    return call1(self, S_SPR_star_aura_effects_update, IV(self, character));
}
static VALUE sc_update_tile_src_rect_ml(VALUE self, int, const VALUE *, bool) {
    if (nEq(IV(self, tile_id), INT2FIX(0)) || !RTEST(IV(self, sprites_cash)))
        return Qnil;
    return callOrig(self, S_SC_update_tile_src_rect, 0, nullptr);
}
static VALUE sc_update_animation_ml(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_SB_animation)))
        return Qnil;
    return callOrig(self, S_SC_update_animation, 0, nullptr);
}
static int updateEachEventMl(VALUE, VALUE value, VALUE map) {
    SETIV(map, updating_event, value);
    call0(value, S_GE_update);
    return ST_CONTINUE;
}
static VALUE gm_update_events_ml(VALUE self, int, const VALUE *, bool) {
    VALUE events = IV(self, events);
    VALUE common = IV(self, common_events);
    if (!(plainHashFast(events) && RB_TYPE_P(common, T_ARRAY) && rb_class_of(common) == rb_cArray))
        return callOrig(self, S_GM_update_events, 0, nullptr);
    rb_hash_foreach(events, updateEachEventMl, self);
    call0(self, S_GM_reset_updating_event);
    for (long i = 0; i < RARRAY_LEN(common); ++i)
        rb_funcall(RARRAY_AREF(common, i), id_update, 0);
    return common;
}
static VALUE gcb_update_ml(VALUE self, int, const VALUE *, bool) {
    call0(self, S_H_GCB_u_ml);
    VALUE x = IV(self, x), y = IV(self, y);
    if (slotOk(g_slots[S_GCB_update_current_floor], rb_class_of(self)) &&
        nEq(x, IV(self, last_x)) && nEq(y, IV(self, last_y))) {
        g_slots[S_GCB_update_current_floor].direct++;
        return Qnil;
    }
    return call2(self, S_GCB_update_current_floor, x, y);
}

/* -- Random Add Animation (Sprite_Base#animation?) -- */

static VALUE sb_animation_rand(VALUE self, int, const VALUE *, bool) {
    if (RTEST(call0(self, S_H_SB_ani_rand)))
        return Qtrue;
    if (RTEST(IV(self, anti_animation_continue_by_random_add_animation)))
        return Qfalse;
    VALUE ra = IV(self, random_add_animations);
    if (emptyAry(ra))
        return Qfalse;
    return rbool(!RTEST(rb_funcall(ra, id_empty_p, 0)));
}

/* -- MOG Damage Popup (Sprite_Base#update / update_damage_popup) -- */

static VALUE sb_update_mog_dmg(VALUE self, int, const VALUE *, bool) {
    call0(self, S_H_SB_u_mog_dmg);
    return call0(self, S_SB_update_damage_popup);
}
static VALUE sb_update_damage_popup_mog(VALUE self, int, const VALUE *, bool) {
    VALUE ds = IV(self, damage_sprites);
    if (NIL_P(ds))
        return Qnil;
    if (emptyAry(ds) && slotOk(g_slots[S_SB_can_create_damage], rb_class_of(self))) {
        VALUE bat = IV(self, battler), ch = IV(self, character);
        if (NIL_P(bat) && NIL_P(ch))
            return Qnil;
        if (NIL_P(bat) && RTEST(ch)) {
            VALUE gs = rb_gvar_get(gv_game_system);
            if (RTEST(gs) && !RTEST(call0(gs, S_GS_damage_popup_map)))
                return Qnil;
            VALUE cbat = call0(ch, S_GCB_battler);
            VALUE dmg = RTEST(cbat) ? IV(cbat, damage) : IV(ch, damage);
            if (NIL_P(dmg) || emptyAry(dmg))
                return Qnil;
        }
    }
    return callOrig(self, S_SB_update_damage_popup, 0, nullptr);
}

/* -- MINTO Light Script (Add_Light_Sprite / Add_Game_Event_Light) -- */

static void ensureGamePlayerClass() {
    if (NIL_P(g_gamePlayerClass) && rb_const_defined(rb_cObject, id_Game_Player)) {
        g_gamePlayerClass = rb_const_get(rb_cObject, id_Game_Player);
        rb_gc_register_address(&g_gamePlayerClass);
    }
}
static VALUE als_update_minto(VALUE self, int, const VALUE *, bool fromRuby) {
    callSuper(self, S_ALS_update, 0, nullptr, fromRuby);
    VALUE c = IV(self, character);
    if (NIL_P(c))
        return Qnil;
    ensureGamePlayerClass();
    bool skipLightCheck = false;
    if (slotOk(g_slots[S_AGEL_get_light_data], rb_class_of(c)) &&
        !NIL_P(g_gamePlayerClass) && !rb_obj_is_kind_of(c, g_gamePlayerClass)) {
        VALUE lpl = IV(c, last_page_light);
        if (hashHasExactPair(lpl, c, IV(c, page)) && !NIL_P(IV(c, light_visible))) {
            g_slots[S_AGEL_get_light_data].direct++;
            skipLightCheck = true;
        }
    }
    if (!skipLightCheck)
        call0(c, S_AGEL_get_light_data);
    if (IV(c, light_visible) != Qtrue) {
        if (RTEST(IV(self, light_sprite)) || !slotOk(g_slots[S_ALS_dispose_light], rb_class_of(self)))
            call0(self, S_ALS_dispose_light);
        else
            g_slots[S_ALS_dispose_light].direct++;
        return Qnil;
    }
    if (IV(c, call_light) == Qtrue) {
        SETIV(c, call_light, Qfalse);
        rb_funcall(self, id_light_set, 1, IV(c, light_id));
    }
    VALUE ls = IV(self, light_sprite);
    if (NIL_P(ls))
        return Qnil;
    return rb_funcall(ls, id_update, 0);
}
static VALUE agel_update_minto(VALUE self, int, const VALUE *, bool fromRuby) {
    return callSuper(self, S_AGEL_update, 0, nullptr, fromRuby);
}

/* ------------------------------------------------------------------ */
/* Ruby-facing entry points                                            */

struct NativeDef {
    int slot;
    const char *variant; /* which script text this native matches */
    NativeFn fn;
    int superSlot;       /* slot `super` must reach, -1 none, KEEP: a wrapper keeps the slot's */
    int superAlt;        /* another slot `super` may reach instead, or -1 */
    int superAlt2;       /* third slot `super` may reach instead, or -1 */
    int lo, hi;          /* arity */
    int helper;          /* wrapper: slot of the alias name it calls, or -1 */
    int base;            /* wrapper: slot whose native that alias points to */
};
enum { KEEP = -2 };

/* ------------------------------------------------------------------ */
/* LonaRPG, second batch: fused map frame (sprites, events, NPCs) and stock party/actor natives. */

struct LonaMapFrame {
    VALUE gm;
    double dx, dy;
    double mapW, mapH, stx, sty;
    bool loopH, loopV;
    int gw, gh;
    bool mapOk;
    VALUE chsData;
    bool chsHashOk;
    VALUE aniChecker, aniSprChecker;
};

static bool lonaMapFrameInit(LonaMapFrame &f, VALUE gm) {
    f.gm = gm;
    f.mapOk = false;
    VALUE gw = gfxWidth(), gh = gfxHeight();
    if (!FIXNUM_P(gw) || !FIXNUM_P(gh))
        return false;
    f.gw = FIX2INT(gw);
    f.gh = FIX2INT(gh);
    f.chsData = rb_gvar_get(gv_chs_data);
    f.chsHashOk = plainHash(f.chsData) && builtinOk(S_HSH_aref, f.chsData);
    VALUE sbk = spriteBaseClass();
    f.aniChecker = rb_cvar_get(sbk, cv_ani_checker);
    f.aniSprChecker = rb_cvar_get(sbk, cv_ani_spr_checker);
    if (RB_SPECIAL_CONST_P(gm))
        return true;
    VALUE mk = rb_class_of(gm);
    VALUE map = IV(gm, map);
    if (RB_SPECIAL_CONST_P(map))
        return true;
    VALUE mapk = rb_class_of(map);
    if (nativeIs(S_GM_adjust_x, mk, gm_adjust_x) && nativeIs(S_GM_adjust_y, mk, gm_adjust_y) &&
        nativeIs(S_GM_loop_horizontal, mk, gm_loop_horizontal) && nativeIs(S_GM_loop_vertical, mk, gm_loop_vertical) &&
        nativeIs(S_GM_width, mk, gm_width) && nativeIs(S_GM_height, mk, gm_height) &&
        nativeIs(S_GM_screen_tile_x, mk, gm_screen_tile_x) && nativeIs(S_GM_screen_tile_y, mk, gm_screen_tile_y) &&
        slotOk(g_slots[S_MAP_scroll_type], mapk) && slotOk(g_slots[S_MAP_width], mapk) &&
        slotOk(g_slots[S_MAP_height], mapk)) {
        Num dxN, dyN, mwN, mhN;
        VALUE st = call0(map, S_MAP_scroll_type);
        if (toNum(IV(gm, display_x), dxN) && toNum(IV(gm, display_y), dyN) &&
            toNum(call0(map, S_MAP_width), mwN) && toNum(call0(map, S_MAP_height), mhN) && FIXNUM_P(st)) {
            long stv = FIX2LONG(st);
            f.dx = dv(dxN);
            f.dy = dv(dyN);
            f.mapW = dv(mwN);
            f.mapH = dv(mhN);
            f.stx = f.gw / 32.0;
            f.sty = f.gh / 32.0;
            f.loopH = (stv == 2 || stv == 3);
            f.loopV = (stv == 1 || stv == 3);
            f.mapOk = true;
        }
    }
    return true;
}

static uint32_t g_lonaSprEpoch = 0;
static VALUE g_lonaSprClass = Qnil;
static bool g_lonaSprFusedOk = false;
static bool lonaSprFusedCheck(VALUE sck) {
    if (g_lonaSprEpoch == g_epoch && sck == g_lonaSprClass)
        return g_lonaSprFusedOk;
    g_lonaSprEpoch = g_epoch;
    g_lonaSprClass = sck;
    g_lonaSprFusedOk = false;
    if (NIL_P(sck))
        return false;
    VALUE sup = rb_class_superclass(sck);
    bool ok = nativeIs(S_SC_update, sck, sc_update_lona) &&
              nativeIs(S_SC_need_update, sck, sc_need_update_lona) &&
              nativeIs(S_SC_graphic_changed, sck, sc_graphic_changed_lona) &&
              nativeIs(S_SC_update_bitmap, sck, sc_update_bitmap_lona) &&
              nativeIs(S_SC_update_src_rect, sck, sc_update_src_rect_lona) &&
              nativeIs(S_SC_update_position, sck, sc_update_position_lona) &&
              nativeIs(S_SC_update_other, sck, sc_update_other_lona) &&
              nativeIs(S_SC_update_other_ex, sck, sc_update_other_ex_lona) &&
              nativeIs(S_SC_update_balloon, sck, sc_update_balloon_lona) &&
              nativeIs(S_SC_update_tone, sck, sc_update_tone_lona) &&
              nativeIs(S_SC_setup_new_effect, sck, sc_setup_new_effect_lona) &&
              nativeIs(S_SB_update, sup, sb_update_lona) &&
              slotOk(g_slots[S_SPR_set_x], sck) && slotOk(g_slots[S_SPR_set_y], sck) &&
              slotOk(g_slots[S_SPR_set_z], sck) && slotOk(g_slots[S_SPR_set_visible], sck) &&
              slotOk(g_slots[S_SPR_set_opacity], sck) && slotOk(g_slots[S_SPR_set_blend_type], sck) &&
              slotOk(g_slots[S_SPR_set_bush_depth], sck) && slotOk(g_slots[S_SPR_set_zoom_x], sck) &&
              slotOk(g_slots[S_SPR_set_zoom_y], sck) && slotOk(g_slots[S_SPR_set_mirror], sck) &&
              slotOk(g_slots[S_SPR_set_angle], sck) && slotOk(g_slots[S_SPR_src_rect], sck) &&
              slotOk(g_slots[S_RECT_set], rb_path2class("Rect"));
    return g_lonaSprFusedOk = ok;
}

static bool lonaFastScreenXY(const LonaMapFrame &f, VALUE c, double &sx, double &sy) {
    VALUE ck = rb_class_of(c);
    if (!f.mapOk || !nativeIs(S_GCB_screen_x, ck, gcb_screen_x_lona) ||
        !nativeIs(S_GCB_screen_y, ck, gcb_screen_y_lona) ||
        !nativeIs(S_GCB_screen_y_common, ck, gcb_screen_y_common_lona) ||
        !nativeIs(S_GCB_screen_y_sample, ck, gcb_screen_y_sample_lona) ||
        !nativeIs(S_GCB_shift_y, ck, gcb_shift_y) || !nativeIs(S_GCB_jump_height, ck, gcb_jump_height)) {
        Num nx, ny;
        if (!lonaScreenXN(c, nx) || !lonaScreenYN(c, ny))
            return false;
        sx = dv(nx);
        sy = dv(ny);
        return true;
    }
    Num rxN, ryN, fxN, fyN;
    if (!toNum(IV(c, real_x), rxN) || !toNum(IV(c, real_y), ryN) ||
        !toNum(call0(c, S_GCB_forced_x), fxN) || !toNum(call0(c, S_GCB_forced_y), fyN))
        return false;
    double rx = dv(rxN), ry = dv(ryN);
    double ax = (f.loopH && rx < f.dx - (f.mapW - f.stx) * 0.5) ? (rx - f.dx + f.mapW) : (rx - f.dx);
    double ay = (f.loopV && ry < f.dy - (f.mapH - f.sty) * 0.5) ? (ry - f.dy + f.mapH) : (ry - f.dy);
    sx = ax * 32.0 + 16.0 + dv(fxN);
    double sampleY = ay * 32.0 + 32.0;
    bool useChs = RTEST(call0(c, S_GE_use_chs));
    if (useChs && RTEST(call0(c, S_GE_sex_mode))) {
        VALUE ct = call0(c, S_CHS_chs_type);
        VALUE d = f.chsHashOk ? rb_hash_aref(f.chsData, ct) : rb_funcall(f.chsData, id_aref, 1, ct);
        VALUE av = rb_funcall(rb_funcall(d, id_sex_cell_y_adjust, 0), id_aref, 1, rb_funcall(c, id_get_chs_sex_pose, 0));
        Num aN;
        if (!toNum(av, aN))
            return false;
        sy = dv(aN) + sampleY;
        return true;
    }
    /* shift_y: object_character? ? 0 : 4 */
    double shiftY = 0.0;
    if (nativeIs(S_GCB_object_character, ck, gcb_object_character)) {
        VALUE tid = IV(c, tile_id);
        VALUE cn = IV(c, character_name);
        bool obj = (FIXNUM_P(tid) && FIX2LONG(tid) > 0) ||
                   (RB_TYPE_P(cn, T_STRING) && RSTRING_LEN(cn) > 0 && RSTRING_PTR(cn)[0] == '!');
        shiftY = obj ? 0.0 : 4.0;
    } else {
        shiftY = RTEST(call0(c, S_GCB_object_character)) ? 0.0 : 4.0;
    }
    /* jump_height */
    double jumpH = 0.0;
    VALUE jc = IV(c, jump_count);
    if (jc != INT2FIX(0)) {
        Num jhN;
        if (!toNum(call0(c, S_GCB_jump_height), jhN))
            return false;
        jumpH = dv(jhN);
    }
    double commonY = sampleY + dv(fyN) - shiftY - jumpH;
    if (!useChs) {
        sy = commonY;
        return true;
    }
    VALUE ct = call0(c, S_CHS_chs_type);
    VALUE d = f.chsHashOk ? rb_hash_aref(f.chsData, ct) : rb_funcall(f.chsData, id_aref, 1, ct);
    VALUE av = rb_funcall(d, id_cell_y_adjust, 0);
    Num aN;
    if (!toNum(av, aN))
        return false;
    sy = dv(aN) + commonY;
    return true;
}

struct LonaSprItem {
    VALUE spr;
    VALUE chr;
    Sprite *sp;
};

static void lonaFusedSpriteUpdate(const LonaMapFrame &f, VALUE spr, VALUE c, Sprite *sp) {
    double sxD, syD;
    if (!lonaFastScreenXY(f, c, sxD, syD)) {
        call0(spr, S_SC_update);
        return;
    }
    /* Fast off-screen check matching Sprite_Character#need_update? exactly:
     * return true if graphic_changed? || @character.animation_id > 0 || @balloon_sprite || @character.balloon_id != 0
     * @sx.between?(-cw, w + cw) && @sy.between?(0, h + ch) */
    VALUE cTile = call0(c, S_GCB_tile_id);
    VALUE cName = call0(c, S_GCB_character_name);
    VALUE cIdx = call0(c, S_GCB_character_index);
    VALUE cChsNeed = call0(c, S_CHS_chs_need_update);
    VALUE sTile = IV(spr, tile_id);
    VALUE sName = IV(spr, character_name);
    VALUE sIdx = IV(spr, character_index);
    bool gChanged = RTEST(cChsNeed) || (sTile != cTile && nNe(sTile, cTile)) ||
                    (sIdx != cIdx && nNe(sIdx, cIdx)) || (sName != cName && nNe(sName, cName));
    VALUE cwV = IV(spr, cw), chV = IV(spr, ch);
    int cwI = FIXNUM_P(cwV) ? FIX2INT(cwV) : (RTEST(cwV) ? NUM2INT(cwV) : 32);
    int chI = FIXNUM_P(chV) ? FIX2INT(chV) : (RTEST(chV) ? NUM2INT(chV) : 32);
    bool inBox = (sxD >= -cwI && sxD <= f.gw + cwI && syD >= 0 && syD <= f.gh + chI);
    VALUE cAnimId = call0(c, S_GCB_animation_id);
    VALUE cBalId = call0(c, S_GCB_balloon_id);
    bool hasBalOrAnim = (FIXNUM_P(cAnimId) ? FIX2LONG(cAnimId) > 0 : nGt(cAnimId, INT2FIX(0))) ||
                        (FIXNUM_P(cBalId) ? FIX2LONG(cBalId) != 0 : nNe(cBalId, INT2FIX(0)));
    VALUE sBalSpr = (!inBox && !gChanged && !hasBalOrAnim) ? IV(spr, balloon_sprite) : Qundef;
    if (!inBox && !gChanged && !hasBalOrAnim && !RTEST(sBalSpr)) {
        if (sp->getVisible()) {
            GFX_LOCK;
            sp->setVisible(false);
            GFX_UNLOCK;
        }
        return;
    }
    /* Visible or active sprite: run exact Lona Sprite_Character#update sequence */
    VALUE sAnim = IV(spr, animation);
    if (RTEST(sAnim)) {
        SETIV(spr, sx, DBL2NUM(sxD));
        SETIV(spr, sy, DBL2NUM(syD));
        call0(spr, S_SB_update_animation);
    }
    if (plainArray(f.aniChecker) && RARRAY_LEN(f.aniChecker) > 0)
        clearArray(f.aniChecker);
    if (plainArray(f.aniSprChecker) && RARRAY_LEN(f.aniSprChecker) > 0)
        clearArray(f.aniSprChecker);
    if (gChanged) {
        sc_update_bitmap_lona(spr, 0, nullptr, false);
        sTile = IV(spr, tile_id);
        cwV = IV(spr, cw);
        chV = IV(spr, ch);
        cwI = FIXNUM_P(cwV) ? FIX2INT(cwV) : (RTEST(cwV) ? NUM2INT(cwV) : 32);
        chI = FIXNUM_P(chV) ? FIX2INT(chV) : (RTEST(chV) ? NUM2INT(chV) : 32);
        if (sp->isDisposed())
            return;
    } else if (RTEST(cChsNeed)) {
        rb_funcall(c, id_chs_need_update_set, 1, Qfalse);
    }
    /* update_src_rect */
    VALUE cAnim = call0(c, S_GCB_animation);
    bool doSrcRect = false;
    int srcX = 0, srcY = 0;
    if (RTEST(cAnim)) {
        call0(spr, S_SC_update_src_rect);
    } else if (sTile == INT2FIX(0)) {
        VALUE idx = gChanged ? call0(c, S_GCB_character_index) : cIdx;
        VALUE pat = call0(c, S_GCB_pattern);
        VALUE dir = call0(c, S_GCB_direction);
        if (FIXNUM_P(idx) && FIXNUM_P(pat) && FIXNUM_P(dir)) {
            long iv = FIX2LONG(idx);
            long pv = FIX2LONG(pat);
            if (pv >= 3) pv = 1;
            long dv2 = (FIX2LONG(dir) - 2) / 2;
            srcX = (int)(((iv % 4) * 3 + pv) * cwI);
            srcY = (int)(((iv / 4) * 4 + dv2) * chI);
            doSrcRect = true;
            VALUE chSet = FIXNUM_P(chV) ? chV : INT2FIX(chI);
            VALUE cwSet = FIXNUM_P(cwV) ? cwV : INT2FIX(cwI);
            call1(c, S_CHS_set_char_block_height, chSet);
            call1(c, S_CHS_set_char_block_width, cwSet);
        } else {
            call0(spr, S_SC_update_src_rect);
        }
    }
    /* update_position + update_other + update_other_ex in one C++ GFX_LOCK block */
    VALUE szV = call0(c, S_GCB_screen_z);
    VALUE opV = call0(c, S_GCB_opacity);
    VALUE btV = call0(c, S_GCB_blend_type);
    VALUE bdV = call0(c, S_GCB_bush_depth);
    bool vis = !RTEST(call0(c, S_GCB_transparent));
    VALUE zxV = call0(c, S_GCB_zoom_x);
    VALUE zyV = call0(c, S_GCB_zoom_y);
    bool mir = RTEST(call0(c, S_GCB_mirror));
    VALUE angV = call0(c, S_GCB_angle);
    int ix = (int)sxD, iy = (int)syD, iz = 0, op = 255, bt = 0, bd = 0;
    float zx = 1.0f, zy = 1.0f, ang = 0.0f;
    bool directOk = !RTEST(cAnim) && std::isfinite(sxD) && std::isfinite(syD) &&
                    sxD >= -2147483648.0 && sxD < 2147483648.0 &&
                    syD >= -2147483648.0 && syD < 2147483648.0 &&
                    numToIntDirect(szV, iz) && numToIntDirect(opV, op) &&
                    numToIntDirect(btV, bt) && numToIntDirect(bdV, bd) &&
                    numToFloatDirect(zxV, zx) && numToFloatDirect(zyV, zy) && numToFloatDirect(angV, ang);
    if (directOk) {
        GFX_LOCK;
        if (doSrcRect)
            sp->getSrcRect().set(srcX, srcY, cwI, chI);
        sp->setX(ix);
        sp->setY(iy);
        sp->setZ(iz);
        sp->setOpacity(op);
        sp->setBlendType(bt);
        sp->setBushDepth(bd);
        sp->setVisible(vis);
        sp->setZoomX(zx);
        sp->setZoomY(zy);
        sp->setMirror(mir);
        sp->setAngle(ang);
        GFX_UNLOCK;
    } else {
        if (doSrcRect) {
            GFX_LOCK;
            sp->getSrcRect().set(srcX, srcY, cwI, chI);
            GFX_UNLOCK;
        }
        SETIV(spr, sx, DBL2NUM(sxD));
        SETIV(spr, sy, DBL2NUM(syD));
        call0(spr, S_SC_update_position);
        call0(spr, S_SC_update_other);
    }
    /* update_balloon */
    VALUE bAge = IV(spr, balloon_age);
    if (!(FIXNUM_P(bAge) && FIX2LONG(bAge) < 0))
        call0(spr, S_SC_update_balloon);
    /* update_tone */
    VALUE ct = call0(c, S_GCB_tone);
    VALUE lt = rb_ivar_get(spr, iv_last_tone);
    bool toneSame = false;
    if (!NIL_P(lt) && rb_class_of(lt) == g_toneClass && slotOk(g_slots[S_TONE_eq], g_toneClass)) {
        Tone *l = getPrivateDataNoRaise<Tone>(lt);
        if (l) {
            if (!RTEST(ct))
                toneSame = (*l == Tone());
            else if (rb_class_of(ct) == g_toneClass) {
                Tone *n = getPrivateDataNoRaise<Tone>(ct);
                toneSame = (n && *l == *n);
            }
        }
    }
    if (!toneSame)
        callOrig(spr, S_SC_update_tone, 0, nullptr);
    /* setup_new_effect */
    if (FIXNUM_P(cBalId) ? FIX2LONG(cBalId) > 0 : nGt(cBalId, INT2FIX(0))) {
        if (sBalSpr == Qundef)
            sBalSpr = IV(spr, balloon_sprite);
        if (!RTEST(sBalSpr))
            callOrig(spr, S_SC_setup_new_effect, 0, nullptr);
    }
}

/* Spriteset_Map#update_characters (LonaRPG):
 *   refresh_characters if @map_id != $game_map.map_id || $ov
 *   append_character if $game_map.added_ev_ids.length>0
 *   @character_sprites.each{|sprite| sprite.dispose if sprite.character.nil? || (!sprite.character.nil? && sprite.character.deleted?) }
 *   @character_sprites.reject!{|sprite| sprite.disposed?}
 *   @character_sprites.each {|sprite| sprite.update } */
static VALUE sm_update_characters_lona(VALUE self, int, const VALUE *, bool) {
    if (!plainArray(IV(self, character_sprites)))
        return callOrig(self, S_SM_update_characters, 0, nullptr);
    VALUE gm = gameMap();
    if (nNe(IV(self, map_id), IV(gm, map_id)) || RTEST(rb_gv_get("$ov")))
        call0(self, S_SM_refresh_characters);
    VALUE added = LIV(gm, "@added_ev_ids");
    if (plainArray(added)) {
        if (RARRAY_LEN(added) > 0)
            rb_funcall(self, LID("append_character"), 0);
    } else {
        VALUE a = rb_funcall(gm, LID("added_ev_ids"), 0);
        VALUE alen = plainArray(a) ? LONG2FIX(RARRAY_LEN(a)) : rb_funcall(a, LID("length"), 0);
        if (nGt(alen, INT2FIX(0)))
            rb_funcall(self, LID("append_character"), 0);
    }
    VALUE list = IV(self, character_sprites);
    if (!plainArray(list))
        return Qnil;
    if (NIL_P(g_spriteCharacterClass) && rb_const_defined(rb_cObject, rb_intern("Sprite_Character"))) {
        g_spriteCharacterClass = rb_const_get(rb_cObject, rb_intern("Sprite_Character"));
        rb_gc_register_address(&g_spriteCharacterClass);
    }
    static std::vector<LonaSprItem> live;
    live.clear();
    const long n = RARRAY_LEN(list);
    if ((long)live.capacity() < n)
        live.reserve(n);
    long j = 0;
    for (long i = 0; i < n && i < RARRAY_LEN(list); ++i) {
        VALUE spr = RARRAY_AREF(list, i);
        Sprite *sp = (!RB_SPECIAL_CONST_P(spr) && rb_class_of(spr) == g_spriteCharacterClass)
                         ? getPrivateDataNoRaise<Sprite>(spr)
                         : nullptr;
        VALUE c = sp ? IV(spr, character) : rb_funcall(spr, LID("character"), 0);
        if (NIL_P(c) || RTEST(call0(c, S_GE_deleted)))
            rb_funcall(spr, LID("dispose"), 0);
        bool disp = sp ? sp->isDisposed() : RTEST(rb_funcall(spr, LID("disposed?"), 0));
        if (disp)
            continue;
        if (i != j)
            rb_ary_store(list, j, spr);
        ++j;
        live.push_back(LonaSprItem{spr, c, sp});
    }
    if (j < RARRAY_LEN(list))
        rb_ary_resize(list, j);
    LonaMapFrame mf;
    bool fusedOk = lonaMapFrameInit(mf, gm) && lonaSprFusedCheck(g_spriteCharacterClass);
    for (size_t i = 0; i < live.size(); ++i) {
        const LonaSprItem &it = live[i];
        if (fusedOk && it.sp && !it.sp->isDisposed())
            lonaFusedSpriteUpdate(mf, it.spr, it.chr, it.sp);
        else
            call0(it.spr, S_SC_update);
    }
    return list;
}

/* Game_Map#update_events (LonaRPG): drops deleted events (foreign, not nappable or not reset
 * strong), updates every event and common event, then places the summoned events. */
struct LonaEvFrame {
    VALUE gm;
    VALUE geK;
    bool interpRunning;
    bool gamePause;
    bool turnBased;
    bool idleOk;
};
static VALUE ge_npc_disabled_lona(VALUE self, int, const VALUE *, bool);
static uint32_t g_leEpoch = 0;
static VALUE g_leClass = Qnil;
static bool g_leOk = false;
static bool lonaIdleEventsOk(VALUE k, VALUE gm) {
    if (g_leEpoch == g_epoch && k == g_leClass)
        return g_leOk;
    g_leEpoch = g_epoch;
    g_leClass = k;
    g_leOk = false;
    if (NIL_P(k) || RB_SPECIAL_CONST_P(gm))
        return false;
    VALUE sup = rb_class_superclass(k);
#define LEN(id, kk, fn) if (!nativeIs(id, kk, fn)) return false;
    LEN(S_GE_update, k, ge_update_lona) LEN(S_GCB_update, sup, gcb_update_lona)
    LEN(S_GE_update_npc, k, ge_update_npc_lona) LEN(S_GCB_ucee, k, gcb_ucee_lona)
    LEN(S_GCB_update_animation, k, gcb_update_animation_lona) LEN(S_H_GCB_uapcs, k, gcb_update_animation)
    LEN(S_GCB_update_anime_count, k, gcb_update_anime_count) LEN(S_GCB_moving, k, gcb_moving)
    LEN(S_GE_update_stop, k, ge_update_stop_lona) LEN(S_GCB_turn_based, k, gcb_turn_based_lona)
    LEN(S_GE_update_npc_stop, k, ge_update_npc_stop_lona) LEN(S_GE_update_self_movement, k, ge_update_self_movement_lona)
    LEN(S_GCB_finish_turn, k, gcb_finish_turn_lona) LEN(S_GE_npc_disabled, k, ge_npc_disabled_lona)
    LEN(S_GE_check_event_trigger_auto, k, ge_check_event_trigger_auto) LEN(S_GE_cet_region, k, ge_cet_region_lona)
    LEN(S_GE_cet_over, k, ge_cet_over_lona) LEN(S_SEX_uas, k, sex_uas_lona) LEN(S_GE_sex_mode, k, ge_sex_mode_lona)
    LEN(S_GE_stop_count_threshold, k, ge_stop_count_threshold)
    LEN(S_GM_turn_based, rb_class_of(gm), gm_turn_based_lona)
#undef LEN
    if (!nativeIs(S_GCB_jumping, k, gcb_jumping) && !nativeIs(S_GCB_jumping, k, gcb_jumping_ne0))
        return false;
    Slot &ti = g_slots[S_GE_trigger_in];
    if (!(slotOk(ti, k) && ti.kind == SK_NATIVE))
        return false;
    return g_leOk = true;
}

static int lonaScanDeletedCb(VALUE key, VALUE ev, VALUE arg) {
    auto *del = (std::vector<VALUE> *)arg;
    if (NIL_P(ev))
        return ST_CONTINUE;
    if (RTEST(call0(ev, S_GE_backgroundEvent)))
        return ST_CONTINUE;
    if (RTEST(call0(ev, S_GE_deleted)))
        del->push_back(key);
    return ST_CONTINUE;
}

static int lonaUpdateEachEventCb(VALUE, VALUE ev, VALUE arg) {
    const LonaEvFrame &ef = *(const LonaEvFrame *)arg;
    if (ef.idleOk && !RB_SPECIAL_CONST_P(ev) && rb_class_of(ev) == ef.geK) {
        if (!RTEST(IV(ev, force_update)) && (ef.interpRunning || ef.gamePause))
            return ST_CONTINUE;
        if (!RTEST(IV(ev, npc)) && !RTEST(IV(ev, interpreter)) && !RTEST(IV(ev, animation)) &&
            !RTEST(IV(ev, move_route_forcing)) && !RTEST(IV(ev, over_trigger)) && !RTEST(IV(ev, step_anime)) &&
            !ef.turnBased && IV(ev, jump_count) == INT2FIX(0)) {
            VALUE t = IV(ev, trigger);
            bool trigSafe = NIL_P(t) || (FIXNUM_P(t) && t != INT2FIX(1) && t != INT2FIX(2) && t != INT2FIX(3));
            if (trigSafe) {
                VALUE mt = IV(ev, move_type);
                VALUE sc = IV(ev, stop_count);
                bool moveIdle = (mt == INT2FIX(0) || NIL_P(mt));
                if (!moveIdle && FIXNUM_P(sc)) {
                    VALUE mf = IV(ev, move_frequency);
                    if (FIXNUM_P(mf)) {
                        long thr = 30L * (5L - FIX2LONG(mf));
                        long nextSc = RTEST(IV(ev, locked)) ? FIX2LONG(sc) : (FIX2LONG(sc) + 1L);
                        if (thr > nextSc)
                            moveIdle = true;
                    }
                }
                if (moveIdle && FIXNUM_P(sc) && !nNe(IV(ev, real_x), IV(ev, x)) && !nNe(IV(ev, real_y), IV(ev, y)) &&
                    !nNe(IV(ev, pattern), IV(ev, original_pattern)) && FIXNUM_P(IV(ev, anime_count))) {
                    bool uceeNoop = RTEST(IV(ev, erased));
                    if (!uceeNoop) {
                        VALUE e = IV(ev, effects);
                        if (RB_TYPE_P(e, T_ARRAY) && rb_class_of(e) == rb_cArray && RARRAY_LEN(e) > 0) {
                            VALUE n0 = RARRAY_AREF(e, 0);
                            uceeNoop = (RB_TYPE_P(n0, T_STRING) && rb_class_of(n0) == rb_cString && RSTRING_LEN(n0) == 0);
                        }
                    }
                    if (uceeNoop && !RTEST(call0(ev, S_GE_sex_mode))) {
                        if (!RTEST(IV(ev, locked)))
                            SETIV(ev, stop_count, LONG2FIX(FIX2LONG(sc) + 1));
                        return ST_CONTINUE;
                    }
                }
            }
        }
    }
    call0(ev, S_GE_update);
    return ST_CONTINUE;
}

static VALUE gm_update_events_lona(VALUE self, int, const VALUE *, bool) {
    VALUE events = IV(self, events), common = IV(self, common_events), summ = LIV(self, "@summoned_evs");
    if (!plainHash(events) || !plainArray(common) || !plainArray(summ))
        return callOrig(self, S_GM_update_events, 0, nullptr);
    static std::vector<VALUE> delKeys;
    delKeys.clear();
    rb_hash_foreach(events, lonaScanDeletedCb, (VALUE)&delKeys);
    for (size_t i = 0; i < delKeys.size(); ++i) {
        VALUE key = delKeys[i];
        VALUE ev = rb_hash_aref(IV(self, events), key);
        if (NIL_P(ev) || RTEST(call0(ev, S_GE_backgroundEvent)) || !RTEST(call0(ev, S_GE_deleted)))
            continue;
        if (RTEST(rb_funcall(ev, LID("npc?"), 0)))
            SETLIV(self, "@npc_changed", Qtrue);
        if (RTEST(rb_funcall(ev, LID("foreign_event"), 0)) || !RTEST(rb_funcall(ev, LID("nappable?"), 0)) ||
            !RTEST(rb_funcall(ev, LID("reset_strong"), 0))) {
            rb_funcall(self, LID("delete_event_from_pos_hash"), 1, ev);
            if (RTEST(IV(ev, npc)))
                rb_funcall(self, LID("delete_npc"), 1, ev);
            rb_funcall(IV(self, events), LID("[]="), 2, key, Qnil);
            rb_funcall(IV(self, events), LID("delete"), 1, key);
        }
    }
    events = IV(self, events);
    if (plainHash(events)) {
        static VALUE geK = Qundef;
        if (geK == Qundef) {
            geK = rb_const_defined(rb_cObject, rb_intern("Game_Event")) ? rb_const_get(rb_cObject, rb_intern("Game_Event")) : Qnil;
            rb_gc_register_address(&geK);
        }
        LonaEvFrame ef;
        ef.gm = self;
        ef.geK = geK;
        ef.interpRunning = RTEST(call0(IV(self, interpreter), S_GI_running));
        ef.gamePause = RTEST(rb_gvar_get(gv_game_pause));
        ef.turnBased = RTEST(IV(self, turn_based));
        ef.idleOk = lonaIdleEventsOk(geK, self);
        rb_hash_foreach(events, lonaUpdateEachEventCb, (VALUE)&ef);
    } else {
        return callOrig(self, S_GM_update_events, 0, nullptr);
    }
    common = IV(self, common_events);
    for (long i = 0; plainArray(common) && i < RARRAY_LEN(common); ++i)
        rb_funcall(RARRAY_AREF(common, i), id_update, 0);
    for (;;) {
        VALUE s = LIV(self, "@summoned_evs");
        if (plainArray(s) ? RARRAY_LEN(s) == 0 : RTEST(rb_funcall(s, LID("empty?"), 0)))
            break;
        VALUE a = rb_funcall(s, LID("shift"), 0);
        VALUE args = plainArray(a) ? a : rb_Array(a);
        rb_funcallv(self, LID("summon_event"), (int)RARRAY_LEN(args), RARRAY_CONST_PTR(args));
        RB_GC_GUARD(args);
    }
    return Qnil;
}

/* Game_Event#screen_z_PlusRate (LonaRPG):  (@priority_type * 10 +@y*3) */
static VALUE ge_szpr_lona(VALUE self, int, const VALUE *, bool) {
    return nAdd(nMul(LIV(self, "@priority_type"), INT2FIX(10)), nMul(LIV(self, "@y"), INT2FIX(3)));
}
/* Game_Event#screen_z (LonaRPG):  return @forced_z+screen_z_PlusRate if !sex_mode?  (rest in Ruby) */
static VALUE ge_screen_z_lona(VALUE self, int, const VALUE *, bool) {
    if (!RTEST(call0(self, S_GE_sex_mode)))
        return nAdd(LIV(self, "@forced_z"), call0(self, S_GE_szpr));
    return callOrig(self, S_GE_screen_z, 0, nullptr);
}

/* Game_Actors#[] (default):
 *   return nil unless $data_actors[actor_id]
 *   @data[actor_id] ||= Game_Actor.new(actor_id) */
static VALUE gas_aref(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE id = argv[0];
    VALUE da = rb_gv_get("$data_actors");
    VALUE data = LIV(self, "@data");
    if (!FIXNUM_P(id) || !plainArray(da) || !plainArray(data) || !builtinOk(S_ARY_aref, da))
        return callOrig(self, S_GAS_aref, argc, argv);
    if (!RTEST(rb_ary_entry(da, FIX2LONG(id))))
        return Qnil;
    VALUE cur = rb_ary_entry(data, FIX2LONG(id));
    if (RTEST(cur))
        return cur;
    return callOrig(self, S_GAS_aref, argc, argv); /* first use: Game_Actor.new in Ruby */
}

/* Story_Stats#[] (LonaRPG):  @data[key] || 0 */
static VALUE ss_aref_lona(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 1);
    VALUE d = LIV(self, "@data");
    VALUE v = plainHash(d) && builtinOk(S_HSH_aref, d) ? rb_hash_aref(d, argv[0]) : rb_funcall(d, id_aref, 1, argv[0]);
    return RTEST(v) ? v : INT2FIX(0);
}

/* ActorStat#get_stat(stat_name, type=CURRENT_STAT) (LonaRPG):
 *   return 0 if @stat[stat_name].nil?
 *   @stat[stat_name][type] */
static VALUE as_get_stat_lona(VALUE self, int argc, const VALUE *argv, bool) {
    checkArity(argc, 1, 2);
    VALUE st = LIV(self, "@stat");
    if (!plainHash(st) || !builtinOk(S_HSH_aref, st))
        return callOrig(self, S_AS_get_stat, argc, argv);
    VALUE e = rb_hash_aref(st, argv[0]);
    if (NIL_P(e))
        return INT2FIX(0);
    VALUE type;
    if (argc > 1) {
        type = argv[1];
    } else {
        static uint32_t cEpoch = 0;
        static VALUE cOwner = Qnil, cVal = INT2FIX(0);
        VALUE own = g_slots[S_AS_get_stat].owner;
        if (cEpoch != g_epoch || cOwner != own) {
            cEpoch = g_epoch;
            cOwner = own;
            cVal = rb_const_get(own, LID("CURRENT_STAT"));
        }
        type = cVal;
    }
    if (plainArray(e) && FIXNUM_P(type) && builtinOk(S_ARY_aref, e))
        return rb_ary_entry(e, FIX2LONG(type));
    return rb_funcall(e, id_aref, 1, type);
}

/* Game_BattlerBase#hidden? (default):  @hidden */
static VALUE gbb_hidden(VALUE self, int, const VALUE *, bool) { return LIV(self, "@hidden"); }
/* Game_BattlerBase#exist? (default):  !hidden? */
static VALUE gbb_exist(VALUE self, int, const VALUE *, bool) { return rbool(!RTEST(call0(self, S_GBB_hidden))); }
/* Game_BattlerBase#states (default):  @states.collect {|id| $data_states[id] } */
static VALUE gbb_states(VALUE self, int, const VALUE *, bool) {
    VALUE st = LIV(self, "@states"), ds = rb_gv_get("$data_states");
    if (!plainArray(st) || !plainArray(ds) || !builtinOk(S_ARY_aref, ds))
        return callOrig(self, S_GBB_states, 0, nullptr);
    const long n = RARRAY_LEN(st);
    VALUE out = rb_ary_new_capa(n);
    for (long i = 0; i < n && i < RARRAY_LEN(st); ++i) {
        VALUE id = RARRAY_AREF(st, i);
        rb_ary_push(out, FIXNUM_P(id) ? rb_ary_entry(ds, FIX2LONG(id)) : rb_funcall(ds, id_aref, 1, id));
    }
    return out;
}
/* Game_Party#max_battle_members (default):  return 4 */
static VALUE gpa_max_battle_members(VALUE, int, const VALUE *, bool) { return INT2FIX(4); }
/* Game_Party#all_members (default):  @actors.collect {|id| $game_actors[id] } */
static VALUE gpa_all_members(VALUE self, int, const VALUE *, bool) {
    VALUE ids = LIV(self, "@actors"), ga = rb_gv_get("$game_actors");
    if (!plainArray(ids))
        return callOrig(self, S_GPA_all_members, 0, nullptr);
    const long n = RARRAY_LEN(ids);
    VALUE out = rb_ary_new_capa(n);
    for (long i = 0; i < RARRAY_LEN(ids); ++i)
        rb_ary_push(out, call1(ga, S_GAS_aref, RARRAY_AREF(ids, i)));
    return out;
}
/* Game_Party#battle_members (default):
 *   all_members[0, max_battle_members].select {|actor| actor.exist? } */
static VALUE gpa_battle_members(VALUE self, int, const VALUE *, bool) {
    VALUE all = call0(self, S_GPA_all_members);
    VALUE max = call0(self, S_GPA_max_battle_members);
    if (!plainArray(all) || !FIXNUM_P(max) || FIX2LONG(max) < 0)
        return callOrig(self, S_GPA_battle_members, 0, nullptr);
    const long n = std::min<long>(RARRAY_LEN(all), FIX2LONG(max));
    VALUE out = rb_ary_new_capa(n);
    for (long i = 0; i < n && i < RARRAY_LEN(all); ++i) {
        VALUE a = RARRAY_AREF(all, i);
        if (RTEST(call0(a, S_GBB_exist)))
            rb_ary_push(out, a);
    }
    RB_GC_GUARD(all);
    return out;
}
/* Game_Player#actor (default):  $game_party.battle_members[0] (zero-allocation fast path) */
static VALUE gpl_actor(VALUE, int, const VALUE *, bool) {
    VALUE gp = rb_gv_get("$game_party");
    if (!RB_SPECIAL_CONST_P(gp)) {
        VALUE pk = rb_class_of(gp);
        if (nativeIs(S_GPA_battle_members, pk, gpa_battle_members) &&
            nativeIs(S_GPA_all_members, pk, gpa_all_members) &&
            nativeIs(S_GPA_max_battle_members, pk, gpa_max_battle_members)) {
            VALUE ids = LIV(gp, "@actors");
            VALUE ga = rb_gv_get("$game_actors");
            if (plainArray(ids) && !RB_SPECIAL_CONST_P(ga)) {
                bool gaFast = nativeIs(S_GAS_aref, rb_class_of(ga), gas_aref);
                VALUE da = gaFast ? rb_gv_get("$data_actors") : Qnil;
                VALUE data = gaFast ? LIV(ga, "@data") : Qnil;
                bool gaArrOk = gaFast && plainArray(da) && plainArray(data) && builtinOk(S_ARY_aref, da);
                const long n = std::min<long>(RARRAY_LEN(ids), 4);
                for (long i = 0; i < n; ++i) {
                    VALUE id = RARRAY_AREF(ids, i);
                    VALUE a = Qnil;
                    if (gaArrOk && FIXNUM_P(id)) {
                        long idx = FIX2LONG(id);
                        if (RTEST(rb_ary_entry(da, idx))) {
                            a = rb_ary_entry(data, idx);
                            if (!RTEST(a))
                                a = call1(ga, S_GAS_aref, id);
                        }
                    } else {
                        a = call1(ga, S_GAS_aref, id);
                    }
                    if (!NIL_P(a)) {
                        VALUE ak = rb_class_of(a);
                        bool ex = (nativeIs(S_GBB_exist, ak, gbb_exist) && nativeIs(S_GBB_hidden, ak, gbb_hidden))
                                      ? !RTEST(LIV(a, "@hidden"))
                                      : RTEST(call0(a, S_GBB_exist));
                        if (ex)
                            return a;
                    }
                }
                return Qnil;
            }
        }
    }
    VALUE m = call0(gp, S_GPA_battle_members);
    return plainArray(m) ? rb_ary_entry(m, 0) : rb_funcall(m, id_aref, 1, INT2FIX(0));
}

/* Game_Event#npc_disabled? (LonaRPG):
 *   return false if @npc.nil? || @force_NpcAbleTrigger
 *   return false if $game_map.isOverMap
 *   return true if @npc.action_state == :stun
 *   return true if @npc.action_state == :sex
 *   return false if (normal_move_type? && !@npc.target) || [nil,:none].include?(npc.ai_state)
 *   return true */
static VALUE ge_npc_disabled_lona(VALUE self, int, const VALUE *, bool) {
    VALUE npc = IV(self, npc);
    if (NIL_P(npc) || RTEST(IV(self, force_NpcAbleTrigger)))
        return Qfalse;
    if (RTEST(call0(gameMap(), S_GM_isOverMap)))
        return Qfalse;
    VALUE as = call0(npc, S_NPC_action_state);
    if (lonaSymEq(as, "stun", LID("stun")) || lonaSymEq(as, "sex", LID("sex")))
        return Qtrue;
    if (RTEST(call0(self, S_GE_normal_move_type)) && !RTEST(call0(npc, S_NPC_target)))
        return Qfalse;
    VALUE ai = call0(npc, S_NPC_ai_state);
    if (NIL_P(ai) || ai == ID2SYM(LID("none")))
        return Qfalse;
    if (!SYMBOL_P(ai) && !FIXNUM_P(ai) && ai != Qtrue && ai != Qfalse &&
        RTEST(rb_funcall(ID2SYM(LID("none")), id_eq, 1, ai)))
        return Qfalse;
    return Qtrue;
}

/* Light_Source#refresh_xyh (Khas lights, LonaRPG's copy):
 *   @screen_x = $game_map.adjust_x(@char.real_x)*32-@width_offset + @offset[@char.direction][0] - $game_map.screen.shake
 *   @screen_y = $game_map.adjust_y(@char.real_y)*32-@height_offset + @offset[@char.direction][1] */
static VALUE lonaOffsetAt(VALUE self, VALUE dir, long k) {
    VALUE off = LIV(self, "@offset");
    VALUE od = plainHash(off) && builtinOk(S_HSH_aref, off) ? rb_hash_aref(off, dir) : rb_funcall(off, id_aref, 1, dir);
    return plainArray(od) && builtinOk(S_ARY_aref, od) ? rb_ary_entry(od, k) : rb_funcall(od, id_aref, 1, LONG2FIX(k));
}
static VALUE ls_refresh_xyh(VALUE self, int, const VALUE *, bool) {
    VALUE gm = gameMap();
    VALUE c = LIV(self, "@char");
    VALUE dir = call0(c, S_GCB_direction);
    VALUE ax = call1(gm, S_GM_adjust_x, IV(c, real_x));
    VALUE sx = nAdd(nSub(nMul(ax, INT2FIX(32)), LIV(self, "@width_offset")), lonaOffsetAt(self, dir, 0));
    sx = nSub(sx, rb_funcall(rb_funcall(gm, LID("screen"), 0), LID("shake"), 0));
    SETLIV(self, "@screen_x", sx);
    VALUE ay = call1(gm, S_GM_adjust_y, IV(c, real_y));
    VALUE sy = nAdd(nSub(nMul(ay, INT2FIX(32)), LIV(self, "@height_offset")), lonaOffsetAt(self, dir, 1));
    SETLIV(self, "@screen_y", sy);
    return sy;
}

/* LonaRPG's input chain, in one call. Input.press?/trigger? (its gamepad script):
 *   if WolfPad.keyboard_key?(button) then vxa_press?(button)
 *   elsif WolfPad.press?(button) then WolfPad.press?(button)   (key_holds(button, 0) > 0; trigger?: == 1)
 *   else vxa_press?(button) end
 * WolfPad.keyboard_key?(b) = !@keys.has_key?(b); key_holds(s, i) = 0 if keyboard_key? or @keys[s] < 0,
 * else @holds[i, @keys[s]]. vxa_press?/vxa_trigger? are Hime's full-keyboard press?/trigger? over
 * @pressed/@triggered (256 entries), SYM_KEYS and KEYMAP. Installed by vxace_map_speedups.rb only
 * after every one of those method texts was checked; anything unusual takes the game's own methods. */
static VALUE g_lonaInput = Qnil, g_lonaWolf = Qnil, g_lonaSymKeys = Qnil, g_lonaKeymap = Qnil;
static ID g_lonaPressOrig, g_lonaTriggerOrig;
static unsigned long g_lonaInputFast = 0, g_lonaInputSlow = 0;

/* -1: not a plain case (caller falls back); else the hold count for pad 0. -2: a keyboard key. */
static long lonaWolfHolds(VALUE button) {
    VALUE keys = rb_ivar_get(g_lonaWolf, LID("@keys"));
    if (!plainHash(keys))
        return -1;
    VALUE idx = rb_hash_lookup2(keys, button, Qundef);
    if (idx == Qundef)
        return -2;
    if (!FIXNUM_P(idx))
        return -1;
    if (FIX2LONG(idx) < 0)
        return 0;
    VALUE holds = rb_ivar_get(g_lonaWolf, LID("@holds"));
    VALUE v = rb_funcall(holds, id_aref, 2, INT2FIX(0), idx);
    return FIXNUM_P(v) ? FIX2LONG(v) : -1;
}
static VALUE lonaInputCall(VALUE self, VALUE button, bool trigger, int depth);
/* Hime's press?/trigger?; Qundef when the case is not a plain one. */
static VALUE lonaHime(VALUE keys, bool trigger, int depth) {
    VALUE pre = rb_ivar_get(g_lonaInput, LID("@pressed")), tri = rb_ivar_get(g_lonaInput, LID("@triggered"));
    if (!plainArray(pre) || !plainArray(tri) || depth > 4)
        return Qundef;
    auto pressAt = [&](long k) -> VALUE {
        VALUE p = rb_ary_entry(pre, k);
        if (!RTEST(p)) return p;
        return RTEST(rb_ary_entry(tri, k)) ? Qfalse : Qtrue;
    };
    if (FIXNUM_P(keys))
        return trigger ? rb_ary_entry(tri, FIX2LONG(keys)) : pressAt(FIX2LONG(keys));
    if (plainArray(keys)) {
        for (long i = 0; i < RARRAY_LEN(keys); ++i) {
            VALUE k = RARRAY_AREF(keys, i);
            VALUE r;
            if (trigger) {
                if (!FIXNUM_P(k)) return Qundef;
                r = rb_ary_entry(tri, FIX2LONG(k));
            } else {
                /* Hime's press? asks self.press? for each: the whole chain again */
                r = lonaInputCall(g_lonaInput, k, false, depth + 1);
            }
            if (RTEST(r)) return Qtrue;
        }
        return Qfalse;
    }
    if (SYMBOL_P(keys)) {
        if (!plainHash(g_lonaSymKeys) || !plainHash(g_lonaKeymap))
            return Qundef;
        VALUE list = rb_hash_lookup2(g_lonaSymKeys, keys, Qundef);
        if (list != Qundef) {
            if (!plainArray(list)) return Qundef;
            for (long i = 0; i < RARRAY_LEN(list); ++i) {
                VALUE k = RARRAY_AREF(list, i);
                if (!FIXNUM_P(k)) return Qundef;
                if (k == INT2FIX(0)) continue;
                long n = FIX2LONG(k);
                if (trigger ? RTEST(rb_ary_entry(tri, n)) : (RTEST(rb_ary_entry(pre, n)) && !RTEST(rb_ary_entry(tri, n))))
                    return Qtrue;
            }
            return Qfalse;
        }
        VALUE k = rb_hash_lookup2(g_lonaKeymap, keys, Qundef);
        if (k == Qundef) return Qfalse;
        if (!FIXNUM_P(k)) return Qundef;
        return trigger ? rb_ary_entry(tri, FIX2LONG(k)) : pressAt(FIX2LONG(k));
    }
    return Qundef;
}
static VALUE lonaInputCall(VALUE self, VALUE button, bool trigger, int depth) {
    long h = lonaWolfHolds(button);
    if (h != -1 && h != -2 && (trigger ? h == 1 : h > 0)) {
        ++g_lonaInputFast;
        return Qtrue;
    }
    if (h != -1) {
        VALUE r = lonaHime(button, trigger, depth);
        if (r != Qundef) {
            ++g_lonaInputFast;
            return r;
        }
    }
    ++g_lonaInputSlow;
    return rb_funcall(self, trigger ? g_lonaTriggerOrig : g_lonaPressOrig, 1, button);
}
static VALUE lona_input_press(VALUE self, VALUE button) { return lonaInputCall(self, button, false, 0); }
static VALUE lona_input_trigger(VALUE self, VALUE button) { return lonaInputCall(self, button, true, 0); }
/* HardRPGNative.lona_input_install(Input, WolfPad, press_alias, trigger_alias) */
static VALUE nev_lona_input_install(VALUE, VALUE input, VALUE wolf, VALUE pressOrig, VALUE triggerOrig) {
    g_lonaInput = input;
    g_lonaWolf = wolf;
    rb_gc_register_address(&g_lonaInput);
    rb_gc_register_address(&g_lonaWolf);
    g_lonaSymKeys = rb_const_get_at(input, LID("SYM_KEYS"));
    g_lonaKeymap = rb_const_get_at(input, LID("KEYMAP"));
    rb_gc_register_address(&g_lonaSymKeys);
    rb_gc_register_address(&g_lonaKeymap);
    g_lonaPressOrig = SYM2ID(pressOrig);
    g_lonaTriggerOrig = SYM2ID(triggerOrig);
    rb_define_singleton_method(input, "press?", RUBY_METHOD_FUNC(lona_input_press), 1);
    rb_define_singleton_method(input, "trigger?", RUBY_METHOD_FUNC(lona_input_trigger), 1);
    return Qtrue;
}
static VALUE nev_lona_input_stats(VALUE) {
    char b[64];
    snprintf(b, sizeof b, "fast=%lu slow=%lu", g_lonaInputFast, g_lonaInputSlow);
    return rb_str_new_cstr(b);
}

#define ND(slot, var, fn, sup) {slot, var, fn, sup, -1, -1, 0, 0, -1, -1}
#define NDS(slot, var, fn, sup, alt) {slot, var, fn, sup, alt, -1, 0, 0, -1, -1}
#define ND3(slot, var, fn, sup, alt, alt2) {slot, var, fn, sup, alt, alt2, 0, 0, -1, -1}
#define NDA(slot, var, fn, sup, lo, hi) {slot, var, fn, sup, -1, -1, lo, hi, -1, -1}
#define NDW(slot, var, fn, helper, base) {slot, var, fn, KEEP, -1, -1, 0, 0, helper, base}
#define NDWA(slot, var, fn, helper, base, lo, hi) {slot, var, fn, KEEP, -1, -1, lo, hi, helper, base}
static const NativeDef g_natives[] = {
    ND(S_GCB_moving, "", gcb_moving, -1),
    ND(S_GCB_jumping, "", gcb_jumping, -1),
    ND(S_GCB_jumping, "ne0", gcb_jumping_ne0, -1),
    ND(S_GCB_stopping, "", gcb_stopping, -1),
    ND(S_GCB_real_move_speed, "", gcb_real_move_speed, -1),
    ND(S_GCB_real_move_speed, "sw", gcb_real_move_speed_sw, -1),
    ND(S_GCB_distance_per_frame, "", gcb_distance_per_frame, -1),
    ND(S_GCB_dash, "", gcb_dash, -1),
    ND(S_GCB_object_character, "", gcb_object_character, -1),
    ND(S_GCB_shift_y, "", gcb_shift_y, -1),
    ND(S_GCB_jump_height, "", gcb_jump_height, -1),
    ND(S_GCB_screen_x, "", gcb_screen_x, -1),
    ND(S_GCB_screen_y, "", gcb_screen_y, -1),
    ND(S_GCB_screen_z, "", gcb_screen_z, -1),
    ND(S_GCB_normal_priority, "", gcb_normal_priority, -1),
    ND(S_GCB_update, "", gcb_update, -1),
    ND(S_GCB_update_move, "", gcb_update_move, -1),
    ND(S_GCB_update_stop, "", gcb_update_stop, -1),
    ND(S_GCB_update_animation, "", gcb_update_animation, -1),
    ND(S_GCB_update_anime_count, "", gcb_update_anime_count, -1),
    ND(S_GCB_update_anime_pattern, "", gcb_update_anime_pattern, -1),
    ND(S_GC_update_stop, "", gc_update_stop, S_GCB_update_stop),
    /* With the symbol encounter / MINTO light scripts, `super` from Game_Event#update reaches
     * Game_Character#update or Add_Game_Event_Light#update instead of Game_CharacterBase#update. */
    ND3(S_GE_update, "", ge_update, S_GCB_update, S_GC_update, S_AGEL_update),
    ND(S_GE_update_stop, "", ge_update_stop, S_GC_update_stop),
    ND(S_GE_update_self_movement, "", ge_update_self_movement, -1),
    NDA(S_GE_near_the_screen, "", ge_near_the_screen, -1, 0, 2),
    ND(S_GE_stop_count_threshold, "", ge_stop_count_threshold, -1),
    ND(S_GE_check_event_trigger_auto, "", ge_check_event_trigger_auto, -1),
    NDA(S_GM_adjust_x, "", gm_adjust_x, -1, 1, 1),
    NDA(S_GM_adjust_y, "", gm_adjust_y, -1, 1, 1),
    ND(S_GM_loop_horizontal, "", gm_loop_horizontal, -1),
    ND(S_GM_loop_vertical, "", gm_loop_vertical, -1),
    ND(S_GM_width, "", gm_width, -1),
    ND(S_GM_height, "", gm_height, -1),
    ND(S_GM_screen_tile_x, "", gm_screen_tile_x, -1),
    ND(S_GM_screen_tile_y, "", gm_screen_tile_y, -1),
    ND(S_GM_update_events, "", gm_update_events, -1),
    ND(S_GM_setup_autorun_common_event, "", gm_setup_autorun_common_event, -1),
    ND(S_GVH_screen_y, "", gvh_screen_y, S_GCB_screen_y),
    /* Event Jitter Fix */
    ND(S_GM_display_x, "jitter", gm_display_x_jitter, -1),
    ND(S_GM_display_y, "jitter", gm_display_y_jitter, -1),
    NDA(S_GM_adjust_x, "jitter", gm_adjust_x_jitter, -1, 1, 1),
    NDA(S_GM_adjust_y, "jitter", gm_adjust_y_jitter, -1, 1, 1),
    /* Yanfly Ace Core Engine */
    NDA(S_GE_near_the_screen, "yanfly", ge_near_the_screen_yanfly, -1, 0, 2),
    /* The default near_the_screen? with other default margins */
    NDA(S_GE_near_the_screen, "margins", ge_near_the_screen_margins, -1, 0, 2),
    /* LISA's shift_y; Galv's Region Effects */
    ND(S_GCB_shift_y, "lisa", gcb_shift_y_lisa, -1),
    NDW(S_GM_update_events, "galv", gm_update_events_galv, S_H_GM_ue_galv, S_GM_update_events),
    NDW(S_SM_update_characters, "galv", sm_update_characters_galv, S_H_SM_uc_galv, S_SM_update_characters),
    /* DMO Parallax Animation's screen_z wrapper */
    NDWA(S_GCB_screen_z, "dmo", gcb_screen_z_dmo, S_H_GCB_sz_dmo, S_GCB_screen_z, 0, 1),
    /* Victor Engine Character Control */
    ND(S_GCB_update_animation, "vic", gcb_update_animation_vic, -1),
    NDW(S_GCB_update_anime_count, "vic", gcb_update_anime_count_vic, S_H_GCB_uac_vic, S_GCB_update_anime_count),
    NDW(S_GCB_update_anime_pattern, "vic", gcb_update_anime_pattern_vic, S_H_GCB_uap_vic, S_GCB_update_anime_pattern),
    NDW(S_GCB_update_stop, "vic", gcb_update_stop_vic, S_H_GCB_us_vic, S_GCB_update_stop),
    NDW(S_SC_graphic_changed, "vic", sc_graphic_changed_vic, S_H_SC_gc_vic, S_SC_graphic_changed),
    /* keyboard scripts (Hime's Any Key Pressed Check, Zale's Keyboard Manager) */
    ND(S_IN_update_hime, "hime", in_update_hime, -1),
    ND(S_IN_update_zale, "zale", in_update_zale, -1),
    /* LonaRPG */
    ND(S_IN_update_lona, "lona", in_update_lona, -1),
    ND(S_GE_cpc, "lona", ge_cpc_lona, -1),
    ND(S_GE_use_chs, "lona", ge_use_chs_lona, -1),
    ND(S_GE_sex_mode, "lona", ge_sex_mode_lona, -1),
    ND(S_GE_character_index_lona, "lona", ge_character_index_lona, -1),
    ND(S_GI_running, "", gi_running, -1),
    ND(S_SC_need_update, "lona", sc_need_update_lona, -1),
    ND(S_SC_update_tone, "lona", sc_update_tone_lona, -1),
    ND(S_SC_graphic_changed, "lona", sc_graphic_changed_lona, -1),
    ND(S_GE_deleted, "lona", ge_deleted_lona, -1),
    ND(S_GCB_screen_x, "lona", gcb_screen_x_lona, -1),
    ND(S_GCB_screen_y, "lona", gcb_screen_y_lona, -1),
    ND(S_GCB_screen_y_common, "lona", gcb_screen_y_common_lona, -1),
    ND(S_GCB_screen_y_sample, "lona", gcb_screen_y_sample_lona, -1),
    NDA(S_GD_calculate_date, "lona", gd_calculate_date_lona, -1, 0, 1),
    ND(S_SB_update, "lona", sb_update_lona, -1),
    ND(S_SC_update, "lona", sc_update_lona, S_SB_update),
    ND(S_SC_update_bitmap, "lona", sc_update_bitmap_lona, -1),
    ND(S_SC_update_src_rect, "lona", sc_update_src_rect_lona, -1),
    ND(S_SC_update_position, "lona", sc_update_position_lona, -1),
    ND(S_SC_update_other, "lona", sc_update_other_lona, -1),
    ND(S_SC_update_other_ex, "lona", sc_update_other_ex_lona, -1),
    ND(S_SC_update_balloon, "lona", sc_update_balloon_lona, -1),
    ND(S_SC_setup_new_effect, "lona", sc_setup_new_effect_lona, -1),
    ND(S_GE_update, "lona", ge_update_lona, S_GCB_update),
    ND(S_GCB_update, "lona", gcb_update_lona, -1),
    ND(S_GCB_ucee, "lona", gcb_ucee_lona, -1),
    NDW(S_GCB_update_animation, "lona", gcb_update_animation_lona, S_H_GCB_uapcs, S_GCB_update_animation),
    ND(S_GE_update_npc, "lona", ge_update_npc_lona, -1),
    ND(S_GE_npc_disabled, "lona", ge_npc_disabled_lona, -1),
    NDA(S_GE_trigger_in, "lona", ge_trigger_in_lona, -1, 1, 1),
    ND(S_GE_cet_region, "lona", ge_cet_region_lona, -1),
    NDA(S_GE_cet_over, "lona", ge_cet_over_lona, -1, 2, 2),
    ND(S_SEX_uas, "lona", sex_uas_lona, -1),
    ND(S_GE_update_npc_stop, "lona", ge_update_npc_stop_lona, -1),
    ND(S_GE_update_self_movement, "lona", ge_update_self_movement_lona, -1),
    ND(S_GM_turn_based, "lona", gm_turn_based_lona, -1),
    ND(S_GCB_turn_based, "lona", gcb_turn_based_lona, -1),
    ND(S_GCB_finish_turn, "lona", gcb_finish_turn_lona, -1),
    ND(S_GE_update_stop, "lona", ge_update_stop_lona, -1),
    ND(S_SM_update_characters, "lona", sm_update_characters_lona, -1),
    ND(S_GM_update_events, "lona", gm_update_events_lona, -1),
    ND(S_GE_szpr, "lona", ge_szpr_lona, -1),
    ND(S_GE_screen_z, "lona", ge_screen_z_lona, -1),
    NDA(S_GAS_aref, "", gas_aref, -1, 1, 1),
    NDA(S_SS_aref, "lona", ss_aref_lona, -1, 1, 1),
    NDA(S_AS_get_stat, "lona", as_get_stat_lona, -1, 1, 2),
    ND(S_GBB_hidden, "", gbb_hidden, -1),
    ND(S_GBB_states, "", gbb_states, -1),
    ND(S_GBB_exist, "", gbb_exist, -1),
    ND(S_GPA_max_battle_members, "", gpa_max_battle_members, -1),
    ND(S_GPA_all_members, "", gpa_all_members, -1),
    ND(S_GPA_battle_members, "", gpa_battle_members, -1),
    ND(S_GPL_actor, "", gpl_actor, -1),
    ND(S_GE_update_delete_frame, "lona", ge_update_delete_frame_lona, -1),
    ND(S_GE_update_npc_dodge_and_aggro, "lona", ge_update_npc_dodge_and_aggro_lona, -1),
    ND(S_GE_update_npc_sensor, "lona", ge_update_npc_sensor_lona, -1),
    ND(S_GE_sensor_stop_count_threshold, "lona", ge_sensor_stop_count_threshold_lona, -1),
    ND(S_GE_update_dodge, "lona", ge_update_dodge_lona, -1),
    ND(S_NPC_is_fatigue, "lona", npc_is_fatigue_lona, -1),
    ND(S_NPC_update_frame, "lona", npc_update_frame_lona, -1),
    ND(S_NPC_update_state_frames, "lona", npc_update_state_frames_lona, -1),
    ND(S_BS_update_stun, "lona", bs_update_stun_lona, -1),
    NDA(S_CHS_set_char_block_height, "lona", chs_set_char_block_height_lona, -1, 1, 1),
    NDA(S_CHS_set_char_block_width, "lona", chs_set_char_block_width_lona, -1, 1, 1),
    ND(S_GE_normal_move_type, "lona", ge_normal_move_type_lona, -1),
    ND(S_GE_update_anime_pattern, "lona", ge_update_anime_pattern_lona, -1),
    ND(S_GCB_update_move, "lona", gcb_update_move_lona, -1),
    ND(S_LS_refresh_xyh, "khas", ls_refresh_xyh, -1),
    ND(S_SB_update, "", sb_update, S_SPR_update),
    ND(S_SB_animation, "", sb_animation, -1),
    ND(S_SB_update_animation, "", sb_update_animation, -1),
    ND(S_SC_update, "", sc_update, S_SB_update),
    ND(S_SC_update_bitmap, "", sc_update_bitmap, -1),
    ND(S_SC_graphic_changed, "", sc_graphic_changed, -1),
    ND(S_SC_update_src_rect, "", sc_update_src_rect, -1),
    ND(S_SC_update_position, "jp", sc_update_position_jp, -1),
    ND(S_SC_update_position, "en", sc_update_position_en, -1),
    /* Enterbrain's VXAce_SP1 wraps the Japanese default (alias vxace_sp1_update_position). */
    NDW(S_SC_update_position, "sp1", sc_update_position_sp1, S_SC_sp1_orig, S_SC_update_position),
    ND(S_SC_update_other, "", sc_update_other, -1),
    ND(S_SC_update_balloon, "", sc_update_balloon, -1),
    ND(S_SC_setup_new_effect, "", sc_setup_new_effect, -1),
    NDA(S_SC_move_animation, "", sc_move_animation, -1, 2, 2),
    ND(S_SM_update_characters, "", sm_update_characters, -1),
    /* symbol encounter */
    NDW(S_GC_update, "symbol", gc_update_symbol, S_H_GC_update_symbol, S_GCB_update),
    ND(S_GC_update_symbol_opacity, "symbol", gc_update_symbol_opacity, -1),
    ND(S_GE_update_symbol_opacity, "symbol", ge_update_symbol_opacity, -1),
    NDW(S_GE_update, "symbol", ge_update_symbol, S_H_GE_update_symbol, S_GE_update),
    NDW(S_GE_update_self_movement, "symbol", ge_update_self_movement_symbol, S_H_GE_usm_symbol,
        S_GE_update_self_movement),
    /* CACAO */
    ND(S_GE_update_self_movement, "cacao", ge_update_self_movement_cacao, -1),
    ND(S_GE_self_movable, "cacao", ge_self_movable_cacao, -1),
    /* 8-direction */
    NDA(S_GV_aref, "", gv_aref, -1, 1, 1),
    NDA(S_GSW_aref, "", gsw_aref, -1, 1, 1),
    /* Yanfly's Stop All Movement */
    ND(S_SW_stop_npc, "yanfly", sw_stop_npc_yanfly, -1),
    ND(S_GE_update_self_movement, "yanfly", ge_update_self_movement_yanfly, -1),
    ND(S_GE_update_self_movement, "always", ge_update_self_movement_always, -1),
    /* passability */
    NDA(S_GCB_passable, "", gcb_passable, -1, 3, 3),
    NDA(S_GCB_map_passable, "", gcb_map_passable, -1, 3, 3),
    NDA(S_GCB_debug_through, "", gcb_debug_through, -1, 0, 0),
    NDA(S_GCB_reverse_dir, "", gcb_reverse_dir, -1, 1, 1),
    NDA(S_GCB_cw_characters, "", gcb_cw_characters, -1, 2, 2),
    NDA(S_GCB_cw_events, "", gcb_cw_events, -1, 2, 2),
    NDA(S_GCB_cw_vehicles, "", gcb_cw_vehicles, -1, 2, 2),
    NDA(S_GCB_pos, "", gcb_pos, -1, 2, 2),
    NDA(S_GCB_pos_nt, "", gcb_pos_nt, -1, 2, 2),
    NDA(S_GVH_pos, "", gvh_pos, S_GCB_pos, 2, 2),
    NDA(S_GE_cw_characters, "", ge_cw_characters, S_GCB_cw_characters, 2, 2),
    NDA(S_GE_cw_player, "", ge_cw_player, -1, 2, 2),
    NDA(S_GP_map_passable, "", gp_map_passable, S_GCB_map_passable, 3, 3),
    NDA(S_GP_debug_through, "", gp_debug_through, -1, 0, 0),
    NDA(S_GP_collide, "", gp_collide, -1, 2, 2),
    NDA(S_GM_passable, "", gm_passable, -1, 3, 3),
    NDA(S_GM_check_passage, "", gm_check_passage, -1, 3, 3),
    NDA(S_GM_all_tiles, "", gm_all_tiles, -1, 2, 2),
    NDA(S_GM_layered_tiles, "", gm_layered_tiles, -1, 2, 2),
    NDA(S_GM_tile_id, "", gm_tile_id, -1, 3, 3),
    NDA(S_GM_tile_events_xy, "", gm_tile_events_xy, -1, 2, 2),
    NDA(S_GM_tileset, "", gm_tileset, -1, 0, 0),
    NDA(S_GM_events_xy_nt, "", gm_events_xy_nt, -1, 2, 2),
    NDA(S_GM_valid, "", gm_valid, -1, 2, 2),
    NDA(S_GM_round_x, "", gm_round_x, -1, 1, 1),
    NDA(S_GM_round_y, "", gm_round_y, -1, 1, 1),
    NDA(S_GM_round_x_wd, "", gm_round_x_wd, -1, 2, 2),
    NDA(S_GM_round_y_wd, "", gm_round_y_wd, -1, 2, 2),
    NDA(S_GM_boat, "", gm_boat, -1, 0, 0),
    NDA(S_GM_ship, "", gm_ship, -1, 0, 0),
    NDW(S_GCB_real_move_speed, "8dir", gcb_real_move_speed_8dir, S_H_GCB_rms_8dir, S_GCB_real_move_speed),
    /* kure */
    ND(S_GCB_screen_z, "kure", gcb_screen_z_kure, -1),
    /* MOG Anti Lag */
    NDW(S_GE_update, "mog", ge_update_mog, S_H_GE_update_mog, S_GE_update),
    ND(S_GE_update_anti_lag, "mog", ge_update_anti_lag, -1),
    ND(S_GE_anti_lag_on_screen, "mog", ge_anti_lag_event_on_screen, -1),
    ND(S_SC_check_can_update_sprite, "mog", sc_check_can_update_sprite, -1),
    NDW(S_SC_update, "mog", sc_update_mog, S_H_SC_update_mog, S_SC_update),
    /* CanariAlternate Multilayer */
    ND(S_SC_update_junction_sprite, "ml", sc_update_junction_sprite_ml, -1),
    ND(S_SC_reset_sprite_origin, "ml", sc_reset_sprite_origin_ml, -1),
    ND(S_SC_dispose_junction_sprites, "ml", sc_dispose_junction_sprites_ml, -1),
    ND(S_SC_multi_viewport, "ml", sc_multi_viewport_ml, -1),
    ND(S_SM_update_characters, "ml", sm_update_characters_ml, -1),
    NDS(S_SC_update, "ml", sc_update_ml, S_SB_update, S_ALS_update),
    ND(S_SC_update_tile_src_rect, "ml", sc_update_tile_src_rect_ml, -1),
    ND(S_SC_update_animation, "ml", sc_update_animation_ml, -1),
    ND(S_GM_update_events, "ml", gm_update_events_ml, -1),
    NDW(S_GCB_update, "ml", gcb_update_ml, S_H_GCB_u_ml, S_GCB_update),
    /* star aura effect */
    NDA(S_SPR_star_aura_effects_update, "aura", spr_star_aura_effects_update, -1, 1, 1),
    NDW(S_SC_update, "aura", sc_update_aura, S_H_SC_u_aura, S_SC_update),
    /* Random Add Animation & MOG Damage Popup */
    NDW(S_SB_animation, "rand_ani", sb_animation_rand, S_H_SB_ani_rand, S_SB_animation),
    NDW(S_SB_update, "mog_dmg", sb_update_mog_dmg, S_H_SB_u_mog_dmg, S_SB_update),
    ND(S_SB_update_damage_popup, "mog_dmg", sb_update_damage_popup_mog, -1),
    /* MINTO Light Script */
    ND(S_ALS_update, "minto", als_update_minto, S_SB_update),
    NDS(S_AGEL_update, "minto", agel_update_minto, S_GCB_update, S_GC_update),
};
#undef ND
#undef NDS
#undef ND3
#undef NDA
#undef NDW
#undef NDWA
static constexpr int N_NATIVES = sizeof(g_natives) / sizeof(g_natives[0]);

/* The Ruby method of each native: bound to that native, so an alias a script makes of it
 * keeps running it after a wrapper takes over the slot. */
template <int I>
static VALUE entry(int argc, VALUE *argv, VALUE self) {
    const NativeDef &d = g_natives[I];
    checkArity(argc, d.lo, d.hi);
    return d.fn(self, argc, argv, true);
}
template <size_t... Is>
static std::array<RubyMethod, sizeof...(Is)> makeEntries(std::index_sequence<Is...>) {
    return {{entry<(int)Is>...}};
}
static const std::array<RubyMethod, N_NATIVES> g_entries = makeEntries(std::make_index_sequence<N_NATIVES>{});

static int slotByName(const char *owner, const char *name) {
    for (int i = 0; i < S_COUNT; ++i)
        if (g_slots[i].owner_name && !strcmp(g_slots[i].owner_name, owner) && !strcmp(g_slots[i].name, name))
            return i;
    return -1;
}

static VALUE instanceMethod(VALUE klass, ID mid) {
    return rb_funcall(klass, id_instance_method, 1, ID2SYM(mid));
}

/* HardRPGNative.replace(klass, :name, variant): swap in the native method. A wrapper variant
 * also takes the alias it calls (helper slot), which must point to the base slot's native. */
static VALUE nev_replace(int argc, VALUE *argv, VALUE) {
    checkArity(argc, 3, 4);
    VALUE klass = argv[0], name = argv[1], variant = argv[2];
    /* The owner's name as STOCK writes it ("Input.self" for Input's singleton class). */
    const char *cname = argc > 3 && !NIL_P(argv[3]) ? StringValueCStr(argv[3]) : rb_class2name(klass);
    const char *mname = rb_id2name(SYM2ID(name));
    const char *var = StringValueCStr(variant);
    for (int i = 0; i < N_NATIVES; ++i) {
        const NativeDef &d = g_natives[i];
        int slot = d.slot;
        Slot &s = g_slots[slot];
        if (!s.owner_name || strcmp(s.owner_name, cname) || strcmp(s.name, mname) || strcmp(d.variant, var))
            continue;
        if (d.helper >= 0) {
            Slot &b = g_slots[d.base], &h = g_slots[d.helper];
            if (b.kind != SK_NATIVE || h.kind != SK_NONE)
                return Qfalse;
            VALUE um = instanceMethod(klass, h.mid);
            h.kind = SK_NATIVE;
            h.native = b.native;
            h.noArgs = b.noArgs;
            h.superSlot = -1;
            h.superFrom = b.superSlot >= 0 ? d.base : -1;
            h.owner = rb_funcall(um, rb_intern("owner"), 0);
            h.expect = instanceMethod(h.owner, h.mid);
            rb_gc_register_mark_object(h.expect);
            /* The script's own Ruby body, for the natives that fall back to it. */
            g_orig[d.helper] = rb_intern((std::string("__nev_") + var + "_" + s.name).c_str());
            rb_alias(klass, g_orig[d.helper], s.mid);
            rb_funcall(klass, rb_intern("send"), 2, ID2SYM(rb_intern("private")), ID2SYM(g_orig[d.helper]));
        } else {
            /* A script variant keeps its own Ruby body apart from the default's. */
            g_orig[slot] = *var ? rb_intern((std::string("__nev_orig_") + var + "_" + s.name).c_str()) : origId(slot);
            rb_alias(klass, g_orig[slot], s.mid);
            rb_funcall(klass, rb_intern("send"), 2, ID2SYM(rb_intern("private")), ID2SYM(g_orig[slot]));
        }
        rb_define_method(klass, mname, RUBY_METHOD_FUNC(g_entries[i]), -1);
        s.kind = SK_NATIVE;
        s.native = d.fn;
        s.noArgs = d.lo == 0;
        if (d.superSlot != KEEP) {
            s.superSlot = d.superSlot;
            s.superAlt = d.superAlt;
            s.superAlt2 = d.superAlt2;
        }
        s.owner = klass;
        s.expect = instanceMethod(klass, s.mid);
        rb_gc_register_mark_object(s.expect);
        g_epoch++;
        return Qtrue;
    }
    return Qfalse;
}

/* HardRPGNative.attr(klass, :name): the stock attr_reader may be read directly. */
static VALUE nev_attr(VALUE, VALUE klass, VALUE name) {
    int slot = slotByName(rb_class2name(klass), rb_id2name(SYM2ID(name)));
    if (slot < 0)
        return Qfalse;
    Slot &s = g_slots[slot];
    s.kind = SK_ATTR;
    s.ivar = rb_intern((std::string("@") + s.name).c_str());
    s.owner = klass;
    s.expect = instanceMethod(klass, s.mid);
    rb_gc_register_mark_object(s.expect);
    g_epoch++;
    return Qtrue;
}

static VALUE nev_bump(VALUE) {
    g_epoch++;
    return Qnil;
}

static VALUE nev_stats(VALUE) {
    VALUE h = rb_hash_new();
    for (int i = 0; i < S_COUNT; ++i) {
        Slot &s = g_slots[i];
        if (!s.owner_name || (!s.direct && !s.viaRuby && s.kind == SK_NONE))
            continue;
        std::string k = std::string(s.owner_name) + "#" + s.name;
        const char *kind = s.kind == SK_NATIVE ? "native" : s.kind == SK_ATTR ? "attr" : s.kind == SK_ENGINE ? "engine" : s.kind == SK_KNOWN ? "known" : "ruby";
        rb_hash_aset(h, rb_str_new_cstr(k.c_str()),
                     rb_ary_new_from_args(4, rb_str_new_cstr(kind), UINT2NUM(s.direct), UINT2NUM(s.viaRuby),
                                          UINT2NUM(s.viaAlt)));
    }
    return h;
}
/* HardRPGNative.known(klass, :name): a script method with known text, checked but run in Ruby. */
static VALUE nev_known(VALUE, VALUE klass, VALUE name) {
    int slot = slotByName(rb_class2name(klass), rb_id2name(SYM2ID(name)));
    if (slot < 0)
        return Qfalse;
    Slot &s = g_slots[slot];
    if (s.kind != SK_NONE)
        return Qfalse;
    s.kind = SK_KNOWN;
    s.owner = klass;
    s.expect = instanceMethod(klass, s.mid);
    rb_gc_register_mark_object(s.expect);
    g_epoch++;
    return Qtrue;
}
/* Timing tests only: HardRPGNative.set_option("viewport_same_skip", bool). */
static VALUE nev_set_option(VALUE, VALUE name, VALUE val) {
    std::string n = StringValueCStr(name);
    if (n == "viewport_same_skip")
        g_viewportSameSkip = RTEST(val);
    else if (n == "offscreen_skip") {
        g_offscreenSkip = RTEST(val);
        if (g_offscreenSkip && NIL_P(g_spriteCharacterClass)) {
            g_spriteCharacterClass = rb_path2class("Sprite_Character");
            rb_gc_register_address(&g_spriteCharacterClass);
        }
    }
    else if (n == "steady_skip") {
        g_steadySkip = RTEST(val) && !NIL_P(g_steadyCharClasses);
        g_steady.clear();
        g_steadyEpoch = 0;
    }
    else if (n == "shadow_park") {
        if (NIL_P(g_shadowClass))
            rb_gc_register_address(&g_shadowClass);
        g_shadowClass = RTEST(val) ? rb_path2class("Sprite_Shadow") : Qnil;
        hardrpgShadowParkHook = RTEST(val) ? parkShadow : nullptr;
    }
    else if (n == "hudell_direct") {
        if (NIL_P(g_hudellClasses))
            rb_gc_register_address(&g_hudellClasses);
        g_hudellDirect = RB_TYPE_P(val, T_ARRAY) && RARRAY_LEN(val) > 0;
        g_hudellClasses = g_hudellDirect ? rb_ary_dup(val) : Qnil;
    }
    else if (n == "park_guard_hudell")
        g_parkGuardHudell = RTEST(val);
    else if (n == "park_guard_aura")
        g_parkGuardAura = RTEST(val);
    else if (n == "park_guard_minto_light") {
        g_parkGuardMintoLight = RTEST(val);
        if (g_parkGuardMintoLight)
            ensureGamePlayerClass();
    }
    else if (n == "near_the_screen_margins") {
        Check_Type(val, T_ARRAY);
        if (RARRAY_LEN(val) != 2 || !FIXNUM_P(rb_ary_entry(val, 0)) || !FIXNUM_P(rb_ary_entry(val, 1)))
            rb_raise(rb_eArgError, "near_the_screen_margins wants [dx, dy]");
        g_nearDx = rb_ary_entry(val, 0);
        g_nearDy = rb_ary_entry(val, 1);
    }
    else if (n == "real_move_speed_switch") {
        Check_Type(val, T_ARRAY);
        if (RARRAY_LEN(val) != 6 || !FIXNUM_P(rb_ary_entry(val, 0)) ||
            !FIXNUM_P(rb_ary_entry(val, 2)) || !FIXNUM_P(rb_ary_entry(val, 3)) ||
            !FIXNUM_P(rb_ary_entry(val, 4)) || !FIXNUM_P(rb_ary_entry(val, 5)))
            rb_raise(rb_eArgError, "real_move_speed_switch wants [id, exact, on_d, on_w, off_d, off_w]");
        g_rmsSwitchId = rb_ary_entry(val, 0);
        g_rmsSwitchExactTrue = RTEST(rb_ary_entry(val, 1));
        g_rmsOnDash = rb_ary_entry(val, 2);
        g_rmsOnWalk = rb_ary_entry(val, 3);
        g_rmsOffDash = rb_ary_entry(val, 4);
        g_rmsOffWalk = rb_ary_entry(val, 5);
    }
    else
        rb_raise(rb_eArgError, "unknown option %s", n.c_str());
    return val;
}
static VALUE nev_reset_stats(VALUE) {
    for (int i = 0; i < S_COUNT; ++i)
        g_slots[i].direct = g_slots[i].viaRuby = 0;
    return Qnil;
}
static VALUE nev_epoch(VALUE) { return UINT2NUM(g_epoch); }
static VALUE nev_checks(VALUE) { return UINT2NUM(g_checks); }

/* HardRPGNative.norm_line(line): the same as Norm.norm_line in native_events.rb (drop a # comment
 * outside quotes, strip, runs of spaces/tabs become one space), which runs for every script line
 * while a game loads. Byte by byte is the same as character by character: quotes, \ and # are ASCII
 * and never part of a UTF-8 multibyte character. */
static VALUE nev_norm_line(VALUE, VALUE line) {
    Check_Type(line, T_STRING);
    const char *p = RSTRING_PTR(line);
    long n = RSTRING_LEN(line), cut = n;
    char q = 0;
    bool esc = false;
    for (long i = 0; i < n; i++) {
        char c = p[i];
        if (q) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == q) q = 0;
        } else if (c == '"' || c == '\'') q = c;
        else if (c == '#') { cut = i; break; }
    }
    VALUE s = rb_funcall(rb_enc_str_new(p, cut, rb_enc_get(line)), rb_intern("strip"), 0);
    p = RSTRING_PTR(s);
    n = RSTRING_LEN(s);
    bool runs = false;
    for (long i = 0; i < n && !runs; i++)
        runs = p[i] == '\t' || (p[i] == ' ' && i + 1 < n && p[i + 1] == ' ');
    if (!runs) return s;
    std::string out;
    out.reserve(n);
    for (long i = 0; i < n; i++) {
        if (p[i] == ' ' || p[i] == '\t') {
            while (i + 1 < n && (p[i + 1] == ' ' || p[i + 1] == '\t')) i++;
            out += ' ';
        } else out += p[i];
    }
    return rb_enc_str_new(out.data(), (long)out.size(), rb_enc_get(line));
}

/* Ruby helpers kept in the engine: resolution checks and the change hooks. */
static const char *kHelpers = R"RUBY(
module HardRPGNative
  # klass resolves name to owner's method, and owner's method is still `expect`.
  def self.resolves_to?(klass, name, owner, expect)
    um = klass.instance_method(name)
    um.owner.equal?(owner) && owner.instance_method(name) == expect
  rescue NameError
    false
  end
  # `super` from owner#name on an instance of klass reaches expect_owner's method `expect`.
  def self.super_ok?(klass, owner, name, expect_owner, expect)
    anc = klass.ancestors
    i = anc.index(owner) or return false
    anc[(i + 1)..-1].each do |mod|
      if mod.method_defined?(name, false) || mod.private_method_defined?(name, false)
        return mod.equal?(expect_owner) && mod.instance_method(name) == expect
      end
    end
    false
  rescue StandardError
    false
  end
  ORIG_METHOD_ADDED = Module.instance_method(:method_added)
  ORIG_METHOD_REMOVED = Module.instance_method(:method_removed)
  ORIG_METHOD_UNDEFINED = Module.instance_method(:method_undefined)
  ORIG_APPEND_FEATURES = Module.instance_method(:append_features)
  ORIG_PREPEND_FEATURES = Module.instance_method(:prepend_features)
  ORIG_EXTEND_OBJECT = Module.instance_method(:extend_object)
  ORIG_SINGLETON_METHOD_ADDED = BasicObject.instance_method(:singleton_method_added)
  HOOK = Module.new do
    def method_added(n); HardRPGNative.bump; defined?(super) ? super : HardRPGNative::ORIG_METHOD_ADDED.bind_call(self, n); end
    def method_removed(n); HardRPGNative.bump; defined?(super) ? super : HardRPGNative::ORIG_METHOD_REMOVED.bind_call(self, n); end
    def method_undefined(n); HardRPGNative.bump; defined?(super) ? super : HardRPGNative::ORIG_METHOD_UNDEFINED.bind_call(self, n); end
    def append_features(m); HardRPGNative.bump; defined?(super) ? super : HardRPGNative::ORIG_APPEND_FEATURES.bind_call(self, m); end
    def prepend_features(m); HardRPGNative.bump; defined?(super) ? super : HardRPGNative::ORIG_PREPEND_FEATURES.bind_call(self, m); end
    def extend_object(o); HardRPGNative.bump; defined?(super) ? super : HardRPGNative::ORIG_EXTEND_OBJECT.bind_call(self, o); end
  end
  OBJ_HOOK = Module.new do
    def singleton_method_added(n); HardRPGNative.bump; defined?(super) ? super : HardRPGNative::ORIG_SINGLETON_METHOD_ADDED.bind_call(self, n); end
  end
end
Module.prepend(HardRPGNative::HOOK)
Object.prepend(HardRPGNative::OBJ_HOOK)
)RUBY";

static void engineSlot(int id, VALUE klass) {
    Slot &s = g_slots[id];
    RubyMethod fn = engineMethod(klass, s.mid);
    if (!fn)
        return;
    s.kind = SK_ENGINE;
    s.engine = fn;
    s.owner = klass;
    s.expect = instanceMethod(klass, s.mid);
    rb_gc_register_mark_object(s.expect);
}

static VALUE rpgClass(const char *path) {
    return rb_path2class(path);
}

static void attrSlotFrom(int id, VALUE klass) {
    Slot &s = g_slots[id];
    s.kind = SK_ATTR;
    s.ivar = rb_intern((std::string("@") + s.name).c_str());
    s.owner = klass;
    s.expect = instanceMethod(klass, s.mid);
    rb_gc_register_mark_object(s.expect);
}

static VALUE initRuby(VALUE);

void nativeEventsInit(int rgssVersion) {
    if (rgssVersion != 3)
        return;

#define I(v, s) v = rb_intern(s)
    I(id_resolves, "resolves_to?"); I(id_super_ok, "super_ok?"); I(id_instance_method, "instance_method");
    I(id_plus, "+"); I(id_minus, "-"); I(id_mul, "*"); I(id_div, "/"); I(id_mod, "%"); I(id_lt, "<");
    I(id_gt, ">"); I(id_le, "<="); I(id_ge, ">="); I(id_eq, "=="); I(id_neq, "!="); I(id_uminus, "-@");
    I(id_pow, "**"); I(id_aref, "[]"); I(id_max, "max"); I(id_min, "min"); I(id_running, "running?");
    I(id_setup, "setup"); I(id_update, "update"); I(id_clear, "clear"); I(id_abs, "abs");
    I(iv_real_x, "@real_x"); I(iv_real_y, "@real_y"); I(iv_x, "@x"); I(iv_y, "@y");
    I(iv_jump_count, "@jump_count"); I(iv_jump_peak, "@jump_peak"); I(iv_move_speed, "@move_speed");
    I(iv_tile_id, "@tile_id"); I(iv_character_name, "@character_name"); I(iv_priority_type, "@priority_type");
    I(iv_locked, "@locked"); I(iv_stop_count, "@stop_count"); I(iv_anime_count, "@anime_count");
    I(iv_walk_anime, "@walk_anime"); I(iv_step_anime, "@step_anime"); I(iv_pattern, "@pattern");
    I(iv_original_pattern, "@original_pattern"); I(iv_move_route_forcing, "@move_route_forcing");
    I(iv_move_type, "@move_type"); I(iv_move_frequency, "@move_frequency"); I(iv_trigger, "@trigger");
    I(iv_interpreter, "@interpreter"); I(iv_list, "@list"); I(iv_event, "@event");
    I(iv_display_x, "@display_x"); I(iv_display_y, "@display_y"); I(iv_map, "@map"); I(iv_events, "@events");
    I(iv_common_events, "@common_events"); I(iv_animation, "@animation"); I(iv_character, "@character");
    I(iv_character_index, "@character_index"); I(iv_cw, "@cw"); I(iv_ch, "@ch");
    I(iv_balloon_duration, "@balloon_duration"); I(iv_balloon_sprite, "@balloon_sprite");
    I(iv_balloon_id, "@balloon_id"); I(iv_character_sprites, "@character_sprites"); I(iv_map_id, "@map_id");
    I(cv_ani_checker, "@@ani_checker"); I(cv_ani_spr_checker, "@@ani_spr_checker");
    I(gv_game_map, "$game_map"); I(gv_data_animations, "$data_animations");
    I(iv_symbol_encount, "@symbol_encount"); I(iv_wait_count, "@wait_count");
    I(iv_visibility_distance, "@visibility_distance"); I(iv_origin_opacity, "@origin_opacity");
    I(iv_opacity, "@opacity"); I(iv_uninhibited_movement, "@uninhibited_movement");
    I(iv_region_z_pos, "@region_z_pos"); I(iv_first_z_pos, "@first_z_pos"); I(iv_anti_lag, "@anti_lag");
    I(iv_can_update, "@can_update"); I(iv_data, "@data"); I(iv_sprites_cash_size, "@sprites_cash_size");
    I(iv_sprites_cash, "@sprites_cash"); I(iv_star_aura_last_x, "@star_aura_last_x");
    I(iv_star_aura_last_y, "@star_aura_last_y"); I(iv_star_aura_effect_update, "@star_aura_effect_update");
    I(iv_star_aura_effect_keys, "@star_aura_effect_keys"); I(iv_star_aura_effect_sprites, "@star_aura_effect_sprites");
    I(iv_star_aura_effects_data, "@star_aura_effects_data");
    I(iv_map_group_id, "@map_group_id"); I(iv_updating_event, "@updating_event");
    I(iv_last_x, "@last_x"); I(iv_last_y, "@last_y");
    I(iv_random_add_animations, "@random_add_animations");
    I(iv_anti_animation_continue_by_random_add_animation, "@anti_animation_continue_by_random_add_animation");
    I(iv_damage_sprites, "@damage_sprites"); I(iv_battler, "@battler");
    I(iv_damage, "@damage"); I(iv_damage_popup_map, "@damage_popup_map");
    I(iv_light_sprite, "@light_sprite"); I(iv_light_visible, "@light_visible");
    I(iv_call_light, "@call_light"); I(iv_light_id, "@light_id");
    I(iv_last_page_light, "@last_page_light"); I(iv_page, "@page");
    I(id_Game_Player, "Game_Player"); I(id_map_group_id, "map_group_id");
    I(id_empty_p, "empty?"); I(id_light_set, "light_set");
    I(id_Calt, "Calt"); I(id_LAYER_UP_TILE, "LAYER_UP_TILE"); I(id_LAYER_DOWN_TILE, "LAYER_DOWN_TILE");
    I(id_star_aura_effect, "star_aura_effect"); I(id_star_aura_effect_update_set, "star_aura_effect_update=");
    I(id_nev_aura_tail, "__nev_aura_tail"); I(gv_game_temp, "$game_temp");
    I(id_autorun, "autorun?"); I(id_switch_id, "switch_id"); I(id_list, "list");
    I(id_each, "each"); I(id_each_value, "each_value"); I(id_GetKeyboardState, "GetKeyboardState");
    I(id_DOWN_STATE_MASK, "DOWN_STATE_MASK"); I(id_Keys_To_Check, "Keys_To_Check");
    I(id_th_update, "th_any_key_pressed_check_update"); I(id_Keys, "Keys"); I(id_AKEY, "AKEY");
    I(id_zale_update, "zale_keyman_input_update_CIO223cjcivoa"); I(iv_r_events, "@r_events");
    I(iv_region_sprites, "@region_sprites"); I(iv_dmo_screen_z, "@dmo_screen_z"); I(iv_state, "@state"); I(iv_page, "@page"); I(iv_chs_configuration, "@chs_configuration");
    I(iv_fiber, "@fiber"); I(iv_triggered, "@triggered"); I(iv_repeated, "@repeated"); I(id_include, "include?");
    I(iv_date, "@date"); I(iv_year, "@year"); I(iv_month, "@month"); I(iv_day, "@day"); I(iv_timeShift, "@timeShift");
    I(id_getTime, "getTime"); I(id_DATE_START, "DATE_START"); I(id_DAY_START, "DAY_START"); I(id_MONTH_START, "MONTH_START");
    I(id_YEAR_START, "YEAR_START"); I(id_DAY_LENGTH, "DAY_LENGTH"); I(id_MONTH_LENGTH, "MONTH_LENGTH"); I(id_YEAR_LENGTH, "YEAR_LENGTH");
    I(iv_balloon_age, "@balloon_age"); I(id_chs_need_update_set, "chs_need_update=");
    I(id_char_block_height_set, "char_block_height="); I(id_char_block_width_set, "char_block_width=");
    I(id_frame_data, "frame_data"); I(iv_force_update, "@force_update"); I(iv_over_trigger, "@over_trigger");
    I(iv_erased, "@erased"); I(iv_effects, "@effects"); I(iv_npc, "@npc"); I(iv_force_NpcAbleTrigger, "@force_NpcAbleTrigger");
    I(iv_npc_detached, "@npc_detached"); I(iv_turn_based, "@turn_based"); I(iv_overmapFollower, "@overmapFollower");
    I(id_interpreter, "interpreter"); I(id_ev_x, "x"); I(id_ev_y, "y"); I(id_sex_receiver, "sex_receiver?");
    I(id_my_turn, "my_turn?"); I(gv_game_pause, "$game_pause");
    I(iv_sx, "@sx"); I(iv_sy, "@sy"); I(iv_last_tone, "@last_tone"); I(iv_deleted, "@deleted");
    I(id_tone, "tone"); I(id_chs_need_update, "chs_need_update"); I(id_get_chs_sex_pose, "get_chs_sex_pose");
    I(id_chs_type, "chs_type"); I(id_forced_x, "forced_x"); I(id_forced_y, "forced_y");
    I(id_sex_cell_y_adjust, "sex_cell_y_adjust"); I(id_cell_y_adjust, "cell_y_adjust"); I(gv_chs_data, "$chs_data");
    I(iv_any_key_pressed, "@any_key_pressed"); I(iv_pressed, "@pressed"); I(iv_triggers, "@triggers");
    I(iv_released, "@released"); I(iv_timer, "@timer");
    I(iv_pose_speed, "@pose_speed"); I(iv_playing_pose, "@playing_pose"); I(iv_pose_loop, "@pose_loop");
    I(iv_pose_sufix, "@pose_sufix"); I(id_change_pose, "change_pose");
    I(gv_data_common_events, "$data_common_events"); I(gv_game_switches, "$game_switches");
    I(id_update_symbol_reaction, "update_symbol_reaction"); I(id_update_symbol_movement, "update_symbol_movement");
    I(id_zero, "zero?"); I(id_truncate, "truncate"); I(id_between, "between?");
    I(id_reset_sprite_effects, "reset_sprite_effects"); I(id_is_a, "is_a?"); I(id_MOVE_CONTROL, "MOVE_CONTROL");
    I(id_DASH_PLUS, "DASH_PLUS"); I(id_MOG_ANTI_LAG, "MOG_ANTI_LAG");
    I(id_UPDATE_OUT_SCREEN_RANGE, "UPDATE_OUT_SCREEN_RANGE"); I(id_Game_Event, "Game_Event");
    I(gv_game_variables, "$game_variables"); I(gv_game_system, "$game_system");
    I(iv_through, "@through"); I(iv_tile_events, "@tile_events"); I(iv_tileset_id, "@tileset_id");
    I(iv_vehicle_type, "@vehicle_type"); I(iv_vehicles, "@vehicles"); I(gv_data_tilesets, "$data_tilesets");
    I(gv_game_player, "$game_player"); I(gv_test, "$TEST"); I(id_band, "&"); I(id_lshift, "<<");
    I(id_press, "press?"); I(id_boat_passable, "boat_passable?"); I(id_ship_passable, "ship_passable?");
    I(id_Input, "Input"); I(id_collide, "collide?"); I(id_followers, "followers"); I(id_tile_id, "tile_id");
    I(id_collect, "collect"); I(id_plus_ary, "+"); I(id_select, "select"); I(id_events_xy_nt, "events_xy_nt"); I(id_map_id, "map_id");
    sym_boat = ID2SYM(rb_intern("boat")); sym_ship = ID2SYM(rb_intern("ship"));
    sym_airship = ID2SYM(rb_intern("airship")); sym_ctrl = ID2SYM(rb_intern("CTRL"));
#undef I

    slotDef(S_GCB_moving, "Game_CharacterBase", "moving?");
    slotDef(S_GCB_jumping, "Game_CharacterBase", "jumping?");
    slotDef(S_GCB_stopping, "Game_CharacterBase", "stopping?");
    slotDef(S_GCB_real_move_speed, "Game_CharacterBase", "real_move_speed");
    slotDef(S_GCB_distance_per_frame, "Game_CharacterBase", "distance_per_frame");
    slotDef(S_GCB_dash, "Game_CharacterBase", "dash?");
    slotDef(S_GCB_object_character, "Game_CharacterBase", "object_character?");
    slotDef(S_GCB_shift_y, "Game_CharacterBase", "shift_y");
    slotDef(S_GCB_jump_height, "Game_CharacterBase", "jump_height");
    slotDef(S_GCB_screen_x, "Game_CharacterBase", "screen_x");
    slotDef(S_GCB_screen_y, "Game_CharacterBase", "screen_y");
    slotDef(S_GCB_screen_z, "Game_CharacterBase", "screen_z");
    slotDef(S_GCB_normal_priority, "Game_CharacterBase", "normal_priority?");
    slotDef(S_GCB_update, "Game_CharacterBase", "update");
    slotDef(S_GCB_update_move, "Game_CharacterBase", "update_move");
    slotDef(S_GCB_update_stop, "Game_CharacterBase", "update_stop");
    slotDef(S_GCB_update_animation, "Game_CharacterBase", "update_animation");
    slotDef(S_GCB_update_anime_count, "Game_CharacterBase", "update_anime_count");
    slotDef(S_GCB_update_anime_pattern, "Game_CharacterBase", "update_anime_pattern");
    slotDef(S_GCB_update_jump, "Game_CharacterBase", "update_jump");
    slotDef(S_GCB_update_bush_depth, "Game_CharacterBase", "update_bush_depth");
    slotDef(S_GCB_tile_id, "Game_CharacterBase", "tile_id");
    slotDef(S_GCB_character_name, "Game_CharacterBase", "character_name");
    slotDef(S_GCB_character_index, "Game_CharacterBase", "character_index");
    slotDef(S_GCB_pattern, "Game_CharacterBase", "pattern");
    slotDef(S_GCB_direction, "Game_CharacterBase", "direction");
    slotDef(S_GCB_opacity, "Game_CharacterBase", "opacity");
    slotDef(S_GCB_blend_type, "Game_CharacterBase", "blend_type");
    slotDef(S_GCB_bush_depth, "Game_CharacterBase", "bush_depth");
    slotDef(S_GCB_transparent, "Game_CharacterBase", "transparent");
    slotDef(S_GCB_animation_id, "Game_CharacterBase", "animation_id");
    slotDef(S_GCB_balloon_id, "Game_CharacterBase", "balloon_id");
    slotDef(S_GC_update_stop, "Game_Character", "update_stop");
    slotDef(S_GC_update_routine_move, "Game_Character", "update_routine_move");
    slotDef(S_GE_update, "Game_Event", "update");
    slotDef(S_GE_update_stop, "Game_Event", "update_stop");
    slotDef(S_GE_update_self_movement, "Game_Event", "update_self_movement");
    slotDef(S_GE_near_the_screen, "Game_Event", "near_the_screen?");
    slotDef(S_GE_stop_count_threshold, "Game_Event", "stop_count_threshold");
    slotDef(S_GE_check_event_trigger_auto, "Game_Event", "check_event_trigger_auto");
    slotDef(S_GE_move_type_random, "Game_Event", "move_type_random");
    slotDef(S_GE_move_type_toward_player, "Game_Event", "move_type_toward_player");
    slotDef(S_GE_move_type_custom, "Game_Event", "move_type_custom");
    slotDef(S_GE_start, "Game_Event", "start");
    slotDef(S_GM_adjust_x, "Game_Map", "adjust_x");
    slotDef(S_GM_adjust_y, "Game_Map", "adjust_y");
    slotDef(S_GM_loop_horizontal, "Game_Map", "loop_horizontal?");
    slotDef(S_GM_loop_vertical, "Game_Map", "loop_vertical?");
    slotDef(S_GM_width, "Game_Map", "width");
    slotDef(S_GM_height, "Game_Map", "height");
    slotDef(S_GM_screen_tile_x, "Game_Map", "screen_tile_x");
    slotDef(S_GM_screen_tile_y, "Game_Map", "screen_tile_y");
    slotDef(S_GM_update_events, "Game_Map", "update_events");
    slotDef(S_MAP_scroll_type, "RPG::Map", "scroll_type");
    slotDef(S_MAP_width, "RPG::Map", "width");
    slotDef(S_MAP_height, "RPG::Map", "height");
    slotDef(S_EVENT_id, "RPG::Event", "id");
    slotDef(S_SB_update, "Sprite_Base", "update");
    slotDef(S_SB_animation, "Sprite_Base", "animation?");
    slotDef(S_SB_update_animation, "Sprite_Base", "update_animation");
    slotDef(S_SC_update, "Sprite_Character", "update");
    slotDef(S_SC_update_bitmap, "Sprite_Character", "update_bitmap");
    slotDef(S_SC_graphic_changed, "Sprite_Character", "graphic_changed?");
    slotDef(S_SC_update_src_rect, "Sprite_Character", "update_src_rect");
    slotDef(S_SC_update_position, "Sprite_Character", "update_position");
    slotDef(S_SC_update_other, "Sprite_Character", "update_other");
    slotDef(S_SC_update_balloon, "Sprite_Character", "update_balloon");
    slotDef(S_SC_setup_new_effect, "Sprite_Character", "setup_new_effect");
    slotDef(S_SC_move_animation, "Sprite_Character", "move_animation");
    slotDef(S_SC_set_tile_bitmap, "Sprite_Character", "set_tile_bitmap");
    slotDef(S_SC_set_character_bitmap, "Sprite_Character", "set_character_bitmap");
    slotDef(S_SC_start_animation, "Sprite_Character", "start_animation");
    slotDef(S_SC_start_balloon, "Sprite_Character", "start_balloon");
    slotDef(S_SC_sp1_orig, "alias", "vxace_sp1_update_position");
    slotDef(S_GC_update, "Game_Character", "update");
    slotDef(S_GC_update_symbol_opacity, "Game_Character", "update_symbol_opacity");
    slotDef(S_GE_update_symbol_opacity, "Game_Event", "update_symbol_opacity");
    slotDef(S_GE_self_movable, "Game_Event", "self_movable?");
    slotDef(S_GE_update_anti_lag, "Game_Event", "update_anti_lag");
    slotDef(S_GE_anti_lag_on_screen, "Game_Event", "anti_lag_event_on_screen");
    slotDef(S_GE_can_update, "Game_Event", "can_update");
    slotDef(S_GV_aref, "Game_Variables", "[]");
    slotDef(S_GSW_aref, "Game_Switches", "[]");
    slotDef(S_GCB_passable, "Game_CharacterBase", "passable?");
    slotDef(S_GCB_map_passable, "Game_CharacterBase", "map_passable?");
    slotDef(S_GCB_debug_through, "Game_CharacterBase", "debug_through?");
    slotDef(S_GCB_reverse_dir, "Game_CharacterBase", "reverse_dir");
    slotDef(S_GCB_cw_characters, "Game_CharacterBase", "collide_with_characters?");
    slotDef(S_GCB_cw_events, "Game_CharacterBase", "collide_with_events?");
    slotDef(S_GCB_cw_vehicles, "Game_CharacterBase", "collide_with_vehicles?");
    slotDef(S_GCB_pos, "Game_CharacterBase", "pos?");
    slotDef(S_GCB_pos_nt, "Game_CharacterBase", "pos_nt?");
    slotDef(S_GE_cw_characters, "Game_Event", "collide_with_characters?");
    slotDef(S_GE_cw_player, "Game_Event", "collide_with_player_characters?");
    slotDef(S_GP_map_passable, "Game_Player", "map_passable?");
    slotDef(S_GP_debug_through, "Game_Player", "debug_through?");
    slotDef(S_GP_collide, "Game_Player", "collide?");
    slotDef(S_GM_passable, "Game_Map", "passable?");
    slotDef(S_GM_check_passage, "Game_Map", "check_passage");
    slotDef(S_GM_all_tiles, "Game_Map", "all_tiles");
    slotDef(S_GM_layered_tiles, "Game_Map", "layered_tiles");
    slotDef(S_GM_tile_id, "Game_Map", "tile_id");
    slotDef(S_GM_tile_events_xy, "Game_Map", "tile_events_xy");
    slotDef(S_GM_tileset, "Game_Map", "tileset");
    slotDef(S_GM_events_xy_nt, "Game_Map", "events_xy_nt");
    slotDef(S_GM_valid, "Game_Map", "valid?");
    slotDef(S_GM_round_x_wd, "Game_Map", "round_x_with_direction");
    slotDef(S_GM_round_y_wd, "Game_Map", "round_y_with_direction");
    slotDef(S_GM_boat, "Game_Map", "boat");
    slotDef(S_GM_ship, "Game_Map", "ship");
    slotDef(S_MAP_data, "RPG::Map", "data");
    slotDef(S_TS_flags, "RPG::Tileset", "flags");
    slotDef(S_TBL_aref, "Table", "[]");
    slotDef(S_HSH_values, "Hash", "values");
    slotDef(S_ARY_select, "Array", "select");
    slotDef(S_ARY_collect, "Array", "collect");
    slotDef(S_ARY_plus, "Array", "+");
    slotDef(S_SYM_eqq, "Symbol", "===");
    slotDef(S_GVH_pos, "Game_Vehicle", "pos?");
    slotDef(S_SW_stop_npc, "Switch.self", "stop_npc_movement");
    id_YEA = rb_intern("YEA"); id_UTILITY = rb_intern("UTILITY");
    id_STOP_NPC = rb_intern("STOP_NPC_MOVEMENT_SWITCH"); id_Switch = rb_intern("Switch");
    id_usm_sam = rb_intern("game_event_update_self_movement_sam");
    slotDef(S_GS_anti_lag, "Game_System", "anti_lag");
    slotDef(S_GM_display_x, "Game_Map", "display_x");
    slotDef(S_GM_setup_autorun_common_event, "Game_Map", "setup_autorun_common_event");
    slotDef(S_GVH_screen_y, "Game_Vehicle", "screen_y");
    slotDef(S_GVH_altitude, "Game_Vehicle", "altitude");
    slotDef(S_CE_autorun, "RPG::CommonEvent", "autorun?");
    slotDef(S_ENUM_find, "Enumerable", "find");
    slotDef(S_H_GM_ue_galv, "alias", "galv_region_effects_gm_update_events");
    slotDef(S_H_SM_uc_galv, "alias", "galv_region_effect_sm_sb_update_characters");
    slotDef(S_H_GCB_sz_dmo, "alias", "dmo_al_screen_z");
    slotDef(S_GCB_pose_sufix, "Game_CharacterBase", "pose_sufix");
    slotDef(S_GCB_idle_stance, "Game_CharacterBase", "idle_stance");
    slotDef(S_GCB_resting_pose, "Game_CharacterBase", "resting_pose");
    slotDef(S_H_GCB_uac_vic, "alias", "update_anime_count_ve_character_control");
    slotDef(S_H_GCB_uap_vic, "alias", "update_anime_pattern_ve_character_control");
    slotDef(S_H_GCB_us_vic, "alias", "update_stop_ve_character_control");
    slotDef(S_H_SC_gc_vic, "alias", "graphic_changed_ve_character_control?");
    slotDef(S_IN_update_hime, "Input.self", "update");
    slotDef(S_IN_update_zale, "Input.self", "update");
    slotDef(S_IN_update_lona, "Input.self", "update");
    slotDef(S_GE_cpc, "Game_Event", "current_page_charset?");
    slotDef(S_GE_use_chs, "Game_Event", "use_chs?");
    slotDef(S_GE_sex_mode, "Game_Event", "sex_mode?");
    slotDef(S_GE_character_index_lona, "Game_Event", "character_index");
    slotDef(S_GI_running, "Game_Interpreter", "running?");
    slotDef(S_PAGE_graphic, "RPG::Event::Page", "graphic");
    slotDef(S_GRAPHIC_character_name, "RPG::Event::Page::Graphic", "character_name");
    slotDef(S_STR_include, "String", "include?");
    slotDef(S_SC_need_update, "Sprite_Character", "need_update?");
    slotDef(S_SC_update_tone, "Sprite_Character", "update_tone");
    slotDef(S_SC_update_other_ex, "Sprite_Character", "update_other_ex");
    slotDef(S_GCB_zoom_x, "Game_CharacterBase", "zoom_x");
    slotDef(S_GCB_zoom_y, "Game_CharacterBase", "zoom_y");
    slotDef(S_GCB_mirror, "Game_CharacterBase", "mirror");
    slotDef(S_GCB_angle, "Game_CharacterBase", "angle");
    slotDef(S_GCB_animation, "Game_CharacterBase", "animation");
    slotDef(S_SPR_set_zoom_x, "Sprite", "zoom_x=");
    slotDef(S_SPR_set_zoom_y, "Sprite", "zoom_y=");
    slotDef(S_SPR_set_mirror, "Sprite", "mirror=");
    slotDef(S_SPR_set_angle, "Sprite", "angle=");
    slotDef(S_GE_update_npc, "Game_Event", "update_npc");
    slotDef(S_GE_npc_disabled, "Game_Event", "npc_disabled?");
    slotDef(S_GE_cet_region, "Game_Event", "check_event_trigger_region");
    slotDef(S_GE_cet_over, "Game_Event", "check_event_trigger_over");
    slotDef(S_GE_trigger_in, "Game_Event", "trigger_in?");
    slotDef(S_SEX_uas, "Sex", "update_animation_synced");
    slotDef(S_GCB_ucee, "Game_CharacterBase", "update_character_ex_effects");
    slotDef(S_H_GCB_uapcs, "alias", "update_animation_pre_charset_system");
    slotDef(S_GE_update_npc_stop, "Game_Event", "update_npc_stop");
    slotDef(S_GCB_turn_based, "Game_CharacterBase", "turn_based?");
    slotDef(S_GCB_finish_turn, "Game_CharacterBase", "finish_turn");
    slotDef(S_GM_turn_based, "Game_Map", "turn_based?");
    slotDef(S_GE_szpr, "Game_Event", "screen_z_PlusRate");
    slotDef(S_GE_screen_z, "Game_Event", "screen_z");
    slotDef(S_GAS_aref, "Game_Actors", "[]");
    slotDef(S_SS_aref, "Story_Stats", "[]");
    slotDef(S_AS_get_stat, "ActorStat", "get_stat");
    slotDef(S_GBB_hidden, "Game_BattlerBase", "hidden?");
    slotDef(S_GBB_states, "Game_BattlerBase", "states");
    slotDef(S_GBB_exist, "Game_BattlerBase", "exist?");
    slotDef(S_GPA_max_battle_members, "Game_Party", "max_battle_members");
    slotDef(S_GPA_all_members, "Game_Party", "all_members");
    slotDef(S_GPA_battle_members, "Game_Party", "battle_members");
    slotDef(S_GPL_actor, "Game_Player", "actor");
    slotDef(S_GCB_forced_x, "Game_CharacterBase", "forced_x");
    slotDef(S_GCB_forced_y, "Game_CharacterBase", "forced_y");
    slotDef(S_GCB_tone, "Game_CharacterBase", "tone");
    slotDef(S_GE_backgroundEvent, "Game_Event", "backgroundEvent");
    slotDef(S_CHS_chs_type, "CHS", "chs_type");
    slotDef(S_CHS_chs_need_update, "CHS", "chs_need_update");
    slotDef(S_CHS_set_char_block_height, "CHS", "char_block_height=");
    slotDef(S_CHS_set_char_block_width, "CHS", "char_block_width=");
    slotDef(S_GE_update_delete_frame, "Game_Event", "update_delete_frame");
    slotDef(S_GE_update_npc_dodge_and_aggro, "Game_Event", "update_npc_dodge_and_aggro");
    slotDef(S_GE_update_npc_sensor, "Game_Event", "update_npc_sensor");
    slotDef(S_GE_sensor_stop_count_threshold, "Game_Event", "sensor_stop_count_threshold");
    slotDef(S_GE_update_dodge, "Game_Event", "update_dodge");
    slotDef(S_NPC_action_state, "Game_NonPlayerCharacter", "action_state");
    slotDef(S_NPC_alert_level, "Game_NonPlayerCharacter", "alert_level");
    slotDef(S_NPC_sensor_freq, "Game_NonPlayerCharacter", "sensor_freq");
    slotDef(S_NPC_is_fatigue, "Game_NonPlayerCharacter", "is_fatigue?");
    slotDef(S_NPC_update_frame, "Game_NonPlayerCharacter", "update_frame");
    slotDef(S_NPC_update_state_frames, "Game_NonPlayerCharacter", "update_state_frames");
    slotDef(S_BS_update_stun, "Battle_System", "update_stun");
    slotDef(S_GM_isOverMap, "Game_Map", "isOverMap");
    slotDef(S_NPC_target, "Game_NonPlayerCharacter", "target");
    slotDef(S_NPC_ai_state, "Game_NonPlayerCharacter", "ai_state");
    slotDef(S_GE_normal_move_type, "Game_Event", "normal_move_type?");
    slotDef(S_GE_update_anime_pattern, "Game_Event", "update_anime_pattern");
    slotDef(S_LS_refresh_xyh, "Light_Source", "refresh_xyh");
    slotDef(S_GE_deleted, "Game_Event", "deleted?");
    slotDef(S_GCB_screen_y_common, "Game_CharacterBase", "screen_y_common");
    slotDef(S_GCB_screen_y_sample, "Game_CharacterBase", "screen_y_sample");
    slotDef(S_GD_calculate_date, "Game_Date", "calculateDate");
    slotDef(S_TONE_eq, "Tone", "==");
    slotDef(S_FFI_call, "MiniFFI", "call");
    slotDef(S_DL_aref, "DL::CPtr", "[]");
    slotDef(S_DL_to_i, "DL::CPtr", "to_i");
    slotDef(S_HSH_aref, "Hash", "[]");
    slotDef(S_HSH_aset, "Hash", "[]=");
    slotDef(S_HSH_each_value, "Hash", "each_value");
    slotDef(S_ARY_any, "Array", "any?");
    slotDef(S_GM_display_y, "Game_Map", "display_y");
    slotDef(S_SC_check_can_update_sprite, "Sprite_Character", "check_can_update_sprite");
    slotDef(S_SPR_visible, "Sprite", "visible");
    slotDef(S_SC_update_junction_sprite, "Sprite_Character", "update_junction_sprite");
    slotDef(S_SC_reset_sprite_origin, "Sprite_Character", "reset_sprite_origin");
    slotDef(S_SC_dispose_junction_sprites, "Sprite_Character", "dispose_junction_sprites");
    slotDef(S_SC_multi_viewport, "Sprite_Character", "multi_viewport");
    slotDef(S_SC_valid_x, "Sprite_Character", "valid_x?");
    slotDef(S_SC_valid_y, "Sprite_Character", "valid_y?");
    slotDef(S_GM_floor_xy, "Game_Map", "floor_xy");
    slotDef(S_GM_round_x, "Game_Map", "round_x");
    slotDef(S_GM_round_y, "Game_Map", "round_y");
    slotDef(S_GT_multi_viewport_accessor, "Game_Temp", "multi_viewport_accessor");
    slotDef(S_GCB_current_floor, "Game_CharacterBase", "current_floor");
    slotDef(S_SPR_star_aura_effects_update, "Sprite", "star_aura_effects_update");
    slotDef(S_GC_star_aura_effect_update, "Game_Character", "star_aura_effect_update");
    slotDef(S_SAE_update_aura_effect, "StarAuraEffect", "update_aura_effect");
    slotDef(S_SAE_aura_effect_data, "StarAuraEffect", "aura_effect_data");
    slotDef(S_SAE_aura_effect_data_delete_opacity_zero, "StarAuraEffect", "aura_effect_data_delete_opacity_zero");
    slotDef(S_SC_update_tile_src_rect, "Sprite_Character", "update_tile_src_rect");
    slotDef(S_SC_update_animation, "Sprite_Character", "update_animation");
    slotDef(S_GM_reset_updating_event, "Game_Map", "reset_updating_event");
    slotDef(S_GCB_update_current_floor, "Game_CharacterBase", "update_current_floor");
    slotDef(S_H_GCB_u_ml, "alias", "update_Multilayer");
    slotDef(S_H_SC_u_aura, "alias", "update_star_aura_effect");
    slotDef(S_H_SB_ani_rand, "alias", "animation_random_add_animation?");
    slotDef(S_H_SB_u_mog_dmg, "alias", "mog_damage_popup_sprite_update");
    slotDef(S_SB_update_damage_popup, "Sprite_Base", "update_damage_popup");
    slotDef(S_SB_can_create_damage, "Sprite_Base", "can_create_damage?");
    slotDef(S_GS_damage_popup_map, "Game_System", "damage_popup_map");
    slotDef(S_GCB_battler, "Game_CharacterBase", "battler");
    slotDef(S_ALS_update, "Add_Light_Sprite", "update");
    slotDef(S_ALS_dispose_light, "Add_Light_Sprite", "dispose_light");
    slotDef(S_AGEL_get_light_data, "Add_Game_Event_Light", "get_light_data");
    slotDef(S_AGEL_update, "Add_Game_Event_Light", "update");
    slotDef(S_SPR_set_ox, "Sprite", "ox=");
    slotDef(S_SPR_set_oy, "Sprite", "oy=");
    slotDef(S_SPR_set_viewport, "Sprite", "viewport=");
    slotDef(S_SPR_opacity, "Sprite", "opacity");
    slotDef(S_ARY_each, "Array", "each");
    slotDef(S_ARY_delete_if, "Array", "delete_if");
    slotDef(S_ARY_each_with_index, "Array", "each_with_index");
    /* alias names the wrappers call; "alias" is no class name, so replace/attr never pick them */
    slotDef(S_H_GE_update_symbol, "alias", "_update_with_symbol");
    slotDef(S_H_GE_update_mog, "alias", "mog_anti_lag_update");
    slotDef(S_H_GC_update_symbol, "alias", "_symbol_opacity_update");
    slotDef(S_H_GE_usm_symbol, "alias", "_update_self_movement_with_symbol");
    slotDef(S_H_GCB_rms_8dir, "alias", "real_move_speed_8direction");
    slotDef(S_H_SC_update_mog, "alias", "mog_anti_lag_update");
    slotDef(S_ARY_aref, "Array", "[]");
    slotDef(S_INT_zero, "Integer", "zero?");
    slotDef(S_INT_truncate, "Integer", "truncate");
    slotDef(S_FLO_truncate, "Float", "truncate");
    slotDef(S_INT_between, "Integer", "between?");
    slotDef(S_OBJ_is_a, "Object", "is_a?");
    slotDef(S_SM_update_characters, "Spriteset_Map", "update_characters");
    slotDef(S_SM_refresh_characters, "Spriteset_Map", "refresh_characters");
    slotDef(S_SPR_update, "Sprite", "update");
    slotDef(S_SPR_x, "Sprite", "x");
    slotDef(S_SPR_y, "Sprite", "y");
    slotDef(S_SPR_set_x, "Sprite", "x=");
    slotDef(S_SPR_set_y, "Sprite", "y=");
    slotDef(S_SPR_set_z, "Sprite", "z=");
    slotDef(S_SPR_set_opacity, "Sprite", "opacity=");
    slotDef(S_SPR_set_blend_type, "Sprite", "blend_type=");
    slotDef(S_SPR_set_bush_depth, "Sprite", "bush_depth=");
    slotDef(S_SPR_set_visible, "Sprite", "visible=");
    slotDef(S_SPR_src_rect, "Sprite", "src_rect");
    slotDef(S_RECT_set, "Rect", "set");
    slotDef(S_GFX_width, "Graphics", "width");
    slotDef(S_GFX_height, "Graphics", "height");
    slotDef(S_ARY_clear, "Array", "clear");
    slotDef(S_STR_eq, "String", "==");
    slotDef(S_STR_neq, "String", "!=");

    int state = 0;
    rb_protect(initRuby, Qnil, &state);
    if (state) {
        /* Native events stay off; the game runs its Ruby methods. */
        VALUE err = rb_errinfo();
        rb_set_errinfo(Qnil);
        VALUE msg = rb_protect([](VALUE e) { return rb_funcall(e, rb_intern("inspect"), 0); }, err, &state);
        fprintf(stderr, "native events off: %s\n", state ? "?" : StringValueCStr(msg));
        rb_set_errinfo(Qnil);
        g_module = Qnil;
    }
}


/* HardRPGNative.cbench(sprite, character, n): C-level cost of the calls the native code makes
 * (microseconds per call). Measurement only. */
static double nowUs() {
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static VALUE nev_cbench(VALUE, VALUE spr, VALUE chr, VALUE nv) {
    int n = NUM2INT(nv);
    VALUE h = rb_hash_new();
    auto rec = [&](const char *k, double t0) { rb_hash_aset(h, rb_str_new_cstr(k), DBL2NUM((nowUs() - t0) / n)); };
    VALUE five = INT2FIX(5);
    double t0 = nowUs();
    for (int i = 0; i < n; ++i) { VALUE v = five; (void)v; }
    rec("empty", t0);
    Slot &sx = g_slots[S_SPR_set_x];
    VALUE cur = rb_funcall(spr, rb_intern("x"), 0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) sx.engine(1, &cur, spr);
    rec("engine x= direct cfunc", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) callSlot(spr, S_SPR_set_x, 1, &cur);
    rec("callSlot x= (check+cfunc)", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) rb_funcallv(spr, sx.mid, 1, &cur);
    rec("rb_funcall x=", t0);
    Sprite *sp = getPrivateData<Sprite>(spr);
    int cx = sp->getX();
    t0 = nowUs();
    for (int i = 0; i < n; ++i) sp->setX(cx);
    rec("C++ Sprite::setX", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) getPrivateData<Sprite>(spr)->setX(cx);
    rec("getPrivateData+setX", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) { shState->graphics().lock(); shState->graphics().unlock(); }
    rec("Graphics lock+unlock", t0);
    {
        SDL_mutex *m = SDL_CreateMutex();
        t0 = nowUs();
        for (int i = 0; i < n; ++i) { SDL_LockMutex(m); SDL_UnlockMutex(m); }
        rec("SDL mutex lock+unlock", t0);
        SDL_DestroyMutex(m);
        SDL_Window *w = SDL_GL_GetCurrentWindow();
        SDL_GLContext c = SDL_GL_GetCurrentContext();
        t0 = nowUs();
        for (int i = 0; i < n; ++i) SDL_GL_MakeCurrent(w, c);
        rec("SDL_GL_MakeCurrent (same ctx)", t0);
        t0 = nowUs();
        for (int i = 0; i < n; ++i) (void)SDL_GL_GetCurrentContext();
        rec("SDL_GL_GetCurrentContext", t0);
        struct TagProbe { static int run(void *out) {
            void *tp; __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
            *(void **)out = tp; return 0; } };
        void *mainTag, *otherTag = nullptr;
        __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(mainTag));
        SDL_Thread *th = SDL_CreateThread(TagProbe::run, "tagprobe", &otherTag);
        int rc = 0;
        SDL_WaitThread(th, &rc);
        char buf[96];
        snprintf(buf, sizeof buf, "main=%p other=%p %s", mainTag, otherTag, mainTag != otherTag && otherTag ? "distinct" : "SAME");
        rb_hash_aset(h, rb_str_new_cstr("thread tags"), rb_str_new_cstr(buf));
        rb_hash_aset(h, rb_str_new_cstr("threadsafe"), shState->graphics().getThreadsafe() ? Qtrue : Qfalse);
    }
    ID iv = rb_intern("@real_x");
    t0 = nowUs();
    for (int i = 0; i < n; ++i) rb_ivar_get(chr, iv);
    rec("rb_ivar_get", t0);
    {
        static IvSite site;
        t0 = nowUs();
        for (int i = 0; i < n; ++i) ivFast(chr, iv, site);
        rec("ivFast (cached)", t0);
    }
    if (!NIL_P(g_spriteBase)) {
        t0 = nowUs();
        for (int i = 0; i < n; ++i) rb_cvar_get(g_spriteBase, cv_ani_checker);
        rec("rb_cvar_get @@ani_checker", t0);
    }
    t0 = nowUs();
    for (int i = 0; i < n; ++i) gameMap();
    rec("gameMap() gvar", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) DBL2NUM(1.5 + i);
    rec("DBL2NUM alloc", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) slotOk(g_slots[S_GCB_screen_x], rb_class_of(chr));
    rec("slotOk hit", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) callSlot(chr, S_GCB_screen_x, 0, nullptr);
    rec("native screen_x", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) callSlot(chr, S_GCB_screen_y, 0, nullptr);
    rec("native screen_y", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) rb_funcallv(chr, rb_intern("screen_y"), 0, nullptr);
    rec("rb_funcall screen_y", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) rb_funcallv(chr, rb_intern("object_id"), 0, nullptr);
    rec("rb_funcall object_id (cfunc)", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) callSlot(spr, S_SPR_src_rect, 0, nullptr);
    rec("callSlot src_rect", t0);
    t0 = nowUs();
    for (int i = 0; i < n; ++i) callSlot(spr, S_SC_update, 0, nullptr);
    rec("native Sprite_Character#update", t0);
    for (int id : {S_SC_update_bitmap, S_SC_graphic_changed, S_SC_update_src_rect, S_SC_update_position,
                   S_SC_update_other, S_SC_update_balloon, S_SC_setup_new_effect, S_SB_update,
                   S_SB_update_animation, S_SPR_update, S_GCB_screen_z, S_GCB_shift_y, S_GCB_jump_height,
                   S_GE_update, S_GCB_update, S_GCB_update_animation, S_GCB_update_stop, S_GE_update_stop,
                   S_GE_check_event_trigger_auto, S_GCB_moving}) {
        bool ev = g_slots[id].owner_name[0] == 'G';
        if (ev && id == S_GE_update)
            continue; /* runs the interpreter; not repeatable here */
        t0 = nowUs();
        for (int i = 0; i < n; ++i) callSlot(ev ? chr : spr, id, 0, nullptr);
        std::string k = std::string(g_slots[id].owner_name) + "#" + g_slots[id].name;
        rec(k.c_str(), t0);
    }
    return h;
}

/* LonaRPG Game_Actor#equips. The game's text, checked by HardRPGLonaEquips in
 * vxace_map_speedups.rb before this is installed:
 *   (119_ACE_Equip) def equips; anti_crash_equips; return game_actor_equips_aee; end
 *   def anti_crash_equips; for i in 0...@equips.size; next unless @equips[i].nil?
 *     @equips[i] = Game_BaseItem.new; end; end
 *   (25_Game_Actor, aliased game_actor_equips_aee) def equips; @equips.collect {|item| item.object }; end
 * With fastObject (the stock Game_BaseItem#object and is_skill?/is_item?/is_weapon?/is_armor?,
 * also checked) a Game_BaseItem's object is read here; anything else calls its object method. */
static VALUE g_le_baseItem = Qnil, g_le_kinds[4] = {Qnil, Qnil, Qnil, Qnil};
static ID g_le_gv[4], g_le_iv_equips, g_le_iv_class, g_le_iv_item_id, g_le_id_object, g_le_id_ruby;
static bool g_le_fastObject = false;
static unsigned long g_le_calls = 0, g_le_slow = 0;

static VALUE leObject(VALUE item) {
    if (g_le_fastObject && rb_obj_class(item) == g_le_baseItem) {
        VALUE cls = rb_ivar_get(item, g_le_iv_class);
        for (int k = 0; k < 4; ++k) {
            if (cls != g_le_kinds[k])
                continue;
            VALUE data = rb_gvar_get(g_le_gv[k]);
            VALUE id = rb_ivar_get(item, g_le_iv_item_id);
            if (RB_TYPE_P(data, T_ARRAY) && FIXNUM_P(id))
                return rb_ary_entry(data, FIX2LONG(id));
            return rb_funcall(data, id_aref, 1, id);
        }
        /* The stock object returns nil for anything else (@class nil, or another class). */
        return Qnil;
    }
    ++g_le_slow;
    return rb_funcall(item, g_le_id_object, 0);
}

static VALUE lona_equips(VALUE self) {
    VALUE e = rb_ivar_get(self, g_le_iv_equips);
    if (!RB_TYPE_P(e, T_ARRAY))
        return rb_funcall(self, g_le_id_ruby, 0);
    ++g_le_calls;
    const long n = RARRAY_LEN(e);
    for (long i = 0; i < n; ++i)
        if (NIL_P(rb_ary_entry(e, i)))
            rb_ary_store(e, i, rb_class_new_instance(0, nullptr, g_le_baseItem));
    VALUE out = rb_ary_new_capa(RARRAY_LEN(e));
    for (long i = 0; i < RARRAY_LEN(e); ++i)
        rb_ary_push(out, leObject(rb_ary_entry(e, i)));
    return out;
}

/* HardRPGNative.lona_equips_install(Game_Actor, Game_BaseItem, [RPG::Skill, RPG::Item, RPG::Weapon,
 * RPG::Armor] or nil, ruby_alias): the Ruby equips stays callable as ruby_alias. */
static VALUE nev_lona_equips_install(VALUE, VALUE actor, VALUE baseItem, VALUE kinds, VALUE rubyAlias) {
    Check_Type(actor, T_CLASS);
    Check_Type(baseItem, T_CLASS);
    g_le_baseItem = baseItem;
    g_le_fastObject = false;
    if (RB_TYPE_P(kinds, T_ARRAY) && RARRAY_LEN(kinds) == 4) {
        for (int k = 0; k < 4; ++k)
            g_le_kinds[k] = rb_ary_entry(kinds, k);
        g_le_fastObject = true;
    }
    g_le_id_ruby = rb_to_id(rubyAlias);
    rb_define_method(actor, "equips", RUBY_METHOD_FUNC(lona_equips), 0);
    return Qtrue;
}
static VALUE nev_lona_equips_stats(VALUE) {
    VALUE h = rb_hash_new();
    rb_hash_aset(h, ID2SYM(rb_intern("calls")), ULONG2NUM(g_le_calls));
    rb_hash_aset(h, ID2SYM(rb_intern("slow")), ULONG2NUM(g_le_slow));
    rb_hash_aset(h, ID2SYM(rb_intern("fast_object")), g_le_fastObject ? Qtrue : Qfalse);
    return h;
}

static VALUE initRuby(VALUE) {
    /* The module and `bump` exist before the change hooks are installed: the hooks call bump. */
    g_module = rb_define_module("HardRPGNative");
    rb_define_singleton_method(g_module, "bump", RUBY_METHOD_FUNC(nev_bump), 0);
    rb_eval_string(kHelpers);
    rb_define_singleton_method(g_module, "replace", RUBY_METHOD_FUNC(nev_replace), -1);
    rb_define_singleton_method(g_module, "attr", RUBY_METHOD_FUNC(nev_attr), 2);
    rb_define_singleton_method(g_module, "stats", RUBY_METHOD_FUNC(nev_stats), 0);
    rb_define_singleton_method(g_module, "lona_input_install", RUBY_METHOD_FUNC(nev_lona_input_install), 4);
    rb_define_singleton_method(g_module, "lona_input_stats", RUBY_METHOD_FUNC(nev_lona_input_stats), 0);
    rb_define_singleton_method(g_module, "reset_stats", RUBY_METHOD_FUNC(nev_reset_stats), 0);
    rb_define_singleton_method(g_module, "set_option", RUBY_METHOD_FUNC(nev_set_option), 2);
    rb_define_singleton_method(g_module, "steady_setup", RUBY_METHOD_FUNC(nev_steady_setup), 2);
    rb_define_singleton_method(g_module, "steady_stats", RUBY_METHOD_FUNC(nev_steady_stats), 0);
    rb_define_singleton_method(g_module, "event_index", RUBY_METHOD_FUNC(nev_event_index), 1);
    rb_define_singleton_method(g_module, "steady_sprites", RUBY_METHOD_FUNC(nev_steady_sprites), 0);
    rb_gc_register_address(&g_steadyCharClasses);
    rb_gc_register_address(&g_spriteClass);
    rb_define_singleton_method(g_module, "steady_debug", RUBY_METHOD_FUNC(nev_steady_debug), 1);
    rb_gc_register_address(&g_steadyList);
    id_steady_ok = rb_intern("steady_ok?");
    iv_upper_area_sprite = rb_intern("@upper_area_sprite");
    iv_set_upper_area_sprite = rb_intern("@set_upper_area_sprite");
    iv_tileset_id = rb_intern("@tileset_id");
    gv_data_tilesets = rb_intern("$data_tilesets");
    rb_define_singleton_method(g_module, "known", RUBY_METHOD_FUNC(nev_known), 2);
    rb_define_singleton_method(g_module, "epoch", RUBY_METHOD_FUNC(nev_epoch), 0);
    rb_define_singleton_method(g_module, "checks", RUBY_METHOD_FUNC(nev_checks), 0);
    rb_define_singleton_method(g_module, "norm_line", RUBY_METHOD_FUNC(nev_norm_line), 1);
    rb_define_singleton_method(g_module, "cbench", RUBY_METHOD_FUNC(nev_cbench), 3);
    rb_gc_register_address(&g_le_baseItem);
    for (int k = 0; k < 4; ++k)
        rb_gc_register_address(&g_le_kinds[k]);
    g_le_gv[0] = rb_intern("$data_skills");
    g_le_gv[1] = rb_intern("$data_items");
    g_le_gv[2] = rb_intern("$data_weapons");
    g_le_gv[3] = rb_intern("$data_armors");
    g_le_iv_equips = rb_intern("@equips");
    g_le_iv_class = rb_intern("@class");
    g_le_iv_item_id = rb_intern("@item_id");
    g_le_id_object = rb_intern("object");
    rb_define_singleton_method(g_module, "lona_equips_install", RUBY_METHOD_FUNC(nev_lona_equips_install), 4);
    rb_define_singleton_method(g_module, "lona_equips_stats", RUBY_METHOD_FUNC(nev_lona_equips_stats), 0);

    /* Engine methods the native code calls. */
    VALUE sprite = rb_path2class("Sprite");
    for (int id : {S_SPR_update, S_SPR_x, S_SPR_y, S_SPR_set_x, S_SPR_set_y, S_SPR_set_z,
                   S_SPR_set_opacity, S_SPR_set_blend_type, S_SPR_set_bush_depth, S_SPR_set_visible,
                   S_SPR_src_rect, S_SPR_visible, S_SPR_set_ox, S_SPR_set_oy, S_SPR_set_viewport, S_SPR_opacity,
                   S_SPR_set_zoom_x, S_SPR_set_zoom_y, S_SPR_set_mirror, S_SPR_set_angle})
        engineSlot(id, sprite);
    engineSlot(S_RECT_set, rb_path2class("Rect"));
    g_graphics = rb_path2class("Graphics");
    g_toneClass = rb_path2class("Tone");
    engineSlot(S_GFX_width, rb_singleton_class(g_graphics));
    engineSlot(S_GFX_height, rb_singleton_class(g_graphics));
    g_slots[S_GFX_width].owner_name = g_slots[S_GFX_height].owner_name = "Graphics.";
    /* Builtins the native code does itself (Array#clear, String#==, String#!=): only while
     * they are not redefined, which the resolution check sees. */
    struct { int id; VALUE klass; } builtins[] = {
        {S_ARY_clear, rb_cArray}, {S_STR_eq, rb_cString}, {S_STR_neq, rb_cString}, {S_ARY_aref, rb_cArray},
        {S_INT_zero, rb_cInteger}, {S_INT_truncate, rb_cInteger}, {S_FLO_truncate, rb_cFloat},
        {S_INT_between, rb_cInteger}, {S_OBJ_is_a, rb_cObject}, {S_ARY_each, rb_cArray},
        {S_ARY_delete_if, rb_cArray}, {S_ARY_each_with_index, rb_cArray}, {S_ENUM_find, rb_cArray},
        {S_HSH_aref, rb_cHash}, {S_HSH_aset, rb_cHash}, {S_HSH_each_value, rb_cHash}, {S_ARY_any, rb_cArray},
        {S_HSH_values, rb_cHash}, {S_ARY_select, rb_cArray}, {S_ARY_collect, rb_cArray}, {S_ARY_plus, rb_cArray},
        {S_SYM_eqq, rb_cSymbol}, {S_STR_include, rb_cString}, {S_TONE_eq, g_toneClass}};
    for (auto &b : builtins) {
        Slot &s = g_slots[b.id];
        /* The method that class has now (String#!= is BasicObject#!=, which calls ==;
         * Integer#between? is Comparable's; is_a? is Kernel's). */
        VALUE um = instanceMethod(b.klass, s.mid);
        s.kind = SK_ENGINE; /* never called through .engine; only checked */
        s.engine = nullptr;
        s.owner = rb_funcall(um, rb_intern("owner"), 0);
        s.expect = instanceMethod(s.owner, s.mid); /* what resolves_to? compares with */
        rb_gc_register_mark_object(s.expect);
    }
    /* RPG data classes come from the engine's module_rpg3 (attr_accessors). */
    attrSlotFrom(S_MAP_scroll_type, rpgClass("RPG::Map"));
    attrSlotFrom(S_MAP_width, rpgClass("RPG::Map"));
    attrSlotFrom(S_MAP_height, rpgClass("RPG::Map"));
    attrSlotFrom(S_EVENT_id, rpgClass("RPG::Event"));
    attrSlotFrom(S_PAGE_graphic, rpgClass("RPG::Event::Page"));
    attrSlotFrom(S_GRAPHIC_character_name, rpgClass("RPG::Event::Page::Graphic"));
    g_str_sex_pos = rb_obj_freeze(rb_str_new_cstr("sex_pos"));
    rb_gc_register_mark_object(g_str_sex_pos);
    g_str_char = rb_obj_freeze(rb_str_new_cstr("-char-"));
    rb_gc_register_mark_object(g_str_char);
    attrSlotFrom(S_MAP_data, rpgClass("RPG::Map"));
    attrSlotFrom(S_TS_flags, rpgClass("RPG::Tileset"));
    engineSlot(S_TBL_aref, rb_path2class("Table"));
    /* RPG::CommonEvent#autorun? is the engine's `@trigger == 1`: checked, then read directly. */
    {
        Slot &s = g_slots[S_CE_autorun];
        s.kind = SK_KNOWN;
        s.owner = rpgClass("RPG::CommonEvent");
        s.expect = instanceMethod(s.owner, s.mid);
        rb_gc_register_mark_object(s.expect);
    }
    /* MiniFFI#call and DL::CPtr#[] / #to_i (engine): checked, the key natives do their work. */
    if (rb_const_defined(rb_cObject, rb_intern("MiniFFI"))) {
        VALUE ffi = rb_path2class("MiniFFI");
        VALUE dl = rb_const_defined(rb_cObject, rb_intern("DL")) ? rb_const_get(rb_cObject, rb_intern("DL")) : Qnil;
        VALUE cptr = !NIL_P(dl) && rb_const_defined_at(dl, rb_intern("CPtr")) ? rb_const_get_at(dl, rb_intern("CPtr")) : Qnil;
        struct { int id; VALUE klass; } known[] = {{S_FFI_call, ffi}, {S_DL_aref, cptr}, {S_DL_to_i, cptr}};
        for (auto &k : known) {
            if (NIL_P(k.klass))
                continue;
            Slot &s = g_slots[k.id];
            s.kind = SK_KNOWN;
            s.owner = k.klass;
            s.expect = instanceMethod(k.klass, s.mid);
            rb_gc_register_mark_object(s.expect);
        }
    }
    id_src_rect_iv = rb_intern("src_rect");
    g_float_256 = DBL2NUM(256.0);
    rb_gc_register_mark_object(g_float_256);
    return Qnil;
}

/* After each game script section ran: let the policy script swap defaults. */
static VALUE sectionHook(VALUE arg) {
    VALUE *a = (VALUE *)arg;
    return rb_funcall(g_module, rb_intern("section_loaded"), 2, a[0], a[1]);
}

void nativeEventsSectionLoaded(VALUE fname, VALUE source) {
    if (NIL_P(g_module) || !rb_respond_to(g_module, rb_intern("section_loaded")))
        return;
    if (g_spriteBase == Qnil && rb_const_defined(rb_cObject, rb_intern("Sprite_Base")))
        g_spriteBase = rb_const_get(rb_cObject, rb_intern("Sprite_Base"));
    VALUE a[2] = {fname, source};
    int state = 0;
    rb_protect(sectionHook, (VALUE)a, &state);
    if (state)
        rb_set_errinfo(Qnil); /* the policy script failing must not stop the game */
}
