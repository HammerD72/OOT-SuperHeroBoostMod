#include "../../core/dispatch.h"
#include "../../core/hid.h"
#include "stamina.h"
#include "../../core/config.h"
#include "../../core/clock.h"

/* Stamina system hooks (independent implementation).
 *
 *  - Y (sword): costs stamina during combat.
 *  - A (dodge): costs stamina only when it actually rolls, i.e. when pressed with the
 *    stick deflected (standing still A costs nothing).
 *  - Sprinting (A held while moving) drains stamina gradually.
 *  - X (jump): costs stamina.
 *  Exhausted (empty, until it refills completely): the evasive actions are blocked (roll, jump, backflip, sidestep,
 *  sprint), and sword attacks stay available but play at FATIGUE_RATE speed and deal FATIGUE_DAMAGE of their damage
 *  (core/player.c applies both through stamina_fatigued()). Link also moves at TIRED_MOVE_SPEED on the ground and the
 *  shield cannot be raised (features/manual_shield asks stamina_guard_blocked(); a raised shield comes down). Items
 *  are not limited.
 * Values are placeholders (stamina_default_config + the constants below).
 */

void hud_set_stamina(float value, float cap, float show);
u32 hud_frame_count(void);
void hud_set_tired(unsigned int t);
u32 player_take_events(void);
u32 player_guard_seq(void);
static u32 g_guard_seen, g_inactive_since;
static volatile u32 g_sprint_a;   /* A held and not taken away by the stamina rules (last input read) */
static volatile u32 g_tired;      /* exhausted and the costly actions are locked (the input filter's lock) */
#define TIRED_MOVE_SPEED 0.75f    /* exhausted: Link's ground speed is scaled by this (walking and running) */

/* Ground-movement hook (main+0x9352F0, x0 player, x1 direction, s0 speed). Only the player's own call (it returns to
 * main+0x934994) is touched: while A (or L3, when enabled) is held his speed is multiplied by the sprint setting, as
 * the game's own sprint is "A held while moving", and while exhausted by TIRED_MOVE_SPEED. Rolling, swimming and
 * climbing do not go through this call (swimming is slowed through the stick instead). */
extern char MAIN_SCHED_VT[];
u32 g_speed_dbg[2];   /* calls from the player's site, calls changed */
void stamina_speed_hook(void *regs) {
    unsigned pct = g_shbcfg.sprint_speed_pct;
    int boost = pct != 100 && pct >= 50 && pct <= 400;
    u32 tired = g_tired;
    if (!boost && !tired) return;
    u64 base = (u64)MAIN_SCHED_VT - 0x4B05318ull;
    u64 lr = *(u64 *)((unsigned char *)regs + 0x08);   /* saved x30 = return address of this call */
    if (lr != base + 0x934994ull) return;
    g_speed_dbg[0]++;
    float k = tired ? TIRED_MOVE_SPEED : 1.0f;
    if (boost && g_sprint_a) k = k * (float)pct / 100.0f;
    if (k == 1.0f) return;
    float *s0 = (float *)((unsigned char *)regs + 0xB0);   /* saved d0: the speed argument */
    *s0 = *s0 * k;
    g_speed_dbg[1]++;
}
/* features/manual_shield: no guard while exhausted (combat-only presets: in combat), where blocking costs stamina */
int stamina_guard_blocked(void) {
    unsigned p = g_shbcfg.preset;
    return g_tired && (p == 2 ? 0 : p == 3 ? g_shbcfg.cost_block : 1);
}
int player_state_is(const char *name);
int player_state_starts(const char *prefix);
int player_active(void);
int player_dead(void);
int player_max_life(void);
int player_in_combat(void);
void player_mark_combat(void);
int player_guarding(void);
int player_climbing(void);
int player_swimming(void);
int player_state_restarted(void);

/* Capacity: 75 (= 75% of the original 100) up to 3 hearts; every heart after the 3rd adds 75/17, so 20 hearts = 150. */
#define STAMINA_BASE 75.0f
#define STAMINA_PER_HEART (STAMINA_BASE / 17.0f)
#define PEV_ROLL 1u
#define PEV_SIDESTEP 2u
#define PEV_JUMP 4u
#define PEV_ATTACK 8u
#define PEV_GUARDHIT 16u
#define PEV_SHOT 32u
#define PEV_BOOMERANG 64u
#define PEV_HAMMER 128u
#define PEV_BACKFLIP 256u
#define PEV_SPIN 512u
#define PEV_CLIMBJUMP 1024u
#define PEV_SWIMDASH 2048u

#define LIFE_QUARTERS 20u       /* placeholder: 5 hearts, not read from the game yet */
#define COMBAT_HOLD_FRAMES 180u
#define DT_FRAME (1.0f / 60.0f)

