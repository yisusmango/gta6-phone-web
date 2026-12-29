--!strict
-- Phone & TV Web 3D: Real YouTube, Twitch & TikTok on GTA VI's 3D Phone Glass & In-Game TVs (VISE v0.9.5+)
-- Bilingual (English / Español) with live language toggle & volume controls.
-- Registers native YouTube, TikTok & Twitch icons on the GTA VI phone home screen,
-- manages 3 separate In-Game TV channels (CH 01 YouTube, CH 02 Twitch, CH 03 TikTok) via
-- GTA VI's per-entity render target API, and communicates with plugins/phone_web.asi.

local ok_mb, MenuBridge = pcall(require, "menu_bridge")
local ok_ui, UI: any = pcall(require, "ui_kit")

local ICON_YT = "phone_web/youtube.png"
local ICON_TT = "phone_web/tiktok.png"
local ICON_TW = "phone_web/twitch.png"

-- GTA VI 1.0.2.1 In-Game TV constants (verified from ViceTV / GTA VI 1.0.2.1)
local TV_MODEL_HASH = "0xD7D2BDD6378113FE" -- vise-validate: model-hash (known-good GTA VI TV prop)
local TV_RT_W: number = 1280
local TV_RT_H: number = 722 -- Unique sentinel height (avoids collision with ViceTV's 1280x1082)
local TV_RT_FMT: number = 28 -- DXGI_FORMAT_R8G8B8A8_UNORM
local TV_BINK_WAKE_PRIMARY: number = 0x7C212375
local TV_BINK_WAKE_FALLBACK: number = 0x0233319E
local TV_SEARCH_RADIUS: number = 14.0
local TV_MAX_LEAVE_DIST: number = 22.0
local TV_LT_FOCUS_RADIUS: number = 4.5
local VOLUME_STEP: number = 5
local VOL_HOLD_DELAY: number = 0.35
local VOL_HOLD_REPEAT: number = 0.14

-- Persistent settings via vise.storage
local function load_str(key: string, fallback: string): string
	if vise.storage ~= nil and type(vise.storage.get) == "function" then
		local ok, v = pcall(vise.storage.get, key)
		if ok and type(v) == "string" and #v > 0 then
			return v
		end
	end
	return fallback
end

local function load_num(key: string, fallback: number): number
	local s = load_str(key, "")
	local n = tonumber(s)
	return if n ~= nil then n else fallback
end

local function load_bool(key: string, fallback: boolean): boolean
	local s = load_str(key, "")
	if s == "1" or s == "true" then
		return true
	elseif s == "0" or s == "false" then
		return false
	end
	return fallback
end

local function save_val(key: string, val: any)
	if vise.storage ~= nil and type(vise.storage.set) == "function" then
		pcall(vise.storage.set, key, tostring(val))
	end
end

local lang: string = load_str("phoneweb_lang", "en")
if lang ~= "en" and lang ~= "es" then
	lang = "en"
end

local autopause: boolean = load_bool("phoneweb_autopause", true)
local tv_autofullscreen: boolean = load_bool("phoneweb_tv_autofullscreen", false)
local volume_pct: number = math.clamp(math.floor(load_num("phoneweb_volume", 80) + 0.5), 0, 100)
local is_muted: boolean = load_bool("phoneweb_muted", false)
if volume_pct == 0 then
	is_muted = true
end

-- Native GTA VI 1.0.2.1 PAD control hashes (all 3 action families from VISE ui_kit_game.luau)
-- Required so PlayStation DualSense controllers work alongside Xbox XInput controllers!
local PAD_HASHES: { [string]: { number } } = {
	DPAD_UP = { 0x911CB09E, 0x0DC15ADD, 0x6319DB71 },
	DPAD_DOWN = { 0x4403F97F, 0xB1DA5574, 0x05CA7C52 },
	DPAD_LEFT = { 0xAD7FCC5B, 0x1AF81D9E, 0xA65EBAB4 },
	DPAD_RIGHT = { 0x65F9EC5B, 0x82A9B758, 0xDEB34313 },
	A = { 0x43DBF61F, 0x37933367, 0xC7B5340A, 0x5181713D },
	B = { 0x308588E6, 0x22A3B800, 0x156F7119, 0x3B24C470 },
	X = { 0xFBD7B3E6, 0xA4DB0458, 0x6DB8C62F, 0xE3BF959B },
	Y = { 0xD596CFB0, 0x771D6E13, 0x7C0162C0, 0xD51B784F },
	LB = { 0xCBD5B26E, 0xE624C062, 0xE885EF16 },
	RB = { 0x110AD1D2, 0x91E9231C, 0x17BEC168 },
	LT = { 0xF84FA74F, 0xF8982F00 },
}
local RIGHT_AXIS_X: { number } = { 0xA987235F, 0xEB5E700B, 0x3D23549A, 0x4685AA33 }
local RIGHT_AXIS_Y: { number } = { 0xD2047988, 0xDDB2D4B4, 0xEB4130DF, 0x60C65EB4 }
local pad_prev: { [string]: boolean } = {}

-- Active-app conflicting controls disabled via PAD::DISABLE_CONTROL_ACTION (keeps R3 free!)
local APP_BLOCK_COMMON_HASHES: { number } = {
	0xA987235F, 0xD2047988, -- right stick look
	0xAD7FCC5B, 0x1AF81D9E, 0xA65EBAB4, -- D-Pad Left (volume conflict)
	0x65F9EC5B, 0x82A9B758, 0xDEB34313, -- D-Pad Right (volume conflict)
	0x911CB09E, 0x0DC15ADD, 0x6319DB71, -- D-Pad Up
	0x4403F97F, 0xB1DA5574, 0x05CA7C52, -- D-Pad Down
	0x43DBF61F, 0x37933367, 0xC7B5340A, 0x5181713D, -- A / Cross
	0xFBD7B3E6, 0xA4DB0458, 0x6DB8C62F, 0xE3BF959B, -- X / Square
	0xD596CFB0, 0x771D6E13, 0x7C0162C0, 0xD51B784F, -- Y / Triangle
}
local APP_BLOCK_B_HASHES: { number } = {
	0x308588E6, 0x22A3B800, 0x156F7119, 0x3B24C470, -- B / Circle
}
local APP_BLOCK_TV_RB_HASHES: { number } = {
	0xDE794E3E, -- cover (RB / R1 on foot)
	0x65D24C98, -- handbrake (RB / R1 in vehicle)
	0x110AD1D2, 0x91E9231C, 0x17BEC168, -- tab right (RB / R1)
}

-- Gameplay & UI control hashes disabled every tick while Typing Mode (T) is active
-- (GTA VI 1.0.2.1 does not expose PAD::DISABLE_ALL_CONTROL_ACTIONS; PAD::DISABLE_CONTROL_ACTION
--  on these verified action hashes blocks Backspace/Cancel, WASD, Space, E, F, Q, R, phone close, etc.)
local TYPING_BLOCK_HASHES: { number } = {
	0x4CF871D0, -- phone
	0x0F39B3D4, -- radar mode
	0x972F8D1E, -- character wheel
	0xE8342FF2, -- multiplayer info
	0x580C4473, -- HUD special
	0xF1301666, -- vehicle headlight
	0xAC4BD4F1, -- wheel menu
	0xD9D0E1C0, -- jump (Space)
	0x8FFC75D6, -- sprint (Shift)
	0xCEFD9220, -- enter vehicle (F)
	0x07CE1E61, -- attack
	0xF84FA74F, -- aim
	0xB2F377E8, -- melee
	0xE30CD707, -- reload (R)
	0xDE794E3E, -- cover (Q)
	0xDB096B85, -- duck (C)
	0x06052D11, -- dive
	0x7DCA9C75, -- talk
	0xB73BCA77, -- context (E)
	0xF19BE385, -- context secondary
	0x9469BE68, -- draw weapon
	0xCEE12B50, -- special ability
	0xD0842EDF, -- next weapon
	0xF78D7337, -- previous weapon
	0x7F8D09B8, -- next camera (V)
	0x9959A6F0, -- look behind
	0xF8982F00, -- lock-on
	0xF63A17F9, 0x26A18F47, 0x09A92B8B, -- lock-on options
	0xF6BB7378, 0x424BD2D2, -- interact (E)
	0xFEFAB9B4, -- vehicle exit (F)
	0x63A0D258, -- horn (E)
	0x65D24C98, -- handbrake (Space)
	0x22E0F7E7, 0x9785CE13, -- radio
	0x889A626F, -- vehicle weapon
	0x4D8FB4C1, 0xFDA83190, -- move (WASD)
	-- Frontend / menu / phone navigation & cancel (Backspace / Circle / B / Enter / Arrows)
	0x308588E6, 0x22A3B800, 0x156F7119, -- back / cancel (Backspace)
	0x43DBF61F, 0x37933367, 0xC7B5340A, -- accept (Enter)
	0x911CB09E, 0x0DC15ADD, 0x6319DB71, -- up
	0x4403F97F, 0xB1DA5574, 0x05CA7C52, -- down
	0xAD7FCC5B, 0x1AF81D9E, 0xA65EBAB4, -- left
	0x65F9EC5B, 0x82A9B758, 0xDEB34313, -- right
	0xFBD7B3E6, 0xA4DB0458, 0x6DB8C62F, -- alt
	0xD596CFB0, 0x771D6E13, 0x7C0162C0, -- extra
	0xCBD5B26E, 0xE624C062, 0xE885EF16, -- tab left
	0x110AD1D2, 0x91E9231C, 0x17BEC168, -- tab right
}

local function disable_game_controls_for_typing()
	if vise.native == nil or not vise.native.available() then
		return
	end
	for _, h in ipairs(TYPING_BLOCK_HASHES) do
		pcall(vise.native.call, "PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, h, true)
	end
end

local function disable_app_controls(block_b: boolean, block_tv_rb: boolean?)
	if vise.native == nil or not vise.native.available() then
		return
	end
	for _, h in ipairs(APP_BLOCK_COMMON_HASHES) do
		pcall(vise.native.call, "PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, h, true)
	end
	if block_b then
		for _, h in ipairs(APP_BLOCK_B_HASHES) do
			pcall(vise.native.call, "PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, h, true)
		end
	end
	if block_tv_rb == true then
		for _, h in ipairs(APP_BLOCK_TV_RB_HASHES) do
			pcall(vise.native.call, "PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, h, true)
		end
	end
end

local function disable_b_controls()
	if vise.native == nil or not vise.native.available() then
		return
	end
	for _, h in ipairs(APP_BLOCK_B_HASHES) do
		pcall(vise.native.call, "PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, h, true)
	end
end

local phone_cursor_x: number = 0.5
local phone_cursor_y: number = 0.5
local phone_cursor_sent_x: number = 0.5
local phone_cursor_sent_y: number = 0.5

local tv_cursor_x: number = 0.5
local tv_cursor_y: number = 0.5
local tv_cursor_sent_x: number = 0.5
local tv_cursor_sent_y: number = 0.5

local function read_right_stick(): (number, number)
	local rx, ry = 0.0, 0.0
	local inp = (vise :: any).input
	if type(inp) == "table" and type(inp.pad_axis) == "function" then
		local okx, vx = pcall(inp.pad_axis, "RX")
		local oky, vy = pcall(inp.pad_axis, "RY")
		if okx and type(vx) == "number" and math.abs(vx) > 0.12 then
			rx = vx
		end
		if oky and type(vy) == "number" and math.abs(vy) > 0.12 then
			ry = -vy -- pad_axis RY has up=+1; screen Y has down=+1
		end
	end
	if math.abs(rx) < 0.01 and math.abs(ry) < 0.01 and vise.native ~= nil and vise.native.available() then
		for _, h in ipairs(RIGHT_AXIS_X) do
			local ok, v = pcall(vise.native.call, "PAD::GET_CONTROL_NORMAL", "i32,u32->f32", 0, h)
			if ok and type(v) == "number" and math.abs(v) > 0.14 then
				rx = math.clamp(v, -1.0, 1.0)
				break
			end
		end
		for _, h in ipairs(RIGHT_AXIS_Y) do
			local ok, v = pcall(vise.native.call, "PAD::GET_CONTROL_NORMAL", "i32,u32->f32", 0, h)
			if ok and type(v) == "number" and math.abs(v) > 0.14 then
				ry = math.clamp(v, -1.0, 1.0)
				break
			end
		end
	end
	return rx, ry
end

local function pad_button_down(name: string): boolean
	local inp = (vise :: any).input
	if type(inp) == "table" and type(inp.pad_is_down) == "function" then
		local ok, down = pcall(inp.pad_is_down, name)
		if ok and down == true then
			return true
		end
	end
	if name == "LT" and type(inp) == "table" and type(inp.pad_axis) == "function" then
		local ok, v = pcall(inp.pad_axis, "LT")
		if ok and type(v) == "number" and v > 0.35 then
			return true
		end
	end
	local hashes = PAD_HASHES[name]
	if hashes ~= nil and vise.native ~= nil and vise.native.available() then
		for _, h in ipairs(hashes) do
			local ok, down = pcall(vise.native.call, "PAD::IS_CONTROL_PRESSED", "i32,u32->b", 0, h)
			if ok and down == true then
				return true
			end
		end
	end
	return false
end

local function pad_button_just_pressed(name: string): boolean
	local now = pad_button_down(name)
	local was = pad_prev[name] == true
	pad_prev[name] = now
	return now and not was
end

local function seed_pad_prev()
	for btn, _ in pairs(PAD_HASHES) do
		pad_prev[btn] = pad_button_down(btn)
	end
end

local STRINGS: { [string]: { [string]: string } } = {
	en = {
		menu_title = "Phone & TV 3D: YouTube, Twitch & TikTok",
		menu_desc = "Real YouTube, Twitch & TikTok on GTA VI's 3D Phone & In-Game TVs. Right Stick: Pointer, X/A: Click, T: Type.",
		open_yt = "Phone: Open YouTube (F10)",
		open_yt_desc = "Displays real YouTube directly on the 3D phone glass.",
		open_tt = "Phone: Open TikTok (F11)",
		open_tt_desc = "Displays real TikTok directly on the 3D phone glass.",
		open_tw = "Phone: Open Twitch (F12)",
		open_tw_desc = "Displays real Twitch directly on the 3D phone glass.",
		close_web = "Phone: Close App (Esc / Circle / B)",
		close_web_desc = "Returns the 3D phone screen to normal and pauses video.",
		tv_ch1 = "TV CH 01: YouTube",
		tv_ch1_desc = "Tune the nearest in-game TV to YouTube (16:9 widescreen).",
		tv_ch2 = "TV CH 02: Twitch",
		tv_ch2_desc = "Tune the nearest in-game TV to Twitch (16:9 widescreen).",
		tv_ch3 = "TV CH 03: TikTok",
		tv_ch3_desc = "Tune the nearest in-game TV to TikTok (16:9 widescreen).",
		tv_next = "TV: Next Channel (F7 / RB)",
		tv_next_desc = "Cycle TV channels: YouTube -> Twitch -> TikTok (RB/R1 while TV is on, or F7).",
		tv_off = "TV: Turn Off (F8)",
		tv_off_desc = "Restores the in-game TV and pauses TV media.",
		tv_spawn = "TV: Spawn Smart TV In Front",
		tv_spawn_desc = "Spawns a working GTA VI TV prop right in front of you and binds it.",
		tv_yt_fs = "YouTube TV Fullscreen (F / X)",
		tv_yt_fs_desc = "Toggles in-TV fullscreen for the YouTube TV channel (fills the in-game TV screen only).",
		tv_yt_autofs = "Auto-Fullscreen YouTube TV",
		tv_yt_autofs_desc = "Automatically expands YouTube videos to fill the in-game TV screen when watching.",
		app_home = "App Home (Reset Page)",
		app_home_desc = "Jumps the active Phone or TV app straight back to its home page (YouTube / TikTok / Twitch).",
		login_yt = "Login: YouTube (Windows Window)",
		login_yt_desc = "Opens a normal Windows browser window to sign into YouTube (shared cookies with Phone & TV).",
		login_tt = "Login: TikTok (Windows Window)",
		login_tt_desc = "Opens a normal Windows browser window to sign into TikTok (shared cookies with Phone & TV).",
		login_tw = "Login: Twitch (Windows Window)",
		login_tw_desc = "Opens a normal Windows browser window to sign into Twitch (shared cookies with Phone & TV).",
		autopause = "Auto-Pause on Close / Leave",
		autopause_desc = "Automatically pauses Phone/TV audio when closing or walking away.",
		vol_up = "Volume +5%% (Current: %d%%%s)",
		vol_down = "Volume -5%% (Current: %d%%%s)",
		vol_mute = "Mute / Unmute Audio (Square / X)",
		vol_desc = "Adjust Phone & TV WebView2 volume in 5%% steps (also hold D-Pad Left/Right or PageUp/PageDown).",
		muted_tag = " - MUTED",
		lang_label = "Language: English (Switch to Español)",
		lang_desc = "Switch menu language live between English and Spanish.",
		hud_select = "SELECT",
		hud_click = "CLICK",
		hud_play_pause = "PLAY / PAUSE",
		hud_fullscreen = "FULLSCREEN",
		hud_back = "BACK",
		hud_tv_leave = "LEAVE ON / HOLD OFF",
		hud_tv_control = "CONTROL TV",
		hud_close = "CLOSE",
		hud_volume = "VOLUME",
		hud_next_ch = "NEXT CHANNEL",
		hud_apps = "APPS",
		hud_exit_typing = "EXIT TYPING",
	},
	es = {
		menu_title = "Celular y TV 3D: YouTube, Twitch y TikTok",
		menu_desc = "YouTube, Twitch y TikTok reales en el celular 3D y TVs del juego. Stick Der: Puntero, X/A: Clic, T: Escribir.",
		open_yt = "Celular: Abrir YouTube (F10)",
		open_yt_desc = "Muestra YouTube real directo en la pantalla 3D del teléfono.",
		open_tt = "Celular: Abrir TikTok (F11)",
		open_tt_desc = "Muestra TikTok real directo en la pantalla 3D del teléfono.",
		open_tw = "Celular: Abrir Twitch (F12)",
		open_tw_desc = "Muestra Twitch real directo en la pantalla 3D del teléfono.",
		close_web = "Celular: Cerrar App (Esc / Círculo / B)",
		close_web_desc = "Devuelve el celular 3D a la normalidad y pausa el video.",
		tv_ch1 = "TV Canal 01: YouTube",
		tv_ch1_desc = "Sintoniza la TV más cercana en YouTube (16:9 pantalla completa).",
		tv_ch2 = "TV Canal 02: Twitch",
		tv_ch2_desc = "Sintoniza la TV más cercana en Twitch (16:9 pantalla completa).",
		tv_ch3 = "TV Canal 03: TikTok",
		tv_ch3_desc = "Sintoniza la TV más cercana en TikTok (16:9 pantalla completa).",
		tv_next = "TV: Siguiente Canal (F7 / RB)",
		tv_next_desc = "Cambia de canal: YouTube -> Twitch -> TikTok (RB/R1 con la TV activa, o F7).",
		tv_off = "TV: Apagar (F8)",
		tv_off_desc = "Restaura la TV del juego y pausa el contenido.",
		tv_spawn = "TV: Generar Smart TV Frente a Ti",
		tv_spawn_desc = "Coloca una TV funcional de GTA VI frente a ti y la vincula.",
		tv_yt_fs = "Pantalla Completa YouTube TV (F / X)",
		tv_yt_fs_desc = "Activa o desactiva pantalla completa en el canal YouTube de la TV (solo dentro de la TV del juego).",
		tv_yt_autofs = "Auto-Pantalla Completa YouTube TV",
		tv_yt_autofs_desc = "Expande automáticamente los videos de YouTube para llenar la TV del juego al reproducir.",
		app_home = "Volver al Inicio de la App",
		app_home_desc = "Regresa la app activa del Celular o TV directo a su página principal (YouTube / TikTok / Twitch).",
		login_yt = "Iniciar Sesión: YouTube (Ventana Windows)",
		login_yt_desc = "Abre una ventana normal de Windows para iniciar sesión en YouTube (cookies compartidas con Celular y TV).",
		login_tt = "Iniciar Sesión: TikTok (Ventana Windows)",
		login_tt_desc = "Abre una ventana normal de Windows para iniciar sesión en TikTok (cookies compartidas con Celular y TV).",
		login_tw = "Iniciar Sesión: Twitch (Ventana Windows)",
		login_tw_desc = "Abre una ventana normal de Windows para iniciar sesión en Twitch (cookies compartidas con Celular y TV).",
		autopause = "Pausar al cerrar o alejarse",
		autopause_desc = "Pausa automáticamente el audio del Celular/TV al cerrar o alejarse.",
		vol_up = "Volumen +5%% (Actual: %d%%%s)",
		vol_down = "Volumen -5%% (Actual: %d%%%s)",
		vol_mute = "Silenciar / Activar Audio (Cuadro / X)",
		vol_desc = "Ajusta el volumen de Celular y TV en pasos de 5%% (también mantén Cruceta Izq/Der o RePág/AvPág).",
		muted_tag = " - SILENCIADO",
		lang_label = "Idioma: Español (Cambiar a English)",
		lang_desc = "Cambia el idioma del menú al vuelo entre Español e Inglés.",
		hud_select = "SELECCIONAR",
		hud_click = "CLIC",
		hud_play_pause = "PAUSAR / REANUDAR",
		hud_fullscreen = "PANTALLA COMPLETA",
		hud_back = "ATRAS",
		hud_tv_leave = "SALIR / MANT. APAGAR",
		hud_tv_control = "CONTROLAR TV",
		hud_close = "CERRAR",
		hud_volume = "VOLUMEN",
		hud_next_ch = "SIG. CANAL",
		hud_apps = "APPS",
		hud_exit_typing = "SALIR DE ESCRITURA",
	},
}

local function tr(key: string): string
	local pack = STRINGS[lang] or STRINGS.en
	return pack[key] or STRINGS.en[key] or key
end

local function vol_label(key: string): string
	local mtag = if is_muted then tr("muted_tag") else ""
	return string.format(tr(key), volume_pct, mtag)
end

-- Runtime state (Phone)
local clock: number = 0.0
local active_app: string = "" -- "" | "youtube" | "tiktok" | "twitch"
local typing_mode: boolean = false
local typing_target: string = "phone"
local opened_from_phone: boolean = false
local phone_was_open: boolean = false
local phone_shut_timer: number = 0.0
local phone_open_grace: number = 0.0
local phone_input_settle: number = 0.0
local phone_b_suppress_timer: number = 0.0
local phone_b_suppress_active: boolean = false

local tile_retry_at: number = 0.0
local yt_icon: any = nil
local tt_icon: any = nil
local tw_icon: any = nil
local yt_tile_id: number? = nil
local tt_tile_id: number? = nil
local tw_tile_id: number? = nil

-- Runtime state (In-Game TV)
local tv_channel: number = 0 -- 0=Off, 1=YouTube, 2=Twitch, 3=TikTok
local tv_controlling: boolean = false
local tv_b_hold_active: boolean = false
local tv_b_hold_elapsed: number = 0.0
local TV_B_HOLD_OFF_SEC: number = 0.55
local tv_b_release_suppress: number = 0.0
local tv_b_suppress_active: boolean = false
local tv_far_from_cpp: boolean = false
local tv_far_timer: number = 0.0
local tv_entity: any = nil
local tv_rt_id: number = 0
local tv_rt_hash: number = 0
local tv_bink_woken: boolean = false
local tv_rebind_accum: number = 0.0
local tv_spawn_pending: boolean = false
local tv_spawn_channel: number = 1
local tv_spawn_timeout: number = 0.0

-- Volume hold-repeat & GTA VI native-style HUD prompt state
local vol_hold_dir: number = 0 -- -1 = Left (Vol-), 0 = none, 1 = Right (Vol+)
local vol_hold_elapsed: number = 0.0
local vol_repeat_accum: number = 0.0

local hud_mode: string = "" -- "" | "lt_tv_apps" | "tv_yt" | "tv_other" | "phone" | "typing"
local hud_handle: any = nil
local hud_err_logged: boolean = false
local lt_tv_near: boolean = false
local lt_tv_check_accum: number = 0.0
local tv_near_from_cpp: boolean = false
local tv_native_on: boolean = false
local tv_near_event_token: number? = nil

local bridge: any = nil
local menu_page: any = nil

local function emit_cmd(payload: { [string]: any })
	local ev = (vise :: any).events
	if type(ev) == "table" and type(ev.emit) == "function" then
		pcall(ev.emit, "phoneweb:cmd", payload)
	end
end

do
	local ev = (vise :: any).events
	if type(ev) == "table" and type(ev.on) == "function" then
		local ok, tok = pcall(ev.on, "phoneweb:tv_near", function(payload: any)
			local near = false
			local tv_on = false
			local far = false
			if type(payload) == "table" then
				near = payload.near == true
				tv_on = near and payload.on == true
				far = payload.far == true
			elseif type(payload) == "boolean" then
				near = payload
			elseif type(payload) == "string" then
				near = string.find(payload, '"near":true', 1, true) ~= nil
					or string.find(payload, '"near":1', 1, true) ~= nil
				tv_on = near and (string.find(payload, '"on":true', 1, true) ~= nil
					or string.find(payload, '"on":1', 1, true) ~= nil)
				far = string.find(payload, '"far":true', 1, true) ~= nil
					or string.find(payload, '"far":1', 1, true) ~= nil
			end
			if near ~= tv_near_from_cpp or tv_on ~= tv_native_on or far ~= tv_far_from_cpp then
				tv_near_from_cpp = near
				tv_native_on = tv_on
				tv_far_from_cpp = far
				if not far then
					tv_far_timer = 0.0
				end
				lt_tv_check_accum = 0.0
			end
		end)
		if ok and type(tok) == "number" then
			tv_near_event_token = tok
		end
	end
end

-- ============================================================================
-- GTA VI Native-Style Bottom-Right HUD Prompts (via VISE ui_kit)
-- ============================================================================
local HUD_INK: { number } = { 16, 16, 20, 0.95 }
local HUD_KEY_WHITE: { number } = { 249, 249, 249, 0.98 }
local HUD_DIVIDER: { number } = { 249, 249, 249, 0.6 }

local function hud_draw_word(
	Draw: any,
	Look: any,
	Hn: any,
	word: string,
	x: number,
	cap_y: number,
	cap: number
)
	local size: number = Draw.cap_size(cap, "heavy")
	local o: number = if type(Hn.outline) == "number" then Hn.outline else 1.5
	local tracking: number = if type(Hn.tracking) == "number" then Hn.tracking else 1.3
	local colors: any = if type(Look.colors) == "table" then Look.colors else {}
	local outline_color: { number } = if type(colors.outline) == "table" then colors.outline else HUD_INK
	local text_color: { number } = if type(colors.text) == "table" then colors.text else HUD_KEY_WHITE
	Draw.text(word, x + o, cap_y + o, {
		size = size,
		face = "heavy",
		color = outline_color,
		align = "right",
		capline = true,
		tracking = tracking,
	})
	Draw.text(word, x, cap_y, {
		size = size,
		face = "heavy",
		color = text_color,
		align = "right",
		capline = true,
		tracking = tracking,
	})
end

local function hud_draw_circle_badge(Draw: any, letter: string, right: number, y: number, h: number): number
	local ring: number = h / 15
	local left: number = right - h
	Draw.round_rect(left, y, h, h, h * 0.5, HUD_INK)
	Draw.round_rect(left + ring, y + ring, h - ring * 2, h - ring * 2, (h - ring * 2) * 0.5, HUD_KEY_WHITE)
	Draw.text(letter, left + h * 0.5, y + h * 0.17, {
		size = h * 0.64,
		face = "heavy",
		color = HUD_INK,
		align = "center",
	})
	return h
end

local function hud_draw_dpad_lr_badge(Draw: any, right: number, y: number, h: number): number
	local ring: number = h / 15
	local w: number = h * 1.55
	local left: number = right - w
	Draw.round_rect(left, y, w, h, h * 0.28, HUD_INK)
	Draw.round_rect(left + ring, y + ring, w - ring * 2, h - ring * 2, h * 0.22, HUD_KEY_WHITE)
	local div_w: number = math.max(1.5, h * 0.06)
	Draw.rect(left + (w - div_w) * 0.5, y + h * 0.22, div_w, h * 0.56, { 16, 16, 20, 0.35 })
	local arrow_size: number = h * 0.60
	Draw.text("<", left + w * 0.26, y + h * 0.19, {
		size = arrow_size,
		face = "heavy",
		color = HUD_INK,
		align = "center",
	})
	Draw.text(">", left + w * 0.74, y + h * 0.19, {
		size = arrow_size,
		face = "heavy",
		color = HUD_INK,
		align = "center",
	})
	return w
end

local function hud_draw_keycap_badge(Draw: any, label: string, right: number, y: number, h: number): number
	local size: number = h * 0.60
	local w: number = math.max(h, Draw.measure(label, size, "heavy") + h * 0.55)
	local left: number = right - w
	local ring: number = h / 15
	Draw.round_rect(left, y, w, h, h * 0.24, HUD_INK)
	Draw.round_rect(left + ring, y + ring, w - ring * 2, h - ring * 2, h * 0.20, HUD_KEY_WHITE)
	Draw.text(label, left + w * 0.5, y + h * 0.19, {
		size = size,
		face = "heavy",
		color = HUD_INK,
		align = "center",
	})
	return w
end

local function hud_draw_badge(Draw: any, kind: string, right: number, y: number, h: number): number
	if kind == "DPAD_LR" then
		return hud_draw_dpad_lr_badge(Draw, right, y, h)
	elseif kind == "ESC" then
		return hud_draw_keycap_badge(Draw, "ESC", right, y, h)
	elseif string.sub(kind, 1, 4) == "btn_" and type(Draw.icon) == "function" then
		local bw, bh = h, h
		if type(Draw.button_size) == "function" then
			bw, bh = Draw.button_size(kind, h)
		end
		if Draw.icon(kind, right - bw, y + (h - bh) * 0.5, bw, bh) then
			return bw
		end
	end
	return hud_draw_circle_badge(Draw, kind, right, y, h)
end

local function draw_phone_web_hud()
	if hud_mode == "" then
		return
	end
	local Draw: any = UI.draw
	local Look: any = UI.look
	if type(Draw) ~= "table" or type(Look) ~= "table" then
		return
	end
	local Hn: any = if type(Look.hints) == "table" then Look.hints else {}
	local right_margin: number = if type(Hn.right) == "number" then Hn.right else 40
	local base_btn: number = if type(Hn.button) == "number" then Hn.button else 31
	local base_cap: number = if type(Hn.cap) == "number" then Hn.cap else 18
	local base_btn_top: number = if type(Hn.button_top) == "number" then Hn.button_top else 1022
	local word_gap: number = if type(Hn.word_gap) == "number" then Hn.word_gap else 11

	local right: number = Draw.width() - right_margin
	local h: number = base_btn * 0.88
	local cap: number = base_cap * 0.88

	if hud_mode == "lt_tv_apps" then
		-- Above VER [R] (0.695 * H) when native TV is ON or our TV is playing, else above INSPECCIONAR [R] (0.788 * H)
		local tv_shown_on: boolean = tv_native_on or tv_channel > 0
		local y: number = if tv_shown_on then Draw.height() * 0.695 else Draw.height() * 0.788
		local label: string = if tv_channel > 0 then tr("hud_tv_control") else tr("hud_apps")
		local w: number = hud_draw_badge(Draw, "B", right, y, h)
		hud_draw_word(Draw, Look, Hn, label, right - w - word_gap, y + (h - cap) * 0.5, cap)
		return
	end

	if hud_mode == "typing" then
		local y: number = base_btn_top
		local w: number = hud_draw_badge(Draw, "ESC", right, y, h)
		hud_draw_word(Draw, Look, Hn, tr("hud_exit_typing"), right - w - word_gap, y + (h - cap) * 0.5, cap)
		return
	end

	local rows: { { string } }
	local y: number = base_btn_top
	local row_step: number = h * 1.45
	if hud_mode == "tv_yt" then
		row_step = h * 1.38
		rows = {
			{ "B", tr("hud_tv_leave") },
			{ "", "" },
			{ "btn_rb", tr("hud_next_ch") },
			{ "DPAD_LR", tr("hud_volume") },
			{ "X", tr("hud_fullscreen") },
			{ "Y", tr("hud_play_pause") },
			{ "A", tr("hud_select") },
		}
	elseif hud_mode == "tv_other" then
		row_step = h * 1.38
		rows = {
			{ "B", tr("hud_tv_leave") },
			{ "", "" },
			{ "btn_rb", tr("hud_next_ch") },
			{ "DPAD_LR", tr("hud_volume") },
			{ "Y", tr("hud_play_pause") },
			{ "A", tr("hud_select") },
		}
	elseif hud_mode == "phone" then
		-- Anchored above GTA VI's native 3-row phone prompt block (~0.825..0.985 * H)
		-- with a clean divider line separating our 3 custom rows from the native rows below.
		y = Draw.height() * 0.79
		Draw.rect(right - 230, y + h * 1.28, 230, 2, HUD_DIVIDER)
		rows = {
			{ "DPAD_LR", tr("hud_volume") },
			{ "Y", tr("hud_play_pause") },
			{ "A", tr("hud_click") },
		}
	else
		return
	end

	for _, r in ipairs(rows) do
		if r[1] == "" then
			Draw.rect(right - 230, y + h * 0.95, 230, 2, HUD_DIVIDER)
			y -= h * 0.45
		else
			local w: number = hud_draw_badge(Draw, r[1], right, y, h)
			hud_draw_word(Draw, Look, Hn, r[2], right - w - word_gap, y + (h - cap) * 0.5, cap)
			y -= row_step
		end
	end
end

if ok_ui and type(UI) == "table" and type(UI.hud) == "function" then
	local ok_reg, handle = pcall(UI.hud, function(_dt: number)
		local ok_draw, err = pcall(draw_phone_web_hud)
		if not ok_draw and not hud_err_logged then
			hud_err_logged = true
			vise.log("[phone_web] HUD draw failed: " .. tostring(err))
		end
	end)
	if ok_reg then
		hud_handle = handle
	end
end

local function reset_vol_hold()
	vol_hold_dir = 0
	vol_hold_elapsed = 0.0
	vol_repeat_accum = 0.0
end

local function open_web(app: string, from_phone: boolean)
	active_app = app
	opened_from_phone = from_phone
	phone_shut_timer = 0.0
	phone_open_grace = if from_phone then 2.0 else 0.0
	phone_input_settle = 0.25
	phone_b_suppress_timer = 0.0
	phone_b_suppress_active = false
	seed_pad_prev()
	emit_cmd({
		cmd = "open",
		app = app,
		autopause = autopause,
		volume = volume_pct / 100.0,
		muted = is_muted,
	})
	vise.log("[phone_web] open 3D phone -> " .. app)
end

local function close_web(reason: string?)
	if active_app == "" then
		return
	end
	local was_from_phone = opened_from_phone
	active_app = ""
	if typing_target == "phone" then
		typing_mode = false
	end
	opened_from_phone = false
	phone_shut_timer = 0.0
	phone_open_grace = 0.0
	phone_input_settle = 0.0
	if was_from_phone and reason ~= "phone_put_away" then
		phone_b_suppress_timer = 0.35
		phone_b_suppress_active = true
		disable_b_controls()
	end
	reset_vol_hold()
	hud_mode = ""
	emit_cmd({ cmd = "close", autopause = autopause })
	if reason ~= nil and reason ~= "" then
		vise.log("[phone_web] close 3D phone (" .. reason .. ")")
	else
		vise.log("[phone_web] close 3D phone")
	end
end

-- ============================================================================
-- In-Game TV Render Target & Channel Engine (GTA VI 1.0.2.1)
-- ============================================================================

local function is_valid_entity(ent: any): boolean
	if ent == nil or vise.native == nil or not vise.native.available() then
		return false
	end
	if type(vise.native.handle_valid) == "function" and not vise.native.handle_valid(ent) then
		return false
	end
	local ok, exists = pcall(vise.native.call, "ENTITY::DOES_ENTITY_EXIST", "h->b", ent)
	return ok and exists == true
end

local function get_player_coords(): (boolean, number, number, number, any)
	if vise.native == nil or not vise.native.available() then
		return false, 0, 0, 0, nil
	end
	local ok_p, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
	if not ok_p or not vise.native.handle_valid(ped) then
		return false, 0, 0, 0, nil
	end
	local ok_c, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_c or type(x) ~= "number" or type(y) ~= "number" or type(z) ~= "number" then
		return false, 0, 0, 0, ped
	end
	return true, x, y, z, ped
end

local function find_nearby_tv(): any
	if is_valid_entity(tv_entity) then
		return tv_entity
	end
	local ok_pos, px, py, pz = get_player_coords()
	if not ok_pos then
		return nil
	end
	local ok_obj, obj = pcall(
		vise.native.call,
		"OBJECT::GET_CLOSEST_OBJECT_OF_TYPE",
		"v3,f32,u64,b,b->h",
		px, py, pz,
		TV_SEARCH_RADIUS,
		TV_MODEL_HASH,
		false,
		false
	)
	if ok_obj and is_valid_entity(obj) then
		return obj
	end
	return nil
end

local function is_near_tv_within(radius: number): boolean
	if tv_near_from_cpp and radius >= 4.0 then
		return true
	end
	local ok_pos, px, py, pz = get_player_coords()
	if not ok_pos then
		return false
	end
	local r2 = radius * radius
	if is_valid_entity(tv_entity) then
		local ok_t, tx, ty, tz = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", tv_entity, true)
		if ok_t and type(tx) == "number" and type(ty) == "number" and type(tz) == "number" then
			local dx = px - tx
			local dy = py - ty
			local dz = pz - tz
			if (dx * dx + dy * dy + dz * dz) <= r2 then
				return true
			end
		end
	end
	local ok_obj, obj = pcall(
		vise.native.call,
		"OBJECT::GET_CLOSEST_OBJECT_OF_TYPE",
		"v3,f32,u64,b,b->h",
		px, py, pz,
		radius,
		TV_MODEL_HASH,
		false,
		false
	)
	if ok_obj and is_valid_entity(obj) then
		local ok_t, tx, ty, tz = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", obj, true)
		if ok_t and type(tx) == "number" and type(ty) == "number" and type(tz) == "number" then
			local dx = px - tx
			local dy = py - ty
			local dz = pz - tz
			return (dx * dx + dy * dy + dz * dz) <= r2
		end
		return true
	end
	return false
end

local function resolve_tv_rt_hash(ent: any): number
	if vise.native == nil or not vise.native.available() then
		return 0
	end
	local ok_e, h_ent = pcall(vise.native.call, "ENTITY::_GET_RENDERTARGET_HASH_OF_ENTITY", "h,i32->u32", ent, 0)
	if ok_e and type(h_ent) == "number" and h_ent ~= 0 then
		return h_ent
	end
	local ok_m, h_mod = pcall(vise.native.call, "GRAPHICS::_GET_RENDERTARGET_HASH_OF_MODEL", "u64,i32->u32", TV_MODEL_HASH, 0)
	if ok_m and type(h_mod) == "number" and h_mod ~= 0 then
		return h_mod
	end
	return 0
end

local function wake_tv_screen_material(ent: any, rt_hash: number)
	if tv_bink_woken or vise.native == nil or not vise.native.available() then
		return
	end
	local ok_b, bink = pcall(vise.native.call, "GRAPHICS::_SET_BINK_MOVIE_FROM_HASH", "u32->i32", TV_BINK_WAKE_PRIMARY)
	if not ok_b or type(bink) ~= "number" or bink == 0 then
		ok_b, bink = pcall(vise.native.call, "GRAPHICS::_SET_BINK_MOVIE_FROM_HASH", "u32->i32", TV_BINK_WAKE_FALLBACK)
	end
	if ok_b and type(bink) == "number" and bink ~= 0 then
		pcall(vise.native.call, "GRAPHICS::SET_BINK_MOVIE_VOLUME", "i32,f32->", bink, 0.0)
		pcall(vise.native.call, "GRAPHICS::_ATTACH_BINK_MOVIE_TO_ENTITY_RENDER_TARGET", "i32,h,u32->", bink, ent, rt_hash)
		pcall(vise.native.call, "GRAPHICS::_UPDATE_BINK_MOVIE_ON_ENTITY", "h,i32,i32->b", ent, 0, bink)
		pcall(vise.native.call, "GRAPHICS::PLAY_BINK_MOVIE", "i32->", bink)
		pcall(vise.native.call, "GRAPHICS::_UPDATE_BINK_MOVIE_ON_ENTITY", "h,i32,i32->b", ent, 0, -1)
		tv_bink_woken = true
	end
end

local function ensure_tv_rt_bound(ent: any): boolean
	if not is_valid_entity(ent) or vise.native == nil or not vise.native.available() then
		return false
	end
	if tv_rt_id == 0 then
		local ok_rt, rt = pcall(
			vise.native.call,
			"GRAPHICS::_ALLOCATE_RENDER_TARGET",
			"i32,i32,i32,i32->i32",
			TV_RT_W, TV_RT_H, TV_RT_FMT, 0
		)
		if ok_rt and type(rt) == "number" and rt ~= 0 then
			tv_rt_id = rt
			vise.log("[phone_web] Allocated TV sentinel RT 1280x722 (id=" .. tostring(rt) .. ")")
		else
			return false
		end
	end

	if tv_rt_hash == 0 or tv_entity ~= ent then
		tv_rt_hash = resolve_tv_rt_hash(ent)
		tv_bink_woken = false
	end
	tv_entity = ent

	if tv_rt_hash ~= 0 then
		wake_tv_screen_material(ent, tv_rt_hash)
		pcall(vise.native.call, "ENTITY::_SET_ENTITY_APPEARANCE_VISIBLE", "h,b->", ent, true)
		pcall(vise.native.call, "GRAPHICS::_UPDATE_RENDER_TARGET_ON_ENTITY", "h,i32,i32->i32", ent, 0, tv_rt_id) -- vise-validate: ignore (calls impl 0x143C21A80, returns const 1)
		return true
	end
	return false
end

local function release_tv_rt()
	if vise.native ~= nil and vise.native.available() then
		if is_valid_entity(tv_entity) then
			pcall(vise.native.call, "GRAPHICS::_REMOVE_PER_ENTITY_RENDER_TARGET", "h->", tv_entity)
		end
		if tv_rt_id ~= 0 then
			pcall(vise.native.call, "GRAPHICS::_DEALLOCATE_RENDER_TARGET", "i32->", tv_rt_id)
		end
	end
	tv_rt_id = 0
	tv_rt_hash = 0
	tv_bink_woken = false
end

local function spawn_smart_tv_in_front(target_ch: number)
	if vise.native == nil or not vise.native.available() then
		return
	end
	local ok_pos, px, py, pz, ped = get_player_coords()
	if not ok_pos or ped == nil then
		return
	end
	local ok_f, fx, fy = pcall(vise.native.call, "ENTITY::GET_ENTITY_FORWARD_VECTOR", "h->v3", ped)
	local dx = if ok_f and type(fx) == "number" then fx * 2.2 else 0.0
	local dy = if ok_f and type(fy) == "number" then fy * 2.2 else 2.2
	local ok_sp = pcall(vise.native.call, "VISE::_CREATE_OBJECT", "u64,v3,b->i32", TV_MODEL_HASH, px + dx, py + dy, pz - 0.35, false)
	if ok_sp then
		tv_entity = nil
		tv_spawn_pending = true
		tv_spawn_channel = target_ch
		tv_spawn_timeout = clock + 4.0
		vise.log("[phone_web] Spawning Smart TV prop in front of player...")
	end
end

local function open_tv_channel(ch: number)
	if ch < 1 or ch > 3 then
		return
	end
	if tv_channel == 1 and ch ~= 1 then
		emit_cmd({ cmd = "action", target = "tv", action = "fullscreen_off" })
	end
	tv_channel = ch
	tv_controlling = true
	tv_b_hold_active = false
	tv_b_hold_elapsed = 0.0
	tv_far_timer = 0.0
	tv_rebind_accum = 0.0
	local ent = find_nearby_tv()
	if ent ~= nil then
		ensure_tv_rt_bound(ent)
	elseif vise.native ~= nil and vise.native.available() then
		-- No TV nearby yet: still allocate sentinel RT & let user spawn one if desired
		if tv_rt_id == 0 then
			local ok_rt, rt = pcall(
				vise.native.call,
				"GRAPHICS::_ALLOCATE_RENDER_TARGET",
				"i32,i32,i32,i32->i32",
				TV_RT_W, TV_RT_H, TV_RT_FMT, 0
			)
			if ok_rt and type(rt) == "number" and rt ~= 0 then
				tv_rt_id = rt
			end
		end
	end
	emit_cmd({
		cmd = "tv_open",
		channel = ch,
		rt_id = tv_rt_id,
		autopause = autopause,
		volume = volume_pct / 100.0,
		muted = is_muted,
	})
	emit_cmd({
		cmd = "tv_autofullscreen",
		enabled = tv_autofullscreen,
	})
	local ch_name = if ch == 1 then "YouTube" elseif ch == 2 then "Twitch" else "TikTok"
	seed_pad_prev()
	vise.log("[phone_web] TV tuned to CH 0" .. tostring(ch) .. " -> " .. ch_name)
end

local function leave_tv_background()
	if tv_channel == 0 or not tv_controlling then
		return
	end
	tv_controlling = false
	tv_b_hold_active = false
	tv_b_hold_elapsed = 0.0
	if typing_target == "tv" then
		typing_mode = false
	end
	reset_vol_hold()
	hud_mode = ""
	tv_b_release_suppress = 0.25
	tv_b_suppress_active = true
	disable_b_controls()
	emit_cmd({ cmd = "tv_control", controlling = false })
	vise.log("[phone_web] TV left playing in background")
end

local function resume_tv_control()
	if tv_channel == 0 then
		return
	end
	tv_controlling = true
	tv_b_hold_active = false
	tv_b_hold_elapsed = 0.0
	seed_pad_prev()
	emit_cmd({ cmd = "tv_control", controlling = true })
	vise.log("[phone_web] Resumed TV control")
end

local function close_tv()
	if tv_channel == 0 and tv_rt_id == 0 then
		return
	end
	emit_cmd({ cmd = "action", target = "tv", action = "fullscreen_off" })
	tv_channel = 0
	tv_controlling = false
	tv_b_hold_active = false
	tv_b_hold_elapsed = 0.0
	tv_far_timer = 0.0
	if typing_target == "tv" then
		typing_mode = false
	end
	reset_vol_hold()
	hud_mode = ""
	release_tv_rt()
	emit_cmd({ cmd = "tv_close", autopause = autopause })
	vise.log("[phone_web] TV turned off")
end

local function next_tv_channel()
	if tv_channel == 1 then
		open_tv_channel(2)
	elseif tv_channel == 2 then
		open_tv_channel(3)
	else
		open_tv_channel(1)
	end
end

local function cycle_tv_channel()
	if tv_channel == 0 then
		open_tv_channel(1)
	elseif tv_channel == 1 then
		open_tv_channel(2)
	elseif tv_channel == 2 then
		open_tv_channel(3)
	else
		close_tv()
	end
end

local function set_typing_mode(on: boolean, target: string)
	typing_mode = on
	typing_target = target
	if on then
		hud_mode = "typing"
	end
	emit_cmd({ cmd = "type_mode", target = target, typing = on })
end

local function open_login_window(app: string)
	emit_cmd({ cmd = "login_window", app = app })
	vise.log("[phone_web] open Windows login popup -> " .. app)
end

local function send_action(target: string, act: string)
	if target == "phone" and active_app == "" then
		return
	end
	if target == "tv" and tv_channel == 0 then
		return
	end
	emit_cmd({ cmd = "action", target = target, action = act })
end

local function sync_volume_to_asi()
	save_val("phoneweb_volume", volume_pct)
	save_val("phoneweb_muted", if is_muted then "1" else "0")
	emit_cmd({
		cmd = "volume",
		volume = volume_pct / 100.0,
		muted = is_muted,
	})
end

local function sync_tv_autofullscreen_to_asi()
	save_val("phoneweb_tv_autofullscreen", if tv_autofullscreen then "1" else "0")
	emit_cmd({
		cmd = "tv_autofullscreen",
		enabled = tv_autofullscreen,
	})
end

-- Register YouTube, TikTok & Twitch icons on GTA VI's native phone home grid
local function try_register_phone_tiles()
	if (yt_tile_id ~= nil and tt_tile_id ~= nil and tw_tile_id ~= nil) or clock < tile_retry_at then
		return
	end
	local gameui = (vise :: any).gameui
	if type(gameui) ~= "table" or type(gameui.available) ~= "function" or not gameui.available() then
		return
	end
	if type(gameui.phone) ~= "table" or type(gameui.phone.app_add) ~= "function" then
		return
	end
	tile_retry_at = clock + 10.0

	if yt_icon == nil and type(gameui.picture_load) == "function" then
		local ok, key = pcall(gameui.picture_load, ICON_YT, "phone_web_yt")
		if ok and key ~= false and key ~= nil then
			yt_icon = key
		end
	end
	if tt_icon == nil and type(gameui.picture_load) == "function" then
		local ok, key = pcall(gameui.picture_load, ICON_TT, "phone_web_tt")
		if ok and key ~= false and key ~= nil then
			tt_icon = key
		end
	end
	if tw_icon == nil and type(gameui.picture_load) == "function" then
		local ok, key = pcall(gameui.picture_load, ICON_TW, "phone_web_tw")
		if ok and key ~= false and key ~= nil then
			tw_icon = key
		end
	end

	if yt_tile_id == nil and yt_icon ~= nil then
		local ok, id = pcall(gameui.phone.app_add, "phone_web_yt", "YouTube", yt_icon)
		if ok and type(id) == "number" then
			yt_tile_id = id
			vise.log("[phone_web] Registered YouTube phone tile (id=" .. tostring(id) .. ")")
		end
	end

	if tt_tile_id == nil and tt_icon ~= nil then
		local ok, id = pcall(gameui.phone.app_add, "phone_web_tt", "TikTok", tt_icon)
		if ok and type(id) == "number" then
			tt_tile_id = id
			vise.log("[phone_web] Registered TikTok phone tile (id=" .. tostring(id) .. ")")
		end
	end

	if tw_tile_id == nil and tw_icon ~= nil then
		local ok, id = pcall(gameui.phone.app_add, "phone_web_tw", "Twitch", tw_icon)
		if ok and type(id) == "number" then
			tw_tile_id = id
			vise.log("[phone_web] Registered Twitch phone tile (id=" .. tostring(id) .. ")")
		end
	end
end

-- VISE Menu integration (bilingual EN/ES + Phone + TV Channels + Volume)
local function update_menu_item_text(id: string, label: string, description: string)
	if menu_page == nil then
		return
	end
	if type(menu_page.set_label) == "function" then
		pcall(menu_page.set_label, menu_page, id, label)
	end
	local page_any: any = menu_page
	local by_id = page_any._items_by_id
	if type(by_id) == "table" then
		local item = by_id[id]
		if type(item) == "table" then
			item.description = if type(MenuBridge) == "table" and type(MenuBridge.sanitize_text) == "function"
				then MenuBridge.sanitize_text(description, 240)
				else description
		end
	end
end

local function refresh_menu_language()
	if menu_page == nil or bridge == nil then
		return
	end
	local sanitize = if type(MenuBridge) == "table" and type(MenuBridge.sanitize_text) == "function"
		then MenuBridge.sanitize_text
		else function(s: string): string return s end
	local page_any: any = menu_page
	local bridge_any: any = bridge
	page_any.title = sanitize(tr("menu_title"), 80)
	page_any.description = sanitize(tr("menu_desc"), 240)
	update_menu_item_text("open_yt", tr("open_yt"), tr("open_yt_desc"))
	update_menu_item_text("open_tt", tr("open_tt"), tr("open_tt_desc"))
	update_menu_item_text("open_tw", tr("open_tw"), tr("open_tw_desc"))
	update_menu_item_text("close_web", tr("close_web"), tr("close_web_desc"))
	update_menu_item_text("tv_ch1", tr("tv_ch1"), tr("tv_ch1_desc"))
	update_menu_item_text("tv_ch2", tr("tv_ch2"), tr("tv_ch2_desc"))
	update_menu_item_text("tv_ch3", tr("tv_ch3"), tr("tv_ch3_desc"))
	update_menu_item_text("tv_next", tr("tv_next"), tr("tv_next_desc"))
	update_menu_item_text("tv_off", tr("tv_off"), tr("tv_off_desc"))
	update_menu_item_text("tv_spawn", tr("tv_spawn"), tr("tv_spawn_desc"))
	update_menu_item_text("tv_yt_fs", tr("tv_yt_fs"), tr("tv_yt_fs_desc"))
	update_menu_item_text("tv_yt_autofs", tr("tv_yt_autofs"), tr("tv_yt_autofs_desc"))
	update_menu_item_text("app_home", tr("app_home"), tr("app_home_desc"))
	update_menu_item_text("login_yt", tr("login_yt"), tr("login_yt_desc"))
	update_menu_item_text("login_tt", tr("login_tt"), tr("login_tt_desc"))
	update_menu_item_text("login_tw", tr("login_tw"), tr("login_tw_desc"))
	update_menu_item_text("autopause", tr("autopause"), tr("autopause_desc"))
	update_menu_item_text("vol_up", vol_label("vol_up"), tr("vol_desc"))
	update_menu_item_text("vol_down", vol_label("vol_down"), tr("vol_desc"))
	update_menu_item_text("vol_mute", tr("vol_mute"), tr("vol_desc"))
	update_menu_item_text("toggle_lang", tr("lang_label"), tr("lang_desc"))
	bridge_any._dirty = true
	pcall(bridge.sync, bridge, true)
end

local function adjust_volume(delta: number)
	volume_pct = math.clamp(volume_pct + delta, 0, 100)
	if volume_pct == 0 then
		is_muted = true
	else
		is_muted = false
	end
	sync_volume_to_asi()
	refresh_menu_language()
end

if ok_mb and type(MenuBridge) == "table" and type(MenuBridge.new) == "function" then
	bridge = MenuBridge.new()
	local page = bridge:add_menu("phone_web", tr("menu_title"), tr("menu_desc"))
	menu_page = page
	page:add_action("open_yt", tr("open_yt"), tr("open_yt_desc"), function()
		open_web("youtube", false)
	end)
	page:add_action("open_tt", tr("open_tt"), tr("open_tt_desc"), function()
		open_web("tiktok", false)
	end)
	page:add_action("open_tw", tr("open_tw"), tr("open_tw_desc"), function()
		open_web("twitch", false)
	end)
	page:add_action("close_web", tr("close_web"), tr("close_web_desc"), function()
		close_web("menu")
	end)
	page:add_action("tv_ch1", tr("tv_ch1"), tr("tv_ch1_desc"), function()
		open_tv_channel(1)
	end)
	page:add_action("tv_ch2", tr("tv_ch2"), tr("tv_ch2_desc"), function()
		open_tv_channel(2)
	end)
	page:add_action("tv_ch3", tr("tv_ch3"), tr("tv_ch3_desc"), function()
		open_tv_channel(3)
	end)
	page:add_action("tv_next", tr("tv_next"), tr("tv_next_desc"), function()
		cycle_tv_channel()
	end)
	page:add_action("tv_off", tr("tv_off"), tr("tv_off_desc"), function()
		close_tv()
	end)
	page:add_action("tv_spawn", tr("tv_spawn"), tr("tv_spawn_desc"), function()
		spawn_smart_tv_in_front(if tv_channel > 0 then tv_channel else 1)
	end)
	page:add_action("tv_yt_fs", tr("tv_yt_fs"), tr("tv_yt_fs_desc"), function()
		if tv_channel == 1 then
			send_action("tv", "fullscreen")
		end
	end)
	if type(page.add_toggle) == "function" then
		page:add_toggle("tv_yt_autofs", tr("tv_yt_autofs"), tr("tv_yt_autofs_desc"), tv_autofullscreen, function(v: boolean)
			tv_autofullscreen = v
			sync_tv_autofullscreen_to_asi()
		end)
	end
	page:add_action("app_home", tr("app_home"), tr("app_home_desc"), function()
		local target = if active_app ~= "" then "phone" elseif tv_channel > 0 then "tv" else ""
		if target ~= "" then
			send_action(target, "home")
		end
	end)
	page:add_action("login_yt", tr("login_yt"), tr("login_yt_desc"), function()
		open_login_window("youtube")
	end)
	page:add_action("login_tt", tr("login_tt"), tr("login_tt_desc"), function()
		open_login_window("tiktok")
	end)
	page:add_action("login_tw", tr("login_tw"), tr("login_tw_desc"), function()
		open_login_window("twitch")
	end)
	if type(page.add_toggle) == "function" then
		page:add_toggle("autopause", tr("autopause"), tr("autopause_desc"), autopause, function(v: boolean)
			autopause = v
			save_val("phoneweb_autopause", if v then "1" else "0")
		end)
	end
	page:add_action("vol_up", vol_label("vol_up"), tr("vol_desc"), function()
		adjust_volume(VOLUME_STEP)
	end)
	page:add_action("vol_down", vol_label("vol_down"), tr("vol_desc"), function()
		adjust_volume(-VOLUME_STEP)
	end)
	page:add_action("vol_mute", tr("vol_mute"), tr("vol_desc"), function()
		is_muted = not is_muted
		sync_volume_to_asi()
		refresh_menu_language()
	end)
	page:add_action("toggle_lang", tr("lang_label"), tr("lang_desc"), function()
		lang = if lang == "en" then "es" else "en"
		save_val("phoneweb_lang", lang)
		refresh_menu_language()
	end)
	bridge:sync(true)
end

local sync_accum: number = 0.0

local function on_tick_safe(dt: number)
	local step = if dt > 0.0 and dt < 0.25 then dt else (1.0 / 60.0)
	clock += step

	if bridge ~= nil then
		bridge:poll()
		sync_accum += step
		if bridge:is_dirty() and sync_accum >= 0.25 then
			sync_accum = 0.0
			bridge:sync(false)
		end
	end

	try_register_phone_tiles()

	-- Pending spawned Smart TV acquisition
	if tv_spawn_pending then
		local ent = find_nearby_tv()
		if ent ~= nil then
			tv_spawn_pending = false
			open_tv_channel(tv_spawn_channel)
		elseif clock > tv_spawn_timeout then
			tv_spawn_pending = false
		end
	end

	-- Maintain In-Game TV RT binding & auto-turn off if player walks far away (>22m / leaves house)
	if tv_channel > 0 then
		tv_rebind_accum += step
		if tv_rebind_accum >= 0.50 then
			tv_rebind_accum = 0.0
			local ent = find_nearby_tv()
			if ent ~= nil then
				ensure_tv_rt_bound(ent)
			end
		end
		local is_far: boolean = tv_far_from_cpp or (is_valid_entity(tv_entity) and not is_near_tv_within(TV_MAX_LEAVE_DIST))
		if is_far then
			tv_far_timer += step
			if tv_far_timer >= 2.0 then
				close_tv()
				vise.log("[phone_web] TV auto-turned off (player >22m away)")
			end
		else
			tv_far_timer = 0.0
		end
	else
		tv_far_timer = 0.0
	end

	local gameui = (vise :: any).gameui
	local phone = if type(gameui) == "table" and type(gameui.phone) == "table" then gameui.phone else nil

	-- Poll custom phone home tiles (YouTube, TikTok & Twitch) without swallowing triggers
	if phone ~= nil and type(phone.app_poll) == "function" then
		local triggered_app: string = ""
		local function match_tile_id(polled: any, expected_app: string): string
			if polled == true then
				return expected_app
			elseif yt_tile_id ~= nil and polled == yt_tile_id then
				return "youtube"
			elseif tt_tile_id ~= nil and polled == tt_tile_id then
				return "tiktok"
			elseif tw_tile_id ~= nil and polled == tw_tile_id then
				return "twitch"
			end
			return ""
		end
		if yt_tile_id ~= nil then
			local ok, polled = pcall(phone.app_poll, yt_tile_id)
			if ok then
				triggered_app = match_tile_id(polled, "youtube")
			end
		end
		if triggered_app == "" and tt_tile_id ~= nil then
			local ok, polled = pcall(phone.app_poll, tt_tile_id)
			if ok then
				triggered_app = match_tile_id(polled, "tiktok")
			end
		end
		if triggered_app == "" and tw_tile_id ~= nil then
			local ok, polled = pcall(phone.app_poll, tw_tile_id)
			if ok then
				triggered_app = match_tile_id(polled, "twitch")
			end
		end
		if triggered_app ~= "" and active_app ~= triggered_app then
			open_web(triggered_app, true)
		end
	end

	-- Tick down phone open grace & input settle timers
	if phone_open_grace > 0.0 then
		phone_open_grace = math.max(0.0, phone_open_grace - step)
	end
	if phone_input_settle > 0.0 then
		phone_input_settle = math.max(0.0, phone_input_settle - step)
	end

	-- Post-close B/cancel suppression: keep GTA VI's native phone on the Home grid
	-- when exiting a 3D phone app until both the 0.35s window expires AND B is released.
	if phone_b_suppress_active then
		if phone_b_suppress_timer > 0.0 then
			phone_b_suppress_timer = math.max(0.0, phone_b_suppress_timer - step)
		end
		local b_still_held = pad_button_down("B")
		if phone_b_suppress_timer > 0.0 or b_still_held then
			disable_b_controls()
		else
			phone_b_suppress_active = false
		end
	end

	-- Post-leave / post-hold-off B suppression for TV background mode
	if tv_b_suppress_active then
		if tv_b_release_suppress > 0.0 then
			tv_b_release_suppress = math.max(0.0, tv_b_release_suppress - step)
		end
		local b_still_held = pad_button_down("B")
		if tv_b_release_suppress > 0.0 or b_still_held then
			disable_b_controls()
		else
			tv_b_suppress_active = false
		end
	end

	-- Auto-close when the player puts the GTA VI phone away (guarded by open-grace so
	-- page-transition flickers or WebView2 init hitches never prematurely kill an app)
	local phone_is_open_now: boolean = false
	if phone ~= nil and type(phone.is_open) == "function" then
		local ok, is_open = pcall(phone.is_open)
		if ok and is_open == true then
			phone_is_open_now = true
			phone_was_open = true
			phone_shut_timer = 0.0
		elseif phone_was_open then
			if active_app ~= "" and opened_from_phone and phone_open_grace > 0.0 then
				phone_shut_timer = 0.0
			else
				phone_shut_timer += step
				if phone_shut_timer > 0.65 then
					phone_was_open = false
					if active_app ~= "" and opened_from_phone then
						close_web("phone_put_away")
					end
				end
			end
		end
	end

	-- Determine which surface currently receives interactive controls (Phone takes priority over TV)
	local ctrl_target: string = if active_app ~= "" then "phone" elseif (tv_channel > 0 and tv_controlling) then "tv" else ""

	-- While Typing Mode is active, disable GTA VI game & phone controls every tick so Backspace,
	-- WASD, Space, E, etc. never close the phone app or move the player.
	if typing_mode then
		if ctrl_target == "" then
			typing_mode = false
			hud_mode = ""
		else
			hud_mode = "typing"
			reset_vol_hold()
			disable_game_controls_for_typing()
		end
	end

	-- Keyboard controls
	local inp = (vise :: any).input
	if type(inp) == "table" and type(inp.just_pressed) == "function" then
		if typing_mode then
			-- Ignore mod hotkeys (F5/F6/F7/F8/F10/F11/F12, Space, Arrows, etc.) while typing;
			-- only Escape or Return exits typing mode (phone_web.cpp handles VK_RETURN submit).
			if inp.just_pressed("ESCAPE") then
				set_typing_mode(false, ctrl_target)
			elseif inp.just_pressed("RETURN") then
				typing_mode = false
			end
		elseif inp.just_pressed("F10") then
			if active_app == "youtube" then close_web("hotkey") else open_web("youtube", false) end
		elseif inp.just_pressed("F11") then
			if active_app == "tiktok" then close_web("hotkey") else open_web("tiktok", false) end
		elseif inp.just_pressed("F12") then
			if active_app == "twitch" then close_web("hotkey") else open_web("twitch", false) end
		elseif inp.just_pressed("F6") or inp.just_pressed("F7") then
			cycle_tv_channel()
		elseif inp.just_pressed("F5") or inp.just_pressed("F8") then
			close_tv()
		elseif ctrl_target ~= "" then
			if inp.just_pressed("T") then
				set_typing_mode(true, ctrl_target)
			elseif ctrl_target == "tv" and tv_channel == 1 and inp.just_pressed("F") then
				send_action("tv", "fullscreen")
			elseif inp.just_pressed("ESCAPE") then
				if ctrl_target == "phone" then
					close_web("escape")
				else
					close_tv()
				end
			elseif inp.just_pressed("DOWN") then
				send_action(ctrl_target, "scroll_down")
			elseif inp.just_pressed("UP") then
				send_action(ctrl_target, "scroll_up")
			elseif inp.just_pressed("SPACE") then
				send_action(ctrl_target, "play_pause")
			elseif inp.just_pressed("PAGEUP") then
				adjust_volume(VOLUME_STEP)
			elseif inp.just_pressed("PAGEDOWN") then
				adjust_volume(-VOLUME_STEP)
			end
		end
	end

	-- While Typing Mode is active, skip gamepad/PAD polling so Backspace (mapped to B/Cancel)
	-- never triggers close_web() or close_tv().
	if typing_mode then
		for btn, _ in pairs(PAD_HASHES) do
			pad_prev[btn] = false
		end
		return
	end

	-- LT / L2 focus near TV -> native [B / ○] Apps / Control TV prompt
	local lt_focus_tv: boolean = false
	if active_app == "" and not phone_is_open_now and not tv_controlling and pad_button_down("LT") then
		if lt_tv_check_accum <= 0.0 then
			lt_tv_near = is_near_tv_within(TV_LT_FOCUS_RADIUS)
			lt_tv_check_accum = 0.20
		else
			lt_tv_check_accum -= step
		end
		lt_focus_tv = lt_tv_near
	else
		lt_tv_near = false
		lt_tv_check_accum = 0.0
	end

	if lt_focus_tv then
		reset_vol_hold()
		hud_mode = "lt_tv_apps"
		local b_pressed = pad_button_just_pressed("B")
		local x_pressed = pad_button_just_pressed("X")
		disable_b_controls()
		if b_pressed then
			if tv_channel > 0 then
				resume_tv_control()
			else
				open_tv_channel(1)
			end
		elseif tv_channel > 0 and x_pressed then
			close_tv()
		end
		return
	end

	-- Sync GTA VI native-style bottom-right HUD prompts for active app
	if ctrl_target == "phone" then
		hud_mode = "phone"
	elseif ctrl_target == "tv" then
		hud_mode = if tv_channel == 1 then "tv_yt" else "tv_other"
	else
		hud_mode = ""
	end

	-- Gamepad controls (supports both DualSense via PAD::IS_CONTROL_PRESSED & Xbox XInput)
	if ctrl_target ~= "" then
		local rx, ry = read_right_stick()
		local dpad_right_down = pad_button_down("DPAD_RIGHT")
		local dpad_left_down = pad_button_down("DPAD_LEFT")
		local dpad_down_jp = pad_button_just_pressed("DPAD_DOWN")
		local dpad_up_jp = pad_button_just_pressed("DPAD_UP")
		local a_jp = pad_button_just_pressed("A")
		local y_jp = pad_button_just_pressed("Y")
		local x_jp = pad_button_just_pressed("X")
		local lb_jp = pad_button_just_pressed("LB")
		local rb_jp = pad_button_just_pressed("RB")
		local b_jp = pad_button_just_pressed("B")
		local b_down = pad_button_down("B")

		-- Disable conflicting face/dpad/right-stick/B game controls AFTER reading inputs (keeps R3 free!);
		-- always suppress B so exiting a 3D phone app never puts GTA VI's native phone away;
		-- also suppress native RB/R1 (cover/handbrake/tab_right) while TV is active.
		disable_app_controls(true, ctrl_target == "tv")

		if math.abs(rx) > 0.01 or math.abs(ry) > 0.01 then
			if ctrl_target == "phone" then
				phone_cursor_x = math.clamp(phone_cursor_x + rx * step * 0.95, 0.02, 0.98)
				phone_cursor_y = math.clamp(phone_cursor_y + ry * step * 0.65, 0.02, 0.98)
				if math.abs(phone_cursor_x - phone_cursor_sent_x) > 0.004 or math.abs(phone_cursor_y - phone_cursor_sent_y) > 0.004 then
					phone_cursor_sent_x = phone_cursor_x
					phone_cursor_sent_y = phone_cursor_y
					emit_cmd({ cmd = "cursor", target = "phone", x = phone_cursor_x, y = phone_cursor_y })
				end
			else
				tv_cursor_x = math.clamp(tv_cursor_x + rx * step * 0.70, 0.02, 0.98)
				tv_cursor_y = math.clamp(tv_cursor_y + ry * step * 0.95, 0.02, 0.98)
				if math.abs(tv_cursor_x - tv_cursor_sent_x) > 0.004 or math.abs(tv_cursor_y - tv_cursor_sent_y) > 0.004 then
					tv_cursor_sent_x = tv_cursor_x
					tv_cursor_sent_y = tv_cursor_y
					emit_cmd({ cmd = "cursor", target = "tv", x = tv_cursor_x, y = tv_cursor_y })
				end
			end
		end

		-- Fine-grained volume (5% steps + smooth hold repeat on D-Pad Left/Right)
		if dpad_right_down or dpad_left_down then
			local dir = if dpad_right_down then 1 else -1
			if vol_hold_dir ~= dir then
				vol_hold_dir = dir
				vol_hold_elapsed = 0.0
				vol_repeat_accum = 0.0
				adjust_volume(dir * VOLUME_STEP)
			else
				vol_hold_elapsed += step
				if vol_hold_elapsed >= VOL_HOLD_DELAY then
					vol_repeat_accum += step
					while vol_repeat_accum >= VOL_HOLD_REPEAT do
						vol_repeat_accum -= VOL_HOLD_REPEAT
						adjust_volume(dir * VOLUME_STEP)
					end
				end
			end
		else
			reset_vol_hold()
		end

		local settling_phone = (ctrl_target == "phone" and phone_input_settle > 0.0)

		if ctrl_target == "tv" and rb_jp then
			reset_vol_hold()
			next_tv_channel()
		elseif dpad_down_jp then
			send_action(ctrl_target, "scroll_down")
		elseif dpad_up_jp then
			send_action(ctrl_target, "scroll_up")
		elseif a_jp and not settling_phone then
			send_action(ctrl_target, "click")
		elseif y_jp then
			send_action(ctrl_target, "play_pause")
		elseif x_jp then
			if ctrl_target == "tv" and tv_channel == 1 then
				send_action("tv", "fullscreen")
			else
				is_muted = not is_muted
				sync_volume_to_asi()
				refresh_menu_language()
			end
		elseif ctrl_target == "phone" and lb_jp then
			send_action("phone", "back")
		elseif ctrl_target == "phone" and rb_jp then
			send_action("phone", "home")
		elseif ctrl_target == "phone" and b_jp and not settling_phone then
			close_web("b_button")
		end

		-- TV B button: short tap leaves TV playing in background; hold (>=0.55s) turns TV off
		if ctrl_target == "tv" then
			if b_jp then
				tv_b_hold_active = true
				tv_b_hold_elapsed = 0.0
			end
			if tv_b_hold_active then
				if b_down then
					tv_b_hold_elapsed += step
					if tv_b_hold_elapsed >= TV_B_HOLD_OFF_SEC then
						tv_b_hold_active = false
						tv_b_hold_elapsed = 0.0
						tv_b_release_suppress = 0.30
						tv_b_suppress_active = true
						disable_b_controls()
						close_tv()
					end
				else
					tv_b_hold_active = false
					tv_b_hold_elapsed = 0.0
					leave_tv_background()
				end
			end
		end
	else
		reset_vol_hold()
		tv_b_hold_active = false
		tv_b_hold_elapsed = 0.0
		for btn, _ in pairs(PAD_HASHES) do
			pad_prev[btn] = false
		end
	end
end

vise.on_tick(function(dt: number)
	local ok, err = pcall(on_tick_safe, dt)
	if not ok then
		vise.log("[phone_web] tick error: " .. tostring(err))
	end
	if ok_ui and type(UI) == "table" and type(UI.tick) == "function" then
		pcall(UI.tick, dt)
	end
end)

vise.on_unload(function(_reason: string)
	hud_mode = ""
	if hud_handle ~= nil and type(hud_handle.remove) == "function" then
		pcall(hud_handle.remove, hud_handle)
		hud_handle = nil
	end
	if tv_near_event_token ~= nil then
		local ev = (vise :: any).events
		if type(ev) == "table" and type(ev.off) == "function" then
			pcall(ev.off, tv_near_event_token)
		end
		tv_near_event_token = nil
	end
	emit_cmd({ cmd = "login_close" })
	close_web("unload")
	close_tv()
	local gameui = (vise :: any).gameui
	if type(gameui) == "table" and type(gameui.phone) == "table" and type(gameui.phone.app_remove) == "function" then
		if yt_tile_id ~= nil then pcall(gameui.phone.app_remove, yt_tile_id) end
		if tt_tile_id ~= nil then pcall(gameui.phone.app_remove, tt_tile_id) end
		if tw_tile_id ~= nil then pcall(gameui.phone.app_remove, tw_tile_id) end
	end
	if bridge ~= nil then
		local menu = (vise :: any).menu
		if type(menu) == "table" and type(menu.sync) == "function" then
			pcall(menu.sync, '{"menus":[]}')
		end
	end
end)

emit_cmd({ cmd = "tv_autofullscreen", enabled = tv_autofullscreen })
vise.log("[phone_web] 3D Phone & TV bridge loaded (Phone: F10=YT F11=TT F12=TW | TV: F7=Channel F8=Off F=YT Fullscreen)")
