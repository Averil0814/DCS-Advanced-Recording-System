// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// guncam core: frame pool, MF H.264 encoder thread, D3D11 Present hook. Shared by dcs_guncam.dll.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include "guncam_postfx.h"

namespace gc {

struct Config {
    int size = 512, fps = 15, bitrate = 5000000;
    float cx = 0.5f, cy = 0.5f, ch = 0.5f;
    int post_fx = kPostFxBuilt ? 1 : 0;
    float preroll = 3.0f;   // seconds kept in memory before trigger; 0 = capture only while recording
    std::string log_path;
    // render-target probe (guncam_probe.cpp); rt_probe = 0 = off
    int rt_probe = 0;
    std::string probe_dir;                 // PNG output folder
    std::string rt_names = "mfd0,render_target_1";   // comma list: render targets to save
    std::string rt_watch;                  // comma list: render targets whose size is only logged
    float rt_secs = 5.0f;                  // seconds between saves
    std::string rt_crc;                    // render target hashed once per rt_crc_secs; "" = off
    float rt_crc_secs = 1.0f;
    // recorder source: rec_rt_name != "" records that engine render target instead of the screen crop (needs the probe)
    std::string rec_rt_name;               // e.g. "mfd8"
    int rec_rt_min = 256;                  // the target must be at least this many pixels on both sides, else the screen is used
    int rt_dump = 1;                       // 0 = no PNG output
    float rt_gamma = 2.2f;                 // out = in^(rt_gamma/2.2) on RT frames; 2.2 = raw values
    // extra recorder sources: "RT[:label],..." up to MAX_EXTRA, each written to its own mp4 <hud name>-<label>.mp4; "" or "none" = off
    std::string rec_extra;
    int rec_extra_fx = 0;                  // 1 = extra sources also get the frame effects (default: clean)
    // cockpit GoPro recording: gopro_rec = 1, gopro_cams = N (1..3) -> N extra mp4 <hud name>-GP<n>.mp4, each a normalised crop gp_crop[n-1] = x0 y0 x1 y1 of the screen render target
    int gopro_rec = 0, gopro_cams = 0;
    int gopro_bitrate = 0;                 // bits/s of the GoPro mp4s only; 0 = automatic by output pixels (gp_bitrate())
    int gopro_max_height = 0;              // GoPro mp4 height cap: 0 = none; else 240..2160 (even), scaled down only
    int gopro_fps = 30;                    // GoPro mp4 frame rate: 15 / 24 / 30 / 60 (else 30); independent of fps
    float gp_crop[3][4] = {{0.5f, 0.0f, 1.0f, 0.5f}, {0.0f, 0.5f, 0.5f, 1.0f}, {0.5f, 0.5f, 1.0f, 1.0f}};
    int strike_on = 0;                     // 0 = off, 1 = external camera EXT1, 2 = EXT1 + EXT2, recorded as <hud name>-EXT1.mp4 etc.
};
const int MAX_EXTRA = 6;
struct ExtraSpec { std::string rt, label; int ext = 0; /* 1 / 2 = external camera EXT1 / EXT2 */ int gp = 0; /* 1..3 = cockpit GoPro cell GPn */ float crop[4] = {0, 0, 1, 1}; };
std::vector<ExtraSpec> all_extras(const Config&);   // parse_extras(rec_extra) plus EXT1 / EXT2 for strike_on >= 1 / 2
bool tag_bt709(const std::string& path_utf8, long long* bytes_read = nullptr);   // append a BT.709 colr box to a finished mp4 (moov last); anything unexpected = file untouched + false
bool gopro_configure(const Config&, std::string& why);   // live GoPro settings for the NEXT recording; false + why = refused
unsigned gopro_epoch();                                  // bumped by every accepted gopro_configure()
int gopro_fps_eff(const Config&);                        // 0 = no GoPro source, else the validated gopro_fps (15 / 24 / 30 / 60)
int extras_copies(const std::string& label);             // tests: staging copies of that extra source; -1 = unknown
bool gopro_out_size(int n, int* w, int* h);              // GoPro n (1..3): output size of its latest recording; false = none; any thread
int gp_bitrate(int w, int h, int want);   // GoPro mp4 bitrate: want if > 0, else scaled by pixel count; always 1..80 Mbps
std::vector<ExtraSpec> parse_extras(const std::string& list, bool say = false);   // trims, label defaults to the RT name, unsafe file-name chars -> '_', duplicates / more than MAX_EXTRA dropped
enum Fmt { F_RGBA8 = 0, F_BGRA8 = 1, F_RGB10A2 = 2, F_RGBA16F = 3, F_R11G11B10 = 4 };
inline int fmt_bpp(int fmt) { return fmt == F_RGBA16F ? 8 : 4; }   // bytes per pixel in Frame::px
// pixel converter: src -> RGBA8; gamma != 1: out = in^gamma before quantisation
void convert_rgba(const uint8_t* src, int w, int h, int pitch, int fmt, float gamma, uint8_t* out);
struct ExPx { std::vector<uint8_t> px; long long t = 0; /* QPC of its slot, 0 = unknown */ int w = 0, h = 0, stride = 0, fmt = 0, srcw = 0, srch = 0; /* size of the whole target when px is a GoPro crop */ float gamma = 1.0f; bool skip = false; /* external camera outside its armed window: no frame for this slot */ };   // px empty = no picture: the worker repeats the last one
struct Frame { std::vector<uint8_t> px; int w = 0, h = 0, stride = 0, fmt = 0; long long t = 0; /* QPC at acquire */ long long st = 0; /* QPC of its slot, 0 = unknown */ float gamma = 1.0f; /* != 1: out = in^gamma, applied by convert_rgba */
               bool hud = true; /* false = a GoPro-only slot (only ex[] counts) */ unsigned epoch = 0; /* GoPro layout (gopro_epoch()) ex[] was built for */
               std::vector<ExPx> ex; /* one per rec_extra source, index = position in parse_extras() */ };
struct Status { bool rec; long frames; std::string path; };

void logf(const char* fmt, ...);
void set_diag(bool on);   // ini diag: per-second diagnostic log lines; default OFF
bool diag();
bool init(const Config&, std::string& err);
bool trigger(const std::string& path_utf8, double seconds, std::string& err);
void stop();
Status status();
void shutdown();
Config config();
void set_fx(float gunfire, float buffet);          // 0..1, picked up by the next processed frame

// joystick buttons: DirectInput8, non-exclusive background (guncam_joy.cpp)
void joy_refresh();
bool joy_down(const std::string& guid, int n);   // n is 1-based; guid: DCS string, any hex case, braces optional
bool joy_guid_equal(const std::string& a, const std::string& b);

// capture side (render thread / tests)
bool capturing();                                     // recording, or preroll > 0
bool capture_due();                                   // capturing and the next fps slot has arrived; consumes the slot
Frame* acquire(int w, int h, int fmt, int stride);    // nullptr = pool exhausted, drop the frame
void submit(Frame*);

// render-target probe: names the engine's render targets and saves chosen ones as PNG from the Present hook (render thread)
bool probe_start(const Config&, std::string& err);   // false = probe unavailable, stays off
void probe_stop();
void probe_tick();                                    // Present hook, render thread; no-op while the probe is off
void probe_disable();                                 // after a fault inside probe_tick
int rt_source_tick(const Config&);                    // Present hook: the recorder's RT source. 1 = handled, 0 = RT not usable: use the screen
void rt_source_reset();                               // drop the staging ring (recording ended / probe off)
// extra sources (rec_extra), render thread only, no-ops while none is configured; they ride the recorder's fps slots. One slot <-> one submitted frame keeps every mp4 at the same frame count.
void extras_issue(bool hud, bool gp);
void extras_attach(Frame*);
void extras_drop();
bool take_restart();                                  // render thread: true once after a no-preroll recording starts: drop in-flight readbacks / queued slots of the previous one
void set_take_pending_hook(void (*)());               // tests: called by the worker just before it takes the start request
void extras_flush();                                  // render thread: leading GoPro-only slots whose copy has landed become hud = false frames
Frame* acquire_carrier();                             // pool frame for a GoPro-only slot (hud = false, no px); nullptr = pool empty (no extras_drop: that slot is simply lost)
void submit_carrier(Frame*);                          // queue it for the worker (no extras_attach)
void extras_clear();                                  // hook_remove: forget the configured sources
uint32_t crc32_bytes(const uint8_t* p, size_t n, uint32_t crc = 0);
bool probe_save_pixels(const std::string& path_utf8, const uint8_t* src, int w, int h, int pitch, int dxgi_fmt, std::string& err, float gamma = 1.0f);   // convert + write PNG

// F-16C Lua injection (guncam_inject.cpp); nothing runs unless the hook script calls it (ini inject = 1)
void set_log_path(const std::string& path);           // before init()
// One lua_load target: `match` is a substring of the normalised chunkname; `chunk` is appended after the original text.
struct InjTarget { std::string match; std::string chunk; };
bool inject_install(const std::vector<InjTarget>& targets, const char* module, std::string& err);   // detour lua_load; module = "lua.dll" (tests: a fake)
bool inject_installed();
bool raise_event(const std::string& name, std::string& err, const char* module = nullptr);   // raise a cockpit global event by name
// cockpit draw-argument access: resolved per call; a missing export / module -> false + err; a fault is logged once and disables both for the session.
bool cockpit_arg_get(int arg, float& value, std::string& err, const char* module = nullptr);
bool cockpit_arg_set(int arg, float value, std::string& err, const char* module = nullptr);
// per-viewport draw-argument rules (max 4), applied after the engine's camera call: gopro_v for GoPro cells, else main_v; n = 0 clears. A fault disables the rules for the session.
struct ViewRule { int arg; float main_v; float gopro_v; };
bool viewport_rules(const ViewRule* rules, int n, std::string& err, const char* module = nullptr);
bool viewport_detour(std::string& err, const char* module = nullptr);   // the same detour without rules; false + err = refused
// GoPro pose override (guncam_campr.cpp); see guncam_native.cpp for the Lua exports
bool gopro_set(int n, double x, double y, double z, double yaw, double pitch, double roll, double fov, const char* module = nullptr);   // n 1..3, finite values; the first call switches the mode from "never" to 1
bool gopro_enable(int mode);                                      // 0 = off, 1 = identify cells by FOV marker, 2 = by pointer order
bool gopro_site(int mode);                                        // camera used for GoPro-cell calls outside the main view: 0 = pose override, 1 = engine output, 2 = main camera (default); false = not 0..2
int gopro_cells();                                                // GoPro cells that have a pose (0..3, no gap)
bool gopro_active();                                              // mode 1 or 2 and not disabled by a fault
bool gopro_off(int mask);                                         // exclude GoPro cells (bit k-1 = cell k) via the engine's own flag (EXPERIMENT); mask 0..7, 0 = nothing
bool gopro_off_mode(int mode);                                   // how a masked cell is excluded, switchable live: 0..3; false = not 0..3
bool gopro_off_work();                                            // the camera detour must call gopro_apply for gpoff
void gopro_apply(const void* vp, void* hfov, void* out, void* vfov, const void* ra = nullptr);   // detour only, after the original; may fault (the caller holds an SEH guard)
void gopro_fault();                                               // the guard caught a fault: pose override off for the session (logged once)
// per-viewport rect / field overrides (EXPERIMENT, guncam_inject.cpp): applied in the camera detour before the original runs; a withdrawn command restores the engine's value. A fault disables the field for the session.
bool vp_rect(int n, bool on, int x, int y, int w, int h, std::string& err, const char* module = nullptr);   // n 1..3; on = false withdraws
bool vp_poke(int n, int off, bool is_float, double value, bool on, std::string& err, const char* module = nullptr);   // n 0..3, 4-byte field at off; at most 7 per viewport; on = false withdraws
void vp_test_gap(void (*fn)());   // tests only: fn runs inside the field write
bool vp_dump(int n, const char* label, std::string& err, const char* module = nullptr);   // n 0..3: log 0x100 bytes of that viewport at its next call; the same label again does nothing, "" withdraws
int vp_slot_of(unsigned flags, float fov);                       // pure: 0 = main view, 1..3 = GoPro cell by flags and FOV marker, -1 = unknown flagged viewport

// D3D11 draw-call filter (guncam_drawfilter.cpp): hooks installed once, forward only unless a rule matches; any fault disables the filter for the session.
enum { DF_RECT = 0, DF_ALL = 1, DF_NONE = 2, DF_NTH = 3, DF_MAIN = 4, DF_CELLS = 5 };   // skipmode: skip on rect match / every watched draw / diagnostics only / by occurrence number / by render-target identity / colour draws into masked cells
// pure: whether to skip a draw: rect = normalised x0 y0 x1 y1; without a rect nothing is skipped.
bool draw_filter_decide(int mode, bool has_rect, const float rect[4], float vx, float vy, float vw, float vh, float tw, float th);
// mode nth (pure): eligible draws of one watched count are numbered per frame; skipped when the number is in the skipnth list.
bool draw_filter_eligible(bool has_colour, unsigned tw, unsigned th, int size_w, int size_h);
bool draw_filter_nth_hit(unsigned occurrence, const unsigned* nth, int nnth);
// mode cells (pure helpers): eligible render targets are numbered per frame in order of first draw: slot 0 = main view, 1..3 = GoPro cells.
int draw_filter_cells_slot(uintptr_t* tab, int* n, uintptr_t rt);   // pure: slot of rt in the frame table tab[8]; -1 = fifth or later target
bool draw_filter_cells_decide(int slot, int off_token, int prev_n);   // pure: skip only for masked cells 1..3 under modes 1 / 3 when the previous frame had exactly 4 targets
// cells skip by segment clock (needs skipsize W H and a locked gphide); without a lock nothing is skipped and the reason is logged. skipslots n ... is the manual alternative.
enum { XC_SKIP = 0, XC_DEFERRED, XC_GPOFF_MODE, XC_GPOFF_MASK0, XC_NO_CLOCK, XC_CLOCK_RANGE, XC_MAIN, XC_NOT_MASKED, XC_SLOT_NONE, XC_NOT_LISTED, XC_NO_SYNC, XC_N };   // verdict of one eligible draw: XC_SKIP = drop, every other value = forward, for that reason
const int XC_MAXRT = 16;
struct XRt { uintptr_t rt = 0; unsigned w = 0, h = 0, fmt = 0, n = 0, seg[5] = {0, 0, 0, 0, 0}, skipped = 0; };   // one eligible render target of a frame: draws seen per segment and dropped
struct XFrame { XRt t[XC_MAXRT]; int n = 0; unsigned over = 0; };   // eligible render targets of one frame in first-draw order; over = draws into a 17th+ target (never dropped)
int draw_filter_xslot(XFrame& f, uintptr_t rt, unsigned w, unsigned h, unsigned fmt);   // pure: index of rt in the frame table (added when new); -1 = table full
// pure: the verdict from gphide's segment clock state and the manual skipslots mask; never drops the main view, any doubt = forward.
int draw_filter_xcells_decide(int tok, bool clockOk, int clock, const int segGp[4], unsigned slots, int slot, bool immediate, bool prevSync = true);
void draw_filter_xrecord(XFrame& f, int slot, int clock, bool skipped);   // pure: count one eligible draw (slot >= 0) for its segment
std::string draw_filter_xowner(const XRt& r, const int segGp[4], bool clockOk);   // pure: "main" / "GP2" / "mixed" / "?" - whom the draws of this target belonged to (by segment clock)
const char* draw_filter_xwhy(int code);   // pure: the log words of an XC_* code
// shadowhold (experiment): restores the cockpit shadow map from the last good copy when its draw count drops; fail-open, disables itself on anything unexpected (see the shadowhold: log line).
int draw_filter_shadow_state();   // tests / log: 0 = off, 1 = waiting, 2 = learning, 3 = armed, 4 = disabled
// mode main (needs skipsize): the main view's render-target pointer is learned per index count; draws of that count into it are skipped, other targets are left alone. Pure state machine.
enum { DF_MAIN_LOCK = 30, DF_MAIN_LOST = 180, DF_MAIN_REHOME = 300 };
struct MainInfo { bool locked; uintptr_t rt; int streak, miss; unsigned relearn, skipMain, passOther, frames, noMain, rehome; };   // state per index count: locked pointer, streaks and counters
void draw_filter_main_reset();
bool draw_filter_main_draw(uintptr_t rt, unsigned ic = 0);   // one eligible draw of index count ic into rt (!= 0): true = skip it
void draw_filter_main_frame();              // a Present
MainInfo draw_filter_main_info();   // all counts together: locked = every count locked; counters are sums
bool draw_filter_main_ic_info(unsigned ic, MainInfo* out);   // one index count (false = never drawn)
struct DfConfig {
    const unsigned* counts = nullptr; int n = 0;                 // skipdraw (<= 48)
    int mode = DF_RECT; const float* rect = nullptr;             // skipmode, skiprect (4 floats or nullptr)
    int size_w = 0, size_h = 0;                                  // skipsize (0 = unset)
    const unsigned* nth = nullptr; int nnth = 0;                 // skipnth (<= 16, 1-based)
    int census_w = 0, census_h = 0;                              // drawcensus (0 = off)
    bool shadow = false; unsigned shadow_thr = 30, shadow_max = 8;   // shadowhold 1: shadowthr / shadowmax
    bool xcells = false; unsigned xslots = 0;                    // skipcells 1 / skipslots bit mask (0 = automatic)
};
bool draw_filter_config(const DfConfig&, std::string& err);   // no counts and no census = clear; everything is validated first
bool draw_filter_rules(const unsigned* counts, int n, int mode, const float* rect /* 4 floats or nullptr */, std::string& err);   // = draw_filter_config with just those four
bool draw_filter_decode_thunk(const void* fn, bool inst, int* k1, int* k2, std::string& why);   // tests: thunk decoder on its own
void draw_filter_test_fail_install(bool fail);       // tests: the next install attempt fails (logged, rules refused, no crash)
bool draw_filter_installed();
// compositing-call census (guncam_drawfilter.cpp): for 1..10 frames the compositing calls are logged as composecensus: lines.
bool compose_census(int frames, int label, const std::string& params, std::string& err);   // edge triggered on the label; params = key=value list
bool compose_rules(const std::string& text, std::string& err);   // composerule lines (one per line, empty = clear); all or nothing
bool compose_rules_active();
bool compose_grab_get(int gp, void** tex);   // texture a grab rule filled for gp 1..3 within the last 30 frames (one reference for the caller), false = none
bool compose_census_installed();
// gphide: the three GoPro cells are not shown on screen but still recorded. Default ON; any thread.
void gopro_hide_set(int on);       // 0|1; the ini key gopro_hide calls this once at mission start (default 1)
void gopro_hide_main(int n);       // which composite Draw stays on screen as the main view (0 = automatic); a change relearns at once
int gopro_hide_off_token();   // tests: the last (mask | mode << 3) sent to gphide
void gopro_hide_off(int mask, int mode);                            // gpoff changed: gphide learns again at once
struct GhBrief { int state; bool hiding; unsigned frames, matched[4], redirected, deviations; };   // gphide counters since the lock
void gopro_hide_brief(GhBrief* o);  // any thread, plain reads
int gopro_hide_state();            // 0 idle, 1 installing, 2 learning, 3 locked, 4 back-off, 5 failed
void draw_filter_present(void* swapchain);           // Present hook, every Present on the render thread: runs a pending install
enum { DF_HIT_A = 1, DF_HIT_B = 2 };
unsigned draw_filter_hits(int strategy);             // tests: watched calls decided so far by the strategy-A / strategy-B targets
void draw_filter_strategies(int* nA, int* nB);       // installed targets per strategy (A = d3d11 thunk, B = generic inline detour)
// tests: prologue length decoder, and the suspend-all-threads patch on its own
bool draw_filter_decode_prologue(const unsigned char* b, int n, int minlen, bool all, int* bounds, int* nb, int* len, std::string& why);
bool draw_filter_test_trampoline(const unsigned char* fn, int avail, unsigned char** tramp, int* len, std::string& why);   // tests: decode the prologue at fn and build the trampoline as the installer does; false = refused
bool draw_filter_test_patch(void* fn, const void* hook, int* nsusp, int* tries);

// vtable thunks for the gun camera (guncam_vt.cpp), applied only when every module check holds, else nothing is written; the option fields all 0 = the thunks only read and log.
struct VtSpec { std::string module; uint32_t timestamp = 0, size = 0, vt_rva = 0, init_rva = 0, event_rva = 0, update_rva = 0, cam_rva = 0, draw_rva = 0; int force_mode = 0, keep_rolling = 0, rt_fps = 30, render_outside = 0, hud_probe = 0, hud_secs = 40; double hud_asp = 0; };
bool vt_status(char* out, int n);                      // one status line; "vt=off" when not applied
long vt_cam_calls();                                   // camera calls so far; 0 when off
struct VtCad { long cam = 0, camNew = 0, upd = 0, updOver = 0, mtSteps = 0; int updGapMaxMs = 0; bool mtOk = false; double mtMaxStepMs = 0; };
void vt_cadence_take(VtCad& out);                      // cadence evidence since the last call (resets)
long hud_draw_count();                                 // draws of our camera so far (0 = off)
bool vt_cam_rendered();                                // the renderer has asked the camera for a frame at least once
VtSpec vt_default_spec();                              // default spec for the supported DCS build
int vt_probe_start(const VtSpec&, std::string& msg);   // 0 applied, 1 refused (msg = why, never retried), 2 pending (module not loaded yet: the lua_load detour retries)
void vt_probe_pending();                               // cheap; called from the lua_load detour
bool vt_probe_applied();
void vt_probe_remove();                                // puts the original pointers back (tests)

// camera probe + strike camera (guncam_campr.cpp; Lua cam_probe / strike_arm); inert until an indicator Lua file sets gc_role = "STRIKE" or cam_probe(1) is called.
bool campr_start(int on, const std::string& dir = "");  // cam_probe: 1 = start the timeline, 0 = stop; always true. dir = absolute PNG folder from the hook
void campr_register_strike(void* self, int render_target);   // this object is the strike camera (render_target < 0 = unknown)
void campr_unregister(void* self);                     // Tinit: this address no longer carries gc_role STRIKE
int campr_role(void* self);                            // 1 = strike object, 2 = HUD camera while cam_probe runs, 3 / 4 = external camera EXT1 / EXT2, 0 = neither
void campr_cam(void* self, bool strike, uint64_t rax);      // Tcam, after the original returned rax
bool campr_swallow(void* self, const char* event);     // Tevent: true = do not forward (gun_cam_start to an unarmed strike object)
bool campr_arm(double seconds);                        // strike_arm: false = no strike object (nothing done) or the event could not be raised
void campr_tick();                                     // Present thread: the cam_probe timeline, then the preview service
void campr_set_clock(unsigned long long ms);           // tests: fixed clock (0 = the real one)
// external cameras EXT1 / EXT2 (ini strike_on; guncam_campr.cpp); inert while strike_on = 0.
void campr_ext_configure(int n);                       // init(): number of cameras (0..2); forgets poses / deadlines of the previous mission
void campr_register_ext(void* self, int idx, int render_target, const double* local = nullptr);   // local = camera local position (body frame), nullptr = (0, 0, 0)
void campr_ext_forget();                               // tests: forget remembered local offsets
bool campr_ext_write(int n, int off, int kind, double x, double y, double z);   // lab: write three floats (kind 0) / doubles (kind 1) at offset off of the EXT<n> object; false = refused
bool campr_set_cam(const char* role, double x, double y, double z, double yaw, double pitch, double roll, double fov);   // Lua set_cam: pose in the aircraft body frame
bool campr_set_cam_rec(const char* role, bool on);     // Lua set_cam_rec: does a weapon release record this camera (default on)
bool campr_view(double seconds);                       // Lua strike_view: render the cameras for N s without recording
void campr_ext_cam(void* self, int idx, uint64_t rax); // after the original: writes the pose into the camera struct
void campr_after_event(void* self, const char* event);   // Tevent, after the original returned (gun_cam_start of an external camera: finite window)
bool campr_ext_frame_ok(int idx);                      // render thread: is this slot inside camera idx's armed window (and a recording running)
// preview (guncam_probe.cpp, render thread): rts = render-target name or comma list of candidates, "test" = test picture. PNG (long side <= max_px) is written to path + ".tmp", then renamed; the newest request wins.
bool preview_request(const std::string& rts, const std::string& path, int max_px, bool describe = false, const float* crop = nullptr, int gp = 0);   // crop = x0 y0 x1 y1 normalised, cut first then shrunk to max_px; gp 1..3 = GoPro page (a grab replaces the picture)
void preview_tick();
std::string probe_out_dir();                           // the probe's PNG folder ("" while the probe was never started)

// HUD clone variant T (guncam_hud.cpp): draws the cockpit HUD clone through the gun camera's overlay for hud_secs; inert for objects not armed by the F-16C injection.
enum { HUD_T = 0, HUD_NV, HUD_DONE = HUD_NV, HUD_OK_PX = 200 };
struct HudScan { int px = 0, x0 = -1, y0 = -1, x1 = -1, y1 = -1; };
const char* hud_variant_name(int v);                                   // "T", "done", "-"
HudScan hud_scan_rgba(const uint8_t* rgba, int w, int h);              // green-dominant pixels: G > 150 && G > R + 40 && G > B + 40, with their bounding box
void hud_configure(int on, double asp, int secs);
bool hud_enabled();
void hud_set_original(void* draw_orig);                                // the original draw function (saved by guncam_vt.cpp)
void* hud_thunk();                                                     // the draw thunk
void hud_note_inject_hit();                                            // the F-16C device_init chunk was extended: the next gun camera initialize() is ours
void hud_after_init(void* self);                                       // initialize thunk, after the original
void hud_note_cam(void* self);                                         // camera thunk: the camera renders -> the cycle clock starts
void hud_reset();                                                      // mission end: forget objects, state back to "wait"
const char* hud_state();                                               // "off" (probe off) | "wait" (no frame yet / not our aircraft) | "run" | "done" (1.5 s after the last variant)
void hud_tick();                                                       // Present thread + thunks: variant switch, summaries
int hud_sample_tag();                                                  // variant a frame issued NOW will belong to; -1 = none / right at a switch (not counted)
void hud_sample(int tag, const HudScan& s);                            // one drained mfd8 frame
bool hud_png_due(std::string& tag);                                    // true once per variant, mid-window: the tag for mfd8_<tag>_HHMMSS.png
void hud_set_rt_size(int w, int h);
std::string hud_crc_text(int tag, const HudScan& s);                   // " hud_px=.. hud_bbox=.. set=.. draws=.." for the `rt crc:` line ("" when the probe is off)
void hud_force_start();                                                // tests: start the cycle clock
void hud_set_clock(unsigned long long ms);                             // tests: fixed clock (0 = the real one)

// ---- flicker experiments (guncam_flicker.cpp): logmute, fpscap, framedump, and the diag frame-time line; inert without their command (diag line: only with diag = 1). ----
bool log_mute(int on);                          // 1 = logf drops every line except log_mute_exempt() ones; false = not 0 / 1
bool log_mute_exempt(const char* msg);          // pure: lines starting "flicker:" or mentioning "exception" / "disabled" are still written while muted
void log_stats_take(unsigned* lines, double* ms);   // logf lines written and the time they took in total (QPC, mutex wait included) since the last call; resets both
bool fps_cap(int n);                            // 0 = off, 10..240 = the Present hook waits until 1/N s after the previous frame; false = any other N
long long fpscap_release(long long last, long long now, long long interval);   // pure: the QPC tick at which a frame may be presented (now when it is already late, never earlier than last + interval)
void flicker_pace(void* swapchain);             // Present hook, after everything else, before the real Present: the fpscap wait
bool frame_dump(int n);                         // for the next N (1..600) frames keep a backbuffer image + one CSV row each, written out after the last; false = bad N / dump running
void flicker_present(void* swapchain);         // Present hook, before the draw filter's tick: closes / starts the dump frames
bool flicker_busy();                            // a dump is armed, collecting or being written
void flicker_set_base_dir(const char* dir);    // tests: the output folder
extern std::atomic<bool> g_fd_on;               // the dump is collecting
extern std::atomic<unsigned> g_fd_cam;          // camera detour calls since the dump frame began
void flicker_draw(unsigned w, unsigned h, uintptr_t rt, unsigned ic, bool listed);   // one draw call of the dump frame into a render target w x h (rt = the texture's pointer, 0 = none); listed = ic is in the skipdraw list
struct FdAcc {                                  // what one dump frame counted
    unsigned draws = 0, nrt = 0, rtOver = 0, sizeOver = 0, icOver = 0;
    uintptr_t rt[96] = {};                      // distinct render targets (nrt of them; more are only counted in rtOver)
    int ng = 0, nic = 0;
    unsigned gw[12] = {}, gh[12] = {}, gn[12] = {};   // draws per render-target size
    unsigned ic[24] = {}, icn[24] = {};         // calls per skipdraw-listed index count
};
void fd_acc_add(FdAcc& a, unsigned w, unsigned h, uintptr_t rt, unsigned ic, bool listed);   // pure
unsigned fd_acc_size(const FdAcc& a, unsigned w, unsigned h);                                // draws into targets of exactly w x h
double fd_luma(const uint8_t* rgba, int w, int h);                                           // pure: mean of 0.2126 R + 0.7152 G + 0.0722 B over the picture, 0..255
struct FdRow { unsigned seq = 0, cam = 0; double ms = 0, dt = 0, luma = 0; FdAcc acc; };
std::string fd_csv_header();
std::string fd_csv_row(const FdRow& r);
struct FdSummary { double mn = 0, mx = 0, med = 0; unsigned worst[3] = {0, 0, 0}; int nworst = 0; };   // worst = the frame numbers whose luma is farthest from the median
FdSummary fd_summarize(const std::vector<FdRow>& rows);
struct FrameStats { double mn = 0, med = 0, mx = 0; unsigned slow = 0; };                    // slow = frames longer than twice the median
FrameStats fd_frame_stats(const double* dt, int n);

// Present hook (guncam_hook.cpp)
bool hook_install(std::string& err);
void hook_remove();

}  // namespace gc