#define JUMP_COST 8.0f
#define SPIN_COST 12.0f            /* spin attack (quick or charged): a plain swing is 8 */
#define GUARD_HOLD_PER_SEC 1.0f    /* shield held up */
/* TEST: climbing costs stamina (set to 0 to turn it off) */
#define CLIMB_STAMINA 1
#define CLIMB_DRAIN_PER_SEC 1.0f    /* on a wall / vines / ladder / hanging from a ledge */
#define CLIMB_JUMP_COST 10.0f
/* TEST: swimming costs stamina (set to 0 to turn it off) */
#define SWIM_STAMINA 1
#define SWIM_DRAIN_PER_SEC 0.5f
#define SWIM_DASH_COST 5.0f
#define SWIM_DASH_MERGE 4u       /* frames: two stroke signals this close together are one stroke */
#define SWIM_STROKE_CYCLE 36u    /* frames: one visible stroke while the dash is kept going (about 0.6 s, from a capture) */
#define SWIM_TIRED_SPEED 0.75f   /* out of stamina: the stick is scaled, so Link swims slower */
#define CLIMB_JUMP_MERGE 4u      /* frames: two jump-start signals this close together are one jump */
#define CLIMB_JUMP_CYCLE 20u     /* frames: a jump restarted by a press during a jump costs only after this long (one visible jump) */
#define RUN_DRAIN_PER_SEC 8.0f
#define SHOT_COST 8.0f              /* bow / slingshot / hookshot / longshot shot (a sword swing is 8) */
#define EXHAUST_RECOVER 15.0f
#define REGEN_DELAY 0.8f             /* seconds without actions before refilling */
#define COMBAT_REGEN_DELAY 1.8f      /* ... while in combat (an enemy is on the player or he just fought) */
#define REGEN_PER_SEC 24.0f
#define TIRED_REGEN_DELAY 2.5f       /* exhausted (yellow): longer wait ... */
#define TIRED_REGEN_PER_SEC 48.0f    /* ... then twice as fast */
#define STICK_MAX 32767.0f
#define STICK_MOVE2 (0.30f * 0.30f * STICK_MAX * STICK_MAX)   /* deflected enough to roll/walk */
#define STICK_RUN2 (0.85f * 0.85f * STICK_MAX * STICK_MAX)    /* running */

/* Diagnostics read by tools/live_check.py (in .data so they are file-backed). */
u64 g_st_seen = 0x100000000ull;  /* OR of every button mask seen at site 3 (+base) */
u32 g_st_count = 0x10000000u;
u32 g_st_dbg[6] = {0x10000000u, 0x10000000u, 0x10000000u, 0x10000000u, 0x10000000u, 0x10000000u};   /* rolls, jumps, run frames, exhausted */

static StaminaState g_stamina;
static StaminaConfig g_config;
static u32 g_initialized;
static u64 g_prev_buttons;
static u32 g_action_token;
static u32 g_combat_hold;
static u32 g_exhausted;
static u32 g_last_frame;
static u32 g_same_reads;

/* ---- configuration (core/config.h, patched by the companion app) ---- */
enum { K_JUMP, K_ATTACK, K_SPRINT, K_BLOCK, K_SHOOT, K_ROLL };
static int combat_only_mode(void) {
    return g_shbcfg.preset == 1 || (g_shbcfg.preset == 3 && g_shbcfg.combat_only);
}
static int sprint_enabled(void) {
    return g_shbcfg.preset == 3 ? g_shbcfg.cost_sprint : 1;   /* every other preset drains while sprinting */
}
/* does this kind of action cost stamina right now under the current preset? Sprinting is never limited to combat. */
static int cost_on(int kind) {
    unsigned p = g_shbcfg.preset;
    int on;
    if (kind == K_SPRINT) return sprint_enabled();
    if (p == 2) on = 0;                                      /* sprint only (sprint-only style): nothing else costs */
    else if (p == 3)                                         /* advanced: each one by hand */
        on = kind == K_JUMP ? g_shbcfg.cost_jump : kind == K_ATTACK ? g_shbcfg.cost_attack :
             kind == K_BLOCK ? g_shbcfg.cost_block : kind == K_SHOOT ? g_shbcfg.cost_shoot : g_shbcfg.cost_roll;
    else on = 1;                                             /* hardcore / hardcore combat only: everything */
    if (!on) return 0;
    if (kind == K_BLOCK) return 1;                           /* taking a hit on the shield is combat by definition (ranged attackers are not "near") */
    return !combat_only_mode() || player_in_combat();
}

/* Exhausted and the costly actions are locked (combat-only presets: only in combat): core/player.c slows the sword
 * swings and halves their damage while this is set, if attacks cost stamina under the current preset. */
static u32 g_fatigue;
int stamina_fatigued(void) { return g_fatigue; }
static int attack_costs(void) {
    unsigned p = g_shbcfg.preset;
    return p == 2 ? 0 : p == 3 ? g_shbcfg.cost_attack : 1;
}
int hud_button_swap(void);   /* core/hud.c: the game's Swap Jump Controls option (jump on B instead of X) */
int hud_a_context(void);     /* core/hud.c: the game's A prompt (talk, open, check ...) is up */
/* Buttons that start an evasive action right now: jump (X, or B with the game's swap), and A while moving or
 * targeting (roll, sprint, backflip, sidestep, jump attack). A standing still, or with the game's A prompt up
 * while not targeting, talks / opens / checks and is left alone. */
