// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
/* DCS Advanced Recording System settings panel (internal name GunCam). One schema (SCHEMA below) drives the screen AND the ini save.
   Bridge: window.edQuery -> GunCamPanel_hook.lua (cmd hello / get / live / save / poll / kb / close, setCam / setGoPro / setCamRec / rec), every answer is a JSON object.
   Mock mode (?mock=1, or no window.edQuery): fake data + local command simulation; open index.html?mock=1 in a normal browser. Optional mock switches are read from the URL (see the code).
   Old CEF: ES5 only, mouse events, no :has / container queries / backdrop-filter. Native <select> popups do not work in the game: custom dropdown. */
(function () {
"use strict";

/*SCHEMA_BEGIN*/
var SCHEMA = {
  "groups": [
    {"id": "hud", "page": "src", "label": "Camera"},
    {"id": "hudsym", "page": "src", "label": "Symbol style"},
    {"id": "src", "page": "src", "label": "Recording sources"},
    {"id": "trig", "page": "rec", "label": "Trigger"},
    {"id": "time", "page": "rec", "label": "Timing"},
    {"id": "qual", "page": "rec", "label": "Quality"},
    {"id": "postfx", "page": "rec", "label": "Post effect"},
    {"id": "gp", "page": "gopro", "label": "GoPro REC"},
    {"id": "diag", "page": "adv", "label": "Diagnostics and probes"},
    {"id": "mtrig", "page": "adv", "label": "Manual trigger"},
    {"id": "hudx", "page": "adv", "label": "HUD symbol (rarely used)"},
    {"id": "boot", "page": "adv", "label": "Startup settings (read-only, edit the ini)"}
  ],
  "sources": [
    {"id": "hud", "label": "HUD camera", "rt": "mfd8", "help": "Forward view plus HUD symbols: the main video. When off, the main video records the screen crop."},
    {"id": "ldi", "label": "Left DDI", "rt": "LMDI_Bake", "flag": "LMDI_Bake:LDDI"},
    {"id": "rdi", "label": "Right DDI", "rt": "RMDI_Bake", "flag": "RMDI_Bake:RDDI"},
    {"id": "ampcd", "label": "AMPCD", "rt": "AMPCD_Bake", "flag": "AMPCD_Bake:AMPCD"},
    {"id": "tgp", "label": "TGP", "rt": "mfd0", "flag": "mfd0:TGP"},
    {"id": "ext1", "label": "External 1", "rt": "mfd9", "cam": 1},
    {"id": "ext2", "label": "External 2", "rt": "mfd10", "cam": 2},
    {"id": "gp1", "label": "GoPro 1", "rt": "gp1", "gp": 1, "help": "GoPro inside the cockpit. The preview is the matching cell cropped from the full screen picture."},
    {"id": "gp2", "label": "GoPro 2", "rt": "gp2", "gp": 2, "help": "GoPro inside the cockpit. The preview is the matching cell cropped from the full screen picture."},
    {"id": "gp3", "label": "GoPro 3", "rt": "gp3", "gp": 3, "help": "GoPro inside the cockpit. The preview is the matching cell cropped from the full screen picture."}
  ],
  "gopro": {
    "pose": [
      {"id": "x", "label": "Fwd", "neg": "Aft", "unit": "m", "min": -1.5, "max": 1.5, "step": 0.05, "dec": 2, "def": 0, "help": "Origin = pilot eye point; forward or aft. Enter a negative value to flip the direction."},
      {"id": "y", "label": "Up", "neg": "Down", "unit": "m", "min": -1.5, "max": 1.5, "step": 0.05, "dec": 2, "def": 0, "help": "Origin = pilot eye point; up or down. Enter a negative value to flip the direction."},
      {"id": "z", "label": "Right", "neg": "Left", "unit": "m", "min": -1.5, "max": 1.5, "step": 0.05, "dec": 2, "def": 0, "help": "Origin = pilot eye point; right or left as the pilot sees it. Enter a negative value to flip the direction."},
      {"id": "yaw", "label": "Yaw", "unit": "°", "min": -180, "max": 180, "step": 1, "dec": 0, "def": 0, "wrap": true, "help": "0 = forward, 90 = right, 180 = aft."},
      {"id": "pitch", "label": "Pitch", "unit": "°", "min": -90, "max": 90, "step": 1, "dec": 0, "def": 0, "help": "Positive = up, negative = down."},
      {"id": "roll", "label": "Roll", "unit": "°", "min": -180, "max": 180, "step": 1, "dec": 0, "def": 0, "wrap": true, "help": "Picture roll; right wing down is positive."},
      {"id": "fov", "label": "FOV", "unit": "°", "min": 10, "max": 140, "step": 1, "dec": 0, "def": 100, "help": "Horizontal field of view; smaller = zoom in."}
    ],
    "def": [
      {"x": 0.1, "y": 0.2, "z": 0, "yaw": 0, "pitch": -30, "roll": 0, "fov": 125},
      {"x": -0.25, "y": 0.12, "z": -0.2, "yaw": 10, "pitch": -10, "roll": 0, "fov": 80},
      {"x": 0.5, "y": -0.2, "z": -0.15, "yaw": 164, "pitch": 23, "roll": 0, "fov": 100}
    ]
  },
  "test_rt": "test",
  "pose": [
    {"id": "x", "label": "Fwd", "neg": "Aft", "unit": "m", "min": -20, "max": 20, "step": 0.1, "dec": 1, "def": 0, "help": "Airframe coordinates; forward or aft. Enter a negative value to flip the direction."},
    {"id": "y", "label": "Up", "neg": "Down", "unit": "m", "min": -20, "max": 20, "step": 0.1, "dec": 1, "def": 0, "help": "Airframe coordinates; up or down. Enter a negative value to flip the direction."},
    {"id": "z", "label": "Right", "neg": "Left", "unit": "m", "min": -20, "max": 20, "step": 0.1, "dec": 1, "def": 0, "help": "Airframe coordinates; toward the right or left wing. Enter a negative value to flip the direction."},
    {"id": "yaw", "label": "Yaw", "unit": "°", "min": -180, "max": 180, "step": 1, "dec": 0, "def": 0, "wrap": true, "help": "0 = forward, 90 = right, 180 = aft."},
    {"id": "pitch", "label": "Pitch", "unit": "°", "min": -90, "max": 90, "step": 1, "dec": 0, "def": 0, "help": "Positive = up, negative = down."},
    {"id": "roll", "label": "Roll", "unit": "°", "min": -180, "max": 180, "step": 1, "dec": 0, "def": 0, "wrap": true, "help": "Picture roll; positive = clockwise."},
    {"id": "fov", "label": "FOV", "unit": "°", "min": 10, "max": 120, "step": 1, "dec": 0, "def": 60, "help": "Smaller = zoom in."}
  ],
  "presets": [
    {"label": "Belly, aft view", "x": -1.0, "y": -1.4, "z": 0, "yaw": 180, "pitch": -14, "roll": 0, "fov": 70},
    {"label": "Under wing, fwd view", "x": 0.8, "y": -0.9, "z": 3.4, "yaw": 0, "pitch": -6, "roll": 0, "fov": 50},
    {"label": "Belly, down view", "x": 0.5, "y": -1.3, "z": 0, "yaw": 0, "pitch": -70, "roll": 0, "fov": 75},
    {"label": "Beside pylon", "x": -2.6, "y": -0.3, "z": 2.0, "yaw": 12, "pitch": -12, "roll": 0, "fov": 55},
    {"label": "Tail chase", "x": -14, "y": 2.5, "z": 0, "yaw": 0, "pitch": -8, "roll": 0, "fov": 55}
  ],
  "keys": [
    {"key": "hud_fov", "grp": "hud", "label": "FOV", "unit": "°", "type": "float", "min": 5, "max": 40, "step": 0.1, "dec": 1, "def": 17.4, "when": "mission", "help": "Scene and HUD zoom together: larger shows more, smaller zooms in. F/A-18C default 17.4."},
    {"key": "hud_elev", "grp": "hud", "label": "Pitch", "unit": "°", "type": "float", "min": -30, "max": 30, "step": 0.1, "dec": 1, "def": -3.9, "when": "mission", "help": "Relative to the boresight line; negative = down. F/A-18C default -3.9."},
    {"key": "hud_shift_y", "grp": "hud", "label": "Y shift", "type": "float", "min": -1, "max": 1, "step": 0.01, "dec": 2, "def": 0, "when": "mission", "help": "Vertical trim of the HUD symbols; 1 = half the picture height."},
    {"key": "hud_size_mul", "grp": "hud", "label": "Size", "unit": "×", "type": "float", "min": 0.5, "max": 2, "step": 0.01, "dec": 2, "def": 0.84, "when": "mission", "help": "Scales the HUD symbols only; the scene is unchanged. F/A-18C default 0.84."},
    {"key": "hud_clone_thick", "grp": "hudsym", "label": "Line", "unit": "×", "type": "float", "min": 1, "max": 40, "step": 0.5, "dec": 1, "def": 14, "when": "mission", "help": "Symbol line thickness. F/A-18C default 14."},
    {"key": "hud_clone_text_thick", "grp": "hudsym", "label": "Text", "unit": "×", "zero": "Stock", "type": "float", "min": 0, "max": 40, "step": 0.5, "dec": 1, "def": 14, "when": "mission", "help": "Text stroke thickness; 0 = stock thin text. F/A-18C default 14."},
    {"key": "hud_clone_fuzz", "grp": "hudsym", "label": "Softness", "unit": "×", "type": "float", "min": 0.2, "max": 3, "step": 0.1, "dec": 1, "def": 1, "when": "mission", "help": "Edge softening: 1 = unchanged, larger = blurrier edges."},
    {"key": "hud_mask_mul", "grp": "hudsym", "label": "Mask", "unit": "×", "type": "float", "min": 1, "max": 3, "step": 0.1, "dec": 1, "def": 3, "when": "mission", "help": "Scale of the stock symbol-cutout mask; 1 = stock. F/A-18C only."},

    {"key": "rec_source", "grp": "src", "label": "HUD camera REC", "type": "enum", "options": [{"v": "screen", "label": "Screen crop"}, {"v": "mfd8", "label": "HUD camera"}], "def": "screen", "when": "mission", "help": "Picture of the main video: HUD camera or screen crop."},
    {"key": "rec_extra", "grp": "src", "label": "Displays and TGP REC", "type": "flags", "options": [{"id": "LMDI_Bake:LDDI", "label": "Left DDI"}, {"id": "RMDI_Bake:RDDI", "label": "Right DDI"}, {"id": "AMPCD_Bake:AMPCD", "label": "AMPCD"}, {"id": "mfd0:TGP", "label": "TGP"}], "def": "", "when": "mission", "help": "Each source switched on writes its own mp4, starting and ending with the main video. All off is written as none."},

    {"key": "enabled", "grp": "trig", "label": "REC enabled", "type": "bool", "def": 1, "when": "mission", "help": "Off = recording does nothing at all."},
    {"key": "fire_trigger", "grp": "trig", "label": "Trigger starts REC", "type": "bool", "def": 1, "when": "live", "help": "Recording starts at the first trigger stage."},
    {"key": "hotkey", "grp": "trig", "label": "Manual hotkey", "type": "bool", "def": 1, "when": "live", "help": "LCtrl+LShift+R: starts REC if idle, stops it if recording."},
    {"key": "aircraft_only", "grp": "trig", "label": "Selected aircraft only", "type": "bool", "def": 0, "when": "live", "help": "No automatic REC on aircraft other than the one chosen under Inject aircraft."},
    {"key": "preroll", "grp": "time", "label": "Pre-roll", "unit": "s", "zero": "Off", "type": "int", "min": 0, "max": 10, "step": 1, "def": 3, "when": "mission", "help": "Seconds kept before the trigger; longer uses more memory."},
    {"key": "seconds", "grp": "time", "label": "Post-roll", "unit": "s", "type": "float", "min": 1, "max": 60, "step": 1, "dec": 1, "def": 10, "when": "live", "help": "Seconds recorded after the trigger is released; holding extends it."},
    {"key": "release_seconds", "grp": "time", "label": "Post-drop", "unit": "s", "zero": "Off", "type": "int", "min": 0, "max": 300, "step": 5, "def": 0, "when": "live", "help": "Missile, bomb or tank release starts REC or extends it to this many seconds."},
    {"key": "size", "grp": "qual", "label": "Resolution", "unit": "px", "choices": [256, 384, 512, 640, 768, 1024], "type": "int", "min": 64, "max": 1024, "step": 16, "def": 512, "when": "mission", "help": "Square side length; larger is sharper and makes bigger files."},
    {"key": "fps", "grp": "qual", "label": "Frame rate", "unit": "fps", "type": "int", "min": 1, "max": 60, "step": 1, "def": 15, "when": "mission", "help": "Frames per second. Ignored while Fixed 30 fps is on."},
    {"key": "high_fps", "grp": "qual", "label": "Fixed 30 fps", "type": "bool", "def": 0, "when": "mission", "help": "On = always 30 fps, overriding the setting above."},
    {"key": "bitrate", "grp": "qual", "label": "Bitrate", "unit": "Mbps", "scale": 0.000001, "sdec": 1, "choices": [2000000, 3000000, 5000000, 8000000, 12000000, 20000000], "type": "int", "min": 100000, "max": 30000000, "step": 100000, "def": 5000000, "when": "mission", "help": "Higher = better picture, bigger files."},
    {"key": "rt_gamma", "grp": "qual", "label": "Gamma", "type": "float", "min": 0.5, "max": 4, "step": 0.1, "dec": 1, "def": 2.2, "when": "mission", "help": "2.2 = no adjustment; lower is brighter, higher is darker. No effect on screen crop."},
    {"key": "post_fx", "grp": "postfx", "label": "HUD camera", "type": "bool", "def": 1, "when": "mission", "help": "Applies the optional post-processing effect to the main video."},
    {"key": "rec_extra_fx", "grp": "postfx", "label": "Displays and TGP", "type": "bool", "def": 0, "when": "mission", "help": "Left and right DDI, AMPCD and TGP share this setting."},
    {"key": "post_fx_level", "grp": "postfx", "label": "Effect strength", "type": "float", "min": 0, "max": 1, "step": 0.005, "dec": 3, "def": 0.025, "when": "live", "help": "0 = none, 0.025 = default, 0.3 = heavy."},

    {"key": "gopro_rec", "grp": "gp", "label": "GoPro REC", "type": "bool", "def": 0, "when": "next", "help": "While recording, each enabled GoPro writes its own video (file name gets -GP1 etc.)."},
    {"key": "gopro_fps", "grp": "gp", "label": "Frame rate", "unit": "fps", "type": "int", "min": 15, "max": 60, "step": 1, "def": 30, "when": "next", "help": "Frame rate of the GoPro videos (15 / 24 / 30 / 60; 24 for 24p editing). Independent of the HUD video."},
    {"key": "gopro_bitrate", "grp": "gp", "label": "Bitrate", "unit": "Mbps", "zero": "Auto", "type": "int", "min": 0, "max": 80, "step": 1, "def": 0, "when": "next", "help": "Auto = by picture size; or set 1 to 80 Mbps."},
    {"key": "gopro_max_height", "grp": "gp", "label": "Output height", "unit": "px", "zero": "Same as source", "choices": [0, 480, 540, 720, 1080, 1440, 2160], "type": "int", "min": 0, "max": 2160, "step": 120, "def": 0, "when": "next", "help": "Only scales down when taller than the source; never scales up."},
    {"key": "gopro_hide", "grp": "gp", "label": "Hide GoPro cells", "type": "bool", "def": 1, "when": "next", "help": "Hides the GoPro cells on screen; recording is not affected and the main view can fill the screen. Hidden cells are still drawn, so this does not save FPS."},
    {"key": "gopro_cams", "grp": "gp", "label": "GoPro count", "unit": "cams", "type": "int", "min": 1, "max": 3, "step": 1, "def": 3, "when": "next", "help": "Records GoPro 1 up to this number; all cells in the layout are still drawn, so this does not save FPS (pick a smaller layout in DCS Options > System > Monitors)."},
    {"key": "diag", "grp": "diag", "label": "Diagnostic log", "type": "bool", "def": 0, "when": "mission", "help": "Writes one diagnostic line per second to dcs.log."},
    {"key": "cam_preview", "grp": "diag", "label": "Cockpit preview box", "type": "bool", "def": 0, "when": "mission", "help": "Shows the camera picture in the lower right of the cockpit (for debugging)."},
    {"key": "rt_every_frame", "grp": "diag", "label": "Gauges every frame", "type": "bool", "def": 0, "when": "mission", "help": "Turns on the DCS option to update gauge screens every frame after mission start; no skipped frames."},
    {"key": "rt_every_frame_delay", "grp": "diag", "label": "Every-frame delay", "unit": "s", "type": "int", "min": 0, "max": 120, "step": 1, "def": 20, "when": "mission", "help": "Seconds to wait after mission start before turning on the setting above."},
    {"key": "cam_probe", "grp": "diag", "label": "Belly probe camera", "type": "bool", "def": 0, "when": "mission", "help": "Experimental: a second camera 1.5 m below the belly, pointing down 45°."},
    {"key": "strike_seconds", "grp": "diag", "label": "Probe arm time", "unit": "s", "type": "int", "min": 1, "max": 120, "step": 1, "def": 45, "when": "mission", "help": "Seconds the probe camera stays armed after a drop; needs Post-drop REC above 0."},
    {"key": "trigger_guid", "grp": "mtrig", "label": "Device GUID", "type": "text", "pattern": "^\\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\\}$", "def": "", "when": "mission", "help": "Format {XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}; empty = auto-detect. Fill in together with the button number."},
    {"key": "trigger_button", "grp": "mtrig", "label": "Button number", "zero": "None", "type": "int", "min": 0, "max": 128, "step": 1, "def": 0, "when": "mission", "help": "The number after JOY_BTN."},
    {"key": "hud_clone_line_thick", "grp": "hudx", "label": "Shader line width", "type": "float", "min": 0.5, "max": 40, "step": 0.5, "dec": 1, "def": 20, "when": "mission", "help": "No visible difference on the F/A-18C. Default 20."},
    {"key": "hud_clone_text_ab", "grp": "hudx", "label": "Thick text A/B", "type": "bool", "def": 0, "when": "mission", "help": "F-16C only."},
    {"key": "hud_asp", "grp": "boot", "label": "HUD aspect", "type": "float", "min": 0.5, "max": 3, "step": 0.01, "dec": 2, "def": 1.37, "when": "restart", "ro": true, "help": "HUD overlay height = width x this value."},
    {"key": "hud_clone", "grp": "boot", "label": "HUD clone", "type": "bool", "def": 1, "when": "restart", "ro": true, "help": "Builds a thick-stroke HUD copy and draws it into the camera picture."},
    {"key": "inject", "grp": "boot", "label": "Inject", "type": "bool", "def": 1, "when": "restart", "ro": true, "help": "At DCS start, wires the camera and HUD overlay into the cockpit."},
    {"key": "inject_aircraft", "grp": "boot", "label": "Inject aircraft", "type": "text", "def": "F18", "when": "restart", "ro": true, "help": "Aircraft table (aircraft\\<id>.ini): F18 = F/A-18C, F16 = F-16C."},
    {"key": "vt_probe", "grp": "boot", "label": "Camera intercept", "type": "bool", "def": 1, "when": "restart", "ro": true, "help": "Installs an intercept on the gun camera."},
    {"key": "force_mode", "grp": "boot", "label": "Force mode", "type": "int", "min": 0, "max": 9, "step": 1, "def": 2, "when": "restart", "ro": true, "help": "2 = make the camera draw a picture."},
    {"key": "keep_rolling", "grp": "boot", "label": "Keep rolling", "type": "bool", "def": 1, "when": "restart", "ro": true, "help": "Keeps the camera producing new frames."},
    {"key": "rt_fps", "grp": "boot", "label": "Camera update rate", "unit": "fps", "type": "int", "min": 1, "max": 120, "step": 1, "def": 30, "when": "restart", "ro": true, "help": "Frames per second while keep rolling is on."},
    {"key": "render_outside", "grp": "boot", "label": "Draw in external views", "type": "bool", "def": 1, "when": "restart", "ro": true, "help": "Also draws the camera picture in the F2 external view."},
    {"key": "hud_set_secs", "grp": "boot", "label": "HUD cycle length", "unit": "s", "type": "int", "min": 1, "max": 60, "step": 1, "def": 40, "when": "restart", "ro": true, "help": "For debug recordings only."}
  ]
};
/*SCHEMA_END*/

/* ---------- schema maps ---------- */
var KEYS = {}, SRC = {}, POSE = {}, GRP = {}, GPOSE = {};
SCHEMA.keys.forEach(function (e) { KEYS[e.key] = e; });
SCHEMA.sources.forEach(function (s) { SRC[s.id] = s; });
SCHEMA.pose.forEach(function (p) { p.type = "float"; POSE[p.id] = p; });
SCHEMA.gopro.pose.forEach(function (p) { p.type = "float"; GPOSE[p.id] = p; });
SCHEMA.groups.forEach(function (g) { GRP[g.id] = g; });
var WHEN = {live: "Now", next: "Next REC", mission: "Mission restart", restart: "DCS restart"};   // when a setting takes effect: the four fixed words (heading tag / row tag / footer)
function majWhen(g) { var n = {}, best = null; inGrp(g).forEach(function (e) { n[e.when] = (n[e.when] || 0) + 1; if (best === null || n[e.when] > n[best]) best = e.when; }); return best; }   // the heading's tag: what most of its rows do
function whenOpt(e, hw) { return e.when !== hw ? {when: e.when} : undefined; }   // a row gets its own tag only when it differs from its heading
function inGrp(g) { return SCHEMA.keys.filter(function (e) { return e.grp === g; }); }
function $(id) { return document.getElementById(id); }

var MOCK = /[?&]mock=1/.test(location.search) || typeof window.edQuery !== "function";
function qp(n) { return new RegExp("[?&]" + n + "=1").test(location.search); }
function qv(n) { var m = new RegExp("[?&]" + n + "=([A-Za-z0-9_]+)").exec(location.search); return m ? m[1] : ""; }
// External cameras are wired when the hook reports set_cam and enough cameras switched on (state.cam, see applyState); otherwise the page shows the explanation in #extOff.
function camWired(n) { var c = info.cam; return !!(gotState && c && c.set && c.n >= n); }
// Cockpit GoPros: wired when the hook reports set_gopro and enough GoPros switched on (state.gopro); a missing field (old hook) counts as n = 0.
function gpWired(n) { var g = info.gopro; return !!(gotState && g && g.set && g.n >= n); }

/* ---------- state ---------- */
var camsInit = false, wiredKey = "";
var vals = {}, base = {};     // typed current / saved values (bool = 0|1, numbers, strings; flags = canonical token string)
var edited = {};              // key -> true once the user touched it and it differs from base
var info = {bridge: false, mod: false, pfn: false, ini_ok: true, ini_exists: true, ini_path: "", file: {}, live: {}, open_seq: 0};
var gotState = false, msg = "", msgBad = false, lastOpenSeq = -1;
var page = /^(src|rec|gopro|adv)$/.test(qv("page")) ? qv("page") : "src";
var sel = SRC[qv("sel")] ? qv("sel") : "hud";
var fold = qp("fold");
var nosig = {};               // source id -> true when the last preview of it had no picture
function poseOf(p) { return {x: p.x, y: p.y, z: p.z, yaw: p.yaw, pitch: p.pitch, roll: p.roll, fov: p.fov}; }
var cams = {1: poseOf(SCHEMA.presets[0]), 2: poseOf(SCHEMA.presets[1])}, camRec = {1: 1, 2: 1}, camRecKnown = {1: false, 2: false};   // camRec: recording switch of the external camera (default on)
function curCam() { return SRC[sel].cam || 1; }
var camBase = {}, gpBase = {};   // external cameras / GoPros: the pose as last saved (or as found at open); Save writes the ones that differ, Revert goes back to it
var gpInit = false, gpDef = {}, gps = {}, GP_IDS = ["x", "y", "z", "yaw", "pitch", "roll", "fov"];   // gpDef: factory values (the hook's def when it sends one), gps: values in effect, both keyed 1..3
SCHEMA.gopro.def.forEach(function (d, i) { gpDef[i + 1] = poseOf(d); gps[i + 1] = poseOf(d); });
function curGp() { return SRC[sel].gp || 1; }

function isNum(v) { return typeof v === "number" && isFinite(v); }
function typed(e, raw) {
  if (raw === undefined || raw === null) return e.def;
  if (e.type === "bool") { var n = parseFloat(raw); return isNaN(n) ? e.def : (n !== 0 ? 1 : 0); }
  if (e.type === "int" || e.type === "float") { var f = parseFloat(raw); return isNaN(f) ? e.def : f; }
  if (e.type === "flags") return flagsCanon(e, raw);
  return String(raw);
}
function eq(e, a, b) { return isNum(a) && isNum(b) ? Math.abs(a - b) <= 1e-9 * Math.max(1, Math.abs(a)) : a === b; }
function trimNum(s) { return s.indexOf(".") >= 0 ? s.replace(/0+$/, "").replace(/\.$/, "") : s; }
function fmt(e, v) {   // the string written to the ini
  if (e.type === "bool") return v ? "1" : "0";
  if (e.type === "int") return String(Math.round(v));
  if (e.type === "float") return trimNum(Number(v).toFixed(e.dec == null ? 3 : e.dec));
  if (e.type === "flags") return v === "" ? "none" : v;
  return String(v);
}
function dispVal(e, v) {   // the number on screen (no unit)
  if (e.zero && v === 0) return e.zero;
  if (e.scale) return trimNum((v * e.scale).toFixed(e.sdec || 1));
  if (e.type === "float") return Number(v).toFixed(e.dec == null ? 3 : e.dec);
  return String(v);
}
function unitOf(e, v) { return e.zero && v === 0 ? "" : (e.unit || ""); }
function parseIn(e, s) {
  s = String(s).trim();
  if (e.zero && s === e.zero) return 0;
  var n = parseFloat(s);
  if (isNaN(n)) return null;
  return e.scale ? n / e.scale : n;
}
function wrap180(v) { v = ((v + 180) % 360 + 360) % 360 - 180; return v; }
function fix(e, v) {
  v = e.wrap ? wrap180(v) : Math.min(e.max, Math.max(e.min, v));
  return e.type === "int" ? Math.round(v) : Number(v.toFixed(e.dec == null ? 3 : e.dec));
}
function validText(e, v) { return !(e.type === "text" && v !== "" && ((e.pattern && !new RegExp(e.pattern).test(v)) || /[;#\s]/.test(v))); }

/* rec_extra: tokens "RT[:label]"; known ones (by render target name) are the switches, unknown ones are kept as they are */
function flagsParse(raw) { raw = String(raw || "").trim(); return (raw === "" || raw.toLowerCase() === "none") ? [] : raw.split(","); }
function flagName(t) { return t.split(":")[0]; }
function flagsCanon(e, raw) {
  var toks = flagsParse(raw), out = [];
  e.options.forEach(function (o) { toks.forEach(function (t) { if (flagName(t) === flagName(o.id) && out.indexOf(t) < 0) out.push(t); }); });
  toks.forEach(function (t) { if (out.indexOf(t) < 0) out.push(t); });
  return out.join(",");
}
function flagOn(e, v, o) { return flagsParse(v).some(function (t) { return flagName(t) === flagName(o.id); }); }
function flagsToggle(e, v, o) {
  var toks = flagsParse(v), n = flagName(o.id);
  if (flagOn(e, v, o)) return flagsCanon(e, toks.filter(function (t) { return flagName(t) !== n; }).join(","));
  return flagsCanon(e, toks.concat([o.id]).join(","));
}
function flagTok(e, v, o) { return flagsParse(v).filter(function (t) { return flagName(t) === flagName(o.id); })[0] || o.id; }

function initDefaults() { Object.keys(KEYS).forEach(function (k) { if (vals[k] === undefined) { vals[k] = KEYS[k].def; base[k] = KEYS[k].def; } }); }
function applyState(s) {   // a state from Lua: file values are the saved baseline, bridge.cfg (live keys) is what runs now; keys the user edited stay
  info = s; gotState = true;
  document.body.classList.toggle("no-postfx", s.postfx === false);   // the DLL has no post-processing extension: hide its controls
  Object.keys(KEYS).forEach(function (k) {
    var e = KEYS[k];
    base[k] = typed(e, s.file ? s.file[k] : undefined);
    if (edited[k] && !eq(e, vals[k], base[k])) return;
    delete edited[k];
    var lv = s.live ? s.live[k] : undefined;
    vals[k] = (e.when === "live" && isNum(lv)) ? (e.type === "bool" ? (lv !== 0 ? 1 : 0) : lv) : base[k];
  });
  camsFromState(s);
  gpFromState(s);
  var wk = camWired(1) + "|" + camWired(2) + "|" + (info.cam ? info.cam.n : "") + (info.cam && info.cam.set ? "s" : "") + "|" + gpWired(1) + gpWired(2) + gpWired(3) + (info.gopro ? info.gopro.n : "") + (info.gopro && info.gopro.set ? "s" : "");
  if (wk !== wiredKey) { wiredKey = wk; syncView(); pvReset(); fit(); }
}
function camsFromState(s) {   // first state only: control values = what is in effect (bridge.ext), or what the panel saved last (ini keys ext<n>_pos / _rot / _fov, which win)
  if (camsInit || !s.cam || !s.cam.ext) return;
  camsInit = true;
  [1, 2].forEach(function (n) {
    var e = s.cam.ext["EXT" + n], f = s.file || {}, p = cams[n], got = {};
    SCHEMA.pose.forEach(function (d) { if (e && isNum(e[d.id])) got[d.id] = e[d.id]; });
    function list(k, ids) {
      var a = String(f["ext" + n + "_" + k] || "").split(","), o = {};
      if (a.length !== ids.length) return;
      for (var i = 0; i < a.length; i++) { var v = parseFloat(a[i]); if (a[i] === "" || isNaN(v)) return; o[ids[i]] = v; }
      Object.keys(o).forEach(function (q) { got[q] = o[q]; });
    }
    list("pos", ["x", "y", "z"]); list("rot", ["yaw", "pitch", "roll"]); list("fov", ["fov"]);
    Object.keys(got).forEach(function (q) { p[q] = fix(POSE[q], got[q]); });
    if (e && isNum(e.rec)) { camRec[n] = e.rec ? 1 : 0; camRecKnown[n] = true; }
    if (camRecKnown[n]) { var rv = parseFloat(f["ext" + n + "_rec"]); if (!isNaN(rv)) camRec[n] = rv ? 1 : 0; }
    camBase[n] = poseOf(p);
  });
}
function gpFromState(s) {   // factory values: the hook's def when complete, else the schema's; first state only: values in effect = bridge cfg (state.gopro.cur), the saved ini keys gp<n>_pos / _rot / _fov win (same rule as the external cameras)
  var g = s.gopro;
  if (!g) return;
  [1, 2, 3].forEach(function (n) {
    var d = g.def && g.def[n];
    if (d && GP_IDS.every(function (k) { return isNum(d[k]); })) gpDef[n] = poseOf(d);
  });
  if (gpInit) return;
  gpInit = true;
  [1, 2, 3].forEach(function (n) {
    var p = gps[n] = poseOf(gpDef[n]), c = g.cur && g.cur[n], f = s.file || {};
    function put(o) { Object.keys(o).forEach(function (q) { if (GPOSE[q] && isNum(o[q])) p[q] = fix(GPOSE[q], o[q]); }); }
    function list(k, ids) {
      var a = String(f["gp" + n + "_" + k] || "").split(","), o = {};
      if (a.length !== ids.length) return;
      for (var i = 0; i < a.length; i++) { var v = parseFloat(a[i]); if (a[i] === "" || isNaN(v)) return; o[ids[i]] = v; }
      put(o);
    }
    if (c) put(c);
    list("pos", ["x", "y", "z"]); list("rot", ["yaw", "pitch", "roll"]); list("fov", ["fov"]);
    gpBase[n] = poseOf(p);
  });
}
function isDirty(k) { var e = KEYS[k]; return !e.ro && !eq(e, vals[k], base[k]); }
function dirtyKeys() { return Object.keys(KEYS).filter(isDirty); }

/* ---------- bridge ---------- */
function send(c, done) {
  if (MOCK) { setTimeout(function () { if (done) done(mockReply(c)); }, 0); return; }
  try {
    window.edQuery({
      request: JSON.stringify(c), persistent: false,
      onSuccess: function (r) { var o; try { o = JSON.parse(r); } catch (e) { return; } if (done) done(o); },
      onFailure: function (code, m) { if (c.cmd !== "poll") flash("Bridge failed: " + c.cmd + " (" + code + ") " + (m || ""), true); }
    });
  } catch (e) { flash("Bridge error: " + e, true); }
}
var kbOn = false;
function kb(on) { if (on === kbOn) return; kbOn = on; if (!MOCK) send({cmd: "kb", on: on}); }
function kbSync() { var a = document.activeElement; kb(!!(a && a.tagName === "INPUT" && a.type === "text")); }
window.addEventListener("blur", function () { kb(false); ddClose(); });

/* ---------- custom dropdown (native <select> popups do not work in the game) ---------- */
var dd = {open: null};
function ddClose() { var l = $("ddList"); l.hidden = true; if (dd.open) dd.open.setAttribute("aria-expanded", "false"); dd.open = null; }
function ddOpen(btn, options, cur, pick) {
  if (dd.open === btn) { ddClose(); return; }
  ddClose();
  var l = $("ddList");
  l.innerHTML = "";
  options.forEach(function (o) {
    var b = el("button", o.v === cur ? "cur" : null, o.label);
    b.type = "button"; b.setAttribute("role", "option");
    b.addEventListener("click", function () { ddClose(); pick(o.v); });
    l.appendChild(b);
  });
  var r = btn.getBoundingClientRect(), h = Math.min(options.length * 28 + 2, 240);
  l.style.left = Math.min(r.left, innerWidth - Math.max(r.width, 120) - 4) + "px"; l.style.minWidth = r.width + "px";
  l.style.top = (r.bottom + h > innerHeight - 4 ? Math.max(4, r.top - h) : r.bottom) + "px";
  l.hidden = false; btn.setAttribute("aria-expanded", "true"); dd.open = btn;
}
document.addEventListener("mousedown", function (e) { if (dd.open && !$("ddList").contains(e.target) && !dd.open.contains(e.target)) ddClose(); });

/* ---------- small DOM helpers ---------- */
function el(tag, cls, text) { var n = document.createElement(tag); if (cls) n.className = cls; if (text != null) n.textContent = text; return n; }
function btn(cls, text, title) { var b = el("button", cls, text); b.type = "button"; if (title) b.title = title; return b; }
var dragN = 0;
function dragging(move, up) {   // mouse capture on the document (Pointer Events are not assumed in the game's CEF)
  function mm(ev) { ev.preventDefault(); move(ev); }
  function mu(ev) { document.removeEventListener("mousemove", mm); document.removeEventListener("mouseup", mu); document.body.classList.remove("drag"); dragN--; if (up) up(ev); camCommit(); }
  document.addEventListener("mousemove", mm); document.addEventListener("mouseup", mu);
  document.body.classList.add("drag"); dragN++;
}

/* ---------- bindings: every control registers a refresh function under an id (ini key, or pose_<id>) ---------- */
var binds = {};
function bind(id, fn) { (binds[id] = binds[id] || []).push(fn); }
function refresh(id) { (binds[id] || []).forEach(function (f) { f(); }); }
function keyAcc(k) { return {id: k, e: KEYS[k], get: function () { return vals[k]; }, set: function (v) { setVal(k, v); }, dirty: function () { return isDirty(k); }}; }
function poseAcc(pid) { return {id: "pose_" + pid, e: POSE[pid], get: function () { return cams[curCam()][pid]; }, set: function (v) { var o = {}; o[pid] = v; setPose(o); }, dirty: function () { return false; }}; }

function setNum(a, v) { a.set(fix(a.e, v)); }
function scrub(lab, a) {   // drag the name left / right = fine adjust
  lab.classList.add("scrub");
  lab.addEventListener("mousedown", function (ev) {
    if (ev.button !== 0) return;
    ev.preventDefault();
    var x0 = ev.clientX, v0 = a.get();
    dragging(function (mv) { setNum(a, v0 + Math.round((mv.clientX - x0) / 6) * a.e.step); });
  });
}
function numInput(inp, a) {
  inp.type = "text"; inp.autocomplete = "off"; inp.spellcheck = false; inp.setAttribute("aria-label", a.e.label);
  inp.addEventListener("focus", function () { kbSync(); setTimeout(function () { try { inp.select(); } catch (x) { /* old CEF */ } }, 0); });
  inp.addEventListener("keydown", function (ev) {
    if (ev.key === "Enter") inp.blur();
    else if (ev.key === "Escape") { ev.stopPropagation(); inp._esc = true; inp.blur(); }
    else if (ev.key === "ArrowUp" || ev.key === "ArrowDown") { ev.preventDefault(); setNum(a, a.get() + (ev.key === "ArrowUp" ? 1 : -1) * a.e.step); inp.value = a.show ? a.show(a.get()) : dispVal(a.e, a.get()); }
  });
  inp.addEventListener("blur", function () {
    if (!inp._esc) { var n = a.parse ? a.parse(inp.value) : parseIn(a.e, inp.value); if (n !== null) setNum(a, n); }
    inp._esc = false; kbSync(); refresh(a.id);
  });
}

/* one control row: name (hover = help) + the control. opt.key = show the ini key (advanced page only), opt.label = other name */
function row(a, opt) {
  opt = opt || {};
  var e = a.e, r = el("div", opt.key ? "row arow" : "row"), lab = el("span", "lab", opt.label || e.label), c = el("span", "ctl"), upd;
  if (e.help) lab.title = e.help;
  r.appendChild(lab);
  if (opt.key) r.appendChild(el("code", "key", e.key));
  if (opt.when) r.appendChild(el("span", "when", WHEN[opt.when] || opt.when));   // only the rows that differ from their heading
  r.appendChild(c);
  if (e.ro) {
    var t = el("span", "rov"); c.appendChild(t);
    upd = function () { var v = a.get(); t.textContent = e.type === "bool" ? (v ? "On" : "Off") : dispVal(e, v) + (unitOf(e, v) ? " " + unitOf(e, v) : ""); };
  } else if (e.type === "bool") {
    var b = btn("chk"); b.setAttribute("role", "checkbox"); b.setAttribute("aria-label", opt.label || e.label);
    b.appendChild(el("i")); c.appendChild(b);
    b.addEventListener("click", function () { a.set(a.get() ? 0 : 1); });
    upd = function () { var on = !!a.get(); b.classList.toggle("on", on); b.setAttribute("aria-checked", on ? "true" : "false"); };
  } else if (e.choices || e.type === "enum") {
    var d = btn("dd"), ds = el("span");
    d.setAttribute("aria-haspopup", "listbox"); d.setAttribute("aria-expanded", "false"); d.setAttribute("aria-label", e.label);
    d.appendChild(ds); d.appendChild(el("i")); c.appendChild(d);
    var opts = function () {
      var o = e.type === "enum" ? e.options.slice() : e.choices.map(function (v) { return {v: v, label: dispVal(e, v) + " " + unitOf(e, v)}; }), cur = a.get();
      if (!o.some(function (x) { return eq(e, x.v, cur); })) o.push({v: cur, label: (e.type === "enum" ? cur : dispVal(e, cur) + " " + unitOf(e, cur)) + " (custom)"});
      return o;
    };
    d.addEventListener("click", function () { ddOpen(d, opts(), a.get(), function (v) { a.set(v); }); });
    upd = function () { var cur = a.get(), o = opts().filter(function (x) { return eq(e, x.v, cur); })[0]; ds.textContent = o ? o.label : String(cur); };
  } else if (e.type === "int" || e.type === "float") {
    var m = btn("stp", "\u2212"), p = btn("stp", "+"), inp = el("input", "val"), u = el("span", "unit");
    m.setAttribute("aria-label", e.label + " decrease"); p.setAttribute("aria-label", e.label + " increase");
    c.appendChild(m); c.appendChild(inp); c.appendChild(u); c.appendChild(p);
    m.addEventListener("click", function () { setNum(a, a.get() - e.step); });
    p.addEventListener("click", function () { setNum(a, a.get() + e.step); });
    numInput(inp, a);
    scrub(lab, a);
    upd = function () { var v = a.get(); if (a.word) lab.textContent = a.word(v); if (document.activeElement !== inp) inp.value = a.show ? a.show(v) : dispVal(e, v); u.textContent = unitOf(e, v); };
  } else if (e.type === "text") {
    var ti = el("input", "txt"); ti.type = "text"; ti.autocomplete = "off"; ti.spellcheck = false; ti.maxLength = 120; ti.setAttribute("aria-label", e.label);
    ti.addEventListener("input", function () { a.set(ti.value.trim()); });
    ti.addEventListener("focus", kbSync); ti.addEventListener("blur", kbSync);
    ti.addEventListener("keydown", function (ev) { if (ev.key === "Escape" || ev.key === "Enter") { ev.stopPropagation(); ti.blur(); } });
    c.appendChild(ti);
    upd = function () { if (document.activeElement !== ti) ti.value = a.get(); };
  }
  bind(a.id, function () { upd(); r.classList.toggle("dirty", a.dirty()); r.classList.toggle("bad", e.type === "text" && !validText(e, a.get())); });
  return r;
}
function head(text, cls, when) { var h = el("div", "sh" + (cls ? " " + cls : ""), text); if (when) h.appendChild(el("span", "when", WHEN[when] || when)); return h; }

/* ---------- values ---------- */
var liveTimer = {};
function queueLive(k) {
  if (liveTimer[k]) return;
  liveTimer[k] = setTimeout(function () {
    liveTimer[k] = 0;
    var v = vals[k];
    send({cmd: "live", key: k, value: typeof v === "number" ? v : 0}, function (r) { if (r && r.ok === false) flash("Live apply failed: " + k + " " + (r.reason || ""), true); });
  }, 100);
}
function setVal(k, v) {
  var e = KEYS[k];
  if (e.type === "int") v = Math.round(v);
  vals[k] = v;
  if (eq(e, v, base[k])) delete edited[k]; else edited[k] = true;
  if (e.when === "live" && !e.ro) queueLive(k);
  msg = ""; msgBad = false;
  refreshAll();
}

/* ---------- external cameras: setCam at <= ~12/s while aiming (the last value always goes out), saved to the ini on release ---------- */
var camTimer = 0, camSaveT = 0, camPend = {1: false, 2: false}, gpPend = {1: false, 2: false, 3: false};
function postCam(c) {
  var p = cams[c];
  send({cmd: "setCam", role: "EXT" + c, x: p.x, y: p.y, z: p.z, yaw: p.yaw, pitch: p.pitch, roll: p.roll, fov: p.fov}, function (r) {
    if (r && r.ok === false) flash("External camera not applied: " + (r.err || "?"), true);
  });
}
function sendCam() {
  if (camTimer) return;
  camTimer = setTimeout(function () {
    camTimer = 0;
    [1, 2].forEach(function (c) { if (camPend[c]) { camPend[c] = false; postCam(c); } });
    [1, 2, 3].forEach(function (n) { if (gpPend[n]) { gpPend[n] = false; postGp(n); } });
  }, 80);
}
function camNum(v) { return String(Math.round(v * 100) / 100); }
function poseKeys(pre, p) {   // ini keys of one pose
  var ch = {};
  ch[pre + "_pos"] = [p.x, p.y, p.z].map(camNum).join(",");
  ch[pre + "_rot"] = [p.yaw, p.pitch, p.roll].map(camNum).join(",");
  ch[pre + "_fov"] = camNum(p.fov);
  return ch;
}
function poseSame(a, b) { return GP_IDS.every(function (k) { return Math.abs(a[k] - b[k]) < 1e-6; }); }
function poseDirty() {   // wired cameras / GoPros whose pose differs from the saved one: [{pre, cur, base, wired}]
  var l = [];
  [1, 2].forEach(function (c) { if (camBase[c] && camWired(c) && !poseSame(cams[c], camBase[c])) l.push({pre: "ext" + c, cur: cams[c], base: camBase[c], c: c}); });
  [1, 2, 3].forEach(function (n) { if (gpBase[n] && gpWired(n) && !poseSame(gps[n], gpBase[n])) l.push({pre: "gp" + n, cur: gps[n], base: gpBase[n], n: n}); });
  return l;
}
function camCommit() {   // release / commit: flush the pending live message (the ini is written by Save only)
  if (dragN) return;
  if (camSaveT) { clearTimeout(camSaveT); camSaveT = 0; }
  [1, 2].forEach(function (c) { if (camPend[c]) { camPend[c] = false; postCam(c); } });
  [1, 2, 3].forEach(function (n) { if (gpPend[n]) { gpPend[n] = false; postGp(n); } });
  refreshFooter();
}
function setPose(o) {
  var c = curCam(), p = cams[c];
  Object.keys(o).forEach(function (k) { p[k] = fix(POSE[k], o[k]); });
  SCHEMA.pose.forEach(function (q) { refresh("pose_" + q.id); });
  refresh("preset"); drawMaps(); renderMock();
  if (!camWired(c)) return;
  camPend[c] = true; msg = ""; msgBad = false; refreshFooter(); sendCam();
  if (camSaveT) clearTimeout(camSaveT);
  camSaveT = setTimeout(function () { camSaveT = 0; camCommit(); }, 600);   // no drag in progress: commit after a quiet moment (stepper, typed value, wheel, preset)
}
function presetIdx() {
  var p = cams[curCam()];
  for (var i = 0; i < SCHEMA.presets.length; i++) {
    var q = SCHEMA.presets[i];
    if (SCHEMA.pose.every(function (d) { return Math.abs(q[d.id] - p[d.id]) < 1e-6; })) return i;
  }
  return -1;
}

/* ---------- cockpit GoPros: same flow as the external cameras (setGoPro <= ~12/s while dragging, last value always goes out, ini written on release) ---------- */
function postGp(n) {
  var p = gps[n];
  send({cmd: "setGoPro", n: n, x: p.x, y: p.y, z: p.z, yaw: p.yaw, pitch: p.pitch, roll: p.roll, fov: p.fov}, function (r) {
    if (r && r.ok === false) flash("GoPro not applied: " + (r.err || "?"), true);
  });
}
function setGp(o) {
  var n = curGp(), p = gps[n];
  Object.keys(o).forEach(function (k) { p[k] = fix(GPOSE[k], o[k]); });
  GP_IDS.forEach(function (q) { refresh("gp_" + q); });
  refresh("gp_reset"); drawMaps();
  if (!gpWired(n)) return;
  gpPend[n] = true; msg = ""; msgBad = false; refreshFooter(); sendCam();
  if (camSaveT) clearTimeout(camSaveT);
  camSaveT = setTimeout(function () { camSaveT = 0; camCommit(); }, 600);   // no drag in progress: commit after a quiet moment
}
function gpIsDef(n) { return GP_IDS.every(function (k) { return Math.abs(gps[n][k] - gpDef[n][k]) < 1e-6; }); }
function gpReset() { setGp(poseOf(gpDef[curGp()])); camCommit(); }   // factory values: apply now; Save keeps them
function gpAcc(pid) {
  var e = GPOSE[pid], a = {id: "gp_" + pid, e: e, get: function () { return gps[curGp()][pid]; }, set: function (v) { var o = {}; o[pid] = v; setGp(o); }, dirty: function () { return false; }};
  if (e.neg) {   // position: the direction is a word (前 / 後 ...), the number has no sign; a typed minus flips the direction
    a.show = function (v) { return dispVal(e, Math.abs(v)); };
    a.parse = function (t) { var n = parseIn(e, t); return n === null ? null : /^\s*-/.test(t) ? -Math.abs(n) : (a.get() < 0 ? -Math.abs(n) : Math.abs(n)); };
    a.word = function (v) { return v < 0 ? e.neg : e.label; };
  }
  return a;
}

/* ---------- sources: record switch + status ---------- */
function extraOpt(s) { return KEYS.rec_extra.options.filter(function (o) { return o.id === s.flag; })[0]; }
function camLive(s) { return !!s.cam && camWired(s.cam); }
function recOn(s) {
  if (s.id === "hud") return vals.rec_source === "mfd8";
  if (s.flag) return flagOn(KEYS.rec_extra, vals.rec_extra, extraOpt(s));
  return camLive(s) && !!camRec[s.cam];
}
function camRecEditable(s) { return camLive(s) && camRecKnown[s.cam] && !!(info.cam && info.cam.recset); }   // old hook / dll: the camera just records, the lamp is only a display
function setCamRec(n, on) {
  send({cmd: "setCamRec", role: "EXT" + n, on: on}, function (r) {
    if (!r || r.ok === false || r.applied === false) { flash("External camera REC switch not applied: " + (r && (r.err || r.reason) || "?"), true); return; }
    camRec[n] = on; refreshAll();
    var ch = {}; ch["ext" + n + "_rec"] = String(on);
    send({cmd: "save", changes: ch}, function (q) { if (!q || !q.ok) flash("REC switch not saved to the ini: " + (q && q.err || "?"), true); });
  });
}
function toggleRec(s) {
  if (s.id === "hud") setVal("rec_source", vals.rec_source === "mfd8" ? "screen" : "mfd8");
  else if (s.flag) setVal("rec_extra", flagsToggle(KEYS.rec_extra, vals.rec_extra, extraOpt(s)));
  else if (camRecEditable(s)) setCamRec(s.cam, camRec[s.cam] ? 0 : 1);
}
function srcStatus(s) {   // the lamp shows recording on / off; this column shows the picture: its size, or no signal
  if (s.cam && !camWired(s.cam)) return "Disabled";
  if (s.gp && !gpWired(s.gp)) return gotState && info.gopro && info.gopro.set ? "Disabled" : "Not wired";
  if (nosig[s.id]) return "No signal";
  if (s.gp) return "";   // the size column is the HUD picture size: not meaningful for a screen crop
  return dispVal(KEYS.size, vals.size) + " px";
}
function recTitle(s) {
  if (s.id === "hud") return recOn(s) ? "Recording the HUD camera (click to record the screen crop instead)" : "Main video records " + (vals.rec_source === "screen" ? "the screen crop" : vals.rec_source) + " (click to record the HUD camera)";
  if (s.cam && !camRecEditable(s)) return "Recording";
  return (recOn(s) ? "Recording; click to stop" : "Not recording; click to start") ;
}
function lamp(s) {
  var b = btn("lamp"); b.appendChild(el("i"));
  b.addEventListener("click", function (ev) { ev.stopPropagation(); toggleRec(s); });
  b.addEventListener("keydown", function (ev) { ev.stopPropagation(); });
  return b;
}
function buildNav() {
  var list = $("srcList");
  SCHEMA.sources.forEach(function (s) {
    var r = el("div", "src"); r.id = "src_" + s.id; r.setAttribute("role", "button"); r.tabIndex = 0;
    if (s.help) r.title = s.help;
    r._lamp = lamp(s); r._lsp = el("span", "lsp");
    r.appendChild(r._lamp); r.appendChild(r._lsp); r.appendChild(el("span", "nm", s.label)); r._st = el("span", "st"); r.appendChild(r._st);
    r.addEventListener("click", function () { select(s.id); });
    r.addEventListener("keydown", function (ev) { if (ev.key === "Enter" || ev.key === " ") { ev.preventDefault(); select(s.id); } });
    list.appendChild(r);
  });
  ["rec", "gopro", "adv"].forEach(function (p) {
    var r = $("nav_" + p);
    r.addEventListener("click", function () { showPage(p); });
    r.addEventListener("keydown", function (ev) { if (ev.key === "Enter" || ev.key === " ") { ev.preventDefault(); showPage(p); } });
  });
}
function refreshNav() {
  SCHEMA.sources.forEach(function (s) {
    var r = $("src_" + s.id), on = recOn(s), off = (!!s.cam && !camWired(s.cam)) || (!!s.gp && !gpWired(s.gp)), nolamp = off || !!s.gp;   // GoPros have no record switch here
    r.classList.toggle("sel", page === "src" && sel === s.id);
    r.classList.toggle("off", off);
    r._st.textContent = srcStatus(s);
    r._lamp.hidden = nolamp; r._lsp.hidden = !nolamp;
    if (!nolamp) { r._lamp.classList.toggle("on", on); r._lamp.setAttribute("aria-label", s.label + " REC " + (on ? "on" : "off")); r._lamp.title = recTitle(s); }
  });
  $("nav_rec").classList.toggle("sel", page === "rec");
  $("nav_gopro").classList.toggle("sel", page === "gopro");
  $("navGpSt").textContent = gpNavText();
  $("nav_adv").classList.toggle("sel", page === "adv");
  $("navRecSt").textContent = dispVal(KEYS.size, vals.size) + " · " + (vals.high_fps ? 30 : vals.fps) + " fps";
}

/* ---------- side columns ---------- */
var sides = {};
function recRow() {   // the record switch of the selected source
  var r = el("div", "row"), lab = el("span", "lab", "REC"), c = el("span", "ctl"), b = btn("lamp"), t = el("span", "lampst");
  b.appendChild(el("i")); c.appendChild(b); c.appendChild(t); r.appendChild(lab); r.appendChild(c);
  b.addEventListener("click", function () { toggleRec(SRC[sel]); });
  bind("rec", function () { var s = SRC[sel], on = recOn(s); b.classList.toggle("on", on); b.title = recTitle(s); b.setAttribute("aria-label", "REC " + (on ? "on" : "off")); t.textContent = s.id === "hud" && !on ? (vals.rec_source === "screen" ? "Screen crop" : "Custom") : ""; });
  return r;
}
function buildSides() {
  var side = $("side");
  // HUD camera
  var h = el("div", "sd");
  h.appendChild(head("Recording", "", "mission"));
  h.appendChild(recRow());
  var tw = row(keyAcc("post_fx"), {label: "Post effect"}); tw.classList.add("postfx"); h.appendChild(tw);
  h.appendChild(head("Camera", "", "mission"));
  inGrp("hud").forEach(function (e) { h.appendChild(row(keyAcc(e.key))); });
  var fb = btn("fold"), fl = el("span", null, GRP.hudsym.label), fi = el("i"), fx = el("div", "foldbody");
  fb.appendChild(fl); fb.appendChild(el("span", "when", WHEN.mission)); fb.appendChild(fi); fb.setAttribute("aria-expanded", fold ? "true" : "false");
  inGrp("hudsym").forEach(function (e) { fx.appendChild(row(keyAcc(e.key))); });
  fb.addEventListener("click", function () { fold = !fold; refreshFold(); });
  function refreshFold() { fb.classList.toggle("open", fold); fb.setAttribute("aria-expanded", fold ? "true" : "false"); fx.hidden = !fold; }
  refreshFold();
  h.appendChild(fb); h.appendChild(fx);
  sides.hud = h;
  // displays + TGP: honest, almost nothing to set
  var d = el("div", "sd");
  d.appendChild(head("Recording", "", "mission"));
  d.appendChild(recRow());
  var tx = row(keyAcc("rec_extra_fx"), {label: "Post effect"}); tx.classList.add("postfx"); d.appendChild(tx);
  var fn = el("div", "note");
  bind("rec", function () { var s = SRC[sel]; if (!s.flag) return; var t = flagTok(KEYS.rec_extra, vals.rec_extra, extraOpt(s)), lb = t.split(":")[1] || flagName(t); fn.textContent = "File suffix -" + lb; });
  d.appendChild(fn);
  sides.disp = d;
  // external camera (mock only, until the game side is wired)
  var x = el("div", "sd");
  x.appendChild(head("Camera", "", "live"));
  x.appendChild(recRow());
  var pr = el("div", "row"), pl = el("span", "lab", "Preset"), pc = el("span", "ctl"), pd = btn("dd"), ps = el("span");
  pd.appendChild(ps); pd.appendChild(el("i")); pc.appendChild(pd); pr.appendChild(pl); pr.appendChild(pc);
  pd.setAttribute("aria-haspopup", "listbox"); pd.setAttribute("aria-label", "Preset");
  pd.addEventListener("click", function () {
    ddOpen(pd, SCHEMA.presets.map(function (q, i) { return {v: i, label: q.label}; }), presetIdx(), function (i) { setPose(poseOf(SCHEMA.presets[i])); });
  });
  bind("preset", function () { var i = presetIdx(); ps.textContent = i < 0 ? "Custom" : SCHEMA.presets[i].label; });
  x.appendChild(pr);
  x.appendChild(head("Aim", "", "live"));
  ["yaw", "pitch", "roll", "fov"].forEach(function (k) { x.appendChild(row(poseAcc(k))); });
  x.appendChild(head("Position", "", "live"));
  var mp = el("div", "maps"); mp.id = "maps"; x.appendChild(mp);
  var xyz = el("div", "xyz");
  ["x", "y", "z"].forEach(function (k) {
    var a = poseAcc(k), w = el("span", "ax"), l = el("span", "lab", a.e.label), i = el("input", "val"), u = el("span", "unit", "m");
    a.show = function (v) { return dispVal(a.e, Math.abs(v)); };   // direction is the word (前 / 後 ...), the number has no sign; a typed minus flips the direction
    a.parse = function (t) { var n = parseIn(a.e, t); return n === null ? null : /^\s*-/.test(t) ? -Math.abs(n) : (a.get() < 0 ? -Math.abs(n) : Math.abs(n)); };
    l.title = a.e.help; numInput(i, a); scrub(l, a);
    w.appendChild(l); w.appendChild(i); w.appendChild(u); xyz.appendChild(w);
    bind(a.id, function () { var v = a.get(); l.textContent = v < 0 ? a.e.neg : a.e.label; if (document.activeElement !== i) i.value = a.show(v); });
  });
  x.appendChild(xyz);
  sides.ext = x;
  buildMaps(mp);
  // cockpit GoPro: aim, position (words, no minus sign), factory values
  var g = el("div", "sd");
  g.appendChild(head("Aim", "", "live"));
  ["yaw", "pitch", "roll", "fov"].forEach(function (k) { g.appendChild(row(gpAcc(k))); if (k === "yaw") g.appendChild(el("div", "rnote", "0 = forward, 180 = aft")); });
  g.appendChild(head("Position (origin = eye point, pilot left/right)", "wrap", "live"));
  ["x", "y", "z"].forEach(function (k) { g.appendChild(row(gpAcc(k))); });
  var rb = btn("btn sm rst", "Reset to default", "Back to this GoPro default position, applied at once; Save writes it to the ini");
  rb.addEventListener("click", gpReset);
  bind("gp_reset", function () { rb.disabled = gpIsDef(curGp()); });
  g.appendChild(rb);
  sides.gp = g;
  [h, d, x, g].forEach(function (n) { n.hidden = true; side.appendChild(n); });
  var off = $("extOff");
  extTxt = [el("p"), el("p", "dim")];
  off.appendChild(extTxt[0]); off.appendChild(extTxt[1]);
}
var extTxt = [];
function extOffText(s) {   // why the selected external camera / GoPro has no controls
  var c = gotState ? info.cam : null, g = gotState ? info.gopro : null, a, b = "";
  if (s.gp) {
    if (!gotState) a = "Connecting…";
    else if (!g || !g.set) { a = s.label + " not wired."; b = "The DLL is too old and has no GoPro position support. Update GunCam and try again."; }
    else { a = s.label + " disabled."; b = "GoPro was not enabled at install (currently " + g.n + " enabled). Reinstall with it enabled to use it."; }
    extTxt[0].textContent = a; extTxt[1].textContent = b;
    return;
  }
  if (!gotState) a = "Connecting…";
  else if (!c || !c.set) { a = "This version cannot adjust external cameras."; b = "Update GunCam and try again."; }
  else if (c.n < 1) { a = "External cameras are turned off in the ini."; b = "Set strike_on = 1 or 2 in the ini, then restart DCS."; }
  else { a = s.label + " disabled."; b = "The ini enables only " + c.n + " external camera(s). Raise strike_on in the ini, then restart DCS."; }
  extTxt[0].textContent = a; extTxt[1].textContent = b;
}

/* ---------- position map: F/A-18C outline, top + side view, nose to the right ---------- */
var MAPW = 184, PPM = 5.6, TOPH = 92, SIDEH = 58, SIDEY0 = 34;
var HALF = [[8.6, 0], [7.2, 0.3], [5.6, 0.55], [4.2, 0.65], [3.0, 0.8], [1.6, 1.25], [0.6, 1.7], [-2.3, 6.2], [-3.8, 6.2], [-3.4, 2.0], [-4.4, 1.8], [-6.9, 3.4], [-8.2, 3.4], [-8.0, 1.6], [-8.7, 1.1], [-8.7, 0]];
var PROFILE = [[8.6, 0.15], [7.0, 0.45], [4.6, 0.75], [3.6, 1.35], [2.2, 1.55], [0.8, 1.1], [-4.2, 0.95], [-6.4, 3.3], [-7.7, 3.3], [-7.6, 1.6], [-8.7, 0.55], [-8.7, -0.15], [-6.0, -0.55], [3.0, -0.55], [6.4, -0.3]];
var PLAN = HALF.concat(HALF.slice(1, -1).reverse().map(function (p) { return [p[0], -p[1]]; }));
function mx(x) { return MAPW / 2 + x * PPM; }
function tz(z) { return TOPH / 2 + z * PPM; }
function sy(y) { return SIDEY0 - y * PPM; }
function pts(list, fx, fy) { return list.map(function (p) { return fx(p[0]).toFixed(1) + "," + fy(p[1]).toFixed(1); }).join(" "); }
var mapEl = null;
function buildMaps(host) {
  var s = '<svg width="' + MAPW + '" height="' + (TOPH + SIDEH + 6) + '" viewBox="0 0 ' + MAPW + " " + (TOPH + SIDEH + 6) + '">' +
    '<g id="mvTop"><rect class="mbg" x="0.5" y="0.5" width="' + (MAPW - 1) + '" height="' + (TOPH - 1) + '"/>' +
    '<line class="mc" x1="1" y1="' + tz(0) + '" x2="' + (MAPW - 1) + '" y2="' + tz(0) + '"/>' +
    '<polygon class="ac" points="' + pts(PLAN, mx, tz) + '"/><text class="mt" x="5" y="12">Top</text><g id="mkTop"></g></g>' +
    '<g id="mvSide" transform="translate(0,' + (TOPH + 6) + ')"><rect class="mbg" x="0.5" y="0.5" width="' + (MAPW - 1) + '" height="' + (SIDEH - 1) + '"/>' +
    '<line class="mc" x1="1" y1="' + sy(0) + '" x2="' + (MAPW - 1) + '" y2="' + sy(0) + '"/>' +
    '<polygon class="ac" points="' + pts(PROFILE, mx, sy) + '"/><text class="mt" x="5" y="12">Side</text><g id="mkSide"></g></g></svg>';
  host.innerHTML = s;
  mapEl = host.firstChild;
  host.title = "Drag the dot to place the camera";
  function hook(id, top) {
    var g = mapEl.querySelector("#" + id);   // the side column is not in the document yet
    g.addEventListener("mousedown", function (ev) {
      if (ev.button !== 0) return;
      ev.preventDefault();
      var go = function (mv) {
        var r = mapEl.getBoundingClientRect(), px = mv.clientX - r.left, py = mv.clientY - r.top - (top ? 0 : TOPH + 6), x = Math.round((px - MAPW / 2) / PPM * 10) / 10;
        if (top) setPose({x: x, z: Math.round((py - TOPH / 2) / PPM * 10) / 10});
        else setPose({x: x, y: Math.round((SIDEY0 - py) / PPM * 10) / 10});
      };
      go(ev); dragging(go);
    });
  }
  hook("mvTop", true); hook("mvSide", false);
}
function cl(v, a, b) { return Math.min(b, Math.max(a, v)); }
function marker(p, top, own) {   // one camera: dot + view direction + field-of-view edges (own = the selected camera)
  var cx = cl(mx(p.x), 3, MAPW - 3), cy = top ? cl(tz(p.z), 3, TOPH - 3) : cl(sy(p.y), 3, SIDEH - 3), out = "";
  if (own) {
    var L = 26;
    [-p.fov / 2, 0, p.fov / 2].forEach(function (o, i) {
      var dx, dy;
      if (top) { var a = (p.yaw + o) * D2R; dx = Math.cos(a) * Math.cos(p.pitch * D2R); dy = Math.sin(a) * Math.cos(p.pitch * D2R); }
      else { var b = (p.pitch + o) * D2R; dx = Math.cos(b) * Math.cos(p.yaw * D2R); dy = -Math.sin(b); }
      var n = Math.max(0.0001, Math.sqrt(dx * dx + dy * dy)), len = L * Math.min(1, n * 1.6);
      out += '<line class="' + (i === 1 ? "md" : "mf") + '" x1="' + cx + '" y1="' + cy + '" x2="' + (cx + dx / n * len).toFixed(1) + '" y2="' + (cy + dy / n * len).toFixed(1) + '"/>';
    });
    out += '<circle class="mo" cx="' + cx + '" cy="' + cy + '" r="4"/>';
  } else out += '<circle class="mx" cx="' + cx + '" cy="' + cy + '" r="3"/>';
  return out;
}
function drawMaps() {
  if (SRC[sel].gp) { if (gpWired(SRC[sel].gp)) drawGp(); return; }
  if (!mapEl || !SRC[sel].cam) return;
  var me = curCam(), other = me === 1 ? 2 : 1;
  $("mkTop").innerHTML = marker(cams[other], true, false) + marker(cams[me], true, true);
  $("mkSide").innerHTML = marker(cams[other], false, false) + marker(cams[me], false, true);
}

/* ---------- cockpit GoPro: position / aim maps, +-0.8 m around the pilot's eye point (top + side view, nose to the right; a plain reference outline, not to scale of a particular type) ---------- */
var GPW = 168, GPPM = 105;
var GP_TOP = [[0.75, -0.35], [0.75, 0.35], [0.45, 0.5], [-0.1, 0.55], [-0.6, 0.5], [-0.75, 0.3], [-0.75, -0.3], [-0.6, -0.5], [-0.1, -0.55], [0.45, -0.5]];   // [x, z]
var GP_SIDE = [[0.75, -0.35], [0.75, 0], [0.55, 0.12], [0.2, 0.5], [-0.3, 0.55], [-0.7, 0.3], [-0.78, -0.1], [-0.6, -0.35]];   // [x, y]
function gpx(x) { return GPW / 2 + x * GPPM; }
function gpy(v) { return GPW / 2 + v * GPPM; }   // top view: z (right = down); side view: pass -y
function gpMapSvg(top, id) {
  var o = top ? GP_TOP : GP_SIDE, f = top ? 1 : -1, head = top ? [-0.1, 0, 0.1] : [-0.1, 0.02, 0.1], seat = top ? [-0.5, -0.2, -0.1, 0.2] : [-0.3, -0.35, -0.3, 0.05];
  var s = '<svg id="' + id + '" width="' + GPW + '" height="' + GPW + '" viewBox="0 0 ' + GPW + " " + GPW + '">' +
    '<rect class="mbg" x="0.5" y="0.5" width="' + (GPW - 1) + '" height="' + (GPW - 1) + '"/>' +
    '<line class="mc" x1="1" y1="' + gpy(0) + '" x2="' + (GPW - 1) + '" y2="' + gpy(0) + '"/><line class="mc" x1="' + gpx(0) + '" y1="1" x2="' + gpx(0) + '" y2="' + (GPW - 1) + '"/>' +
    '<polygon class="ac" points="' + o.map(function (p) { return gpx(p[0]).toFixed(1) + "," + gpy(f * p[1]).toFixed(1); }).join(" ") + '"/>' +
    (top ? '<line class="ac" x1="' + gpx(0.62) + '" y1="' + gpy(-0.35) + '" x2="' + gpx(0.62) + '" y2="' + gpy(0.35) + '"/><line class="ac" x1="' + gpx(-0.25) + '" y1="' + gpy(-0.25) + '" x2="' + gpx(-0.25) + '" y2="' + gpy(0.25) + '"/>'
      : '<line class="ac" x1="' + gpx(seat[0]) + '" y1="' + gpy(-seat[1]) + '" x2="' + gpx(seat[2]) + '" y2="' + gpy(-seat[3]) + '"/>') +
    '<circle class="ac" cx="' + gpx(head[0]) + '" cy="' + gpy(-head[1]) + '" r="' + (head[2] * GPPM).toFixed(1) + '"/>' +
    '<text class="mt" x="5" y="12">' + (top ? "Top" : "Side") + '</text><text class="mt" text-anchor="end" x="' + (GPW - 5) + '" y="12">Fwd →</text>' +
    (top ? '<text class="mt" x="5" y="26">Left ↑</text><text class="mt" x="5" y="' + (GPW - 6) + '">Right ↓</text>' : "") + '<g id="' + id + 'K"></g></svg>';
  return s;
}
function gpDot(n, top, own) {   // one GoPro: dot + number; the selected one also shows its aim line (square handle = drag to turn) and, in the top view, the field-of-view edges
  var p = gps[n], cx = cl(gpx(p.x), 3, GPW - 3), cy = cl(top ? gpy(p.z) : gpy(-p.y), 3, GPW - 3), out = "";
  if (own) {
    var dx, dy, L = 38;
    if (top) {
      [-p.fov / 2, p.fov / 2].forEach(function (o) { var a = (p.yaw + o) * D2R; out += '<line class="mf" x1="' + cx + '" y1="' + cy + '" x2="' + (cx + Math.cos(a) * L * 0.8).toFixed(1) + '" y2="' + (cy + Math.sin(a) * L * 0.8).toFixed(1) + '"/>'; });
      dx = Math.cos(p.yaw * D2R); dy = Math.sin(p.yaw * D2R);
    } else {
      var sg = Math.cos(p.yaw * D2R) < 0 ? -1 : 1;
      dx = sg * Math.cos(p.pitch * D2R); dy = -Math.sin(p.pitch * D2R);
    }
    var tx = cx + dx * L, ty = cy + dy * L;
    out += '<line class="md" x1="' + cx + '" y1="' + cy + '" x2="' + tx.toFixed(1) + '" y2="' + ty.toFixed(1) + '"/><rect class="mh" data-h="1" x="' + (tx - 4).toFixed(1) + '" y="' + (ty - 4).toFixed(1) + '" width="8" height="8"/>' +
      '<circle class="mo" cx="' + cx + '" cy="' + cy + '" r="4"/>';
  } else out += '<circle class="mx" cx="' + cx + '" cy="' + cy + '" r="3"/>';
  return out + '<text class="mt" x="' + (cx + 7) + '" y="' + (cy - 6) + '">' + n + '</text>';
}
function gpHook(svg, top) {
  svg.addEventListener("mousedown", function (ev) {
    if (ev.button !== 0 || !gpWired(curGp())) return;
    ev.preventDefault();
    var aim = !!(ev.target && ev.target.getAttribute && ev.target.getAttribute("data-h"));
    var r2 = function (v) { return Math.round(v * 100) / 100; };
    var go = function (mv) {
      var r = svg.getBoundingClientRect(), px = mv.clientX - r.left, py = mv.clientY - r.top, p = gps[curGp()], ox = (px - GPW / 2) / GPPM, oy = (py - GPW / 2) / GPPM;
      if (aim) {
        var cx = gpx(p.x), cy = top ? gpy(p.z) : gpy(-p.y);
        if (top) setGp({yaw: Math.round(Math.atan2(py - cy, px - cx) / D2R)});
        else setGp({pitch: cl(Math.round(Math.atan2(cy - py, (Math.cos(p.yaw * D2R) < 0 ? -1 : 1) * (px - cx)) / D2R), -90, 90)});
      } else if (top) setGp({x: r2(ox), z: r2(oy)});
      else setGp({x: r2(ox), y: r2(-oy)});
    };
    go(ev); dragging(go);
  });
}
function buildGp() {
  var host = $("gpMaps");
  host.innerHTML = gpMapSvg(true, "gpTop") + gpMapSvg(false, "gpSide");
  host.title = "Drag the dot to place, drag the box to turn, wheel for FOV";
  gpHook($("gpTop"), true); gpHook($("gpSide"), false);
  var wheel = function (ev) {
    if (!gpWired(curGp())) return;
    ev.preventDefault();
    var dy = ev.deltaY !== undefined ? ev.deltaY : -(ev.wheelDelta || 0);
    setGp({fov: gps[curGp()].fov * (dy > 0 ? 1.08 : 1 / 1.08)});
  };
  if ("onwheel" in document) host.addEventListener("wheel", wheel); else host.addEventListener("mousewheel", wheel);
}
function drawGp() {
  var me = curGp(), t = "", sd = "";
  [1, 2, 3].forEach(function (n) { if (n !== me && gpWired(n)) { t += gpDot(n, true, false); sd += gpDot(n, false, false); } });
  $("gpTopK").innerHTML = t + gpDot(me, true, true); $("gpSideK").innerHTML = sd + gpDot(me, false, true);
}

/* ---------- monitor ---------- */
var D2R = Math.PI / 180;
function fit() {
  var pg = $("pgSrc");
  if (pg.hidden) return;
  var wmax = pg.clientWidth - 32 - 16 - 184, w, h;
  if (SRC[sel].gp) {   // GoPro: 16:9 picture, the two maps sit under it
    w = Math.max(240, Math.floor(Math.min(wmax, (pg.clientHeight - 32 - 28 - 20 - 8 - GPW) * 16 / 9))); h = Math.round(w * 9 / 16);
  } else w = h = Math.max(160, Math.floor(Math.min(wmax, pg.clientHeight - 32 - 28)));
  $("scr").style.width = w + "px"; $("scr").style.height = h + "px"; $("mon").style.width = w + "px";
  var cv = $("pvCv");
  if (cv.width !== w || cv.height !== h) { cv.width = w; cv.height = h; renderMock(); }
}
function select(id) {
  sel = id; page = "src";
  pvReset();
  showPage("src");
}
function syncView() {   // monitor / side column / explanation for the selected source
  var s = SRC[sel], off = (!!s.cam && !camWired(s.cam)) || (!!s.gp && !gpWired(s.gp));
  $("mon").hidden = off; $("gpMon").hidden = off || !s.gp; $("gpNote").hidden = !s.gp; $("side").hidden = off; $("extOff").hidden = !off;
  sides.hud.hidden = s.id !== "hud"; sides.disp.hidden = !s.flag; sides.ext.hidden = !s.cam || off; sides.gp.hidden = !s.gp || off;
  $("capName").textContent = s.label;
  $("capHint").textContent = aimLive(s) ? "Drag the picture to aim, wheel to zoom" : "";
  $("scr").classList.toggle("aim", aimLive(s));
  if (off) extOffText(s);
}
function showPage(p) {
  page = p;
  $("pgSrc").hidden = p !== "src"; $("pgRec").hidden = p !== "rec"; $("pgGopro").hidden = p !== "gopro"; $("pgAdv").hidden = p !== "adv";
  syncView();
  ddClose();
  pvReset();
  fit();
  refreshAll();
}

/* direct aiming on the monitor (external cameras): drag = grab the scene, wheel = field of view */
function aimLive(s) { return camLive(s) || (!!s.gp && gpWired(s.gp)); }
function aimPose() { var s = SRC[sel]; return s.gp ? gps[s.gp] : cams[curCam()]; }
function aimSet(o) { if (SRC[sel].gp) setGp(o); else setPose(o); }   // external cameras and GoPros: same drag direction
function buildAim() {
  var scr = $("scr");
  scr.addEventListener("mousedown", function (ev) {
    if (ev.button !== 0 || !aimLive(SRC[sel])) return;
    ev.preventDefault();
    var x0 = ev.clientX, y0 = ev.clientY, p = aimPose(), yaw0 = p.yaw, pit0 = p.pitch, k = p.fov / scr.clientWidth;
    dragging(function (mv) { aimSet({yaw: yaw0 - (mv.clientX - x0) * k, pitch: pit0 + (mv.clientY - y0) * k}); });
  });
  var wheel = function (ev) {
    if (!aimLive(SRC[sel])) return;
    ev.preventDefault();
    var dy = ev.deltaY !== undefined ? ev.deltaY : -(ev.wheelDelta || 0);
    aimSet({fov: aimPose().fov * (dy > 0 ? 1.08 : 1 / 1.08)});
  };
  if ("onwheel" in document) scr.addEventListener("wheel", wheel); else scr.addEventListener("mousewheel", wheel);
}

/* ---------- footer, header ---------- */
function flash(t, bad) { msg = t; msgBad = !!bad; refreshFooter(); }
function whenLine(d, np, saved) {   // "3 changes: 1 now, 2 at next REC" / "1 change, applies at next REC": how many of the changed keys take effect when (poses are live)
  var c = {live: np, next: 0, mission: 0}, n = d.length + np, parts = [], one = null;
  d.forEach(function (k) { var w = KEYS[k].when; c[w === "live" || w === "next" ? w : "mission"]++; });
  if (c.live) parts.push(c.live + (saved ? " already applied" : " now"));
  if (c.next) parts.push(c.next + " at next REC");
  if (c.mission) parts.push(c.mission + " at mission restart");
  if (parts.length === 1) one = c.live ? (saved ? "already applied" : "applied now, kept after Save") : c.next ? "applies at next REC" : "applies at mission restart";
  return n + (n === 1 ? " change" : " changes") + (one ? ", " + one : ": " + parts.join(", "));
}
function refreshFooter() {
  var d = dirtyKeys(), np = poseDirty().length, bad = d.some(function (k) { return !validText(KEYS[k], vals[k]); });
  $("save").disabled = !(d.length + np) || bad;
  $("revert").disabled = !(d.length + np);
  var s;
  if (msgBad) s = msg;
  else if (!(d.length + np)) s = msg || "No changes";
  else {
    s = whenLine(d, np, false);
    if (bad) s += "; a field has a bad format";
  }
  $("sum").textContent = s;
  $("sum").className = "sum" + (msgBad || bad ? " bad" : "");
}
function prettyKey(k) { return String(k || "ctrl+shift+F7").split("+").map(function (w) { return w.charAt(0).toUpperCase() + w.slice(1); }).join("+"); }
function refreshHeader() {
  var n = [], warn = false;
  if (MOCK) n.push("Mock data; saves go to the console only");
  if (!MOCK && !gotState) n.push("Connecting…");
  if (gotState && !info.bridge) { n.push("REC main program not loaded: no live apply or preview"); warn = true; }
  else if (gotState && !info.mod) { n.push("DLL not loaded: no preview"); warn = true; }
  else if (gotState && !info.pfn) { n.push("Preview needs a newer DLL"); warn = true; }
  if (gotState && !info.ini_ok) { n.push("gc_ini.lua failed to load: cannot save"); warn = true; }
  else if (gotState && !info.ini_exists) n.push("guncam.ini not found; it will be created on save");
  if (gotState && base.enabled === 0) { n.push("REC is turned off"); warn = true; }
  var h = $("hnote"); h.textContent = n.join(" · "); h.title = n.join("\n"); h.className = "hnote" + (warn ? " warn" : "");
  $("hk").textContent = prettyKey(info.hotkey) + " or Esc to close";
  if ($("iniPath")) { $("iniPath").textContent = info.ini_path || "(unknown)"; $("iniPath").title = info.ini_path || ""; }
}
function refreshAll() {
  Object.keys(binds).forEach(refresh);
  refreshNav(); refreshFooter(); refreshHeader(); drawTL(); drawMaps(); refreshPv(); renderMock();
}
function doSave() {
  var d = dirtyKeys(), ch = {}, pd = poseDirty();
  if (!d.length && !pd.length) return;
  d.forEach(function (k) { ch[k] = fmt(KEYS[k], vals[k]); });
  pd.forEach(function (o) { var q = poseKeys(o.pre, o.cur); Object.keys(q).forEach(function (k) { ch[k] = q[k]; }); });
  if (MOCK) console.log("[mock save]", JSON.stringify(ch));
  send({cmd: "save", changes: ch}, function (r) {
    if (!r || !r.ok) { flash("Save failed: " + (r && r.err || "?"), true); return; }
    d.forEach(function (k) { base[k] = vals[k]; delete edited[k]; });
    pd.forEach(function (o) { var b = o.c ? camBase : gpBase; b[o.c || o.n] = poseOf(o.cur); });
    msg = "Saved " + whenLine(d, pd.length, true); msgBad = false;
    refreshAll();
    send({cmd: "get"}, function (s) { if (s && s.ver) { applyState(s); refreshAll(); } });
  });
}
function doRevert() {
  dirtyKeys().forEach(function (k) { vals[k] = base[k]; delete edited[k]; if (KEYS[k].when === "live") queueLive(k); });
  poseDirty().forEach(function (o) {   // back to the saved pose, and the camera follows at once
    var t = o.c ? cams[o.c] : gps[o.n], k;
    for (k in o.base) t[k] = o.base[k];
    if (o.c) camPend[o.c] = true; else gpPend[o.n] = true;
  });
  sendCam(); camCommit();
  GP_IDS.forEach(function (q) { refresh("gp_" + q); refresh("pose_" + q); });
  refresh("gp_reset"); refresh("preset");
  msg = "Reverted to the saved values"; msgBad = false;
  refreshAll();
}

/* ---------- 錄影 page: timeline (drag the edges) + the rest ---------- */
var TL0 = -10, TL1 = 60, HOLD = 4, tl = {};   // HOLD: the trigger-held span is drawn 4 s long (its real length is whatever the pilot holds)
function tlx(s) { return (Math.max(TL0, Math.min(TL1, s)) - TL0) / (TL1 - TL0) * 100; }
function place(n, a, b) { n.style.left = tlx(a) + "%"; n.style.width = Math.max(0, tlx(b) - tlx(a)) + "%"; }
function buildRec() {
  var pg = $("pgRec");
  pg.appendChild(head(GRP.time.label, "", "Now; Pre-roll: Mission restart"));
  var box = el("div", "tl");
  function lane(name, title) {
    var l = el("div", "lane"), n = el("span", "ll", name), t = el("div", "trk");
    n.title = title; l.appendChild(n); l.appendChild(t); box.appendChild(l);
    t.appendChild(el("i", "zero"));
    return t;
  }
  var g = lane("Trigger", "Trigger pull: pre-roll + held + post-release REC"), r = lane("Drop", "Weapon release: pre-roll + post-drop REC");
  tl.gPre = el("div", "sg pre"); tl.gHold = el("div", "sg hold", "Held"); tl.gPost = el("div", "sg post");
  tl.rPre = el("div", "sg pre"); tl.rPost = el("div", "sg post"); tl.rOff = el("span", "tloff", "Off");
  [tl.gPre, tl.gHold, tl.gPost].forEach(function (n) { g.appendChild(n); });
  [tl.rPre, tl.rPost, tl.rOff].forEach(function (n) { r.appendChild(n); });
  function handle(track, key, toVal) {
    var h = el("div", "hd"); h.title = KEYS[key].label + " (drag to adjust)"; track.appendChild(h);
    h.addEventListener("mousedown", function (ev) {
      if (ev.button !== 0) return;
      ev.preventDefault();
      dragging(function (mv) { var b = track.getBoundingClientRect(), s = TL0 + (mv.clientX - b.left) / b.width * (TL1 - TL0), e = KEYS[key]; setVal(key, fix(e, Math.round(toVal(s) / e.step) * e.step)); });
    });
    return h;
  }
  tl.hPre = handle(g, "preroll", function (s) { return -s; });
  tl.hRPre = handle(r, "preroll", function (s) { return -s; });
  tl.hPost = handle(g, "seconds", function (s) { return s - HOLD; });
  tl.hRel = handle(r, "release_seconds", function (s) { return s; });
  var ax = el("div", "axis");
  for (var t = TL0; t <= TL1; t += 10) { var k = el("span", t === TL1 ? "end" : null, t === TL1 ? t + " s" : String(t)); k.style.left = tlx(t) + "%"; ax.appendChild(k); }
  box.appendChild(ax);
  pg.appendChild(box);
  var trio = el("div", "trio");
  inGrp("time").forEach(function (e) { trio.appendChild(row(keyAcc(e.key))); });
  pg.appendChild(trio);
  var cols = el("div", "cols"), c1 = el("div", "col"), c2 = el("div", "col");
  [[c1, "trig"], [c1, "postfx"], [c2, "qual"]].forEach(function (q) {
    var hw = majWhen(q[1]), tg = q[1] === "postfx" ? el("div", "postfx") : q[0];
    tg.appendChild(head(GRP[q[1]].label, "", hw)); inGrp(q[1]).forEach(function (e) { tg.appendChild(row(keyAcc(e.key), whenOpt(e, hw))); });
    if (tg !== q[0]) q[0].appendChild(tg);
  });
  cols.appendChild(c1); cols.appendChild(c2);
  pg.appendChild(cols);
}
function segText(n, text, title) { n.textContent = n.offsetWidth >= 58 || !n.offsetWidth ? text : ""; n.title = title; }
function drawTL() {
  if (!tl.gPre || page !== "rec") return;
  var p = vals.preroll, s = vals.seconds, r = vals.release_seconds;
  place(tl.gPre, -p, 0); place(tl.gHold, 0, HOLD); place(tl.gPost, HOLD, HOLD + s);
  place(tl.rPre, -p, 0); place(tl.rPost, 0, r);
  tl.gPre.hidden = tl.rPre.hidden = !p; tl.rPost.hidden = !r; tl.rOff.hidden = !!r;
  tl.hPre.style.left = tl.hRPre.style.left = tlx(-p) + "%"; tl.hPost.style.left = tlx(HOLD + s) + "%"; tl.hRel.style.left = tlx(r) + "%";
  tl.rOff.style.left = tlx(0) + "%";
  segText(tl.gPre, "Pre " + p, "Pre-roll " + p + " s"); segText(tl.rPre, "Pre " + p, "Pre-roll " + p + " s");
  segText(tl.gPost, "Post " + dispVal(KEYS.seconds, s) + " s", "Post-release REC " + s + " s");
  segText(tl.rPost, "Post " + r + " s" + (r > TL1 ? " ›" : ""), "Post-drop REC " + r + " s");
}

/* ---------- GoPro 錄影 page: switch + frame rate on top, one read-only status line, the rest folded ---------- */
var gpFold = qp("gpfold"), GP_FPS = [15, 24, 30, 60], GP_HIDE = ["Not hidden: not started yet", "Not hidden: installing", "Not hidden: learning", "Hidden", "Not hidden: failed, retrying later", "Not hidden: failed, disabled"];
function even(n) { n = Math.round(n); return n - (n % 2); }
function gpSize() {   // "1920x1080": the REAL video size of GoPro 1's latest recording (dll gopro_out_size, via state.gopro.out); "" = not known (nothing recorded yet / old dll / no bridge)
  var o = info.gopro && info.gopro.out;
  return o && isNum(o.w) && isNum(o.h) && o.w > 0 && o.h > 0 ? o.w + "x" + o.h : "";
}
function hideText() {
  var g = info.gopro, hs = g && g.hs;
  if (!isNum(hs)) return g && g.hset === false ? "Hide status unknown (DLL too old)" : "Hide status unknown";
  if (hs === 3 && base.gopro_hide === 0) return "Hidden (unhides at next REC)";
  if (base.gopro_hide === 0) return "Not hidden: set to show";
  return GP_HIDE[hs] || "Hide status unknown";
}
var GP_LAYOUT_HOW = "Pick a Advanced Recording System GoPro layout in DCS Options > System > Monitors (needs a DCS restart).";
var GP_COST = "Each GoPro is one more full DCS view, so it costs FPS; that is the trade-off. Hide and Count do not save FPS. For fewer views pick Advanced Recording System GoPro x1 / x2 in Options > System > Monitors (needs a DCS restart).\nAuthor's PC, 0 / 1 / 3 cams: about 80 / 46 / 24 FPS on DCS 2.9.33. 3 cams: about 15 on 2.9.34.";
function cellsN() {   // GoPro cells of the layout DCS started with (state.gopro.cells); null = the hook does not say (old main hook): no limit but the schema's 3
  var g = info.gopro;
  return g && isNum(g.cells) ? Math.max(0, Math.min(3, Math.round(g.cells))) : null;
}
function gpCamsShown() { var n = cellsN(); return n === null ? vals.gopro_cams : Math.min(vals.gopro_cams, n); }   // the count in effect: the ini value, never above the layout's cells
function gpCamsNote(n) {   // the line under the count: how to get cells (none / fewer than 3) + what the count costs
  return [n === 0 ? "The current layout has no GoPro cells. " + GP_LAYOUT_HOW : n !== null && n < 3 ? "The current layout has " + n + " GoPro cell(s), so the count is capped at " + n + ". To change layout: " + GP_LAYOUT_HOW : "", GP_COST].filter(Boolean).join(" ");
}
function gpStatus() {   // [text, needs attention]
  var g = info.gopro;
  if (!gotState) return ["Connecting…", false];
  if (!info.bridge) return ["No signal: REC main program not loaded", true];
  if (!g || !g.set) return ["Not wired: DLL too old", true];
  if (cellsN() === 0) return ["Disabled: the current layout has no GoPro cells. " + GP_LAYOUT_HOW, true];
  if (g.n < 1) return ["Disabled: GoPro is not enabled for this mission", true];
  var h = hideText(), z = gpSize();
  return [(vals.gopro_rec ? (z || (g.oset === false ? "Size unknown" : "Not recording yet")) : "REC off") + " · " + h, h.indexOf("Not hidden") === 0 || h.indexOf("unknown") > 0];
}
function gpNavText() { return vals.gopro_rec ? (GP_FPS.indexOf(vals.gopro_fps) < 0 ? 30 : vals.gopro_fps) + " fps" : "Off"; }
function segRow(k, opts) {   // a short list of values as joined buttons (not a dropdown, not a slider)
  var e = KEYS[k], r = el("div", "row"), lab = el("span", "lab", e.label), c = el("span", "ctl"), bs = [];
  lab.title = e.help; r.appendChild(lab); r.appendChild(c);
  opts.forEach(function (v) {
    var b = btn("seg", String(v)); b.setAttribute("aria-label", e.label + " " + v + " " + e.unit);
    b.addEventListener("click", function () { setVal(k, v); });
    c.appendChild(b); bs.push(b);
  });
  bind(k, function () {
    var cur = opts.indexOf(vals[k]) < 0 ? e.def : vals[k];   // a value outside the list is what the main hook falls back to
    bs.forEach(function (b, i) { var on = opts[i] === cur; b.classList.toggle("on", on); b.setAttribute("aria-pressed", on ? "true" : "false"); });
    r.classList.toggle("dirty", isDirty(k));
  });
  return r;
}
function buildGopro() {
  var pg = $("pgGopro"), col = el("div", "gpcol");
  pg.appendChild(col);
  col.appendChild(head(GRP.gp.label, "", "next"));
  var r = el("div", "row"), lab = el("span", "lab", "REC"), c = el("span", "ctl"), b = btn("lamp"), t = el("span", "lampst");
  lab.title = KEYS.gopro_rec.help; b.appendChild(el("i")); c.appendChild(b); c.appendChild(t); r.appendChild(lab); r.appendChild(c);
  b.addEventListener("click", function () { setVal("gopro_rec", vals.gopro_rec ? 0 : 1); });
  bind("gopro_rec", function () { var on = !!vals.gopro_rec; b.classList.toggle("on", on); b.setAttribute("aria-label", "GoPro REC " + (on ? "on" : "off")); b.title = on ? "GoPro records separate videos (click to turn off)" : "GoPro videos are not recorded (click to turn on)"; t.textContent = on ? "On" : "Off"; r.classList.toggle("dirty", isDirty("gopro_rec")); });
  col.appendChild(r);
  col.appendChild(segRow("gopro_fps", GP_FPS));
  var st = el("div", "gpst"); st.setAttribute("role", "status"); col.appendChild(st);
  bind("gp_status", function () { var s = gpStatus(); st.textContent = s[0]; st.title = "Frame size is the actual output of the last recording" + (info.gopro && info.gopro.out && info.gopro.out.d ? " (the three differ; GoPro 1 shown)" : "") + "; hide status comes from the REC module"; st.className = "gpst" + (s[1] ? " bad" : "") + (vals.gopro_rec ? "" : " idle"); });
  var fb = btn("fold"), fx = el("div", "foldbody"), fi = el("i");
  fb.appendChild(el("span", null, "Advanced")); fb.appendChild(el("span", "when", WHEN.next)); fb.appendChild(fi);
  fx.appendChild(row(keyAcc("gopro_bitrate")));
  fx.appendChild(row(keyAcc("gopro_max_height")));
  fx.appendChild(row(keyAcc("gopro_hide")));
  var cr = row({id: "gopro_cams", e: KEYS.gopro_cams, get: gpCamsShown, set: function (v) { setVal("gopro_cams", v); }, dirty: function () { return isDirty("gopro_cams"); }}), cn = el("div", "gpcost");
  fx.appendChild(cr); fx.appendChild(cn);
  bind("gopro_cams", function () {   // the count never goes above the layout's cells; no cell = the control is off and the way to get one is written next to it
    var n = cellsN();
    KEYS.gopro_cams.max = n === null ? 3 : Math.max(1, n);
    cr.classList.toggle("off", n === 0);
    Array.prototype.forEach.call(cr.querySelectorAll("button,input"), function (x) { x.disabled = n === 0; });
    cn.textContent = gpCamsNote(n);
  });
  function refreshGpFold() { fb.classList.toggle("open", gpFold); fb.setAttribute("aria-expanded", gpFold ? "true" : "false"); fx.hidden = !gpFold; }
  fb.addEventListener("click", function () { gpFold = !gpFold; refreshGpFold(); });
  refreshGpFold();
  col.appendChild(fb); col.appendChild(fx);
}

/* ---------- 進階 page: plain reference table ---------- */
function buildAdv() {
  var pg = $("pgAdv");
  pg.appendChild(head("Preview", "", "live"));
  var t1 = el("div", "row arow"), b1 = btn("btn sm");
  t1.appendChild(el("span", "lab", "Transport")); t1.appendChild(el("code", "key", "")); var c1 = el("span", "ctl"); c1.appendChild(b1); t1.appendChild(c1);
  b1.appendChild(el("span")); b1.title = "File: reads preview.png. Inline: base64 through the bridge. On open, a test image checks this automatically and switches to inline if the file is unreadable or not updating.";
  b1.addEventListener("click", function () { pv.auto = false; pv.mode = pv.mode === "file" ? "data" : "file"; pv.why = "manual"; pvReset(); refreshPv(); });
  pv.xport = b1.firstChild;
  pg.appendChild(t1);
  var t2 = el("div", "row arow tst"), b2 = btn("chk");
  b2.appendChild(el("i")); b2.setAttribute("role", "checkbox"); b2.setAttribute("aria-label", "Test image");
  t2.appendChild(el("span", "lab", "Test image")); t2.lastChild.title = "Draws a gradient that changes every time, to confirm the preview transport is running.";
  var th = el("span", "thumb"), ti = el("img"); ti.id = "tstImg"; ti.alt = ""; th.appendChild(ti); t2.appendChild(th);
  var c2 = el("span", "ctl"); c2.appendChild(b2); t2.appendChild(c2);
  b2.addEventListener("click", function () { pv.test = !pv.test; pvReset(); refreshPv(); });
  bind("test", function () { b2.classList.toggle("on", pv.test); b2.setAttribute("aria-checked", pv.test ? "true" : "false"); th.hidden = !pv.test; });
  pg.appendChild(t2);
  var t3 = el("div", "row arow"); t3.appendChild(el("span", "lab", "Config file")); var ip = el("code", "key path"); ip.id = "iniPath"; t3.appendChild(ip);
  pg.appendChild(t3);
  ["diag", "mtrig", "hudx", "boot"].forEach(function (g) {
    pg.appendChild(head(GRP[g].label, "", majWhen(g)));
    inGrp(g).forEach(function (e) { pg.appendChild(row(keyAcc(e.key), {key: true})); });
  });
  pg.appendChild(head("Settings on other pages (ini reference)"));
  SCHEMA.keys.filter(function (e) { return GRP[e.grp].page !== "adv"; }).forEach(function (e) {
    var r = el("div", "row arow ref"), where = GRP[e.grp].page === "rec" ? "REC" : GRP[e.grp].page === "gopro" ? "GoPro REC" : e.grp === "src" ? "Source list" : "HUD camera", v = el("span", "rov");
    r.appendChild(el("span", "lab", e.label + " · " + where)); r.lastChild.title = e.help || "";
    r.appendChild(el("code", "key", e.key)); var c = el("span", "ctl"); c.appendChild(v); r.appendChild(c); r.appendChild(el("span", "when", WHEN[e.when]));
    bind(e.key, function () { v.textContent = fmt(e, vals[e.key]); r.classList.toggle("dirty", isDirty(e.key)); });
    pg.appendChild(r);
  });
}

/* ---------- preview transport (file polling, automatic base64 fallback) ---------- */
var pv = {on: true, mode: "file", auto: true, why: "", seq: -1, lastHash: null, same: 0, fail: 0, gotImg: false, test: false, probe: false, probeN: 0, tSeq: 0, stale: false, xport: null};
var N_SAME = 6;
function pvRt() {   // the render target the page wants now, or null (nothing on screen needs a picture)
  if (pv.probe) return SCHEMA.test_rt;
  if (page === "adv") return pv.test ? SCHEMA.test_rt : null;
  if (page !== "src") return null;
  var s = SRC[sel];
  return (s.cam && !camWired(s.cam)) || (s.gp && !gpWired(s.gp)) ? null : s.rt;   // gp1..gp3: the hook crops that cell out of the whole screen picture
}
function pvReset() { pv.seq = -1; pv.lastHash = null; pv.same = pv.fail = 0; pv.gotImg = false; pv.stale = false; pv.tSeq = Date.now(); $("pvImg").removeAttribute("src"); }
function refreshPv() {
  $("pvOn").textContent = pv.on ? "Pause preview" : "Resume preview";
  if (pv.xport) pv.xport.textContent = MOCK ? "mock" : (pv.mode === "file" ? "File" : "Inline base64") + (pv.why ? " (" + pv.why + ")" : "");
  refresh("test");
  $("pvImg").hidden = MOCK; $("pvCv").hidden = !MOCK;
}
function hashBuf(buf) {
  var u = new Uint8Array(buf), h = 2166136261 >>> 0, step = Math.max(1, (u.length / 4096) | 0);
  for (var i = 0; i < u.length; i += step) { h ^= u[i]; h = Math.imul(h, 16777619) >>> 0; }
  return u.length + ":" + h;
}
function endProbe() { if (pv.probe) { pv.probe = false; pvReset(); } }
function toData(why) { pv.mode = "data"; pv.why = why; endProbe(); pvReset(); refreshPv(); }
function detect(url) {   // file transport, test render target only (it changes on every call): fetch the file back and compare
  if (MOCK || pv.mode !== "file" || !pv.auto || typeof fetch !== "function") return;
  fetch(url, {cache: "no-store"}).then(function (r) { if (!r.ok) throw new Error("http " + r.status); return r.arrayBuffer(); }).then(function (buf) {
    var h = hashBuf(buf);
    if (h === pv.lastHash) pv.same++; else { pv.same = 0; pv.lastHash = h; }
    pv.fail = 0;
    if (pv.same >= N_SAME) toData("auto: content unchanged");
    else if (pv.probe && ++pv.probeN >= N_SAME + 2) endProbe();
  }).catch(function () { if (++pv.fail >= N_SAME) toData("auto: file unreadable"); });
}
function showFrame(r, rt) {
  var test = rt === SCHEMA.test_rt, img = test ? $("tstImg") : $("pvImg");
  if (MOCK) { if (test) img.src = mockTest(r.seq); else renderMock(); pv.gotImg = true; return; }
  if (pv.mode === "data") { if (r.b64) { if (!pv.probe) img.src = "data:image/png;base64," + r.b64; pv.gotImg = true; } return; }
  if (r.seq !== pv.seq) {
    pv.seq = r.seq;
    var url = "preview.png?t=" + r.seq;
    if (!pv.probe) { img.src = url; pv.gotImg = true; }
    if (test) detect(url);
  }
}
function overlay(r, rt) {   // [big line, small line] over the monitor, or null when the picture is fine
  if (!rt) return null;
  if (!pv.on) return ["Preview paused", ""];
  if (!r.bridge) return ["No signal", "REC main program not loaded"];
  if (!r.pfn) return ["No signal", "Preview needs a newer DLL"];
  if (pv.probe) return ["Checking preview transport…", ""];
  if (r.err) return ["No signal", "This source has no picture right now"];
  if (pv.mode === "data" && !r.b64 && r.why) return ["No signal", r.why];
  if (!pv.gotImg) return ["Waiting for picture…", ""];
  return null;
}
/* ---------- manual recording: the whole recording (HUD, displays, GoPros), the readout follows the hook's true state (hotkey / trigger / release starts count too) ---------- */
var rec = {on: null, secs: null, msg: ""};   // on: null = unknown (no bridge / old main hook)
var REC_WHY = {off: "REC main program not running", aircraft: "REC disabled for this aircraft", unwired: "Needs a newer REC main program", error: "REC command failed"};
function p2(n) { return (n < 10 ? "0" : "") + n; }
function mmss(s) { s = Math.max(0, Math.floor(s)); return p2(Math.floor(s / 60)) + ":" + p2(s % 60); }
function refreshRec() {
  var known = rec.on !== null;
  $("recSt").textContent = !known ? "Offline" : rec.on ? "REC" + (rec.secs !== null ? " " + mmss(rec.secs) : "") : "STBY";
  $("recSt").className = "recst" + (rec.on ? " on" : "");
  $("recBtn").textContent = rec.on ? "Stop REC" : "Start REC";
  $("recBtn").disabled = !known;
  $("recBtn").title = known ? "" : "REC main program not loaded or too old";
  $("recMsg").textContent = rec.msg;
}
function setRec(on, secs) {
  var o = typeof on === "boolean" ? on : null;
  if (o !== rec.on) rec.msg = "";
  rec.on = o; rec.secs = o && isNum(secs) ? secs : null;
  refreshRec();
}
function pollOnce() {
  var rt = pvRt(), want = pv.on && !!rt;
  send({cmd: "poll", on: want, rt: rt || SCHEMA.test_rt, mode: pv.mode}, function (r) {
    if (!r) return;
    setRec(r.rec, r.rec_s);
    if (info.gopro) {   // gopro_hide_state (learning -> locked) and the real video size (appears after the first recording) move on their own
      var oo = r.out && isNum(r.out.w) ? r.out : undefined, ch = false;
      if (typeof r.hs === "number" && info.gopro.hs !== r.hs) { info.gopro.hs = r.hs; ch = true; }
      if (JSON.stringify(info.gopro.out) !== JSON.stringify(oo)) { info.gopro.out = oo; ch = true; }
      if (ch) { refresh("gp_status"); refreshNav(); }
    }
    if (r.open_seq !== undefined && r.open_seq !== lastOpenSeq) { lastOpenSeq = r.open_seq; send({cmd: "get"}, function (s) { if (s && s.ver) { applyState(s); refreshAll(); } }); }
    if (rt !== pvRt()) return;   // the page switched source while this poll was in flight
    if (want && r.pfn && r.shown !== false && !r.err) showFrame(r, rt);
    var o = overlay(r, rt), test = rt === SCHEMA.test_rt;
    if (page === "src" && (pv.probe || !test)) {
      var ns = !pv.probe && !!(o && o[0] === "No signal");
      if (nosig[sel] !== ns) { nosig[sel] = ns; refreshNav(); }
      $("pvE1").textContent = o ? o[0] : ""; $("pvE2").textContent = o ? o[1] : ""; $("pvE2").title = r.err || "";
      $("pvEmpty").hidden = !o;
      if (r.seq !== pv.lastSeq) { pv.lastSeq = r.seq; pv.tSeq = Date.now(); }
      var stale = !MOCK && !o && Date.now() - pv.tSeq > 1500;
      $("capNote").textContent = stale ? "Frozen" : ""; $("capNote").title = stale ? "The preview does not update while the game is paused" : "";
      if (SRC[sel].gp) $("gpNote").style.visibility = (o || stale) ? "visible" : "hidden";   // fallback explanation while there is no picture
    }
  });
}
function buildPreview() {
  $("pvOn").addEventListener("click", function () { pv.on = !pv.on; refreshPv(); });
  $("pvImg").addEventListener("error", function () { if (pv.mode === "file" && pv.seq >= 0 && ++pv.fail >= N_SAME && pv.auto) toData("auto: image failed to load"); });
  $("tstImg").addEventListener("error", function () { if (pv.mode === "file" && pv.seq >= 0 && ++pv.fail >= N_SAME && pv.auto) toData("auto: image failed to load"); });
  // file transport check at open: a few frames of the test render target (changes on every call) before the selected source is shown
  if (!MOCK && typeof fetch === "function") { pv.probe = true; setTimeout(endProbe, 6000); }
  refreshPv();
  setInterval(pollOnce, 250);
}

/* ---------- mock (browser preview only): synthetic pictures that follow the settings ---------- */
var mockSeq = 0, offCv = null;
var MOCK_FILE = {
  enabled: "1", fire_trigger: "1", hotkey: "1", preroll: "3", seconds: "10", size: "512", fps: "15", high_fps: "0", bitrate: "5000000", post_fx: "1", post_fx_level: "0.025", rt_gamma: "2.2",
  rec_source: "mfd8", rec_extra: "LMDI_Bake:LDDI,RMDI_Bake:RDDI,AMPCD_Bake:AMPCD,foo:BAR", rec_extra_fx: "0", release_seconds: "45", aircraft_only: "1",
  gopro_rec: "1", gopro_fps: "30", gopro_bitrate: "0", gopro_max_height: "0", gopro_hide: "1", gopro_cams: "3",
  hud_clone: "1", hud_clone_thick: "14", hud_clone_line_thick: "20", hud_clone_text_thick: "14", hud_clone_text_ab: "0", hud_fov: "17.4", hud_elev: "-3.9", hud_size_mul: "0.84", hud_asp: "1.37", hud_mask_mul: "3",
  inject: "1", inject_aircraft: "F18", vt_probe: "1", force_mode: "2", keep_rolling: "1", rt_fps: "30", render_outside: "1", rt_every_frame: "1", rt_every_frame_delay: "20", diag: "0", cam_preview: "0", hud_set_secs: "40"
};
var MOCK_LIVE = {}, MOCK_REC = {on: false, t0: 0};
function mockExt(i) { var o = poseOf(SCHEMA.presets[i]); if (qv("rec") !== "none") o.rec = 1; return o; }   // &rec=none: old hook without the recording switch
function mockState() {
  var b = !qp("nobridge");
  return {ver: 1, open_seq: 1, bridge: b, mod: b && !qp("nodll"), pfn: b && !qp("nodll"), ini_ok: true, ini_exists: true, ini_path: "C:\\Users\\you\\Saved Games\\DCS\\Scripts\\GunCam\\guncam.ini",
    file: MOCK_FILE, live: b ? MOCK_LIVE : {}, hotkey: "ctrl+shift+F7",
    cam: {set: b && qv("ext") !== "off", recset: b && qv("ext") !== "off" && qv("rec") !== "none", n: qv("cams") === "" ? 2 : +qv("cams"), ext: {EXT1: mockExt(0), EXT2: mockExt(1)}},
    gopro: {set: b && qv("gp") !== "off", n: qv("gps") === "" ? 3 : +qv("gps"), cells: qv("cells") === "" ? 3 : +qv("cells"), def: {"1": poseOf(SCHEMA.gopro.def[0]), "2": poseOf(SCHEMA.gopro.def[1]), "3": poseOf(SCHEMA.gopro.def[2])}, cur: {}, hset: qv("hs") !== "none", hs: qv("hs") === "" ? 3 : +qv("hs"), out: mockOut()}};
}
function mockOut() { var m = /[?&]out=(\d+)x(\d+)/.exec(location.search); return m ? {w: +m[1], h: +m[2]} : qp("out") === "none" ? undefined : {w: 1920, h: 1080}; }
function mockReply(c) {
  switch (c.cmd) {
    case "hello": case "get": return mockState();
    case "live": MOCK_LIVE[c.key] = c.value; console.log("[mock live]", c.key, c.value); return {ok: true, applied: !qp("nobridge")};
    case "save": Object.keys(c.changes).forEach(function (k) { MOCK_FILE[k] = c.changes[k]; }); return {ok: true, changed: true, written: Object.keys(c.changes), appended: [], bak: ""};
    case "poll": mockSeq++; var p = !qp("nobridge") && !qp("nodll");
      return {seq: mockSeq, rt: c.rt, open_seq: 1, shown: true, bridge: !qp("nobridge"), pfn: p, hs: qv("hs") === "" ? 3 : qv("hs") === "none" ? undefined : +qv("hs"), out: mockOut(), err: p && c.rt === "mfd0" ? "render target mfd0 not available" : undefined,
        rec: qv("manrec") === "none" ? undefined : MOCK_REC.on, rec_s: MOCK_REC.on ? (Date.now() - MOCK_REC.t0) / 1000 : undefined};
    case "rec":
      if (qv("manrec") === "none") return {ok: false, reason: "unwired"};
      if (c.on && qv("manrec") === "aircraft") return {ok: false, rec: MOCK_REC.on, reason: "aircraft"};
      MOCK_REC.on = !!c.on; MOCK_REC.t0 = Date.now(); return {ok: true, rec: MOCK_REC.on, secs: MOCK_REC.on ? 0 : undefined};
    case "setCamRec": console.log("[mock setCamRec]", JSON.stringify(c)); return {ok: true, applied: true};
    case "setCam": console.log("[mock setCam]", JSON.stringify(c)); return {ok: true, applied: true};
    case "setGoPro": console.log("[mock setGoPro]", JSON.stringify(c)); return {ok: true, applied: true};
    default: return {ok: true};
  }
}
function mockTest(seq) {
  var c = document.createElement("canvas"); c.width = c.height = 128;
  var g = c.getContext("2d");
  for (var i = 0; i < 8; i++) { var v = ((i * 32 + seq * 8) % 256); g.fillStyle = "rgb(" + v + "," + v + "," + v + ")"; g.fillRect(i * 16, 0, 16, 128); }
  g.fillStyle = "#000"; g.fillRect(0, 100, 128, 28); g.fillStyle = "#fff"; g.font = "14px Consolas, monospace"; g.fillText("test #" + seq, 8, 119);
  return c.toDataURL("image/png");
}
function basis(yaw, pitch, roll) {
  var y = yaw * D2R, p = pitch * D2R, r = roll * D2R;
  var f = [Math.cos(p) * Math.cos(y), Math.sin(p), Math.cos(p) * Math.sin(y)], rr = [-Math.sin(y), 0, Math.cos(y)];
  var u = [rr[1] * f[2] - rr[2] * f[1], rr[2] * f[0] - rr[0] * f[2], rr[0] * f[1] - rr[1] * f[0]];
  var cr = Math.cos(r), sr = Math.sin(r);
  return {f: f, r: [rr[0] * cr - u[0] * sr, rr[1] * cr - u[1] * sr, rr[2] * cr - u[2] * sr], u: [u[0] * cr + rr[0] * sr, u[1] * cr + rr[1] * sr, u[2] * cr + rr[2] * sr]};
}
var ALT = 1500;
function mockScene(c, W, cam, seq) {   // ground checkerboard + sky, ray cast at low resolution, scaled up
  var N = 144, B = basis(cam.yaw, cam.pitch, cam.roll), t = Math.tan(cam.fov / 2 * D2R), drift = seq * 30;
  if (!offCv) { offCv = document.createElement("canvas"); offCv.width = offCv.height = N; }
  var g = offCv.getContext("2d"), img = g.createImageData(N, N), d = img.data, i, j;
  for (j = 0; j < N; j++) {
    var sv = (1 - 2 * (j + 0.5) / N) * t;
    for (i = 0; i < N; i++) {
      var su = (2 * (i + 0.5) / N - 1) * t;
      var dx = B.f[0] + B.r[0] * su + B.u[0] * sv, dy = B.f[1] + B.r[1] * su + B.u[1] * sv, dz = B.f[2] + B.r[2] * su + B.u[2] * sv, v;
      var len = Math.sqrt(dx * dx + dy * dy + dz * dz);
      if (dy >= 0) v = 150 - 60 * Math.min(1, dy / len * 2.5);
      else {
        var s = (-ALT - cam.y) / dy, px = cam.x + dx * s + drift, pz = cam.z + dz * s;
        v = ((Math.floor(px / 300) + Math.floor(pz / 300)) & 1) ? 74 : 60;
        if ((((pz + 700) % 1800) + 1800) % 1800 < 25) v = 110;
        var k = Math.min(1, s * len / 30000); v = v * (1 - k) + 140 * k;
      }
      var o = (j * N + i) * 4; d[o] = v; d[o + 1] = v; d[o + 2] = v + 3; d[o + 3] = 255;
    }
  }
  g.putImageData(img, 0, 0);
  c.imageSmoothingEnabled = true; c.drawImage(offCv, 0, 0, W, W);
  return {B: B, k: (W / 2) / t};
}
var WIRE = (function () {   // the aircraft as line segments in body axes (x forward, y up, z right)
  var s = [], i;
  function poly(list, f, closed) { for (i = 0; i < list.length - (closed ? 0 : 1); i++) s.push([f(list[i]), f(list[(i + 1) % list.length])]); }
  poly(PLAN, function (p) { return [p[0], 0.2, p[1]]; }, true);
  poly(PROFILE, function (p) { return [p[0], p[1], 0]; }, true);
  var fin = [[-4.2, 0.95], [-6.4, 3.3], [-7.7, 3.3], [-7.6, 1.0]];
  [-1.2, 1.2].forEach(function (z) { poly(fin, function (p) { return [p[0], p[1], z]; }, false); });
  [-3.3, 3.3].forEach(function (z) { s.push([[1.8, -0.7, z], [-1.8, -0.7, z]]); s.push([[0.4, 0.1, z], [0.4, -0.6, z]]); s.push([[-1.6, -0.5, z], [-1.6, -0.9, z]]); });
  s.push([[2.6, -1.0, 0], [-2.6, -1.0, 0]]); s.push([[0.6, -0.55, 0], [0.6, -0.95, 0]]);
  return s;
}());
function mockWire(c, W, cam, P) {
  var B = P.B, k = P.k, near = 0.15;
  function cs(p) { var dx = p[0] - cam.x, dy = p[1] - cam.y, dz = p[2] - cam.z; return [dx * B.r[0] + dy * B.r[1] + dz * B.r[2], dx * B.u[0] + dy * B.u[1] + dz * B.u[2], dx * B.f[0] + dy * B.f[1] + dz * B.f[2]]; }
  function cut(a, b) { var t = (near - a[2]) / (b[2] - a[2]); return [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, near]; }
  c.strokeStyle = "rgba(235,236,232,0.9)"; c.lineWidth = Math.max(1, W / 360); c.beginPath();
  WIRE.forEach(function (sg) {
    var a = cs(sg[0]), b = cs(sg[1]);
    if (a[2] < near && b[2] < near) return;
    if (a[2] < near) a = cut(a, b); else if (b[2] < near) b = cut(b, a);
    c.moveTo(W / 2 + a[0] / a[2] * k, W / 2 - a[1] / a[2] * k); c.lineTo(W / 2 + b[0] / b[2] * k, W / 2 - b[1] / b[2] * k);
  });
  c.stroke();
  c.strokeStyle = "rgba(235,236,232,0.5)"; c.lineWidth = 1; c.beginPath();
  c.moveTo(W / 2 - 8, W / 2); c.lineTo(W / 2 + 8, W / 2); c.moveTo(W / 2, W / 2 - 8); c.lineTo(W / 2, W / 2 + 8); c.stroke();
}
function mockHud(c, W, seq) {   // HUD camera, drawn from the SAVED values (in game these settings apply at the next mission start)
  var cam = {x: 6.6, y: 0.9, z: 0, yaw: 0, pitch: base.hud_elev, roll: 0, fov: base.hud_fov};
  mockScene(c, W, cam, seq);
  var s = W * 0.42 * base.hud_size_mul, cx = W / 2, cy = W / 2 - base.hud_shift_y * W / 2, lw = Math.max(1, base.hud_clone_thick / 9 * W / 480);
  c.strokeStyle = c.fillStyle = "rgba(232,238,226,0.95)"; c.lineWidth = lw;
  c.font = (base.hud_clone_text_thick >= 8 ? "bold " : "") + Math.round(W / 26) + "px Consolas, monospace"; c.textAlign = "center";
  c.beginPath();
  [-2, -1, 1, 2].forEach(function (n) { var y = cy - n * 0.3 * s; c.moveTo(cx - 0.55 * s, y); c.lineTo(cx - 0.18 * s, y); c.moveTo(cx + 0.18 * s, y); c.lineTo(cx + 0.55 * s, y); });
  var vy = cy + 0.08 * s; c.moveTo(cx + 0.045 * s, vy); c.arc(cx, vy, 0.045 * s, 0, Math.PI * 2);
  c.moveTo(cx - 0.13 * s, vy); c.lineTo(cx - 0.045 * s, vy); c.moveTo(cx + 0.045 * s, vy); c.lineTo(cx + 0.13 * s, vy); c.moveTo(cx, vy - 0.045 * s); c.lineTo(cx, vy - 0.1 * s);
  var ty = cy - 0.85 * s, hd = (seq * 0.4) % 10;
  c.moveTo(cx - 0.4 * s, ty); c.lineTo(cx + 0.4 * s, ty);
  for (var i = -4; i <= 4; i++) { var x = cx + (i - hd / 10) * 0.1 * s; if (x > cx - 0.4 * s && x < cx + 0.4 * s) { c.moveTo(x, ty); c.lineTo(x, ty - 0.03 * s); } }
  c.rect(cx - 0.82 * s, cy - 0.5 * s, 0.24 * s, 0.09 * s); c.rect(cx + 0.58 * s, cy - 0.5 * s, 0.26 * s, 0.09 * s);
  c.stroke();
  c.fillText("350", cx - 0.7 * s, cy - 0.425 * s); c.fillText("12000", cx + 0.71 * s, cy - 0.425 * s);
  c.fillText(String(270 + Math.floor(seq * 0.04) % 10).slice(0, 3), cx, ty - 0.06 * s);
  c.textAlign = "start";
}
function mockDisplay(c, W, kind, seq) {
  c.fillStyle = "#0b0c0c"; c.fillRect(0, 0, W, W);
  c.strokeStyle = c.fillStyle = "#cfd3c9"; c.lineWidth = Math.max(1, W / 300);
  c.font = Math.round(W / 24) + "px Consolas, monospace"; c.textAlign = "center";
  c.beginPath();
  for (var i = 0; i < 5; i++) { var t = W * (0.2 + i * 0.15); c.moveTo(t, 0); c.lineTo(t, W * 0.03); c.moveTo(t, W); c.lineTo(t, W * 0.97); c.moveTo(0, t); c.lineTo(W * 0.03, t); c.moveTo(W, t); c.lineTo(W * 0.97, t); }
  c.stroke();
  var lab = {ldi: ["STORES", "SMS", "FCS", "BIT", "ADI"], rdi: ["FCS", "ENG", "FUEL", "HSI", "CHKLST"], ampcd: ["HSI", "TAC", "DATA", "SA", "MENU"]}[kind];
  lab.forEach(function (s, i) { c.fillText(s, W * (0.2 + i * 0.15), W * 0.08); });
  c.beginPath();
  if (kind === "ampcd") {
    var r = W * 0.3, a0 = -seq * 0.02;
    c.arc(W / 2, W * 0.55, r, 0, Math.PI * 2);
    for (var d = 0; d < 36; d++) { var a = a0 + d * Math.PI / 18, q = d % 3 ? 0.95 : 0.9; c.moveTo(W / 2 + Math.sin(a) * r, W * 0.55 - Math.cos(a) * r); c.lineTo(W / 2 + Math.sin(a) * r * q, W * 0.55 - Math.cos(a) * r * q); }
    c.moveTo(W / 2, W * 0.5); c.lineTo(W / 2, W * 0.6); c.moveTo(W * 0.46, W * 0.55); c.lineTo(W * 0.54, W * 0.55);
    c.stroke();
    ["N", "E", "S", "W"].forEach(function (s, n) { var a = a0 + n * Math.PI / 2; c.fillText(s, W / 2 + Math.sin(a) * r * 0.8, W * 0.55 - Math.cos(a) * r * 0.8 + W / 70); });
  } else if (kind === "ldi") {
    c.moveTo(W * 0.5, W * 0.25); c.lineTo(W * 0.5, W * 0.75); c.moveTo(W * 0.2, W * 0.5); c.lineTo(W * 0.8, W * 0.5); c.moveTo(W * 0.38, W * 0.68); c.lineTo(W * 0.62, W * 0.68);
    [0.24, 0.36, 0.5, 0.64, 0.76].forEach(function (x) { c.rect(W * x - W * 0.035, W * 0.53, W * 0.07, W * 0.05); });
    c.stroke();
    c.fillText("STA 2   STA 8", W / 2, W * 0.86);
  } else {
    for (var y = 0; y < 3; y++) for (var x = 0; x < 3; x++) c.rect(W * (0.18 + x * 0.22), W * (0.25 + y * 0.18), W * 0.18, W * 0.12);
    c.stroke();
    c.fillText("FCS  " + (seq % 2 ? "OK" : "  "), W / 2, W * 0.86);
  }
  c.textAlign = "start";
}
function mockGoPro(c, W, H, n) {   // a plain 16:9 stand-in that follows yaw / pitch / roll / fov (the real picture is cropped out of the screen)
  var p = gps[n], k = W / p.fov, hy = H / 2 + p.pitch * k, a;
  c.save(); c.translate(W / 2, H / 2); c.rotate(-p.roll * D2R); c.translate(-W / 2, -H / 2);
  c.fillStyle = "#64676a"; c.fillRect(-W, -H, 3 * W, hy + H);
  c.fillStyle = "#37393b"; c.fillRect(-W, hy, 3 * W, 3 * H);
  c.strokeStyle = "rgba(235,236,232,0.3)"; c.lineWidth = 1; c.beginPath();
  for (a = -360; a <= 360; a += 30) { var x = W / 2 + (a - p.yaw) * k; c.moveTo(x, hy); c.lineTo(x, hy + H); }
  c.moveTo(-W, hy); c.lineTo(2 * W, hy); c.stroke();
  c.restore();
  c.fillStyle = "rgba(235,236,232,0.6)"; c.font = "12px Consolas, monospace"; c.fillText("GoPro " + n + " (mock)", 8, 18);
}
function renderMock() {
  if (!MOCK || page !== "src") return;
  var s = SRC[sel], cv = $("pvCv"), W = cv.width, c = cv.getContext("2d");
  if (s.gp) { if (W && gpWired(s.gp)) mockGoPro(c, W, cv.height, s.gp); return; }
  if (!W ||(s.cam && !camWired(s.cam))) return;
  if (s.id === "tgp" && !qp("nobridge") && !qp("nodll")) { c.fillStyle = "#050505"; c.fillRect(0, 0, W, W); return; }
  if (qp("nobridge") || qp("nodll")) { c.fillStyle = "#050505"; c.fillRect(0, 0, W, W); return; }
  if (s.id === "hud") mockHud(c, W, mockSeq);
  else if (s.cam) { var cam = cams[s.cam], P = mockScene(c, W, cam, mockSeq); mockWire(c, W, cam, P); }
  else mockDisplay(c, W, s.id, mockSeq);
}

/* ---------- start ---------- */
if (MOCK) document.body.classList.add("mock");
initDefaults();
buildNav();
buildSides();
buildGp();
buildRec();
buildGopro();
buildAdv();
buildAim();
buildPreview();
refreshRec();
$("save").addEventListener("click", doSave);
$("revert").addEventListener("click", doRevert);
function recClick() {   // intent, not a toggle (on = !state shown): a double click sends the same request twice
  if (rec.on === null) return;
  rec.msg = "";
  send({cmd: "rec", on: !rec.on}, function (r) {
    if (!r) return;
    rec.msg = r.ok ? "" : (REC_WHY[r.reason] || String(r.reason || "Failed"));
    if (typeof r.rec === "boolean") setRec(r.rec, r.secs); else refreshRec();
  });
}
$("recBtn").addEventListener("click", recClick);
$("close").addEventListener("click", function () { send({cmd: "close"}); });
document.addEventListener("keydown", function (e) {
  if (e.key !== "Escape") return;
  if (dd.open) { ddClose(); return; }
  var a = document.activeElement;
  if (a && a.tagName === "INPUT" && a.type === "text") return;
  send({cmd: "close"});
});
window.addEventListener("resize", function () { fit(); drawTL(); });
showPage(page);
send({cmd: "hello", w: innerWidth, h: innerHeight, dpr: window.devicePixelRatio || 1, first: true}, function (s) {
  if (s && s.ver) { lastOpenSeq = s.open_seq; applyState(s); refreshAll(); }
});
if (typeof window.GC_SELFTEST === "function") window.GC_SELFTEST({setPose: setPose, setGp: setGp, doSave: doSave, doRevert: doRevert, footer: function () { return [$("save").disabled, $("revert").disabled, $("sum").textContent]; }, cams: function () { return cams; }, gps: function () { return gps; }, gpDef: function () { return gpDef; }, gpReset: gpReset, camCommit: camCommit, lamp: function (id) { return [recOn(SRC[id]), camRecEditable(SRC[id])]; }, click: function (id) { toggleRec(SRC[id]); }, setVal: setVal, gpStatus: gpStatus, cellsN: cellsN, camsShown: gpCamsShown, camsNote: gpCamsNote, keyMax: function (k) { return KEYS[k].max; }, fixKey: function (k, v) { return fix(KEYS[k], v); }, gpNav: gpNavText, gpSize: gpSize, vals: function () { return vals; }, rec: function () { return [$("recSt").textContent, $("recBtn").textContent, $("recBtn").disabled, $("recMsg").textContent, $("recSt").className]; }, recPoll: function (on, secs) { setRec(on, secs); }, recClick: recClick});   // optional test hook (does nothing when window.GC_SELFTEST is not defined)
// the hook answers hello again when the window is re-opened (open_seq changes, see pollOnce): no extra timer needed
})();