static u64 evasive_mask(int jump, int dodge, u32 moving) {
    u64 m = 0;
    if (jump) m |= hud_button_swap() ? BTN_B : BTN_X;
    if (dodge) {
        int targeting = player_state_starts("LockOn");
        if (targeting || (moving && !hud_a_context())) m |= BTN_A;
    }
    return m;
}

static void ensure_init(void) {
    if (g_initialized) return;
    stamina_default_config(&g_config);
    stamina_init(&g_stamina, &g_config, LIFE_QUARTERS);
    g_stamina.cap = STAMINA_BASE;
    g_stamina.stamina = STAMINA_BASE;
    g_initialized = 1;
}

/* NpadFullKeyState: left stick = two s32 at +0x10 (x, y). Returns max squared deflection. */
int g_stick_dbg[16] = {0x7777};
static float stick_mag2(const HidView *v) {
    float best = 0.0f;
    for (u32 i = 0; i < v->count; i++) {
        volatile int *p = (volatile int *)((unsigned char *)v->samples + (u64)i * HID_STRIDE + 0x10);
        if (i < 8) { g_stick_dbg[i * 2] = p[0]; g_stick_dbg[i * 2 + 1] = p[1]; }
        float x = (float)p[0], y = (float)p[1];
        float m = x * x + y * y;
        if (m > best) best = m;
    }
    return best;
}

/* L3 sprint: the game only plays the sprint animation while A is held, and pressing A while
 * already moving makes Link roll first. So L3 is injected as A, and on the frame the A press
 * arrives while the stick is pushed the stick is centred for two frames: the game sees the
 * press while standing, which is the "hold A then move" case (sprint, no roll). */
static u32 g_l3_a;         /* A is being injected for L3 */
static u32 g_l3_neutral;   /* frames left with the stick centred (avoid the roll) */
static u32 g_l3_frame;     /* last rendered frame seen here */

/* Toggle mode (sprint_l3_toggle): a press of L3 turns the sprint on, the next one off. It also stops when stamina
 * runs out, when the player presses A (their own roll / sprint takes over) and in events (dialogues, shops: an
 * injected A would answer them). */
static u32 g_l3_on, g_l3_prev;
/* A toggled sprint also ends when the player stops moving: armed once he has moved since the toggle (so a toggle
 * pressed standing still waits for the first step), then L3_IDLE_FRAMES rendered frames with the stick at rest. */
#define L3_IDLE_FRAMES 12u
static u32 g_l3_armed, g_l3_idle, g_l3_idle_frame;
/* Link is carrying or lifting something (jar, bush, rock): the sprint's A would throw it, so none is injected; the
 * sprint then is only the speed boost (g_sprint_a), so he runs with the object. Set by features/manual_shield (its frame
 * hook runs whatever the guard option is). */
extern unsigned char g_ms_carrying;
/* L3 is sprinting (held, or toggled on) */
static u32 l3_sprint(u64 b) {
    if (!g_shbcfg.sprint_l3) return 0;
    return g_shbcfg.sprint_l3_toggle ? g_l3_on : (b & BTN_L3) != 0;
}
int hud_game_covered(void);   /* core/hud.c: a menu covers the game */
static void l3_inject_a(const HidView *v, u64 buttons, u32 moving) {
    /* Never under a menu: an A held there is the menu's A (on the pause menu's Items tab it puts the highlighted
     * item in the item box, which took items off the mod's buttons). A toggled sprint stops with the pause. */
    if (hud_game_covered()) {
        g_l3_on = 0; g_l3_a = 0; g_l3_neutral = 0;
        g_l3_prev = (buttons & BTN_L3) != 0;
        return;
    }
    u32 l3 = (buttons & BTN_L3) != 0, want;
    /* Lifting or carrying: the object flag only turns on once the lift is done, so the lift states count too (their
     * first frames are exactly when an injected A would throw the object again). The toggled sprint is dropped as the
     * lift starts: it is what picked the object up (an injected A next to it), and left on it threw it again at once
     * and on every new pickup. Pressing the sprint button again while carrying only gives the speed. */
    u32 carrying = g_ms_carrying != 0 || player_state_starts("Lift") || player_state_starts("Grab") ||
                   player_state_starts("HoldItem");
    static u32 carry_prev;
    if (carrying && !carry_prev) g_l3_on = 0;
    carry_prev = carrying;
    if (g_shbcfg.sprint_l3 && g_shbcfg.sprint_l3_toggle) {
        if (l3 && !g_l3_prev) { g_l3_on = !g_l3_on; g_l3_armed = 0; g_l3_idle = 0; }
        if ((buttons & BTN_A) || g_exhausted || player_state_starts("Evt")) g_l3_on = 0;
        if (g_l3_on) {
            u32 f = hud_frame_count();
            if (moving) { g_l3_armed = 1; g_l3_idle = 0; }
            else if (g_l3_armed && f != g_l3_idle_frame) {   /* stopped: the sprint lets go by itself */
                g_l3_idle_frame = f;
                if (++g_l3_idle >= shb_frames(L3_IDLE_FRAMES)) g_l3_on = 0;
            }
        }
        want = g_l3_on;
    } else {
        g_l3_on = 0;
        want = g_shbcfg.sprint_l3 && l3;
    }
    g_l3_prev = l3;
    /* Standing still (stick at rest): no A either. The sprint's A only matters while running, and held on the spot next to
     * a jar it lifted it by itself (the game takes a held A as the lift once Link is stopped against the object), so the
     * player's own A then threw it. The toggle keeps counting its idle frames (it still lets go by itself), it just no
     * longer holds A meanwhile. */
    if (!want || (buttons & BTN_A) || carrying || !moving) {   /* (carrying: no A, it would throw the object) */
        g_l3_a = 0;
        g_l3_neutral = 0;
        return;
    }
    u32 now = hud_frame_count();
    u32 new_frame = now != g_l3_frame;
    g_l3_frame = now;
    if (!g_l3_a && moving) g_l3_neutral = 2;
    g_l3_a = 1;
    for (u32 i = 0; i < v->count; i++)
        hid_set_buttons(v, i, hid_get_buttons(v, i) | BTN_A);
    if (g_l3_neutral) {
        for (u32 i = 0; i < v->count; i++) {
            volatile int *p = (volatile int *)((unsigned char *)v->samples + (u64)i * HID_STRIDE + 0x10);
            p[0] = 0;
            p[1] = 0;
        }
        if (new_frame) g_l3_neutral--;
    }
}

#define RUN_HOLD_FRAMES 12u
static u32 g_run_hold;
u32 g_st_guard;           /* diagnostic: guard hits that cost stamina */
float g_st_lowest = 1.0e9f;   /* diagnostic: lowest stamina right after a guard hit */
static u32 g_jump_pressed;      /* the jump button went down since the last frame (the player's own press) */
static u32 g_climb_jump_frame;  /* frame of the last climb jump that cost */
static u32 g_dash_pressed;      /* the swim-dash button (the jump button: X, or B with Swap Jump Controls) went down */
static u32 g_swim_dash_frame;   /* frame of the last stroke that cost (0 = none yet) */
static u32 g_drop_tick;   /* frames since Link ran out of stamina while climbing */
static void spend(float cost) {
    g_stamina.stamina -= cost * g_stamina.drain_multiplier;
    if (g_stamina.stamina < 0.0f) g_stamina.stamina = 0.0f;
    g_stamina.idle_seconds = 0.0f;
}

/* Buttons that went down in samples not looked at before. The game reads a history of samples (sampling number at
 * +0, newest first) and OR-ing them all hides presses repeated faster than the history is long: the button looks
 * held the whole time. Walking the new samples oldest first sees every press. */
static long long g_seq_last = -1;
static u64 g_seq_btns;
static u64 fresh_presses(const HidView *v) {
    u64 out = 0;
    long long cur = g_seq_last, top = -1;
    for (u32 i = 0; i < v->count; i++) {
        long long s = *(volatile long long *)((unsigned char *)v->samples + (u64)i * HID_STRIDE);
        if (s > top) top = s;
    }
    if (top < cur) cur = -1;   /* numbering started over (controller reconnected) */
    for (u32 k = 0; k < v->count; k++) {
        long long best = 0;
        u32 bi = 0xFFFFFFFFu;
        for (u32 i = 0; i < v->count; i++) {
            long long s = *(volatile long long *)((unsigned char *)v->samples + (u64)i * HID_STRIDE);
            if (s > cur && (bi == 0xFFFFFFFFu || s < best)) { best = s; bi = i; }
        }
        if (bi == 0xFFFFFFFFu) break;
        u64 b = hid_get_buttons(v, bi);
        out |= b & ~g_seq_btns;
        g_seq_btns = b;
        cur = best;
    }
    g_seq_last = cur;
    return out;
}

/* ---- TEST: swim log, save:/slot_00/shbswim.bin (one entry per frame in the water, written when Link leaves it).
 * Changes nothing the game sees. ---- */
#define SWIM_LOG 0   /* 1: write the swim / climb log (diagnostic) */
const char *player_state_name(void);
typedef struct { void *h; } SlFile;
typedef struct { int flags; } SlWriteOpt;
extern u32 fs_create_file(const char *path, long long size);
extern u32 fs_open_file(SlFile *out, const char *path, int mode);
extern u32 fs_write_file(SlFile f, long long off, const void *buf, unsigned long long size, const SlWriteOpt *opt);
extern u32 fs_set_file_size(SlFile f, long long size);
extern void fs_close_file(SlFile f);
typedef struct { u32 frame, calls, seq_new, seq_old, merged, tapped, flags; float stamina; char st[16];
                 unsigned char pl[0x600], anim[0x100]; } SwimLog;   /* pl: player component +0..+0x600, anim: [table+0x40] +0..+0x100 */
extern u64 g_player_comp, g_player_table;
#define SL_N 256
static SwimLog g_sl[SL_N];
static u32 g_sl_n, g_sl_calls, g_sl_dumped, g_sl_was;
static u64 g_sl_tap;
static long long g_sl_seq_new, g_sl_seq_old;
static void sl_view(const HidView *v, u64 tapped) {
    long long hi = -1, lo = -1;
    for (u32 i = 0; i < v->count; i++) {
        long long s = *(volatile long long *)((unsigned char *)v->samples + (u64)i * HID_STRIDE);
        if (s > hi) hi = s;
        if (lo < 0 || s < lo) lo = s;
    }
    g_sl_seq_new = hi; g_sl_seq_old = lo;
    g_sl_tap |= tapped;
    g_sl_calls++;
}
static void sl_dump(void) {
    static unsigned char hdr[16] = {'S', 'W', 'L', 'G', 2};
    u32 n = g_sl_n;
    for (int i = 0; i < 4; i++) hdr[8 + i] = (unsigned char)(n >> (8 * i));
    long long size = 16 + (long long)sizeof g_sl;
    SlFile f = {0};
    fs_create_file("save:/slot_00/shbswim.bin", size);
    if (fs_open_file(&f, "save:/slot_00/shbswim.bin", 2 | 4)) return;
    SlWriteOpt opt = {1};
    fs_set_file_size(f, size);
    fs_write_file(f, 0, hdr, 16, &opt);
    fs_write_file(f, 16, g_sl, sizeof g_sl, &opt);
    fs_close_file(f);
    g_sl_dumped = n;
}
static void sl_frame(u32 now, u64 merged, u32 flags) {
    int wet = player_swimming() || player_climbing();
    if (wet && (player_state_starts("SwimDash") || player_state_starts("Climb") ||
                player_state_starts("Ladder"))) {   /* dash / climb / ladder frames only */
        SwimLog *e = &g_sl[g_sl_n % SL_N];
        const char *st = player_state_name();
        e->frame = now; e->calls = g_sl_calls; e->seq_new = (u32)g_sl_seq_new; e->seq_old = (u32)g_sl_seq_old;
        e->merged = (u32)merged; e->tapped = (u32)g_sl_tap; e->flags = flags; e->stamina = g_stamina.stamina;
        for (int i = 0; i < 16; i++) e->st[i] = st[i];
        u64 pl = g_player_comp, an = g_player_table > 0x10000ULL ? *(volatile u64 *)(g_player_table + 0x40) : 0;
        for (int i = 0; i < 0x600; i++) e->pl[i] = pl > 0x10000ULL ? *(volatile unsigned char *)(pl + i) : 0;
        for (int i = 0; i < 0x100; i++) e->anim[i] = an > 0x10000ULL ? *(volatile unsigned char *)(an + i) : 0;
        g_sl_n++;
    } else if (!wet && g_sl_was && g_sl_n != g_sl_dumped) {
        sl_dump();
    }
    g_sl_was = wet;
    g_sl_tap = 0;
    g_sl_calls = 0;
}

void stamina_on_input(u32 site, void *a0, void *a1, void *a2, u32 stock_result) {
    (void)a2;
    ensure_init();
    if (!a0) return;

    /* Same argument reading as the input wrappers: a1 is the sample count. */
    u32 count = hid_sample_count(a1, stock_result);
    if (count == 0 || count > 64) return;

    HidView view = {a0, count, 0};

    if (site != 3) return;   /* only site 3 runs during gameplay */
    if (player_dead()) {     /* death ragdoll / game over: never filter the menu's buttons */
        g_sprint_a = 0;
        g_l3_a = 0;
        g_l3_on = 0;
        g_l3_neutral = 0;
        player_take_events();
        g_fatigue = 0;
        g_tired = 0;
        hud_set_tired(0);
        hud_set_stamina(g_stamina.stamina, g_stamina.cap, 0.0f);
        return;
    }
    if (!g_shbcfg.stamina_enabled) {   /* stamina system switched off in the config */
        g_fatigue = 0;
        g_tired = 0;
        u64 b = hid_merge_buttons(&view);
        l3_inject_a(&view, b, stick_mag2(&view) > STICK_MOVE2);
        g_sprint_a = ((b & BTN_A) || l3_sprint(b)) != 0;
        player_take_events();
        hud_set_tired(0);
        hud_set_stamina(g_stamina.stamina, g_stamina.cap, 0.0f);
        return;
    }

    u64 buttons = hid_merge_buttons(&view);
    g_st_seen |= buttons;
    g_st_count = count;
    u64 pressed = buttons & ~g_prev_buttons;
    g_prev_buttons = buttons;
    u64 tapped = pressed | fresh_presses(&view);   /* every press, also when mashed (used for the stroke / jump counts) */
    if (SWIM_LOG) sl_view(&view, tapped);
    if (tapped & (hud_button_swap() ? BTN_B : BTN_X)) g_dash_pressed = 1;   /* swim dash = the jump button (swim log, 2026-11-18) */
    if (tapped & (hud_button_swap() ? BTN_B : BTN_X)) {   /* stick pulled down: that is a drop, not a jump */
        int down = 0;
        for (u32 i = 0; i < count; i++)
            if (((volatile int *)((unsigned char *)view.samples + (u64)i * HID_STRIDE + 0x10))[1] < -16000) down = 1;
        if (!down) g_jump_pressed = 1;
    }

    float m2 = stick_mag2(&view);
    u32 moving = m2 > STICK_MOVE2;
    /* Sprint: A held, or L3 held when the app option is on (L3 is injected as A further down,
     * so the game's sprint animation plays; the stick is centred on the press to avoid the roll). */
    u32 sprint_held = ((buttons & BTN_A) || l3_sprint(buttons)) != 0;
    u32 running = sprint_held && moving;

    /* State advances once per rendered frame (the reader can run more than once). */
    u32 now = hud_frame_count();
    u32 frames = now - g_last_frame;
    int new_frame = (now == 0) || frames != 0;
    if (frames > 4) frames = 1;
    if (frames == 0 && now != 0) g_same_reads++; else g_same_reads = 0;
    g_last_frame = now;
    /* Outside the world (menus, pause, game over, dead) nothing of this runs. */
    if (!(player_active() && g_same_reads <= 8)) {
        player_take_events();
        g_l3_a = 0;
        g_l3_neutral = 0;
        /* shield hits survive a short pause (the player's hit reaction); after a real break (menu, loading) they are dropped */
        if (!g_inactive_since) g_inactive_since = now ? now : 1;
        if (now - g_inactive_since > shb_frames(60u)) g_guard_seen = player_guard_seq();
        g_combat_hold = 0;
        g_tired = 0;   /* no slow-down or shield block in scripted scenes */
        hud_set_tired(0);
        hud_set_stamina(g_stamina.stamina, g_stamina.cap, 0.0f);
        return;
    }
    g_inactive_since = 0;
    float dt = (now == 0 ? 1u : frames) * shb_dt_frame();   /* real frame time, 1/60 when there is no clock */

    if (g_exhausted && g_stamina.stamina >= g_stamina.cap - 0.5f) g_exhausted = 0;   /* must refill completely */
    if (!g_exhausted && g_stamina.stamina <= 0.0f) g_exhausted = 1;

    if (new_frame) {
        int mq = player_max_life();
        if (mq >= 4) {                                  /* quarters -> hearts */
            int hearts = mq / 4;
            if (hearts < 3) hearts = 3;
            if (hearts > 20) hearts = 20;
            float cap = STAMINA_BASE + (float)(hearts - 3) * STAMINA_PER_HEART;
            if (cap != g_stamina.cap) g_stamina.cap = cap;
        }
        if (g_stamina.stamina > g_stamina.cap) g_stamina.stamina = g_stamina.cap;
        /* Costs come from the player's ACTIONS (player_track), not from button presses. */
        u32 ev = player_take_events();
        if ((ev & PEV_ATTACK) && cost_on(K_ATTACK)) {
            g_combat_hold = COMBAT_HOLD_FRAMES;
            g_stamina.in_combat = 1;   /* the first swing already counts */
            stamina_begin_action(&g_stamina, &g_config, ACTION_SLASH, 0, 0, ++g_action_token);
            g_st_dbg[4]++;
        }
        if ((ev & PEV_SPIN) && cost_on(K_ATTACK)) {
            g_combat_hold = COMBAT_HOLD_FRAMES;
            g_stamina.in_combat = 1;
            spend(SPIN_COST);
            g_st_dbg[4]++;
        }
        /* Climb jump: charged on the frame the game starts the jump, not on the button press. The first jump is an
         * entry into ClimbJump; a jump chained from a jump keeps the state name (ClimbJump into ClimbJump) but the
         * game marks the restart (player_state_restarted), the same as a swim stroke. Presses the game ignores
         * start nothing and cost nothing. The game restarts the jump on every press during a jump, but Link only does
         * a new visible jump about every CLIMB_JUMP_CYCLE frames, so a restart costs only after that long. */
        u32 jlog = g_jump_pressed ? 16u : 0u;
        if (CLIMB_STAMINA && cost_on(K_JUMP)) {
            u32 since = g_climb_jump_frame ? now - g_climb_jump_frame : 0xFFFFFFFFu;
            int jumped = ((ev & PEV_CLIMBJUMP) && since >= shb_frames(CLIMB_JUMP_MERGE)) ||
                         ((player_state_is("ClimbJump") || player_state_is("LadderJump")) && player_state_restarted() &&
                          since >= shb_frames(CLIMB_JUMP_CYCLE));
            if (jumped) {
                jlog |= 32u;
                spend(CLIMB_JUMP_COST);
                g_climb_jump_frame = now ? now : 1;
                g_st_dbg[1]++;
            }
        }
        g_jump_pressed = 0;
        /* Swim dash: 5 per visible stroke. A dash from SwimWait/SwimMove (an entry into SwimDash) always costs. Pressing
         * during a dash restarts it (SwimDash into SwimDash, marked by player_state_restarted) on every press, but
         * Link only shows a new stroke about every SWIM_STROKE_CYCLE frames, so a restart costs only once that much
         * time has passed since the last charge; mashing faster keeps the dash going without paying for each press. */
        u32 slf = ((ev & PEV_SWIMDASH) ? 1u : 0u) | (g_dash_pressed ? 2u : 0u) | (g_exhausted ? 8u : 0u) | (frames << 8) | jlog;
        if (SWIM_STAMINA && cost_on(K_SPRINT)) {
            u32 since = g_swim_dash_frame ? now - g_swim_dash_frame : 0xFFFFFFFFu;
            int entry = (ev & PEV_SWIMDASH) && since >= shb_frames(SWIM_DASH_MERGE);
            int restart = player_state_starts("SwimDash") && player_state_restarted() && since >= shb_frames(SWIM_STROKE_CYCLE);
            if (entry || restart) {
                spend(SWIM_DASH_COST);
                g_swim_dash_frame = now ? now : 1;
                slf |= 4u;
            }
        }
        g_dash_pressed = 0;
        if (SWIM_LOG) sl_frame(now, buttons, slf);
        if ((ev & PEV_ROLL) && cost_on(K_ROLL)) {
            g_combat_hold = COMBAT_HOLD_FRAMES;
            spend(g_config.roll_cost);
            g_st_dbg[0]++;
        }
        if ((ev & PEV_BACKFLIP) && cost_on(K_ROLL)) {
            g_combat_hold = COMBAT_HOLD_FRAMES;
            spend(g_config.backflip_cost);
        }
        if ((ev & PEV_SIDESTEP) && cost_on(K_ROLL)) {
            g_combat_hold = COMBAT_HOLD_FRAMES;
            spend(g_config.sidestep_cost);
        }
        if ((ev & PEV_SHOT) && cost_on(K_SHOOT)) {   /* bow / slingshot / hookshot */
            g_combat_hold = COMBAT_HOLD_FRAMES;
            spend(SHOT_COST);
        }
        if ((ev & PEV_BOOMERANG) && cost_on(K_ATTACK)) {
            g_combat_hold = COMBAT_HOLD_FRAMES;
            spend(g_config.weapon_cost[0] * g_config.move_cost_scale[1]);
        }
        if ((ev & PEV_HAMMER) && cost_on(K_ATTACK)) {
            g_combat_hold = COMBAT_HOLD_FRAMES;
            spend(g_config.weapon_cost[2]);
        }
        u32 gseq = player_guard_seq(), ghits = gseq - g_guard_seen;
        g_guard_seen = gseq;
        if (ghits && ghits < 8 && cost_on(K_BLOCK)) {   /* a hit on the shield costs stamina */
            g_combat_hold = COMBAT_HOLD_FRAMES;
            spend(g_config.block_base_cost);
            g_st_guard++;
            player_mark_combat();
            if (g_stamina.stamina < g_st_lowest) g_st_lowest = g_stamina.stamina;
        }
        if ((ev & PEV_JUMP) && cost_on(K_JUMP)) {
            spend(JUMP_COST);
            g_st_dbg[1]++;
        }
        u32 in_combat = g_combat_hold != 0;
        if (g_combat_hold) g_combat_hold--;
        g_stamina.in_combat = in_combat;

        /* Sprint: A held while the move state is active drains gradually. */
        /* A roll starts with A + stick while the player is still in "Move" for a few frames: that is not a sprint.
         * Sprinting only counts once A has been held for RUN_HOLD_FRAMES in the Move state. */
        if (running && player_state_is("Move")) g_run_hold += (frames ? frames : 1); else g_run_hold = 0;
        u32 draining = g_run_hold >= shb_frames(RUN_HOLD_FRAMES) && !g_exhausted && g_stamina.stamina > 0.0f && cost_on(K_SPRINT);
        if (draining) {
            g_stamina.stamina -= RUN_DRAIN_PER_SEC * dt * g_stamina.drain_multiplier;
            if (g_stamina.stamina < 0.0f) g_stamina.stamina = 0.0f;
            g_stamina.idle_seconds = 0.0f;
            g_st_dbg[2]++;
        }
        /* TEST: swimming drains slowly and keeps the refill off while Link is in the water */
        if (SWIM_STAMINA && player_swimming() && cost_on(K_SPRINT)) {
            if (g_stamina.stamina > 0.0f) g_stamina.stamina -= SWIM_DRAIN_PER_SEC * dt * g_stamina.drain_multiplier;
            if (g_stamina.stamina < 0.0f) g_stamina.stamina = 0.0f;
            g_stamina.idle_seconds = 0.0f;
        }
        /* TEST: climbing drains slowly and keeps the refill off while Link is on the wall */
        if (CLIMB_STAMINA && player_climbing() && cost_on(K_JUMP)) {
            if (g_stamina.stamina > 0.0f) g_stamina.stamina -= CLIMB_DRAIN_PER_SEC * dt * g_stamina.drain_multiplier;
            if (g_stamina.stamina < 0.0f) g_stamina.stamina = 0.0f;
            g_stamina.idle_seconds = 0.0f;
        }
        /* Shield held up: a slow drain, and no refill while it stays up (combat-only presets: only in combat). */
        if (player_guarding() && cost_on(K_BLOCK) && (!combat_only_mode() || player_in_combat())) {
            if (g_stamina.stamina > 0.0f) g_stamina.stamina -= GUARD_HOLD_PER_SEC * dt * g_stamina.drain_multiplier;
            if (g_stamina.stamina < 0.0f) g_stamina.stamina = 0.0f;
            g_stamina.idle_seconds = 0.0f;
        }
        /* Refill: after a short pause without any action (moving is fine); once exhausted the
         * pause is longer but the refill is twice as fast. spend()/drain reset idle_seconds. */
        g_stamina.idle_seconds += dt;
        float wait = g_exhausted ? TIRED_REGEN_DELAY : (in_combat || player_in_combat()) ? COMBAT_REGEN_DELAY : REGEN_DELAY;
        if (g_stamina.idle_seconds >= wait)
            g_stamina.stamina += (g_exhausted ? TIRED_REGEN_PER_SEC : REGEN_PER_SEC) * dt;
        if (g_stamina.stamina > g_stamina.cap) g_stamina.stamina = g_stamina.cap;        if (g_stamina.stamina <= 0.0f) g_exhausted = 1;
        g_st_dbg[3] = 0x10000000u + g_exhausted;
        g_st_dbg[5] = 0x10000000u + (u32)(player_in_combat() != 0);   /* diagnostic: in combat now */

        hud_set_tired(g_exhausted);
        hud_set_stamina(g_stamina.stamina, g_stamina.cap,
                        (in_combat || draining || g_exhausted || g_stamina.stamina < g_stamina.cap - 0.5f)
                            ? 1.0f : 0.0f);
    }
    /* L3: inject A so the game's own sprint (and its animation) plays, without the roll. */
    l3_inject_a(&view, buttons, moving);

    /* Filters on the input the game sees (every call, not only the first of a frame). */
    u64 strip = 0;
    unsigned preset = g_shbcfg.preset;
    int lock = g_exhausted;                       /* exhausted (yellow): the costly actions are blocked */
    if (combat_only_mode() && !player_in_combat()) lock = 0;
    /* Exhausted: the evasive actions are blocked (no forced walk: Link is slowed to TIRED_MOVE_SPEED instead, and
     * the shield is held back by features/manual_shield; sword and items stay). */
    if (lock) {
        if (preset == 2) strip |= evasive_mask(0, 1, moving);   /* sprint only: no sprinting / rolling (A) */
        else if (preset == 3)                                     /* advanced: only what costs */
            strip |= evasive_mask(g_shbcfg.cost_jump, g_shbcfg.cost_roll || g_shbcfg.cost_sprint, moving);
        else strip |= evasive_mask(1, 1, moving);
    } else if (g_exhausted && sprint_enabled()) {
        strip |= evasive_mask(0, 1, moving);      /* combat-only presets: sprinting is still limited out of combat */
    }
    /* Dialogues, shops and other events (Evt* states) choose with the stick and confirm with A / B: never filtered. */
    if (player_state_starts("Evt")) { strip = 0; lock = 0; }
    /* Menus (pause, map ...) keep every button: the pause menu assigns items with X / Y / L / R. */
    if (hud_game_covered()) { strip = 0; lock = 0; }
    g_fatigue = lock && attack_costs();
    g_tired = (u32)lock;
    g_sprint_a = sprint_held && !(strip & BTN_A);
    if (strip) {
        for (u32 i = 0; i < count; i++) {
            u64 b = hid_get_buttons(&view, i);
            hid_set_buttons(&view, i, b & ~strip);
        }
    }
    /* TEST: out of stamina in the water: the stick is scaled down, so Link swims at SWIM_TIRED_SPEED, and the dash
     * button is held back (no dash strokes while exhausted). */
    if (SWIM_STAMINA && cost_on(K_SPRINT) && player_swimming() && (g_exhausted || g_stamina.stamina <= 0.0f) &&
        !player_state_starts("Evt")) {
        u64 dashb = hud_button_swap() ? BTN_B : BTN_X;   /* the swim dash is on the jump button */
        for (u32 i = 0; i < count; i++) {
            hid_set_buttons(&view, i, hid_get_buttons(&view, i) & ~dashb);
            volatile int *st = (volatile int *)((unsigned char *)view.samples + (u64)i * HID_STRIDE + 0x10);
            st[0] = (int)((float)st[0] * SWIM_TIRED_SPEED);
            st[1] = (int)((float)st[1] * SWIM_TIRED_SPEED);
        }
    }
    /* TEST: out of stamina on a wall / ladder / ledge: Link loses his grip. A button is pressed for him, 6 frames
     * down and 6 up, until he is off: first the jump button (top face button) with the stick pulled down (the top
     * button alone is a climb jump up the wall), then B with the stick centred, alternating. After the filter
     * above, which strips the jump button while exhausted. */
    if (CLIMB_STAMINA && cost_on(K_JUMP) && player_climbing() && g_stamina.stamina <= 0.0f &&
        !player_state_starts("Evt")) {
        u32 pulse = shb_frames(12u);   /* frames per try (0.2 s), whatever the frame rate */
        int try_b = (g_drop_tick / pulse) & 1u;
        u64 jump = hud_button_swap() ? BTN_B : BTN_X;
        u64 other = hud_button_swap() ? BTN_X : BTN_B;
        for (u32 i = 0; i < count; i++) {
            volatile int *st = (volatile int *)((unsigned char *)view.samples + (u64)i * HID_STRIDE + 0x10);
            u64 b = hid_get_buttons(&view, i) & ~(jump | other);
            if (g_drop_tick % pulse < pulse / 2u) b |= try_b ? other : jump;
            hid_set_buttons(&view, i, b);
            st[0] = 0;
            st[1] = try_b ? 0 : -32767;   /* stick pulled down for the jump-button try */
        }
        if (new_frame) g_drop_tick++;
    } else {
        g_drop_tick = 0;
    }
}
