// GTA VI 3D Phone & In-Game TV WebView2 Plugin (phone_web.asi)
// Renders REAL YouTube, Twitch & TikTok DIRECTLY onto:
//   1. GTA VI's 3D in-hand phone glass (512x1024 R8G8B8A8_UNORM_SRGB via ID3D12Device SRV redirection)
//   2. GTA VI's in-game TV screens (1280x722 sentinel RT via _ALLOCATE_RENDER_TARGET + SRV redirection)
// ZERO floating windows, ZERO Present hooks, 100% DLSS Frame Generation compatible.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define INITGUID
#include <windows.h>
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#include <objbase.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <wincodec.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include "vise.h"
#include "WebView2.h"

namespace {

constexpr UINT WM_PHONEWEB_CMD           = WM_APP + 101;
constexpr UINT WM_PHONEWEB_CAPTURE_PHONE = WM_APP + 102;
constexpr UINT WM_PHONEWEB_CAPTURE_TV    = WM_APP + 103;
constexpr UINT_PTR TIMER_CAPTURE         = 1;
constexpr UINT_PTR TIMER_CAPTURE_PHONE   = 2;
constexpr UINT_PTR TIMER_CAPTURE_TV      = 3;

// Target 0: Native GTA VI 1.0.2.1 3D phone glass texture dimensions & format
constexpr UINT PHONE_TEX_W = 512;
constexpr UINT PHONE_TEX_H = 1024;
constexpr UINT PHONE_ROW_PITCH = PHONE_TEX_W * 4; // 2048 bytes (exact multiple of 256)
constexpr size_t PHONE_TEX_BYTES = static_cast<size_t>(PHONE_ROW_PITCH) * PHONE_TEX_H;
constexpr DXGI_FORMAT PHONE_FMT = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;

// Target 1: In-Game TV sentinel render target dimensions (allocated via _ALLOCATE_RENDER_TARGET(1280, 722, 28, 0))
// Distinct from ViceTV's 1280x1082 so both mods never collide.
constexpr UINT TV_TEX_W = 1280;
constexpr UINT TV_TEX_H = 722;
constexpr UINT TV_ROW_PITCH = TV_TEX_W * 4; // 5120 bytes (exact multiple of 256)
constexpr size_t TV_TEX_BYTES = static_cast<size_t>(TV_ROW_PITCH) * TV_TEX_H;
constexpr DXGI_FORMAT TV_FMT = DXGI_FORMAT_R8G8B8A8_UNORM;

// Offscreen WebView2 portrait viewport for 3D Phone (exact 1:2 ratio)
constexpr int PHONE_WEB_W = 460;
constexpr int PHONE_WEB_H = 920;

// Offscreen WebView2 widescreen 16:9 viewport for In-Game TV (854x480 for ~2.25x faster capture)
constexpr int TV_WEB_W = 854;
constexpr int TV_WEB_H = 480;

constexpr const wchar_t* URL_PHONE_YOUTUBE = L"https://m.youtube.com";
constexpr const wchar_t* URL_PHONE_TIKTOK  = L"https://www.tiktok.com";
constexpr const wchar_t* URL_PHONE_TWITCH  = L"https://m.twitch.tv";

constexpr const wchar_t* URL_TV_YOUTUBE    = L"https://www.youtube.com";
constexpr const wchar_t* URL_TV_TWITCH     = L"https://www.twitch.tv";
constexpr const wchar_t* URL_TV_TIKTOK     = L"https://www.tiktok.com";

constexpr const wchar_t* URL_LOGIN_YOUTUBE = L"https://accounts.google.com/ServiceLogin?service=youtube&continue=https://m.youtube.com";
constexpr const wchar_t* URL_LOGIN_TIKTOK  = L"https://www.tiktok.com/login";
constexpr const wchar_t* URL_LOGIN_TWITCH  = L"https://www.twitch.tv/login";

constexpr const wchar_t* INIT_PAGE_SCRIPT =
    L"(function(){"
    L"if(window.__gtaPhoneInit)return;window.__gtaPhoneInit=true;"
    L"window.__gtaPhoneVol=0.8;window.__gtaPhoneMuted=false;"
    L"function applyVol(){"
    L"  var v=window.__gtaPhoneMuted?0:window.__gtaPhoneVol;"
    L"  document.querySelectorAll('video,audio').forEach(function(m){"
    L"    try{if(Math.abs(m.volume-v)>0.01)m.volume=v;m.muted=window.__gtaPhoneMuted||(v<=0.001);}catch(e){}"
    L"  });"
    L"}"
    L"window.__gtaPhoneSetVol=function(v,muted){window.__gtaPhoneVol=Math.max(0,Math.min(1,v));window.__gtaPhoneMuted=!!muted;applyVol();};"
    L"document.addEventListener('play',applyVol,true);"
    L"document.addEventListener('loadedmetadata',applyVol,true);"
    L"setInterval(function(){"
    L"  applyVol();"
    L"  try{"
    L"    var host=location.hostname||'';"
    L"    if(host.indexOf('tiktok')!==-1){"
    L"      var dlgs=document.querySelectorAll('[role=\"dialog\"],[class*=\"Modal\" i],[class*=\"Banner\" i]');"
    L"      dlgs.forEach(function(dlg){"
    L"        var dtxt=(dlg.textContent||'').toLowerCase();"
    L"        var isAppNag=dtxt.indexOf('experiencia completa en la aplicaci')!==-1||dtxt.indexOf('full app experience')!==-1||dtxt.indexOf('get the full app')!==-1||dtxt.indexOf('open tiktok')!==-1;"
    L"        if(!isAppNag)return;"
    L"        var isLogin=dtxt.indexOf('iniciar sesi')!==-1||dtxt.indexOf('log in')!==-1||dtxt.indexOf('sign in')!==-1||dtxt.indexOf('qr')!==-1||dtxt.indexOf('contrase')!==-1||dtxt.indexOf('password')!==-1||dtxt.indexOf('tel\\u00e9fono')!==-1||dtxt.indexOf('telefono')!==-1||dtxt.indexOf('phone')!==-1||dtxt.indexOf('email')!==-1||dtxt.indexOf('correo')!==-1||dtxt.indexOf('c\\u00f3digo')!==-1||dtxt.indexOf('codigo')!==-1||dtxt.indexOf('code')!==-1;"
    L"        if(isLogin)return;"
    L"        var closeBtns=dlg.querySelectorAll('[data-e2e=\"modal-close-inner-button\"],button[aria-label*=\"Close\" i],button[aria-label*=\"Cerrar\" i],button');"
    L"        closeBtns.forEach(function(b){"
    L"          var txt=(b.textContent||'').trim().toLowerCase();"
    L"          var lbl=(b.getAttribute('aria-label')||'').toLowerCase();"
    L"          if(txt==='x'||txt==='\\u00d7'||txt.indexOf('ahora no')!==-1||txt.indexOf('not now')!==-1||b.getAttribute('data-e2e')==='modal-close-inner-button'||lbl.indexOf('close')!==-1||lbl.indexOf('cerrar')!==-1){b.click();}"
    L"        });"
    L"      });"
    L"    }"
    L"    if(host.indexOf('twitch')!==-1){"
    L"      var twBtns=document.querySelectorAll('button[data-a-target=\"consent-banner-accept\"],button[aria-label*=\"Close\" i],button[aria-label*=\"Dismiss\" i]');"
    L"      twBtns.forEach(function(b){"
    L"        var txt=(b.textContent||'').trim().toLowerCase();"
    L"        if(b.getAttribute('data-a-target')==='consent-banner-accept'||txt.indexOf('continue in browser')!==-1||txt.indexOf('continuar en el navegador')!==-1||txt.indexOf('not now')!==-1){b.click();}"
    L"      });"
    L"    }"
    L"  }catch(e){}"
    L"},400);"
    L"window.__gtaPhoneScroll=function(dir){"
    L"  try{"
    L"    var host=location.hostname||'';"
    L"    var isTikTok=host.indexOf('tiktok')!==-1;"
    L"    var isShorts=(location.pathname||'').indexOf('/shorts')!==-1;"
    L"    if(isTikTok){"
    L"      var sel=dir>0?'button[data-e2e=\"arrow-right\"],button[aria-label*=\"next\" i],button[aria-label*=\"siguiente\" i]':'button[data-e2e=\"arrow-left\"],button[aria-label*=\"prev\" i],button[aria-label*=\"anterior\" i]';"
    L"      var btn=document.querySelector(sel);"
    L"      if(btn){btn.click();return;}"
    L"    }"
    L"    var key=dir>0?'ArrowDown':'ArrowUp';var code=dir>0?40:38;"
    L"    var target=document.activeElement||document.body;"
    L"    ['keydown','keyup'].forEach(function(tp){"
    L"      var ev=new KeyboardEvent(tp,{key:key,code:key,keyCode:code,which:code,bubbles:true,cancelable:true});"
    L"      target.dispatchEvent(ev);document.dispatchEvent(ev);window.dispatchEvent(ev);"
    L"    });"
    L"    var dy=dir*(isTikTok||isShorts?Math.max(500,Math.round(window.innerHeight*0.92)):420);"
    L"    var centerEl=document.elementFromPoint(window.innerWidth/2,window.innerHeight/2)||document.body;"
    L"    centerEl.dispatchEvent(new WheelEvent('wheel',{deltaY:dy,bubbles:true,cancelable:true}));"
    L"    var scroller=null,bestH=0,cur=centerEl;"
    L"    while(cur&&cur!==document.documentElement){"
    L"      var st=getComputedStyle(cur);"
    L"      if((st.overflowY==='auto'||st.overflowY==='scroll')&&cur.scrollHeight>cur.clientHeight+40){"
    L"        if(cur.scrollHeight>bestH){bestH=cur.scrollHeight;scroller=cur;}"
    L"      }"
    L"      cur=cur.parentElement;"
    L"    }"
    L"    if(scroller){scroller.scrollBy({top:dy,behavior:'smooth'});}"
    L"    window.scrollBy({top:dy,behavior:'smooth'});"
    L"  }catch(e){}"
    L"};"
    L"window.__gtaPhoneType=function(ch,special){"
    L"  try{"
    L"    var el=document.activeElement;"
    L"    if(!el||(el.tagName!=='INPUT'&&el.tagName!=='TEXTAREA'&&!el.isContentEditable)){"
    L"      el=document.querySelector('input[type=\"search\"],input[name=\"search_query\"],input[data-e2e=\"search-user-input\"],input[aria-label*=\"Search\" i],input[type=\"text\"],input:not([type=\"hidden\"])');"
    L"      if(el)el.focus();"
    L"    }"
    L"    if(!el)return;"
    L"    if(special==='ENTER'){"
    L"      ['keydown','keypress','keyup'].forEach(function(tp){"
    L"        el.dispatchEvent(new KeyboardEvent(tp,{key:'Enter',code:'Enter',keyCode:13,which:13,bubbles:true,cancelable:true}));"
    L"      });"
    L"      if(el.form){try{el.form.requestSubmit?el.form.requestSubmit():el.form.submit();}catch(e){}}"
    L"      return;"
    L"    }"
    L"    var proto=el.tagName==='TEXTAREA'?HTMLTextAreaElement.prototype:HTMLInputElement.prototype;"
    L"    var desc=Object.getOwnPropertyDescriptor(proto,'value');"
    L"    var val=(el.value!==undefined)?String(el.value):'';"
    L"    if(special==='BACK'){val=val.slice(0,-1);}else if(ch){val+=ch;}"
    L"    if(desc&&desc.set){desc.set.call(el,val);}else if(el.value!==undefined){el.value=val;}"
    L"    el.dispatchEvent(new InputEvent('input',{bubbles:true,data:special==='BACK'?null:ch,inputType:special==='BACK'?'deleteContentBackward':'insertText'}));"
    L"    el.dispatchEvent(new Event('change',{bubbles:true}));"
    L"  }catch(e){}"
    L"};"
    L"})();";

// In-TV YouTube viewport-only fullscreen helper (injected ONLY into tv_yt, never phone or PC monitor)
constexpr const wchar_t* TV_YT_FULLSCREEN_SCRIPT =
    L"(function(){"
    L"if(window.__gtaTvFsInit)return;window.__gtaTvFsInit=true;"
    L"window.__gtaTvFsActive=false;"
    L"try{window.__gtaTvAutoFs=(sessionStorage.getItem('__gta_tv_autofs')==='1');}catch(e){window.__gtaTvAutoFs=false;}"
    L"function isWatch(){return (location.pathname||'').indexOf('/watch')===0;}"
    L"function setFs(on){"
    L"  try{"
    L"    if(on&&!isWatch())on=false;"
    L"    var st=document.getElementById('__gta_tv_fs_style');"
    L"    if(on){"
    L"      if(!st){"
    L"        st=document.createElement('style');"
    L"        st.id='__gta_tv_fs_style';"
    L"        st.textContent="
    L"          'html,body{overflow:hidden!important;background:#000!important;}'"
    L"          +'#masthead-container,ytd-masthead,#secondary,#below,#chat-container,tp-yt-app-drawer,#guide{display:none!important;}'"
    L"          +'#movie_player,.html5-video-container,video.html5-main-video{position:fixed!important;inset:0!important;top:0!important;left:0!important;width:100vw!important;height:100vh!important;max-width:100vw!important;max-height:100vh!important;z-index:2147483647!important;background:#000!important;object-fit:contain!important;}'"
    L"          +'#movie_player .ytp-chrome-bottom{width:calc(100vw - 24px)!important;left:12px!important;}';"
    L"        (document.head||document.documentElement).appendChild(st);"
    L"      }"
    L"    }else if(st){"
    L"      st.remove();"
    L"    }"
    L"    window.__gtaTvFsActive=!!on;"
    L"    window.dispatchEvent(new Event('resize'));"
    L"  }catch(e){}"
    L"}"
    L"window.__gtaTvFullscreen=function(mode){"
    L"  if(mode==='on'||mode===true){setFs(true);}"
    L"  else if(mode==='off'||mode===false){setFs(false);}"
    L"  else{setFs(!window.__gtaTvFsActive);}"
    L"};"
    L"window.__gtaTvSetAutoFs=function(enabled){"
    L"  window.__gtaTvAutoFs=!!enabled;"
    L"  try{sessionStorage.setItem('__gta_tv_autofs',window.__gtaTvAutoFs?'1':'0');}catch(e){}"
    L"  if(window.__gtaTvAutoFs&&isWatch()){setFs(true);}"
    L"};"
    L"var lastHref=location.href;"
    L"function checkNav(force){"
    L"  var w=isWatch();"
    L"  if(!w&&window.__gtaTvFsActive){setFs(false);}"
    L"  else if(w&&window.__gtaTvAutoFs&&!window.__gtaTvFsActive&&(force||location.href!==lastHref)){setFs(true);}"
    L"  lastHref=location.href;"
    L"}"
    L"window.addEventListener('yt-navigate-finish',function(){checkNav(true);});"
    L"window.addEventListener('popstate',function(){checkNav(true);});"
    L"setInterval(function(){"
    L"  if(location.href!==lastHref||(!isWatch()&&window.__gtaTvFsActive)){checkNav(false);}"
    L"},500);"
    L"if(document.readyState==='loading'){"
    L"  document.addEventListener('DOMContentLoaded',function(){if(window.__gtaTvAutoFs&&isWatch())setFs(true);});"
    L"}else if(window.__gtaTvAutoFs&&isWatch()){"
    L"  setFs(true);"
    L"}"
    L"})();";

// ============================================================================
// Logging helpers
// ============================================================================

const vise_host_api_v1* g_host = nullptr;

void log_info(const std::string& msg) {
    if (g_host && g_host->log) {
        vise_str_view_t sv{msg.data(), msg.size()};
        g_host->log(g_host->ctx, VISE_LOG_INFO, sv);
    }
}

void log_err(const std::string& msg) {
    if (g_host && g_host->log) {
        vise_str_view_t sv{msg.data(), msg.size()};
        g_host->log(g_host->ctx, VISE_LOG_ERROR, sv);
    }
}

// ============================================================================
// Dual-Target D3D12 SRV Redirection Engine (3D Phone Glass + In-Game TV RT)
// ============================================================================

namespace screen_gpu {

enum ScreenKind : int {
    KIND_NONE  = -1,
    KIND_PHONE = 0, // 512x1024 RGBA8_SRGB
    KIND_TV    = 1  // 1280x722 RGBA8_UNORM / RGBA8_SRGB sentinel RT
};

constexpr size_t SLOT_CBV         = 17;
constexpr size_t SLOT_SRV         = 18;
constexpr size_t SLOT_UAV         = 19;
constexpr size_t SLOT_COPY        = 23;
constexpr size_t SLOT_COPY_SIMPLE = 24;

constexpr size_t MAX_SCREENS = 24;
constexpr size_t MAX_VIEWS   = 6144;

using CbvFn        = void(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
using SrvFn        = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
using UavFn        = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
using CopyFn       = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE);
using CopySimpleFn = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);

std::atomic<void*> g_orig[5]{nullptr, nullptr, nullptr, nullptr, nullptr};
std::atomic<size_t> g_step{0};
std::atomic<size_t> g_view_count{0};
std::atomic<size_t> g_low{SIZE_MAX};
std::atomic<size_t> g_high{0};
std::atomic<void*> g_active_screen[2]{nullptr, nullptr};
std::atomic<void*> g_our_texture[2]{nullptr, nullptr};
std::atomic<bool> g_installed{false};
std::atomic<bool> g_logged_screen[2]{false, false};

struct TrackedView {
    uintptr_t screen = 0;
    ScreenKind kind = KIND_NONE;
    bool has_desc = false;
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    bool copied = false;
};

struct TrackedScreen {
    ID3D12Resource* tex = nullptr; // AddRef'd
    ScreenKind kind = KIND_NONE;
    std::chrono::steady_clock::time_point last;
};

std::mutex g_known_mtx;
std::vector<TrackedScreen> g_screens;
std::map<size_t, TrackedView> g_views;

inline ScreenKind classify_resource(const D3D12_RESOURCE_DESC& d) {
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        d.DepthOrArraySize != 1 ||
        d.MipLevels != 1 ||
        d.SampleDesc.Count != 1) {
        return KIND_NONE;
    }
    if (d.Width == PHONE_TEX_W &&
        d.Height == PHONE_TEX_H &&
        d.Format == PHONE_FMT &&
        d.Flags == D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) {
        return KIND_PHONE;
    }
    if (d.Width == TV_TEX_W &&
        d.Height == TV_TEX_H &&
        (d.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
         d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
         d.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS)) {
        return KIND_TV;
    }
    return KIND_NONE;
}

inline D3D12_SHADER_RESOURCE_VIEW_DESC make_our_srv_desc(ScreenKind kind, const TrackedView* tv_opt) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    if (kind == KIND_PHONE) {
        d.Format = PHONE_FMT;
    } else {
        DXGI_FORMAT fmt = TV_FMT;
        if (tv_opt && tv_opt->has_desc &&
            (tv_opt->desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
             tv_opt->desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) {
            fmt = tv_opt->desc.Format;
        }
        d.Format = fmt;
    }
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1;
    return d;
}

inline bool is_our_texture(ID3D12Resource* res) {
    return res == g_our_texture[KIND_PHONE].load(std::memory_order_acquire) ||
           res == g_our_texture[KIND_TV].load(std::memory_order_acquire);
}

inline bool is_near(size_t start, size_t end) {
    return g_view_count.load(std::memory_order_acquire) != 0 &&
           end > g_low.load(std::memory_order_acquire) &&
           start <= g_high.load(std::memory_order_acquire);
}

inline void forget_range_locked(size_t start, size_t end) {
    auto it = g_views.lower_bound(start);
    while (it != g_views.end() && it->first < end) {
        it = g_views.erase(it);
    }
    g_view_count.store(g_views.size(), std::memory_order_release);
}

inline void remember_view_locked(size_t at, const TrackedView& v) {
    if (g_views.size() >= MAX_VIEWS && g_views.find(at) == g_views.end() && !g_views.empty()) {
        g_views.erase(g_views.begin());
    }
    g_views[at] = v;
    size_t cur_low = g_low.load(std::memory_order_relaxed);
    while (at < cur_low && !g_low.compare_exchange_weak(cur_low, at, std::memory_order_acq_rel)) {}
    size_t cur_high = g_high.load(std::memory_order_relaxed);
    while (at > cur_high && !g_high.compare_exchange_weak(cur_high, at, std::memory_order_acq_rel)) {}
    g_view_count.store(g_views.size(), std::memory_order_release);
}

inline bool only_our_ref(ID3D12Resource* res) {
    res->AddRef();
    return res->Release() == 1;
}

void track_screen_locked(ID3D12Resource* res, ScreenKind kind) {
    auto now = std::chrono::steady_clock::now();
    for (auto& s : g_screens) {
        if (s.tex == res) {
            s.last = now;
            return;
        }
    }
    void* shown0 = g_active_screen[KIND_PHONE].load(std::memory_order_acquire);
    void* shown1 = g_active_screen[KIND_TV].load(std::memory_order_acquire);
    std::vector<uintptr_t> gone;
    for (auto& s : g_screens) {
        if (s.tex != shown0 && s.tex != shown1 && only_our_ref(s.tex)) {
            gone.push_back(reinterpret_cast<uintptr_t>(s.tex));
        }
    }
    if (gone.empty() && g_screens.size() >= MAX_SCREENS) {
        TrackedScreen* oldest = nullptr;
        for (auto& s : g_screens) {
            if (s.tex != shown0 && s.tex != shown1 && (!oldest || s.last < oldest->last)) oldest = &s;
        }
        if (oldest) gone.push_back(reinterpret_cast<uintptr_t>(oldest->tex));
    }
    if (!gone.empty()) {
        for (auto it = g_views.begin(); it != g_views.end(); ) {
            if (std::find(gone.begin(), gone.end(), it->second.screen) != gone.end()) it = g_views.erase(it);
            else ++it;
        }
        for (auto it = g_screens.begin(); it != g_screens.end(); ) {
            if (std::find(gone.begin(), gone.end(), reinterpret_cast<uintptr_t>(it->tex)) != gone.end()) {
                it->tex->Release();
                it = g_screens.erase(it);
            } else {
                ++it;
            }
        }
        g_view_count.store(g_views.size(), std::memory_order_release);
    }
    res->AddRef();
    g_screens.push_back({res, kind, now});
    if (!g_logged_screen[kind].exchange(true, std::memory_order_relaxed)) {
        if (kind == KIND_PHONE) {
            log_info("[phone_web] 3D phone glass texture detected (512x1024 RGBA8_SRGB)!");
        } else {
            log_info("[phone_web] In-game TV sentinel render target detected (1280x722 RGBA8)!");
        }
    }
}

inline ID3D12Resource* get_replacement(uintptr_t screen, ScreenKind kind) {
    if (kind != KIND_PHONE && kind != KIND_TV) return nullptr;
    void* s = g_active_screen[kind].load(std::memory_order_acquire);
    if (s && reinterpret_cast<uintptr_t>(s) == screen) {
        return static_cast<ID3D12Resource*>(g_our_texture[kind].load(std::memory_order_acquire));
    }
    return nullptr;
}

inline void call_orig_srv(ID3D12Device* dev, ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    auto fn = reinterpret_cast<SrvFn>(g_orig[1].load(std::memory_order_acquire));
    fn(dev, res, desc, at);
}

void STDMETHODCALLTYPE hook_cbv(ID3D12Device* dev, const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    auto fn = reinterpret_cast<CbvFn>(g_orig[0].load(std::memory_order_acquire));
    fn(dev, desc, at);
    if (is_near(at.ptr, at.ptr + 1)) {
        std::lock_guard<std::mutex> lk(g_known_mtx);
        forget_range_locked(at.ptr, at.ptr + 1);
    }
}

void STDMETHODCALLTYPE hook_uav(ID3D12Device* dev, ID3D12Resource* res, ID3D12Resource* cnt, const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    auto fn = reinterpret_cast<UavFn>(g_orig[2].load(std::memory_order_acquire));
    fn(dev, res, cnt, desc, at);
    if (is_near(at.ptr, at.ptr + 1)) {
        std::lock_guard<std::mutex> lk(g_known_mtx);
        forget_range_locked(at.ptr, at.ptr + 1);
    }
}

void STDMETHODCALLTYPE hook_srv(ID3D12Device* dev, ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    if (res && !is_our_texture(res)) {
        D3D12_RESOURCE_DESC rd = res->GetDesc();
        ScreenKind kind = classify_resource(rd);
        if (kind != KIND_NONE) {
            TrackedView tv{};
            tv.screen = reinterpret_cast<uintptr_t>(res);
            tv.kind = kind;
            if (desc) { tv.has_desc = true; tv.desc = *desc; }
            tv.copied = false;
            {
                std::lock_guard<std::mutex> lk(g_known_mtx);
                track_screen_locked(res, kind);
                remember_view_locked(at.ptr, tv);
            }
            ID3D12Resource* ours = get_replacement(reinterpret_cast<uintptr_t>(res), kind);
            if (ours) {
                auto our_desc = make_our_srv_desc(kind, &tv);
                call_orig_srv(dev, ours, &our_desc, at);
            } else {
                call_orig_srv(dev, res, desc, at);
            }
            return;
        }
    }
    if (is_near(at.ptr, at.ptr + 1)) {
        std::lock_guard<std::mutex> lk(g_known_mtx);
        forget_range_locked(at.ptr, at.ptr + 1);
    }
    call_orig_srv(dev, res, desc, at);
}

void STDMETHODCALLTYPE hook_copy_simple(ID3D12Device* dev, UINT n, D3D12_CPU_DESCRIPTOR_HANDLE dst, D3D12_CPU_DESCRIPTOR_HANDLE src, D3D12_DESCRIPTOR_HEAP_TYPE kind_heap) {
    auto fn = reinterpret_cast<CopySimpleFn>(g_orig[4].load(std::memory_order_acquire));
    fn(dev, n, dst, src, kind_heap);
    size_t span = static_cast<size_t>(n) * g_step.load(std::memory_order_relaxed);
    if (kind_heap != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || span == 0 ||
        !(is_near(src.ptr, src.ptr + span) || is_near(dst.ptr, dst.ptr + span))) {
        return;
    }
    struct RebindItem {
        size_t at;
        ID3D12Resource* ours;
        TrackedView view;
    };
    std::vector<RebindItem> rebind;
    {
        std::lock_guard<std::mutex> lk(g_known_mtx);
        std::vector<std::pair<size_t, TrackedView>> found;
        for (auto it = g_views.lower_bound(src.ptr); it != g_views.end() && it->first < src.ptr + span; ++it) {
            TrackedView copy_v = it->second;
            copy_v.copied = true;
            found.push_back({dst.ptr + (it->first - src.ptr), copy_v});
        }
        forget_range_locked(dst.ptr, dst.ptr + span);
        auto now = std::chrono::steady_clock::now();
        for (auto& [at, v] : found) {
            remember_view_locked(at, v);
            for (auto& s : g_screens) {
                if (reinterpret_cast<uintptr_t>(s.tex) == v.screen) { s.last = now; break; }
            }
            if (ID3D12Resource* ours = get_replacement(v.screen, v.kind)) {
                rebind.push_back({at, ours, v});
            }
        }
    }
    for (auto& item : rebind) {
        auto our_desc = make_our_srv_desc(item.view.kind, &item.view);
        D3D12_CPU_DESCRIPTOR_HANDLE h{item.at};
        call_orig_srv(dev, item.ours, &our_desc, h);
    }
}

void STDMETHODCALLTYPE hook_copy(ID3D12Device* dev, UINT dn, const D3D12_CPU_DESCRIPTOR_HANDLE* dst, const UINT* ds, UINT sn, const D3D12_CPU_DESCRIPTOR_HANDLE* src, const UINT* ss, D3D12_DESCRIPTOR_HEAP_TYPE kind_heap) {
    auto fn = reinterpret_cast<CopyFn>(g_orig[3].load(std::memory_order_acquire));
    fn(dev, dn, dst, ds, sn, src, ss, kind_heap);
    if (kind_heap != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !dst || g_view_count.load(std::memory_order_acquire) == 0) {
        return;
    }
    size_t step = g_step.load(std::memory_order_relaxed);
    for (UINT i = 0; i < dn; ++i) {
        size_t cnt = ds ? static_cast<size_t>(ds[i]) : 1;
        size_t a = dst[i].ptr;
        size_t b = a + cnt * step;
        if (is_near(a, b)) {
            std::lock_guard<std::mutex> lk(g_known_mtx);
            forget_range_locked(a, b);
        }
    }
}

bool swap_vtable_slot(void** slot, void* new_fn, std::atomic<void*>& keep) {
    DWORD old_prot = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_prot)) return false;
    keep.store(*slot, std::memory_order_seq_cst);
    reinterpret_cast<std::atomic<void*>*>(slot)->store(new_fn, std::memory_order_seq_cst);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old_prot, &ignored);
    return true;
}

void pin_self_module() {
    HMODULE mod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&pin_self_module),
        &mod);
}

bool install_hooks() {
    if (g_installed.load(std::memory_order_acquire)) return true;

    using D3D12CreateDeviceFn = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
    if (!d3d12) return false;
    auto create_dev = reinterpret_cast<D3D12CreateDeviceFn>(GetProcAddress(d3d12, "D3D12CreateDevice"));
    if (!create_dev) return false;

    ID3D12Device* dev = nullptr;
    if (FAILED(create_dev(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, reinterpret_cast<void**>(&dev))) || !dev) {
        return false;
    }

    g_step.store(static_cast<size_t>(dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)), std::memory_order_release);
    pin_self_module();

    void** vtbl = *reinterpret_cast<void***>(dev);
    bool ok =
        swap_vtable_slot(&vtbl[SLOT_COPY_SIMPLE], reinterpret_cast<void*>(&hook_copy_simple), g_orig[4]) &&
        swap_vtable_slot(&vtbl[SLOT_COPY],        reinterpret_cast<void*>(&hook_copy),        g_orig[3]) &&
        swap_vtable_slot(&vtbl[SLOT_CBV],         reinterpret_cast<void*>(&hook_cbv),         g_orig[0]) &&
        swap_vtable_slot(&vtbl[SLOT_UAV],         reinterpret_cast<void*>(&hook_uav),         g_orig[2]) &&
        swap_vtable_slot(&vtbl[SLOT_SRV],         reinterpret_cast<void*>(&hook_srv),         g_orig[1]);

    if (!ok) {
        dev->Release();
        log_err("[phone_web] Failed to patch ID3D12Device vtable");
        return false;
    }
    // Intentionally keep `dev` alive so D3D12 stays loaded while hooks are active
    g_installed.store(true, std::memory_order_release);
    log_info("[phone_web] ID3D12Device hooks installed (3D Phone 512x1024 + In-Game TV 1280x722)");
    return true;
}

size_t rewrite_screen_views(uintptr_t screen_addr, ScreenKind kind, ID3D12Resource* ours) {
    ID3D12Resource* game_tex = nullptr;
    std::vector<std::pair<size_t, TrackedView>> views;
    {
        std::lock_guard<std::mutex> lk(g_known_mtx);
        for (auto& s : g_screens) {
            if (reinterpret_cast<uintptr_t>(s.tex) == screen_addr) {
                game_tex = s.tex;
                game_tex->AddRef();
                break;
            }
        }
        if (!game_tex) return 0;
        for (auto& [at, v] : g_views) {
            if (v.screen == screen_addr) views.push_back({at, v});
        }
    }
    ID3D12Device* dev = nullptr;
    if (FAILED(game_tex->GetDevice(IID_ID3D12Device, reinterpret_cast<void**>(&dev))) || !dev) {
        game_tex->Release();
        return 0;
    }
    for (int pass = 0; pass < 2; ++pass) {
        bool want_copied = (pass == 1);
        for (auto& [at, v] : views) {
            if (v.copied != want_copied) continue;
            D3D12_CPU_DESCRIPTOR_HANDLE h{at};
            if (ours) {
                auto our_desc = make_our_srv_desc(kind, &v);
                call_orig_srv(dev, ours, &our_desc, h);
            } else {
                call_orig_srv(dev, game_tex, v.has_desc ? &v.desc : nullptr, h);
            }
        }
    }
    dev->Release();
    game_tex->Release();
    return views.size();
}

struct CopyUploader {
    static constexpr UINT kUploadSlots = 2;

    struct UploadSlot {
        ID3D12CommandAllocator* alloc = nullptr;
        ID3D12Resource* upload = nullptr;
        uint8_t* mapped = nullptr;
        uint64_t fence_val = 0;
    };

    uintptr_t device_addr = 0;
    UINT tex_w = 0;
    UINT tex_h = 0;
    UINT row_pitch = 0;
    size_t tex_bytes = 0;
    DXGI_FORMAT resource_fmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT copy_fmt = DXGI_FORMAT_UNKNOWN;

    ID3D12CommandQueue* queue = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE event = nullptr;
    uint64_t next_fence = 0;
    UINT slot_idx = 0;
    UploadSlot slots[kUploadSlots]{};
    ID3D12Resource* texture = nullptr;

    ~CopyUploader() {
        for (UINT i = 0; i < kUploadSlots; ++i) {
            if (slots[i].upload) {
                if (slots[i].mapped) { slots[i].upload->Unmap(0, nullptr); slots[i].mapped = nullptr; }
                slots[i].upload->Release();
                slots[i].upload = nullptr;
            }
            if (slots[i].alloc) { slots[i].alloc->Release(); slots[i].alloc = nullptr; }
        }
        if (texture) { texture->Release(); texture = nullptr; }
        if (list) { list->Release(); list = nullptr; }
        if (fence) { fence->Release(); fence = nullptr; }
        if (event) { CloseHandle(event); event = nullptr; }
        if (queue) { queue->Release(); queue = nullptr; }
    }

    bool init(ID3D12Device* dev, UINT w, UINT h, DXGI_FORMAT res_fmt, DXGI_FORMAT cp_fmt) {
        device_addr = reinterpret_cast<uintptr_t>(dev);
        tex_w = w;
        tex_h = h;
        row_pitch = w * 4;
        tex_bytes = static_cast<size_t>(row_pitch) * h;
        resource_fmt = res_fmt;
        copy_fmt = cp_fmt;

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_COPY;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_ID3D12CommandQueue, reinterpret_cast<void**>(&queue)))) return false;

        D3D12_HEAP_PROPERTIES up_heap{};
        up_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        up_heap.CreationNodeMask = 1;
        up_heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC up_desc{};
        up_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        up_desc.Width = tex_bytes;
        up_desc.Height = 1;
        up_desc.DepthOrArraySize = 1;
        up_desc.MipLevels = 1;
        up_desc.SampleDesc.Count = 1;
        up_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        for (UINT i = 0; i < kUploadSlots; ++i) {
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_ID3D12CommandAllocator, reinterpret_cast<void**>(&slots[i].alloc)))) return false;
            if (FAILED(dev->CreateCommittedResource(&up_heap, D3D12_HEAP_FLAG_NONE, &up_desc,
                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_ID3D12Resource, reinterpret_cast<void**>(&slots[i].upload)))) return false;
            D3D12_RANGE empty_r{0, 0};
            void* p = nullptr;
            if (FAILED(slots[i].upload->Map(0, &empty_r, &p)) || !p) return false;
            slots[i].mapped = static_cast<uint8_t*>(p);
            slots[i].fence_val = 0;
        }

        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, slots[0].alloc, nullptr, IID_ID3D12GraphicsCommandList, reinterpret_cast<void**>(&list)))) return false;
        list->Close();
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence, reinterpret_cast<void**>(&fence)))) return false;
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) return false;

        D3D12_HEAP_PROPERTIES def_heap{};
        def_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        def_heap.CreationNodeMask = 1;
        def_heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC tex_desc{};
        tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex_desc.Width = tex_w;
        tex_desc.Height = tex_h;
        tex_desc.DepthOrArraySize = 1;
        tex_desc.MipLevels = 1;
        tex_desc.Format = resource_fmt;
        tex_desc.SampleDesc.Count = 1;
        tex_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &tex_desc,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_ID3D12Resource, reinterpret_cast<void**>(&texture)))) return false;
        return true;
    }

    bool upload_rgba(const uint8_t* rgba) {
        if (!rgba || !texture || !list || !queue || !fence) return false;

        UploadSlot& s = slots[slot_idx];
        if (!s.mapped || !s.upload || !s.alloc) return false;

        // Only wait if this older upload slot is still in flight on the GPU
        if (s.fence_val != 0 && fence->GetCompletedValue() < s.fence_val) {
            if (FAILED(fence->SetEventOnCompletion(s.fence_val, event))) return false;
            if (WaitForSingleObject(event, 200) != WAIT_OBJECT_0) return false;
        }

        // Direct RGBA copy (no CPU B<->R swizzle loop; WIC outputs 32bppRGBA directly)
        std::memcpy(s.mapped, rgba, tex_bytes);

        if (FAILED(s.alloc->Reset())) return false;
        if (FAILED(list->Reset(s.alloc, nullptr))) return false;

        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = texture;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = s.upload;
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Offset = 0;
        src.PlacedFootprint.Footprint.Format = copy_fmt;
        src.PlacedFootprint.Footprint.Width = tex_w;
        src.PlacedFootprint.Footprint.Height = tex_h;
        src.PlacedFootprint.Footprint.Depth = 1;
        src.PlacedFootprint.Footprint.RowPitch = row_pitch;

        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        if (FAILED(list->Close())) return false;

        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        ++next_fence;
        if (FAILED(queue->Signal(fence, next_fence))) return false;
        s.fence_val = next_fence;
        slot_idx = (slot_idx + 1) % kUploadSlots;
        return true;
    }
};

class ScreenSurface {
public:
    ScreenSurface(ScreenKind kind, UINT w, UINT h, DXGI_FORMAT res_fmt, DXGI_FORMAT cp_fmt)
        : kind_(kind), w_(w), h_(h), res_fmt_(res_fmt), cp_fmt_(cp_fmt) {}

    bool show(const uint8_t* rgba_opt) {
        ID3D12Resource* screen = pick_current_screen();
        if (!screen) {
            hide();
            return false;
        }
        ID3D12Device* dev = nullptr;
        if (FAILED(screen->GetDevice(IID_ID3D12Device, reinterpret_cast<void**>(&dev))) || !dev) {
            screen->Release();
            return false;
        }
        if (!gpu_ || gpu_->device_addr != reinterpret_cast<uintptr_t>(dev)) {
            hide();
            auto* next = new CopyUploader();
            if (!next->init(dev, w_, h_, res_fmt_, cp_fmt_)) {
                delete next;
                dev->Release();
                screen->Release();
                return false;
            }
            gpu_ = next;
        }
        dev->Release();

        if (rgba_opt) {
            gpu_->upload_rgba(rgba_opt);
        }
        if (gpu_->next_fence == 0) {
            screen->Release();
            return false;
        }

        uintptr_t s_addr = reinterpret_cast<uintptr_t>(screen);
        if (shown_ != s_addr) {
            hide();
            g_our_texture[kind_].store(gpu_->texture, std::memory_order_release);
            g_active_screen[kind_].store(screen, std::memory_order_release);
            shown_ = s_addr;
            if (rewrite_screen_views(shown_, kind_, gpu_->texture) == 0) {
                hide();
                screen->Release();
                return false;
            }
            if (!logged_active_) {
                logged_active_ = true;
                if (kind_ == KIND_PHONE) {
                    log_info("[phone_web] Live WebView2 is now drawing on the 3D phone glass!");
                } else {
                    log_info("[phone_web] Live WebView2 is now drawing on the in-game TV screen!");
                }
            }
        }
        screen->Release();
        return true;
    }

    void hide() {
        if (shown_ != 0) {
            g_active_screen[kind_].store(nullptr, std::memory_order_release);
            rewrite_screen_views(shown_, kind_, nullptr);
            shown_ = 0;
        }
    }

    bool is_shown() const {
        return shown_ != 0;
    }

private:
    ID3D12Resource* pick_current_screen() {
        std::lock_guard<std::mutex> lk(g_known_mtx);
        TrackedScreen* best = nullptr;
        for (auto& s : g_screens) {
            if (s.kind != kind_) continue;
            uintptr_t addr = reinterpret_cast<uintptr_t>(s.tex);
            bool has_view = false;
            for (auto& [_, v] : g_views) {
                if (v.screen == addr) { has_view = true; break; }
            }
            if (has_view && (!best || s.last > best->last)) best = &s;
        }
        if (!best) return nullptr;
        best->tex->AddRef();
        return best->tex;
    }

    ScreenKind kind_;
    UINT w_;
    UINT h_;
    DXGI_FORMAT res_fmt_;
    DXGI_FORMAT cp_fmt_;
    CopyUploader* gpu_ = nullptr;
    uintptr_t shown_ = 0;
    bool logged_active_ = false;
};

} // namespace screen_gpu

// ============================================================================
// Compact 5x7 Bitmap Font for In-Game TV Channel OSD Banner
// ============================================================================

struct Glyph5x7 {
    char ch;
    uint8_t rows[7];
};

constexpr Glyph5x7 kFont5x7[] = {
    {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    {'%', {0x19,0x19,0x02,0x04,0x08,0x13,0x13}},
    {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
    {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
    {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
    {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
    {'2', {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},
    {'3', {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
    {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
    {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
    {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
    {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
    {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
    {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
    {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
    {'D', {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}},
    {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
    {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
    {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
    {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
    {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
    {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
    {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
    {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
    {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
};

const uint8_t* find_glyph(char c) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    for (const auto& g : kFont5x7) {
        if (g.ch == c) return g.rows;
    }
    return kFont5x7[0].rows;
}

void draw_osd_text(uint8_t* rgba, int img_w, int img_h, int x0, int y0, int scale, const char* text, uint8_t r, uint8_t g, uint8_t b) {
    int cx = x0;
    for (const char* p = text; *p; ++p) {
        const uint8_t* rows = find_glyph(*p);
        for (int ry = 0; ry < 7; ++ry) {
            uint8_t bits = rows[ry];
            for (int rx = 0; rx < 5; ++rx) {
                if ((bits & (1u << (4 - rx))) == 0) continue;
                for (int sy = 0; sy < scale; ++sy) {
                    int py = y0 + ry * scale + sy;
                    if (py < 0 || py >= img_h) continue;
                    for (int sx = 0; sx < scale; ++sx) {
                        int px = cx + rx * scale + sx;
                        if (px < 0 || px >= img_w) continue;
                        uint8_t* dst = rgba + (static_cast<size_t>(py) * img_w + px) * 4;
                        dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = 255;
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

void draw_tv_channel_osd(uint8_t* rgba, int channel, int frames_left) {
    if (!rgba || frames_left <= 0 || channel < 1 || channel > 3) return;
    const char* label = (channel == 1) ? "CH 01 - YOUTUBE" :
                        (channel == 2) ? "CH 02 - TWITCH" :
                                         "CH 03 - TIKTOK";
    uint8_t acc_r = 255, acc_g = 0, acc_b = 0;
    if (channel == 1)      { acc_r = 255; acc_g = 32;  acc_b = 32;  } // YouTube Red
    else if (channel == 2) { acc_r = 145; acc_g = 70;  acc_b = 255; } // Twitch Purple
    else                   { acc_r = 37;  acc_g = 244; acc_b = 238; } // TikTok Cyan

    const int box_w = 340;
    const int box_h = 54;
    const int x0 = static_cast<int>(TV_TEX_W) - box_w - 28;
    const int y0 = 26;

    for (int y = y0; y < y0 + box_h; ++y) {
        for (int x = x0; x < x0 + box_w; ++x) {
            uint8_t* p = rgba + (static_cast<size_t>(y) * TV_TEX_W + x) * 4;
            if (x < x0 + 8) {
                p[0] = acc_r; p[1] = acc_g; p[2] = acc_b; p[3] = 255;
            } else {
                p[0] = static_cast<uint8_t>((p[0] * 3 + 24 * 7) / 10);
                p[1] = static_cast<uint8_t>((p[1] * 3 + 18 * 7) / 10);
                p[2] = static_cast<uint8_t>((p[2] * 3 + 18 * 7) / 10);
                p[3] = 255;
            }
        }
    }
    draw_osd_text(rgba, static_cast<int>(TV_TEX_W), static_cast<int>(TV_TEX_H),
                  x0 + 24, y0 + 17, 3, label, 255, 255, 255);
}

inline void blend_pixel(uint8_t* rgba, int img_w, int img_h, int x, int y, uint8_t r, uint8_t g, uint8_t b, int alpha_num, int alpha_den) {
    if (x < 0 || x >= img_w || y < 0 || y >= img_h) return;
    uint8_t* p = rgba + (static_cast<size_t>(y) * img_w + x) * 4;
    int inv = alpha_den - alpha_num;
    p[0] = static_cast<uint8_t>((p[0] * inv + r * alpha_num) / alpha_den);
    p[1] = static_cast<uint8_t>((p[1] * inv + g * alpha_num) / alpha_den);
    p[2] = static_cast<uint8_t>((p[2] * inv + b * alpha_num) / alpha_den);
    p[3] = 255;
}

void draw_volume_osd_pill(uint8_t* rgba, int img_w, int img_h, int box_w, int box_h, int bottom_margin, float volume, bool muted) {
    if (!rgba) return;
    float clamped = std::max(0.0f, std::min(1.0f, volume));
    int vol_pct = static_cast<int>(std::lround(clamped * 100.0f));
    bool is_silent = muted || (vol_pct <= 0);

    const int x0 = (img_w - box_w) / 2;
    const int y0 = img_h - box_h - bottom_margin;
    const int rad = box_h / 2;

    // Dark translucent rounded pill with subtle 1px border
    for (int ly = 0; ly < box_h; ++ly) {
        int py = y0 + ly;
        if (py < 0 || py >= img_h) continue;
        for (int lx = 0; lx < box_w; ++lx) {
            int px = x0 + lx;
            if (px < 0 || px >= img_w) continue;

            int dx = 0;
            int dy = 0;
            if (lx < rad) dx = rad - lx;
            else if (lx >= box_w - rad) dx = lx - (box_w - rad - 1);
            if (ly < rad) dy = rad - ly;
            else if (ly >= box_h - rad) dy = ly - (box_h - rad - 1);

            int d2 = dx * dx + dy * dy;
            if (dx > 0 && dy > 0 && d2 > rad * rad) continue;

            bool border = (ly == 0 || ly == box_h - 1 || lx == 0 || lx == box_w - 1) ||
                          (dx > 0 && dy > 0 && d2 >= (rad - 1) * (rad - 1));
            if (border) {
                blend_pixel(rgba, img_w, img_h, px, py, 96, 112, 128, 7, 10);
            } else {
                blend_pixel(rgba, img_w, img_h, px, py, 16, 18, 24, 8, 10);
            }
        }
    }

    // Speaker icon (left side, vertically centered)
    const int spk_x = x0 + 22;
    const int spk_cy = y0 + box_h / 2;
    const uint8_t ic_r = is_silent ? 255 : 235;
    const uint8_t ic_g = is_silent ? 72  : 248;
    const uint8_t ic_b = is_silent ? 72  : 255;

    // Speaker body (6x10)
    for (int dy = -5; dy <= 5; ++dy) {
        for (int dx = 0; dx < 6; ++dx) {
            blend_pixel(rgba, img_w, img_h, spk_x + dx, spk_cy + dy, ic_r, ic_g, ic_b, 1, 1);
        }
    }
    // Speaker trapezoidal cone (7px wide, flaring from +-5 to +-11)
    for (int dx = 0; dx < 7; ++dx) {
        int half_h = 5 + dx;
        for (int dy = -half_h; dy <= half_h; ++dy) {
            blend_pixel(rgba, img_w, img_h, spk_x + 6 + dx, spk_cy + dy, ic_r, ic_g, ic_b, 1, 1);
        }
    }
    if (is_silent) {
        // Diagonal red mute slash across icon
        for (int i = -11; i <= 11; ++i) {
            int sx = spk_x + 9 + i;
            int sy = spk_cy + i;
            blend_pixel(rgba, img_w, img_h, sx, sy, 255, 64, 64, 1, 1);
            blend_pixel(rgba, img_w, img_h, sx + 1, sy, 255, 64, 64, 1, 1);
            blend_pixel(rgba, img_w, img_h, sx, sy + 1, 255, 64, 64, 1, 1);
        }
    } else {
        // Cyan sound wave arcs
        const uint8_t wv_r = 37, wv_g = 244, wv_b = 238;
        for (int dy = -6; dy <= 6; ++dy) {
            int wx = spk_x + 16 + (6 - std::abs(dy)) / 3;
            blend_pixel(rgba, img_w, img_h, wx, spk_cy + dy, wv_r, wv_g, wv_b, 1, 1);
            blend_pixel(rgba, img_w, img_h, wx + 1, spk_cy + dy, wv_r, wv_g, wv_b, 1, 1);
        }
        if (vol_pct > 50) {
            for (int dy = -9; dy <= 9; ++dy) {
                int wx = spk_x + 21 + (9 - std::abs(dy)) / 4;
                blend_pixel(rgba, img_w, img_h, wx, spk_cy + dy, wv_r, wv_g, wv_b, 1, 1);
            }
        }
    }

    // Smooth filled progress bar (Smart TV style: clean integer 0..100 on the right)
    const int text_area_w = 60;
    const int bar_x = spk_x + 34;
    const int bar_w = std::max(80, (x0 + box_w - text_area_w) - bar_x - 14);
    const int bar_h = 10;
    const int bar_y = spk_cy - bar_h / 2;
    const int fill_w = is_silent ? 0 : static_cast<int>(std::lround(clamped * static_cast<float>(bar_w)));

    for (int by = 0; by < bar_h; ++by) {
        for (int bx = 0; bx < bar_w; ++bx) {
            bool filled = (bx < fill_w);
            if (filled) {
                blend_pixel(rgba, img_w, img_h, bar_x + bx, bar_y + by, 37, 244, 238, 1, 1);
            } else {
                blend_pixel(rgba, img_w, img_h, bar_x + bx, bar_y + by, 64, 72, 86, 1, 1);
            }
        }
    }
    // Bright thumb dot at current level
    if (!is_silent && fill_w > 0) {
        int tx = bar_x + std::min(bar_w - 1, fill_w);
        for (int dy = -7; dy <= 7; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (dx * dx + dy * dy <= 49) {
                    blend_pixel(rgba, img_w, img_h, tx + dx, spk_cy + dy, 255, 255, 255, 1, 1);
                }
            }
        }
    }

    // Smart TV clean numeric readout ("0" to "100", right-aligned inside the pill)
    char label[16]{};
    std::snprintf(label, sizeof(label), "%d", is_silent ? 0 : vol_pct);
    const int text_len = static_cast<int>(std::strlen(label));
    const int text_px_w = (text_len > 0) ? (text_len * 12 - 2) : 0; // scale=2: 5*2=10px glyph, 6*2=12px advance
    const int text_x = (x0 + box_w - 20) - text_px_w;
    const int text_y = spk_cy - 7; // scale=2 -> 14px tall
    draw_osd_text(rgba, img_w, img_h, text_x, text_y, 2, label,
                  255, is_silent ? 92 : 255, is_silent ? 92 : 255);
}

void draw_tv_volume_osd(uint8_t* rgba, float volume, bool muted) {
    draw_volume_osd_pill(rgba, static_cast<int>(TV_TEX_W), static_cast<int>(TV_TEX_H), 380, 56, 32, volume, muted);
}

void draw_phone_volume_osd(uint8_t* rgba, float volume, bool muted) {
    draw_volume_osd_pill(rgba, static_cast<int>(PHONE_TEX_W), static_cast<int>(PHONE_TEX_H), 336, 46, 40, volume, muted);
}

void draw_loading_splash(uint8_t* rgba, int img_w, int img_h, const std::string& app) {
    if (!rgba || img_w <= 0 || img_h <= 0) return;

    // Dark #0E0E12 full-frame background
    const size_t total_px = static_cast<size_t>(img_w) * static_cast<size_t>(img_h);
    for (size_t i = 0; i < total_px; ++i) {
        uint8_t* p = rgba + i * 4;
        p[0] = 0x0E;
        p[1] = 0x0E;
        p[2] = 0x12;
        p[3] = 255;
    }

    // App branding colors & label
    const char* title = "YOUTUBE";
    uint8_t acc_r1 = 0xFF, acc_g1 = 0x00, acc_b1 = 0x33; // YouTube #FF0033
    uint8_t acc_r2 = 0xFF, acc_g2 = 0x00, acc_b2 = 0x33;
    if (app == "tiktok") {
        title = "TIKTOK";
        acc_r1 = 0x00; acc_g1 = 0xF2; acc_b1 = 0xEA; // TikTok Cyan #00F2EA
        acc_r2 = 0xFF; acc_g2 = 0x00; acc_b2 = 0x50; // TikTok Pink #FF0050
    } else if (app == "twitch") {
        title = "TWITCH";
        acc_r1 = 0x91; acc_g1 = 0x46; acc_b1 = 0xFF; // Twitch Purple #9146FF
        acc_r2 = 0x91; acc_g2 = 0x46; acc_b2 = 0xFF;
    }

    const int badge_w = (img_w >= 1000) ? 440 : 340;
    const int badge_h = (img_w >= 1000) ? 168 : 156;
    const int bx0 = (img_w - badge_w) / 2;
    const int by0 = (img_h - badge_h) / 2;
    const int rad = 18;
    const int bar_h = 8;

    // Centered dark elevated badge with rounded corners and top app-colored accent bar
    for (int ly = 0; ly < badge_h; ++ly) {
        int py = by0 + ly;
        if (py < 0 || py >= img_h) continue;
        for (int lx = 0; lx < badge_w; ++lx) {
            int px = bx0 + lx;
            if (px < 0 || px >= img_w) continue;

            int dx = 0;
            int dy = 0;
            if (lx < rad) dx = rad - lx;
            else if (lx >= badge_w - rad) dx = lx - (badge_w - rad - 1);
            if (ly < rad) dy = rad - ly;
            else if (ly >= badge_h - rad) dy = ly - (badge_h - rad - 1);

            int d2 = dx * dx + dy * dy;
            if (dx > 0 && dy > 0 && d2 > rad * rad) continue;

            uint8_t* p = rgba + (static_cast<size_t>(py) * img_w + px) * 4;
            if (ly < bar_h) {
                bool second_half = (lx >= badge_w / 2);
                p[0] = second_half ? acc_r2 : acc_r1;
                p[1] = second_half ? acc_g2 : acc_g1;
                p[2] = second_half ? acc_b2 : acc_b1;
                p[3] = 255;
            } else {
                bool border = (ly == badge_h - 1 || lx == 0 || lx == badge_w - 1) ||
                              (dx > 0 && dy > 0 && d2 >= (rad - 1) * (rad - 1));
                if (border) {
                    p[0] = 0x2A; p[1] = 0x2A; p[2] = 0x36; p[3] = 255;
                } else {
                    p[0] = 0x18; p[1] = 0x18; p[2] = 0x20; p[3] = 255;
                }
            }
        }
    }

    // Centered app title
    const int title_scale = 4;
    const int title_len = static_cast<int>(std::strlen(title));
    const int title_px_w = (title_len > 0) ? (title_len * 6 * title_scale - title_scale) : 0;
    const int title_x = bx0 + (badge_w - title_px_w) / 2;
    const int title_y = by0 + 40;
    draw_osd_text(rgba, img_w, img_h, title_x, title_y, title_scale, title, 245, 245, 250);

    // Centered "LOADING..." subtitle
    const char* sub = "LOADING...";
    const int sub_scale = 2;
    const int sub_len = static_cast<int>(std::strlen(sub));
    const int sub_px_w = sub_len * 6 * sub_scale - sub_scale;
    const int sub_x = bx0 + (badge_w - sub_px_w) / 2;
    const int sub_y = by0 + 92;
    draw_osd_text(rgba, img_w, img_h, sub_x, sub_y, sub_scale, sub, 152, 158, 174);

    // Centered slim accent pill bar at bottom of badge
    const int pill_w = 180;
    const int pill_h = 5;
    const int px0 = bx0 + (badge_w - pill_w) / 2;
    const int py0 = by0 + badge_h - 24;
    for (int ly = 0; ly < pill_h; ++ly) {
        int py = py0 + ly;
        if (py < 0 || py >= img_h) continue;
        for (int lx = 0; lx < pill_w; ++lx) {
            int px = px0 + lx;
            if (px < 0 || px >= img_w) continue;
            bool second_half = (lx >= pill_w / 2);
            uint8_t* p = rgba + (static_cast<size_t>(py) * img_w + px) * 4;
            p[0] = second_half ? acc_r2 : acc_r1;
            p[1] = second_half ? acc_g2 : acc_g1;
            p[2] = second_half ? acc_b2 : acc_b1;
            p[3] = 255;
        }
    }
}

// ============================================================================
// GTA VI 1.0.2.1 In-Game TV Watcher (VISE ABI 1.6 hooks on Bink TV natives)
// Automatically captures ANY turned-on TV entity in the world (safehouse TV,
// hotels, bars, etc.), suppresses game Bink overwrite while our channel is on,
// mutes game TV audio, and binds our 1280x722 sentinel RT directly onto it.
// ============================================================================

void post_tv_dist_gain(float gain);

namespace tv_watch {

struct RageNativeCtx {
    uint64_t* args;
    uint64_t* ret;
    int32_t argc;
    int32_t retc;
};
using RageNativeFn = void(*)(RageNativeCtx*);

constexpr uint64_t RVA_UPDATE_BINK_ON_ENTITY = 0x03C17E40ull;
constexpr uint64_t RVA_ATTACH_BINK_TO_RT     = 0x03C05A40ull;
constexpr uint64_t RVA_ATTACH_BINK_TO_ENTITY = 0x03C05AC0ull;

constexpr uint64_t HASH_SET_BINK_VOLUME       = 0x1EB7555E83290BD6ull;
constexpr uint64_t HASH_UPDATE_BINK_ON_ENTITY = 0xB385BE27CFC70B7Aull;
constexpr uint64_t HASH_APPEARANCE_VISIBLE    = 0xB89B3E498232E254ull;
constexpr uint64_t HASH_UPDATE_RT_ON_ENTITY   = 0x8322B5196D98C143ull;
constexpr uint64_t HASH_REMOVE_RT_ON_ENTITY   = 0x6CEAB8DEDA79634Dull;
constexpr uint64_t HASH_PLAYER_PED_ID         = 0x6471F11FF69D8A77ull;
constexpr uint64_t HASH_GET_ENTITY_COORDS     = 0x6C660BB25792A0F9ull;

RageNativeFn g_orig_upd_ent    = nullptr;
RageNativeFn g_orig_attach_rt  = nullptr;
RageNativeFn g_orig_attach_ent = nullptr;
vise_handle_t g_hook_upd{0, 0};
vise_handle_t g_hook_att{0, 0};
vise_handle_t g_hook_att_ent{0, 0};
vise_handle_t g_tick_handle{0, 0};

std::atomic<DWORD>    g_mine_tid{0};
std::atomic<uint64_t> g_tv_a{0};
std::atomic<uint64_t> g_tv_b{0};
std::atomic<int32_t>  g_tv_movie{-1};
std::atomic<bool>     g_tv_native_on{false};
std::atomic<int32_t>  g_desired_rt_id{0};
std::atomic<bool>     g_hold_active{false};
std::atomic<bool>     g_logged_tv_found{false};
std::atomic<bool>     g_was_bound{false};
std::atomic<uint64_t> g_bound_a{0};
std::atomic<uint64_t> g_bound_b{0};
std::atomic<int32_t>  g_held_movie{-1};
std::atomic<int32_t>  g_muted_movie{-1};
double g_rebind_accum = 0.0;
double g_prox_accum = 0.0;
int g_last_tv_near = -1; // -1=unknown, 0=far, 1=near
int g_last_tv_on = -1;   // -1=unknown, 0=off, 1=on
int g_last_tv_far = -1;  // -1=unknown, 0=within 22m, 1=>22m
float g_last_dist_gain = 1.0f;

void detour_update_bink_on_entity(RageNativeCtx* c) {
    if (g_mine_tid.load(std::memory_order_relaxed) != GetCurrentThreadId() &&
        c && c->args && c->argc >= 4) {
        uint64_t a = c->args[0];
        uint64_t b = c->args[1];
        int32_t mov = static_cast<int32_t>(c->args[3]);
        if (a != 0 || b != 0) {
            if (g_hold_active.load(std::memory_order_acquire) &&
                a == g_tv_a.load(std::memory_order_relaxed) &&
                b == g_tv_b.load(std::memory_order_relaxed)) {
                if (mov >= 0) g_tv_movie.store(mov, std::memory_order_relaxed);
                if (c->ret) c->ret[0] = 1;
                return;
            }
            g_tv_a.store(a, std::memory_order_relaxed);
            g_tv_b.store(b, std::memory_order_relaxed);
            g_tv_native_on.store(mov >= 0, std::memory_order_relaxed);
            if (mov >= 0) g_tv_movie.store(mov, std::memory_order_relaxed);
            if (!g_logged_tv_found.exchange(true, std::memory_order_relaxed)) {
                log_info("[phone_web] Game TV detected via Bink hook!");
            }
        }
    }
    if (g_orig_upd_ent) g_orig_upd_ent(c);
}

void detour_attach_bink_to_rt(RageNativeCtx* c) {
    if (g_mine_tid.load(std::memory_order_relaxed) != GetCurrentThreadId() &&
        c && c->args && c->argc >= 3) {
        int32_t mov = static_cast<int32_t>(c->args[0]);
        uint64_t a = c->args[1];
        uint64_t b = c->args[2];
        if (a != 0 || b != 0) {
            if (g_hold_active.load(std::memory_order_acquire) &&
                a == g_tv_a.load(std::memory_order_relaxed) &&
                b == g_tv_b.load(std::memory_order_relaxed)) {
                if (mov >= 0) g_tv_movie.store(mov, std::memory_order_relaxed);
                return;
            }
            g_tv_a.store(a, std::memory_order_relaxed);
            g_tv_b.store(b, std::memory_order_relaxed);
            if (mov >= 0) {
                g_tv_movie.store(mov, std::memory_order_relaxed);
                g_tv_native_on.store(true, std::memory_order_relaxed);
            }
            if (!g_logged_tv_found.exchange(true, std::memory_order_relaxed)) {
                log_info("[phone_web] Game TV detected via Bink RT hook!");
            }
        }
    }
    if (g_orig_attach_rt) g_orig_attach_rt(c);
}

void detour_attach_bink_to_entity(RageNativeCtx* c) {
    if (g_mine_tid.load(std::memory_order_relaxed) != GetCurrentThreadId() &&
        c && c->args && c->argc >= 3) {
        int32_t mov = static_cast<int32_t>(c->args[0]);
        uint64_t a = c->args[1];
        uint64_t b = c->args[2];
        if (a != 0 || b != 0) {
            if (g_hold_active.load(std::memory_order_acquire) &&
                a == g_tv_a.load(std::memory_order_relaxed) &&
                b == g_tv_b.load(std::memory_order_relaxed)) {
                if (mov >= 0) g_tv_movie.store(mov, std::memory_order_relaxed);
                return;
            }
            g_tv_a.store(a, std::memory_order_relaxed);
            g_tv_b.store(b, std::memory_order_relaxed);
            if (mov >= 0) {
                g_tv_movie.store(mov, std::memory_order_relaxed);
                g_tv_native_on.store(true, std::memory_order_relaxed);
            }
            if (!g_logged_tv_found.exchange(true, std::memory_order_relaxed)) {
                log_info("[phone_web] Game TV detected via Bink entity hook!");
            }
        }
    }
    if (g_orig_attach_ent) g_orig_attach_ent(c);
}

void set_bink_on_entity(uint64_t a, uint64_t b, int32_t movie_id) {
    if (!g_host || !g_host->invoke_native || (a == 0 && b == 0)) return;
    vise_native_ctx_v1 ctx{};
    ctx.size = sizeof(ctx);
    ctx.arg_count = 4;
    ctx.args[0] = a;
    ctx.args[1] = b;
    ctx.args[2] = 0;
    ctx.args[3] = static_cast<uint64_t>(static_cast<uint32_t>(movie_id));
    g_mine_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    g_host->invoke_native(g_host->ctx, HASH_UPDATE_BINK_ON_ENTITY, &ctx);
    g_mine_tid.store(0, std::memory_order_relaxed);
}

void set_bink_vol(int32_t movie_id, float vol) {
    if (!g_host || !g_host->invoke_native || movie_id < 0) return;
    vise_native_ctx_v1 ctx{};
    ctx.size = sizeof(ctx);
    ctx.arg_count = 2;
    ctx.args[0] = static_cast<uint64_t>(static_cast<uint32_t>(movie_id));
    uint32_t fbits = 0;
    std::memcpy(&fbits, &vol, sizeof(fbits));
    ctx.args[1] = static_cast<uint64_t>(fbits);
    g_mine_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    g_host->invoke_native(g_host->ctx, HASH_SET_BINK_VOLUME, &ctx);
    g_mine_tid.store(0, std::memory_order_relaxed);
}

void bind_rt_to_watched_tv(uint64_t a, uint64_t b, int32_t rt_id) {
    if (!g_host || !g_host->invoke_native || (a == 0 && b == 0) || rt_id <= 0) return;
    {
        vise_native_ctx_v1 ctx{};
        ctx.size = sizeof(ctx);
        ctx.arg_count = 3;
        ctx.args[0] = a;
        ctx.args[1] = b;
        ctx.args[2] = 1;
        g_host->invoke_native(g_host->ctx, HASH_APPEARANCE_VISIBLE, &ctx);
    }
    {
        vise_native_ctx_v1 ctx{};
        ctx.size = sizeof(ctx);
        ctx.arg_count = 4;
        ctx.args[0] = a;
        ctx.args[1] = b;
        ctx.args[2] = 0;
        ctx.args[3] = static_cast<uint64_t>(static_cast<uint32_t>(rt_id));
        g_host->invoke_native(g_host->ctx, HASH_UPDATE_RT_ON_ENTITY, &ctx);
    }
}

void unbind_rt_from_watched_tv(uint64_t a, uint64_t b) {
    if (!g_host || !g_host->invoke_native || (a == 0 && b == 0)) return;
    vise_native_ctx_v1 ctx{};
    ctx.size = sizeof(ctx);
    ctx.arg_count = 2;
    ctx.args[0] = a;
    ctx.args[1] = b;
    g_host->invoke_native(g_host->ctx, HASH_REMOVE_RT_ON_ENTITY, &ctx);
}

bool get_entity_coords_xyz(uint64_t ent_a, uint64_t ent_b, float& out_x, float& out_y, float& out_z) {
    if (!g_host || !g_host->invoke_native || (ent_a == 0 && ent_b == 0)) return false;
    vise_native_ctx_v1 ctx{};
    ctx.size = sizeof(ctx);
    ctx.arg_count = 3;
    ctx.args[0] = ent_a;
    ctx.args[1] = ent_b;
    ctx.args[2] = 1; // alive = true
    if (g_host->invoke_native(g_host->ctx, HASH_GET_ENTITY_COORDS, &ctx) != VISE_OK || ctx.return_count < 2) {
        return false;
    }
    uint32_t bx = static_cast<uint32_t>(ctx.returns[0] & 0xFFFFFFFFull);
    uint32_t by = static_cast<uint32_t>(ctx.returns[0] >> 32u);
    uint32_t bz = static_cast<uint32_t>(ctx.returns[1] & 0xFFFFFFFFull);
    std::memcpy(&out_x, &bx, sizeof(out_x));
    std::memcpy(&out_y, &by, sizeof(out_y));
    std::memcpy(&out_z, &bz, sizeof(out_z));
    return std::isfinite(out_x) && std::isfinite(out_y) && std::isfinite(out_z);
}

void emit_tv_near(bool is_near, bool tv_on, bool is_far) {
    int n = is_near ? 1 : 0;
    int o = tv_on ? 1 : 0;
    int f = is_far ? 1 : 0;
    if (g_last_tv_near == n && g_last_tv_on == o && g_last_tv_far == f) return;
    g_last_tv_near = n;
    g_last_tv_on = o;
    g_last_tv_far = f;
    if (!g_host || !g_host->emit_event) return;
    static constexpr char kEvt[] = "phoneweb:tv_near";
    char payload[64]{};
    std::snprintf(payload, sizeof(payload),
        "{\"near\":%s,\"on\":%s,\"far\":%s}",
        is_near ? "true" : "false",
        tv_on ? "true" : "false",
        is_far ? "true" : "false");
    vise_str_view_t ev{kEvt, sizeof(kEvt) - 1};
    vise_str_view_t pl{payload, std::strlen(payload)};
    g_host->emit_event(g_host->ctx, ev, pl, VISE_EVENT_EMIT_DEFERRED | VISE_EVENT_EMIT_EXCLUDE_SELF);
}

void update_tv_proximity(double dt, uint64_t tv_a, uint64_t tv_b) {
    bool hold = g_hold_active.load(std::memory_order_relaxed);
    if (!hold) {
        g_last_dist_gain = 1.0f;
    }
    if (tv_a == 0 && tv_b == 0) {
        if (g_last_tv_near == 1 || g_last_tv_on == 1 || g_last_tv_far == 1) {
            emit_tv_near(false, false, false);
        }
        return;
    }
    g_prox_accum += (dt > 0.0 && dt < 0.25) ? dt : 0.016;
    if (g_prox_accum < 0.25) return;
    g_prox_accum = 0.0;

    if (!g_host || !g_host->invoke_native) return;
    vise_native_ctx_v1 ped_ctx{};
    ped_ctx.size = sizeof(ped_ctx);
    ped_ctx.arg_count = 0;
    if (g_host->invoke_native(g_host->ctx, HASH_PLAYER_PED_ID, &ped_ctx) != VISE_OK || ped_ctx.return_count < 2) {
        return;
    }
    uint64_t ped_a = ped_ctx.returns[0];
    uint64_t ped_b = ped_ctx.returns[1];
    if (ped_a == 0 && ped_b == 0) return;

    float px = 0.0f, py = 0.0f, pz = 0.0f;
    float tx = 0.0f, ty = 0.0f, tz = 0.0f;
    if (!get_entity_coords_xyz(ped_a, ped_b, px, py, pz)) return;
    if (!get_entity_coords_xyz(tv_a, tv_b, tx, ty, tz)) {
        emit_tv_near(false, false, hold);
        return;
    }
    if (tx == 0.0f && ty == 0.0f && tz == 0.0f) {
        emit_tv_near(false, false, hold);
        return;
    }
    float dx = px - tx;
    float dy = py - ty;
    float dz = pz - tz;
    float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    emit_tv_near(dist <= 4.5f, g_tv_native_on.load(std::memory_order_relaxed), dist > 22.0f);

    if (hold) {
        float gain = 1.0f;
        if (dist <= 3.5f) {
            gain = 1.0f;
        } else if (dist >= 20.0f) {
            gain = 0.10f;
        } else {
            gain = 1.0f - 0.90f * ((dist - 3.5f) / 16.5f);
        }
        if (std::fabs(gain - g_last_dist_gain) >= 0.04f) {
            g_last_dist_gain = gain;
            post_tv_dist_gain(gain);
        }
    }
}

void VISE_CALL on_script_tick(void* /*user*/, double dt) {
    bool want = g_hold_active.load(std::memory_order_acquire);
    int32_t rt_id = g_desired_rt_id.load(std::memory_order_acquire);
    uint64_t a = g_tv_a.load(std::memory_order_relaxed);
    uint64_t b = g_tv_b.load(std::memory_order_relaxed);
    int32_t mov = g_tv_movie.load(std::memory_order_relaxed);

    update_tv_proximity(dt, a, b);

    if (want && rt_id > 0 && (a != 0 || b != 0)) {
        g_rebind_accum += (dt > 0.0 && dt < 0.25) ? dt : 0.016;
        bool first = !g_was_bound.load(std::memory_order_relaxed) ||
                     g_bound_a.load(std::memory_order_relaxed) != a ||
                     g_bound_b.load(std::memory_order_relaxed) != b;
        if (first || g_rebind_accum >= 0.45) {
            g_rebind_accum = 0.0;
            if (first) {
                g_held_movie.store(mov, std::memory_order_relaxed);
                set_bink_on_entity(a, b, -1);
            } else if (mov >= 0 && g_held_movie.load(std::memory_order_relaxed) < 0) {
                g_held_movie.store(mov, std::memory_order_relaxed);
            }
            if (mov >= 0) {
                set_bink_vol(mov, 0.0f);
                g_muted_movie.store(mov, std::memory_order_relaxed);
            }
            bind_rt_to_watched_tv(a, b, rt_id);
            if (first) {
                g_was_bound.store(true, std::memory_order_relaxed);
                g_bound_a.store(a, std::memory_order_relaxed);
                g_bound_b.store(b, std::memory_order_relaxed);
                log_info("[phone_web] Detached game Bink & bound 1280x722 TV RT directly onto active game TV!");
            }
        }
    } else if (!want && g_was_bound.exchange(false, std::memory_order_relaxed)) {
        uint64_t ba = g_bound_a.load(std::memory_order_relaxed);
        uint64_t bb = g_bound_b.load(std::memory_order_relaxed);
        unbind_rt_from_watched_tv(ba, bb);
        int32_t saved_mov = g_held_movie.exchange(-1, std::memory_order_relaxed);
        if (saved_mov >= 0) set_bink_on_entity(ba, bb, saved_mov);
        int32_t mm = g_muted_movie.exchange(-1, std::memory_order_relaxed);
        if (mm >= 0) set_bink_vol(mm, 1.0f);
    }
}

void install(const vise_host_api_v1* host) {
    if (!host) return;
    if (host->register_tick) {
        host->register_tick(host->ctx, on_script_tick, nullptr, &g_tick_handle);
    }
    if (host->abi_minor >= 6 && host->register_hook) {
        vise_hook_desc_v1 d1{};
        d1.size = sizeof(d1);
        d1.target_rva = RVA_UPDATE_BINK_ON_ENTITY;
        d1.detour = reinterpret_cast<void*>(&detour_update_bink_on_entity);
        d1.original = reinterpret_cast<void**>(&g_orig_upd_ent);
        vise_status_t s1 = host->register_hook(host->ctx, &d1, &g_hook_upd);

        vise_hook_desc_v1 d2{};
        d2.size = sizeof(d2);
        d2.target_rva = RVA_ATTACH_BINK_TO_RT;
        d2.detour = reinterpret_cast<void*>(&detour_attach_bink_to_rt);
        d2.original = reinterpret_cast<void**>(&g_orig_attach_rt);
        vise_status_t s2 = host->register_hook(host->ctx, &d2, &g_hook_att);

        vise_hook_desc_v1 d3{};
        d3.size = sizeof(d3);
        d3.target_rva = RVA_ATTACH_BINK_TO_ENTITY;
        d3.detour = reinterpret_cast<void*>(&detour_attach_bink_to_entity);
        d3.original = reinterpret_cast<void**>(&g_orig_attach_ent);
        vise_status_t s3 = host->register_hook(host->ctx, &d3, &g_hook_att_ent);

        if (s1 == VISE_OK || s2 == VISE_OK || s3 == VISE_OK) {
            log_info("[phone_web] Game TV Bink hooks installed (works on safehouse & world TVs)");
        } else {
            log_info("[phone_web] Game TV Bink hooks unavailable; fallback to Smart TV prop");
        }
    }
}

void shutdown(const vise_host_api_v1* host) {
    g_hold_active.store(false, std::memory_order_release);
    if (!host) return;
    if (host->unregister_tick && vise_handle_valid(g_tick_handle)) {
        host->unregister_tick(host->ctx, g_tick_handle);
        g_tick_handle = {0, 0};
    }
    if (host->abi_minor >= 6 && host->unregister_hook) {
        if (vise_handle_valid(g_hook_upd)) { host->unregister_hook(host->ctx, g_hook_upd); g_hook_upd = {0, 0}; }
        if (vise_handle_valid(g_hook_att)) { host->unregister_hook(host->ctx, g_hook_att); g_hook_att = {0, 0}; }
        if (vise_handle_valid(g_hook_att_ent)) { host->unregister_hook(host->ctx, g_hook_att_ent); g_hook_att_ent = {0, 0}; }
    }
}

} // namespace tv_watch

// ============================================================================
// Hidden Offscreen WebView2 + Live Dual-Surface Frame Capture
// ============================================================================

struct Command {
    std::string cmd;    // "open" | "close" | "tv_open" | "tv_close" | "tv_control" | "tv_dist_gain" | "tv_autofullscreen" | "login_window" | "login_close" | "action" | "volume" | "cursor" | "type_mode" | "shutdown"
    std::string app;    // "youtube" | "tiktok" | "twitch"
    std::string target; // "phone" | "tv" | ""
    std::string action; // "scroll_down" | "scroll_up" | "play_pause" | "click" | "back" | "home" | "reload" | "mute" | "fullscreen" | "fullscreen_off"
    int channel = 0;    // 1=youtube, 2=twitch, 3=tiktok
    int rt_id = 0;      // Allocated 1280x722 sentinel RT id for direct binding to watched game TV
    bool autopause = true;
    float volume = 0.8f;
    bool muted = false;
    float cx = 0.5f;
    float cy = 0.5f;
    bool typing = false;
    bool enabled = false;
    bool controlling = true;
    float dist_gain = 1.0f;
};

template <typename Interface, typename... Args>
class SimpleCallback final : public Interface {
public:
    using Fn = std::function<HRESULT(Args...)>;
    SimpleCallback(REFIID iid, Fn fn) : ref_(1), iid_(iid), fn_(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == iid_) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(Args... args) override {
        return fn_(args...);
    }

private:
    std::atomic<ULONG> ref_;
    IID iid_;
    Fn fn_;
};

size_t find_json_key_value_pos(const std::string& json, const char* key) {
    if (!key || !*key) return std::string::npos;
    std::string needle = std::string("\"") + key + "\"";
    size_t search_from = 0;
    while (search_from < json.size()) {
        size_t pos = json.find(needle, search_from);
        if (pos == std::string::npos) return std::string::npos;
        size_t bs = 0;
        for (size_t k = pos; k > 0 && json[k - 1] == '\\'; --k) ++bs;
        if ((bs & 1u) != 0u) {
            search_from = pos + 1;
            continue;
        }
        size_t after = pos + needle.size();
        while (after < json.size() &&
               (json[after] == ' ' || json[after] == '\t' || json[after] == '\r' || json[after] == '\n')) {
            ++after;
        }
        if (after < json.size() && json[after] == ':') {
            return after + 1;
        }
        search_from = pos + needle.size();
    }
    return std::string::npos;
}

bool json_get_string(const std::string& json, const char* key, std::string& out) {
    size_t pos = find_json_key_value_pos(json, key);
    if (pos == std::string::npos) return false;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (pos >= json.size() || json[pos] != '"') return false;
    size_t end = pos + 1;
    out.clear();
    while (end < json.size()) {
        char c = json[end];
        if (c == '\\' && end + 1 < json.size()) { out.push_back(json[end + 1]); end += 2; }
        else if (c == '"') return true;
        else { out.push_back(c); ++end; }
    }
    return false;
}

bool json_get_float(const std::string& json, const char* key, float& out) {
    size_t pos = find_json_key_value_pos(json, key);
    if (pos == std::string::npos) return false;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (pos >= json.size()) return false;
    char* endp = nullptr;
    float v = std::strtof(json.c_str() + pos, &endp);
    if (endp == json.c_str() + pos) return false;
    out = v;
    return true;
}

bool json_get_int(const std::string& json, const char* key, int& out) {
    float f = 0.0f;
    if (!json_get_float(json, key, f)) return false;
    out = static_cast<int>(std::lround(f));
    return true;
}

bool json_get_bool(const std::string& json, const char* key, bool& out) {
    size_t pos = find_json_key_value_pos(json, key);
    if (pos == std::string::npos) return false;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (json.compare(pos, 4, "true") == 0) { out = true; return true; }
    if (json.compare(pos, 5, "false") == 0) { out = false; return true; }
    return false;
}

using CreateEnvFn = HRESULT(STDAPICALLTYPE*)(
    PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

struct WebSlot {
    std::string id;
    const wchar_t* home_url = L"";
    int view_w = PHONE_WEB_W;
    int view_h = PHONE_WEB_H;
    double zoom = 1.0;
    bool is_tv = false;

    HWND host_hwnd = nullptr;
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* webview = nullptr;
    EventRegistrationToken nav_completed_token{};
    bool has_nav_completed_token = false;
    uint64_t gen = 0;
    bool creating = false;
    bool ready = false;
};

struct PluginState {
    vise_handle_t event_handle{0, 0};
    std::thread ui_thread;
    std::atomic<bool> shutting_down{false};
    std::atomic<bool> phone_active{false};
    std::atomic<bool> tv_active{false};

    std::mutex cmd_mtx;
    std::queue<Command> cmd_queue;

    HWND hwnd = nullptr; // message & timer window
    HMODULE wv2_loader = nullptr;
    CreateEnvFn create_env = nullptr;
    ICoreWebView2Environment* env = nullptr;
    bool env_creating = false;

    // Visible Windows Login Popup Window (shares g_state.env & cookies with all 6 slots)
    HWND login_hwnd = nullptr;
    ICoreWebView2Controller* login_controller = nullptr;
    ICoreWebView2* login_webview = nullptr;
    bool login_creating = false;
    bool login_ready = false;
    std::string login_pending_app;
    std::string login_active_app;

    // 3 Portrait Phone slots (460x920) - genuine native WebView2 UA (no spoofing)
    WebSlot phone_yt{"phone_yt", URL_PHONE_YOUTUBE, PHONE_WEB_W, PHONE_WEB_H, 1.00, false};
    WebSlot phone_tt{"phone_tt", URL_PHONE_TIKTOK,  PHONE_WEB_W, PHONE_WEB_H, 0.72, false};
    WebSlot phone_tw{"phone_tw", URL_PHONE_TWITCH,  PHONE_WEB_W, PHONE_WEB_H, 1.00, false};

    // 3 Widescreen TV Channel slots (854x480 scaled to 1280x722) - genuine native WebView2 UA (no spoofing)
    WebSlot tv_yt{"tv_yt", URL_TV_YOUTUBE, TV_WEB_W, TV_WEB_H, 1.00, true};
    WebSlot tv_tw{"tv_tw", URL_TV_TWITCH,  TV_WEB_W, TV_WEB_H, 1.00, true};
    WebSlot tv_tt{"tv_tt", URL_TV_TIKTOK,  TV_WEB_W, TV_WEB_H, 0.70, true};

    std::string active_phone_app; // "youtube" | "tiktok" | "twitch"
    int active_tv_channel = 0;    // 0=off, 1=youtube, 2=twitch, 3=tiktok
    int tv_osd_frames = 0;
    bool tv_autofullscreen = false;

    bool autopause = true;
    float volume = 0.8f;
    bool muted = false;
    std::atomic<bool> tv_controlling{false};
    float tv_dist_gain = 1.0f;
    std::chrono::steady_clock::time_point volume_osd_until{};

    // Virtual pointer, double-tap tracking & typing mode state (independent per surface)
    float phone_cursor_x = 0.5f;
    float phone_cursor_y = 0.5f;
    int phone_click_pulse = 0;
    std::chrono::steady_clock::time_point phone_last_click_tp{};
    double phone_last_click_x = -1000.0;
    double phone_last_click_y = -1000.0;
    bool phone_has_last_click = false;

    float tv_cursor_x = 0.5f;
    float tv_cursor_y = 0.5f;
    int tv_click_pulse = 0;
    std::chrono::steady_clock::time_point tv_last_click_tp{};
    double tv_last_click_x = -1000.0;
    double tv_last_click_y = -1000.0;
    bool tv_has_last_click = false;

    std::atomic<bool> typing_mode{false};
    bool typing_on_tv = false;
    bool key_prev[256]{};

    IWICImagingFactory* wic = nullptr;

    // Phone capture state
    bool phone_preview_in_flight = false;
    uint32_t phone_capture_gen = 0;
    std::chrono::steady_clock::time_point phone_capture_start{};
    std::vector<uint8_t> phone_frame_rgba;
    bool phone_has_frame = false;
    bool phone_frame_dirty = false;
    bool logged_first_phone_frame = false;

    // TV capture state
    bool tv_preview_in_flight = false;
    uint32_t tv_capture_gen = 0;
    std::chrono::steady_clock::time_point tv_capture_start{};
    std::vector<uint8_t> tv_frame_rgba;
    bool tv_has_frame = false;
    bool tv_frame_dirty = false;
    bool logged_first_tv_frame = false;

    screen_gpu::ScreenSurface handset{
        screen_gpu::KIND_PHONE, PHONE_TEX_W, PHONE_TEX_H, PHONE_FMT, PHONE_FMT
    };
    screen_gpu::ScreenSurface tv_surface{
        screen_gpu::KIND_TV, TV_TEX_W, TV_TEX_H, DXGI_FORMAT_R8G8B8A8_TYPELESS, TV_FMT
    };
};

PluginState g_state;

std::wstring get_self_dir() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&get_self_dir), &mod)) return L"";
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    std::wstring path(buf, n);
    size_t slash = path.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? path.substr(0, slash) : L"";
}

std::wstring get_user_data_dir() {
    wchar_t* local_app_data = nullptr;
    std::wstring base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) && local_app_data) {
        base = local_app_data;
        CoTaskMemFree(local_app_data);
    } else {
        base = get_self_dir();
    }
    std::wstring dir = base + L"\\GTA6PhoneWeb";
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\WebView2";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

WebSlot* get_phone_slot(const std::string& app) {
    if (app == "youtube") return &g_state.phone_yt;
    if (app == "tiktok")  return &g_state.phone_tt;
    if (app == "twitch")  return &g_state.phone_tw;
    return nullptr;
}

WebSlot* get_tv_slot(int ch) {
    if (ch == 1) return &g_state.tv_yt;
    if (ch == 2) return &g_state.tv_tw;
    if (ch == 3) return &g_state.tv_tt;
    return nullptr;
}

WebSlot* get_slot_by_id(const std::string& id) {
    if (id == "phone_yt") return &g_state.phone_yt;
    if (id == "phone_tt") return &g_state.phone_tt;
    if (id == "phone_tw") return &g_state.phone_tw;
    if (id == "tv_yt")    return &g_state.tv_yt;
    if (id == "tv_tw")    return &g_state.tv_tw;
    if (id == "tv_tt")    return &g_state.tv_tt;
    return nullptr;
}

bool is_slot_currently_active(const WebSlot& slot) {
    if (!slot.is_tv) {
        return g_state.phone_active.load(std::memory_order_relaxed) &&
               get_phone_slot(g_state.active_phone_app) == &slot;
    }
    return g_state.tv_active.load(std::memory_order_relaxed) &&
           get_tv_slot(g_state.active_tv_channel) == &slot;
}

void set_slot_muted(WebSlot& slot, bool mute) {
    if (!slot.ready || !slot.webview) return;
    ICoreWebView2_8* wv8 = nullptr;
    if (SUCCEEDED(slot.webview->QueryInterface(IID_ICoreWebView2_8, reinterpret_cast<void**>(&wv8))) && wv8) {
        wv8->put_IsMuted(mute ? TRUE : FALSE);
        wv8->Release();
    }
}

void apply_volume_to_slot(WebSlot& slot) {
    if (!slot.ready || !slot.webview) return;
    bool active = is_slot_currently_active(slot);
    float ui_vol = std::max(0.0f, std::min(1.0f, g_state.volume));
    float audio_vol = std::max(0.0f, std::min(1.0f, std::pow(ui_vol, 1.8f)));
    if (slot.is_tv) {
        audio_vol *= std::max(0.0f, std::min(1.0f, g_state.tv_dist_gain));
    }
    bool eff_muted = !active || g_state.muted || (ui_vol <= 0.001f);
    set_slot_muted(slot, eff_muted);
    wchar_t js[160]{};
    std::swprintf(js, 160,
        L"if(window.__gtaPhoneSetVol)window.__gtaPhoneSetVol(%.4f,%s);",
        static_cast<double>(audio_vol),
        eff_muted ? L"true" : L"false");
    slot.webview->ExecuteScript(js, nullptr);
}

void apply_volume_all() {
    apply_volume_to_slot(g_state.phone_yt);
    apply_volume_to_slot(g_state.phone_tt);
    apply_volume_to_slot(g_state.phone_tw);
    apply_volume_to_slot(g_state.tv_yt);
    apply_volume_to_slot(g_state.tv_tw);
    apply_volume_to_slot(g_state.tv_tt);
}

void sync_tv_yt_autofullscreen() {
    if (!g_state.tv_yt.ready || !g_state.tv_yt.webview) return;
    const wchar_t* js = g_state.tv_autofullscreen
        ? L"if(window.__gtaTvSetAutoFs)window.__gtaTvSetAutoFs(true);"
        : L"if(window.__gtaTvSetAutoFs)window.__gtaTvSetAutoFs(false);";
    g_state.tv_yt.webview->ExecuteScript(js, nullptr);
}

void force_tv_yt_fullscreen_off() {
    if (!g_state.tv_yt.ready || !g_state.tv_yt.webview) return;
    g_state.tv_yt.webview->ExecuteScript(L"if(window.__gtaTvFullscreen)window.__gtaTvFullscreen('off');", nullptr);
}

void sync_controller_visibility() {
    WebSlot* all[] = {
        &g_state.phone_yt, &g_state.phone_tt, &g_state.phone_tw,
        &g_state.tv_yt, &g_state.tv_tw, &g_state.tv_tt
    };
    for (WebSlot* s : all) {
        bool active = is_slot_currently_active(*s);
        if (s->controller) {
            s->controller->put_IsVisible(active ? TRUE : FALSE);
        }
        if (!active) {
            set_slot_muted(*s, true);
        }
    }
}

void draw_virtual_cursor(uint8_t* rgba, int img_w, int img_h, float norm_x, float norm_y, int& click_pulse, bool show_typing_bar) {
    if (!rgba) return;
    if (show_typing_bar) {
        for (int y = 0; y < 10; ++y) {
            for (int x = 0; x < img_w; ++x) {
                uint8_t* p = rgba + (static_cast<size_t>(y) * img_w + x) * 4;
                p[0] = 40; p[1] = 230; p[2] = 80; p[3] = 255;
            }
        }
    }

    int cx = static_cast<int>(std::lround(norm_x * static_cast<float>(img_w - 1)));
    int cy = static_cast<int>(std::lround(norm_y * static_cast<float>(img_h - 1)));
    int outer_r = (click_pulse > 0) ? 16 : 13;
    int inner_r = 9;
    int dot_r = 4;
    if (click_pulse > 0) --click_pulse;

    int y0 = std::max(0, cy - outer_r - 2);
    int y1 = std::min(img_h - 1, cy + outer_r + 2);
    int x0 = std::max(0, cx - outer_r - 2);
    int x1 = std::min(img_w - 1, cx + outer_r + 2);

    for (int y = y0; y <= y1; ++y) {
        int dy = y - cy;
        for (int x = x0; x <= x1; ++x) {
            int dx = x - cx;
            int d2 = dx * dx + dy * dy;
            uint8_t* p = rgba + (static_cast<size_t>(y) * img_w + x) * 4;
            if (d2 <= dot_r * dot_r) {
                if (show_typing_bar) { p[0] = 40; p[1] = 240; p[2] = 80; p[3] = 255; }
                else { p[0] = 37; p[1] = 244; p[2] = 238; p[3] = 255; }
            } else if (d2 >= inner_r * inner_r && d2 <= outer_r * outer_r) {
                p[0] = 255; p[1] = 255; p[2] = 255; p[3] = 255;
            } else if (d2 <= (outer_r + 2) * (outer_r + 2) && d2 > outer_r * outer_r) {
                p[0] = 20; p[1] = 15; p[2] = 15; p[3] = 255;
            }
        }
    }
}

void poll_typing_keyboard() {
    if (!g_state.typing_mode.load(std::memory_order_relaxed)) return;
    WebSlot* slot = nullptr;
    if (g_state.typing_on_tv && g_state.tv_active.load(std::memory_order_relaxed)) {
        slot = get_tv_slot(g_state.active_tv_channel);
    } else if (g_state.phone_active.load(std::memory_order_relaxed)) {
        slot = get_phone_slot(g_state.active_phone_app);
    }
    if (!slot || !slot->ready || !slot->webview) return;

    BYTE kbd_state[256]{};
    GetKeyboardState(kbd_state);
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (shift) kbd_state[VK_SHIFT] = 0x80;

    for (int vk = 8; vk <= 222; ++vk) {
        if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
            vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
            vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
            (vk >= VK_F1 && vk <= VK_F12)) {
            continue;
        }
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool was = g_state.key_prev[vk];
        g_state.key_prev[vk] = down;
        if (!down || was) continue;

        if (vk == VK_ESCAPE) {
            g_state.typing_mode.store(false, std::memory_order_relaxed);
            return;
        }
        if (vk == VK_BACK) {
            slot->webview->ExecuteScript(L"if(window.__gtaPhoneType)window.__gtaPhoneType('','BACK');", nullptr);
            continue;
        }
        if (vk == VK_RETURN) {
            slot->webview->ExecuteScript(L"if(window.__gtaPhoneType)window.__gtaPhoneType('','ENTER');", nullptr);
            g_state.typing_mode.store(false, std::memory_order_relaxed);
            return;
        }
        wchar_t out[4]{};
        UINT sc = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
        int n = ToUnicode(static_cast<UINT>(vk), sc, kbd_state, out, 4, 0);
        if (n == 1 && out[0] >= 32 && out[0] != L'\'' && out[0] != L'\\') {
            wchar_t js[128]{};
            std::swprintf(js, 128, L"if(window.__gtaPhoneType)window.__gtaPhoneType('%lc','');", out[0]);
            slot->webview->ExecuteScript(js, nullptr);
        }
    }
}

void present_phone_buffer() {
    if (!g_state.phone_active.load(std::memory_order_relaxed) || !g_state.phone_has_frame) return;
    if (g_state.phone_frame_rgba.size() < PHONE_TEX_BYTES) return;
    const uint8_t* ptr = g_state.phone_frame_dirty ? g_state.phone_frame_rgba.data() : nullptr;
    if (g_state.handset.show(ptr)) {
        g_state.phone_frame_dirty = false;
    }
}

void present_tv_buffer() {
    if (!g_state.tv_active.load(std::memory_order_relaxed) || !g_state.tv_has_frame) return;
    if (g_state.tv_frame_rgba.size() < TV_TEX_BYTES) return;
    const uint8_t* ptr = g_state.tv_frame_dirty ? g_state.tv_frame_rgba.data() : nullptr;
    if (g_state.tv_surface.show(ptr)) {
        g_state.tv_frame_dirty = false;
    }
}

void paint_phone_loading_splash(const std::string& app) {
    if (g_state.phone_frame_rgba.size() < PHONE_TEX_BYTES) {
        g_state.phone_frame_rgba.resize(PHONE_TEX_BYTES, 0);
    }
    draw_loading_splash(g_state.phone_frame_rgba.data(),
                        static_cast<int>(PHONE_TEX_W), static_cast<int>(PHONE_TEX_H), app);
    g_state.phone_has_frame = true;
    g_state.phone_frame_dirty = true;
    present_phone_buffer();
}

void paint_tv_loading_splash(int channel) {
    if (g_state.tv_frame_rgba.size() < TV_TEX_BYTES) {
        g_state.tv_frame_rgba.resize(TV_TEX_BYTES, 0);
    }
    std::string app = (channel == 2) ? "twitch" : (channel == 3) ? "tiktok" : "youtube";
    draw_loading_splash(g_state.tv_frame_rgba.data(),
                        static_cast<int>(TV_TEX_W), static_cast<int>(TV_TEX_H), app);
    if (g_state.tv_osd_frames > 0) {
        draw_tv_channel_osd(g_state.tv_frame_rgba.data(), channel, g_state.tv_osd_frames);
    }
    g_state.tv_has_frame = true;
    g_state.tv_frame_dirty = true;
    present_tv_buffer();
}

void decode_and_present_phone(IStream* stream, uint32_t gen) {
    if (!g_state.wic || !stream || gen != g_state.phone_capture_gen) return;
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    IWICBitmapDecoder* decoder = nullptr;
    if (FAILED(g_state.wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) || !decoder) return;
    IWICBitmapFrameDecode* frame = nullptr;
    if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
        IWICBitmapScaler* scaler = nullptr;
        IWICFormatConverter* conv = nullptr;
        if (SUCCEEDED(g_state.wic->CreateBitmapScaler(&scaler)) && scaler &&
            SUCCEEDED(scaler->Initialize(frame, PHONE_TEX_W, PHONE_TEX_H, WICBitmapInterpolationModeNearestNeighbor)) &&
            SUCCEEDED(g_state.wic->CreateFormatConverter(&conv)) && conv &&
            SUCCEEDED(conv->Initialize(scaler, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            if (SUCCEEDED(conv->CopyPixels(nullptr, PHONE_ROW_PITCH, static_cast<UINT>(PHONE_TEX_BYTES), g_state.phone_frame_rgba.data()))) {
                if (!g_state.logged_first_phone_frame) {
                    g_state.logged_first_phone_frame = true;
                    log_info("[phone_web] First 512x1024 Phone WebView2 frame decoded (fast JPEG RGBA)!");
                }
                if (g_state.phone_active.load(std::memory_order_relaxed) && gen == g_state.phone_capture_gen) {
                    if (std::chrono::steady_clock::now() < g_state.volume_osd_until) {
                        draw_phone_volume_osd(g_state.phone_frame_rgba.data(), g_state.volume, g_state.muted);
                    }
                    bool typing_here = g_state.typing_mode.load(std::memory_order_relaxed) && !g_state.typing_on_tv;
                    draw_virtual_cursor(g_state.phone_frame_rgba.data(),
                                        static_cast<int>(PHONE_TEX_W), static_cast<int>(PHONE_TEX_H),
                                        g_state.phone_cursor_x, g_state.phone_cursor_y,
                                        g_state.phone_click_pulse, typing_here);
                    g_state.phone_has_frame = true;
                    g_state.phone_frame_dirty = true;
                    present_phone_buffer();
                }
            }
        }
        if (conv) conv->Release();
        if (scaler) scaler->Release();
        frame->Release();
    }
    decoder->Release();
}

void decode_and_present_tv(IStream* stream, uint32_t gen) {
    if (!g_state.wic || !stream || gen != g_state.tv_capture_gen) return;
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    IWICBitmapDecoder* decoder = nullptr;
    if (FAILED(g_state.wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) || !decoder) return;
    IWICBitmapFrameDecode* frame = nullptr;
    if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
        IWICBitmapScaler* scaler = nullptr;
        IWICFormatConverter* conv = nullptr;
        if (SUCCEEDED(g_state.wic->CreateBitmapScaler(&scaler)) && scaler &&
            SUCCEEDED(scaler->Initialize(frame, TV_TEX_W, TV_TEX_H, WICBitmapInterpolationModeNearestNeighbor)) &&
            SUCCEEDED(g_state.wic->CreateFormatConverter(&conv)) && conv &&
            SUCCEEDED(conv->Initialize(scaler, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            if (SUCCEEDED(conv->CopyPixels(nullptr, TV_ROW_PITCH, static_cast<UINT>(TV_TEX_BYTES), g_state.tv_frame_rgba.data()))) {
                if (!g_state.logged_first_tv_frame) {
                    g_state.logged_first_tv_frame = true;
                    log_info("[phone_web] First 854x480->1280x722 TV WebView2 frame decoded (fast JPEG RGBA)!");
                }
                if (g_state.tv_active.load(std::memory_order_relaxed) && gen == g_state.tv_capture_gen) {
                    if (g_state.tv_osd_frames > 0) {
                        draw_tv_channel_osd(g_state.tv_frame_rgba.data(), g_state.active_tv_channel, g_state.tv_osd_frames);
                        --g_state.tv_osd_frames;
                    }
                    if (std::chrono::steady_clock::now() < g_state.volume_osd_until) {
                        draw_tv_volume_osd(g_state.tv_frame_rgba.data(), g_state.volume, g_state.muted);
                    }
                    // Show TV cursor only when user is actively controlling the TV (and phone is closed)
                    if (!g_state.phone_active.load(std::memory_order_relaxed) &&
                        g_state.tv_controlling.load(std::memory_order_relaxed)) {
                        bool typing_here = g_state.typing_mode.load(std::memory_order_relaxed) && g_state.typing_on_tv;
                        draw_virtual_cursor(g_state.tv_frame_rgba.data(),
                                            static_cast<int>(TV_TEX_W), static_cast<int>(TV_TEX_H),
                                            g_state.tv_cursor_x, g_state.tv_cursor_y,
                                            g_state.tv_click_pulse, typing_here);
                    }
                    g_state.tv_has_frame = true;
                    g_state.tv_frame_dirty = true;
                    present_tv_buffer();
                }
            }
        }
        if (conv) conv->Release();
        if (scaler) scaler->Release();
        frame->Release();
    }
    decoder->Release();
}

void schedule_next_capture(bool is_tv, std::chrono::steady_clock::time_point start_tp) {
    if (!g_state.hwnd || g_state.shutting_down.load(std::memory_order_relaxed)) return;
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start_tp).count();
    constexpr int64_t kTargetFrameMs = 16;
    if (elapsed_ms >= kTargetFrameMs) {
        PostMessageW(g_state.hwnd, is_tv ? WM_PHONEWEB_CAPTURE_TV : WM_PHONEWEB_CAPTURE_PHONE, 0, 0);
    } else {
        UINT delay = static_cast<UINT>(std::max<int64_t>(1, kTargetFrameMs - elapsed_ms));
        SetTimer(g_state.hwnd, is_tv ? TIMER_CAPTURE_TV : TIMER_CAPTURE_PHONE, delay, nullptr);
    }
}

void capture_phone_frame() {
    if (!g_state.phone_active.load(std::memory_order_relaxed)) return;
    screen_gpu::install_hooks();

    WebSlot* slot = get_phone_slot(g_state.active_phone_app);
    if (!slot || !slot->ready || !slot->webview || g_state.phone_preview_in_flight) return;

    IStream* mem_stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &mem_stream)) || !mem_stream) return;
    g_state.phone_preview_in_flight = true;
    g_state.phone_capture_start = std::chrono::steady_clock::now();
    uint32_t gen = g_state.phone_capture_gen;
    std::string id_copy = slot->id;
    uint64_t slot_gen = slot->gen;

    auto* handler = new SimpleCallback<ICoreWebView2CapturePreviewCompletedHandler, HRESULT>(
        IID_ICoreWebView2CapturePreviewCompletedHandler,
        [mem_stream, gen, id_copy, slot_gen](HRESULT hr) -> HRESULT {
            WebSlot* s = get_slot_by_id(id_copy);
            bool valid_slot = (s != nullptr && s->gen == slot_gen && s->ready);
            if (gen == g_state.phone_capture_gen && valid_slot) {
                g_state.phone_preview_in_flight = false;
            }
            bool still_active = valid_slot &&
                                g_state.phone_active.load(std::memory_order_relaxed) &&
                                gen == g_state.phone_capture_gen &&
                                is_slot_currently_active(*s);
            if (SUCCEEDED(hr) && still_active) {
                decode_and_present_phone(mem_stream, gen);
            }
            mem_stream->Release();
            if (still_active) {
                if (SUCCEEDED(hr)) {
                    schedule_next_capture(false, g_state.phone_capture_start);
                } else if (g_state.hwnd && !g_state.shutting_down.load(std::memory_order_relaxed)) {
                    SetTimer(g_state.hwnd, TIMER_CAPTURE_PHONE, 80, nullptr);
                }
            }
            return S_OK;
        });

    if (FAILED(slot->webview->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_JPEG, mem_stream, handler))) {
        g_state.phone_preview_in_flight = false;
        mem_stream->Release();
        if (g_state.phone_active.load(std::memory_order_relaxed) && g_state.hwnd && !g_state.shutting_down.load(std::memory_order_relaxed)) {
            SetTimer(g_state.hwnd, TIMER_CAPTURE_PHONE, 80, nullptr);
        }
    }
    handler->Release();
}

void capture_tv_frame() {
    if (!g_state.tv_active.load(std::memory_order_relaxed)) return;
    screen_gpu::install_hooks();

    WebSlot* slot = get_tv_slot(g_state.active_tv_channel);
    if (!slot || !slot->ready || !slot->webview || g_state.tv_preview_in_flight) return;

    IStream* mem_stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &mem_stream)) || !mem_stream) return;
    g_state.tv_preview_in_flight = true;
    g_state.tv_capture_start = std::chrono::steady_clock::now();
    uint32_t gen = g_state.tv_capture_gen;
    std::string id_copy = slot->id;
    uint64_t slot_gen = slot->gen;

    auto* handler = new SimpleCallback<ICoreWebView2CapturePreviewCompletedHandler, HRESULT>(
        IID_ICoreWebView2CapturePreviewCompletedHandler,
        [mem_stream, gen, id_copy, slot_gen](HRESULT hr) -> HRESULT {
            WebSlot* s = get_slot_by_id(id_copy);
            bool valid_slot = (s != nullptr && s->gen == slot_gen && s->ready);
            if (gen == g_state.tv_capture_gen && valid_slot) {
                g_state.tv_preview_in_flight = false;
            }
            bool still_active = valid_slot &&
                                g_state.tv_active.load(std::memory_order_relaxed) &&
                                gen == g_state.tv_capture_gen &&
                                is_slot_currently_active(*s);
            if (SUCCEEDED(hr) && still_active) {
                decode_and_present_tv(mem_stream, gen);
            }
            mem_stream->Release();
            if (still_active) {
                if (SUCCEEDED(hr)) {
                    schedule_next_capture(true, g_state.tv_capture_start);
                } else if (g_state.hwnd && !g_state.shutting_down.load(std::memory_order_relaxed)) {
                    SetTimer(g_state.hwnd, TIMER_CAPTURE_TV, 80, nullptr);
                }
            }
            return S_OK;
        });

    if (FAILED(slot->webview->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_JPEG, mem_stream, handler))) {
        g_state.tv_preview_in_flight = false;
        mem_stream->Release();
        if (g_state.tv_active.load(std::memory_order_relaxed) && g_state.hwnd && !g_state.shutting_down.load(std::memory_order_relaxed)) {
            SetTimer(g_state.hwnd, TIMER_CAPTURE_TV, 80, nullptr);
        }
    }
    handler->Release();
}

void destroy_slot_webview(WebSlot& s) {
    ++s.gen;
    s.ready = false;
    s.creating = false;
    if (s.webview) {
        if (s.has_nav_completed_token) {
            s.webview->remove_NavigationCompleted(s.nav_completed_token);
            s.has_nav_completed_token = false;
        }
        s.webview->Release();
        s.webview = nullptr;
    }
    if (s.controller) {
        s.controller->Close();
        s.controller->Release();
        s.controller = nullptr;
    }
    if (s.is_tv) {
        ++g_state.tv_capture_gen;
        g_state.tv_preview_in_flight = false;
        g_state.tv_capture_start = {};
        if (g_state.hwnd) KillTimer(g_state.hwnd, TIMER_CAPTURE_TV);
    } else {
        ++g_state.phone_capture_gen;
        g_state.phone_preview_in_flight = false;
        g_state.phone_capture_start = {};
        if (g_state.hwnd) KillTimer(g_state.hwnd, TIMER_CAPTURE_PHONE);
    }
}

void ensure_slot_created(WebSlot* slot) {
    if (!slot || slot->ready || slot->creating || !g_state.env || !slot->host_hwnd) return;
    slot->creating = true;

    std::string id_copy = slot->id;
    uint64_t slot_gen = slot->gen;
    auto* handler = new SimpleCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                                       HRESULT, ICoreWebView2Controller*>(
        IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
        [id_copy, slot_gen](HRESULT hr, ICoreWebView2Controller* controller) -> HRESULT {
            WebSlot* s = get_slot_by_id(id_copy);
            if (!s || s->gen != slot_gen) {
                if (controller) controller->Close();
                return S_OK;
            }
            s->creating = false;
            if (FAILED(hr) || !controller) {
                log_err("[phone_web] WebView2 controller failed for " + id_copy);
                return S_OK;
            }
            if (g_state.shutting_down.load(std::memory_order_relaxed) || !is_slot_currently_active(*s)) {
                controller->Close();
                return S_OK;
            }
            s->controller = controller;
            s->controller->AddRef();

            RECT bounds{0, 0, s->view_w, s->view_h};
            s->controller->put_Bounds(bounds);
            if (std::abs(s->zoom - 1.0) > 0.001) {
                s->controller->put_ZoomFactor(s->zoom);
            }

            ICoreWebView2* wv = nullptr;
            if (SUCCEEDED(controller->get_CoreWebView2(&wv)) && wv) {
                s->webview = wv;
                ICoreWebView2Settings* settings = nullptr;
                if (SUCCEEDED(wv->get_Settings(&settings)) && settings) {
                    settings->put_AreDefaultContextMenusEnabled(FALSE);
                    settings->put_AreDevToolsEnabled(FALSE);
                    settings->put_IsStatusBarEnabled(FALSE);
                    settings->put_IsZoomControlEnabled(FALSE);
                    // Intentionally do NOT call put_UserAgent: genuine native Chromium/Edge UA
                    // avoids Sec-CH-UA mismatch and Google/YouTube "browser not supported" errors.
                    settings->Release();
                }
                ICoreWebView2Controller2* ctrl2 = nullptr;
                if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller2, reinterpret_cast<void**>(&ctrl2))) && ctrl2) {
                    COREWEBVIEW2_COLOR bg{255, 14, 14, 18};
                    ctrl2->put_DefaultBackgroundColor(bg);
                    ctrl2->Release();
                }
                wv->AddScriptToExecuteOnDocumentCreated(INIT_PAGE_SCRIPT, nullptr);
                if (s == &g_state.tv_yt) {
                    wv->AddScriptToExecuteOnDocumentCreated(TV_YT_FULLSCREEN_SCRIPT, nullptr);
                }

                auto* nav_handler = new SimpleCallback<ICoreWebView2NavigationCompletedEventHandler,
                                                       ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*>(
                    IID_ICoreWebView2NavigationCompletedEventHandler,
                    [id_copy, slot_gen](ICoreWebView2* /*sender*/, ICoreWebView2NavigationCompletedEventArgs* /*args*/) -> HRESULT {
                        WebSlot* cur = get_slot_by_id(id_copy);
                        if (!cur || cur->gen != slot_gen || !cur->ready) return S_OK;
                        if (g_state.shutting_down.load(std::memory_order_relaxed) || !is_slot_currently_active(*cur)) return S_OK;
                        apply_volume_to_slot(*cur);
                        if (cur == &g_state.tv_yt) {
                            sync_tv_yt_autofullscreen();
                        }
                        if (cur->is_tv) {
                            capture_tv_frame();
                        } else {
                            capture_phone_frame();
                        }
                        return S_OK;
                    });
                if (SUCCEEDED(wv->add_NavigationCompleted(nav_handler, &s->nav_completed_token))) {
                    s->has_nav_completed_token = true;
                }
                nav_handler->Release();

                wv->Navigate(s->home_url);
                s->ready = true;
                apply_volume_to_slot(*s);
                if (s == &g_state.tv_yt) {
                    sync_tv_yt_autofullscreen();
                }
                log_info("[phone_web] On-demand WebView2 ready for " + id_copy);
            }
            sync_controller_visibility();
            if (s->is_tv) {
                if (g_state.tv_active.load(std::memory_order_relaxed)) capture_tv_frame();
            } else {
                if (g_state.phone_active.load(std::memory_order_relaxed)) capture_phone_frame();
            }
            return S_OK;
        });

    g_state.env->CreateCoreWebView2Controller(slot->host_hwnd, handler);
    handler->Release();
}

void open_login_window(const std::string& app);
void close_login_window(bool reload_slots);

void ensure_environment() {
    if (g_state.env || g_state.env_creating || !g_state.create_env) return;
    g_state.env_creating = true;

    std::wstring user_data = get_user_data_dir();
    auto* handler = new SimpleCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                                       HRESULT, ICoreWebView2Environment*>(
        IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
        [](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            g_state.env_creating = false;
            if (FAILED(hr) || !env) {
                log_err("[phone_web] WebView2 environment creation failed");
                return S_OK;
            }
            g_state.env = env;
            g_state.env->AddRef();
            // Create ONLY the currently requested Phone / TV / Login WebView2 on demand
            // (zero background Chromium processes at startup or when apps are closed).
            if (g_state.phone_active.load(std::memory_order_relaxed)) {
                ensure_slot_created(get_phone_slot(g_state.active_phone_app));
            }
            if (g_state.tv_active.load(std::memory_order_relaxed)) {
                ensure_slot_created(get_tv_slot(g_state.active_tv_channel));
            }
            if (!g_state.login_pending_app.empty()) {
                open_login_window(g_state.login_pending_app);
            }
            return S_OK;
        });

    if (FAILED(g_state.create_env(nullptr, user_data.c_str(), nullptr, handler))) {
        g_state.env_creating = false;
    }
    handler->Release();
}

const wchar_t* get_login_url(const std::string& app) {
    if (app == "youtube") return URL_LOGIN_YOUTUBE;
    if (app == "tiktok")  return URL_LOGIN_TIKTOK;
    if (app == "twitch")  return URL_LOGIN_TWITCH;
    return nullptr;
}

const wchar_t* get_login_title(const std::string& app) {
    if (app == "youtube") return L"GTA VI Phone & TV - Sign In (YouTube)";
    if (app == "tiktok")  return L"GTA VI Phone & TV - Sign In (TikTok)";
    if (app == "twitch")  return L"GTA VI Phone & TV - Sign In (Twitch)";
    return L"GTA VI Phone & TV - Sign In";
}

void reload_app_slots(const std::string& app) {
    auto reload_slot = [](WebSlot& s) {
        if (s.ready && s.webview) {
            s.webview->Reload();
        }
    };
    if (app == "youtube") {
        reload_slot(g_state.phone_yt);
        reload_slot(g_state.tv_yt);
    } else if (app == "tiktok") {
        reload_slot(g_state.phone_tt);
        reload_slot(g_state.tv_tt);
    } else if (app == "twitch") {
        reload_slot(g_state.phone_tw);
        reload_slot(g_state.tv_tw);
    }
}

void close_login_window(bool reload_slots) {
    if (g_state.login_controller) {
        g_state.login_controller->Close();
        g_state.login_controller->Release();
        g_state.login_controller = nullptr;
    }
    if (g_state.login_webview) {
        g_state.login_webview->Release();
        g_state.login_webview = nullptr;
    }
    g_state.login_creating = false;
    g_state.login_ready = false;

    if (g_state.login_hwnd) {
        HWND h = g_state.login_hwnd;
        g_state.login_hwnd = nullptr;
        DestroyWindow(h);
    }

    std::string app = g_state.login_active_app;
    g_state.login_pending_app.clear();
    g_state.login_active_app.clear();

    if (reload_slots && !app.empty()) {
        reload_app_slots(app);
        log_info("[phone_web] Login popup closed; reloaded slots for " + app);
    }
}

void open_login_window(const std::string& app) {
    const wchar_t* url = get_login_url(app);
    if (!url) return;

    g_state.login_pending_app = app;
    g_state.login_active_app = app;

    if (!g_state.login_hwnd) {
        int scr_w = GetSystemMetrics(SM_CXSCREEN);
        int scr_h = GetSystemMetrics(SM_CYSCREEN);
        int win_w = 540;
        int win_h = 760;
        int pos_x = std::max(0, (scr_w - win_w) / 2);
        int pos_y = std::max(0, (scr_h - win_h) / 2);

        g_state.login_hwnd = CreateWindowExW(
            WS_EX_TOPMOST,
            L"GTA6PhoneWebLoginClass",
            get_login_title(app),
            WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
            pos_x, pos_y, win_w, win_h,
            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_state.login_hwnd) {
            log_err("[phone_web] Failed to create Windows login popup window");
            return;
        }
    } else {
        SetWindowTextW(g_state.login_hwnd, get_login_title(app));
    }

    ShowWindow(g_state.login_hwnd, SW_SHOWNORMAL);
    SetWindowPos(g_state.login_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(g_state.login_hwnd);

    if (!g_state.env) {
        ensure_environment();
        return;
    }

    if (g_state.login_ready && g_state.login_webview) {
        g_state.login_webview->Navigate(url);
        g_state.login_pending_app.clear();
        return;
    }

    if (g_state.login_creating) return;
    g_state.login_creating = true;

    auto* handler = new SimpleCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                                       HRESULT, ICoreWebView2Controller*>(
        IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
        [](HRESULT hr, ICoreWebView2Controller* controller) -> HRESULT {
            g_state.login_creating = false;
            if (FAILED(hr) || !controller) {
                log_err("[phone_web] WebView2 login controller creation failed");
                return S_OK;
            }
            if (!g_state.login_hwnd || g_state.shutting_down.load(std::memory_order_relaxed)) {
                controller->Close();
                return S_OK;
            }
            g_state.login_controller = controller;
            g_state.login_controller->AddRef();

            RECT rc{};
            GetClientRect(g_state.login_hwnd, &rc);
            g_state.login_controller->put_Bounds(rc);
            g_state.login_controller->put_IsVisible(TRUE);

            ICoreWebView2* wv = nullptr;
            if (SUCCEEDED(controller->get_CoreWebView2(&wv)) && wv) {
                g_state.login_webview = wv;
                // Do NOT call put_UserAgent and do NOT inject INIT_PAGE_SCRIPT:
                // 100% genuine native Microsoft Edge/Chromium browser for OAuth/login.
                std::string target_app = !g_state.login_pending_app.empty()
                                             ? g_state.login_pending_app
                                             : g_state.login_active_app;
                g_state.login_pending_app.clear();
                const wchar_t* target_url = get_login_url(target_app);
                if (target_url) {
                    wv->Navigate(target_url);
                }
                g_state.login_ready = true;
                log_info("[phone_web] Login popup window ready for " + target_app);
            }
            return S_OK;
        });

    g_state.env->CreateCoreWebView2Controller(g_state.login_hwnd, handler);
    handler->Release();
}

void run_action(const std::string& target, const std::string& action) {
    bool use_tv = (target == "tv") ||
                  (target.empty() && !g_state.phone_active.load(std::memory_order_relaxed) && g_state.tv_active.load(std::memory_order_relaxed));
    WebSlot* slot = use_tv ? get_tv_slot(g_state.active_tv_channel) : get_phone_slot(g_state.active_phone_app);
    if (!slot || !slot->ready || !slot->webview) return;

    if (action == "click") {
        float cx = use_tv ? g_state.tv_cursor_x : g_state.phone_cursor_x;
        float cy = use_tv ? g_state.tv_cursor_y : g_state.phone_cursor_y;
        if (use_tv) g_state.tv_click_pulse = 4;
        else g_state.phone_click_pulse = 4;

        double nx = static_cast<double>(std::max(0.0f, std::min(1.0f, cx)));
        double ny = static_cast<double>(std::max(0.0f, std::min(1.0f, cy)));
        double zoom = (slot->zoom > 0.01) ? slot->zoom : 1.0;
        double px = (nx * static_cast<double>(slot->view_w)) / zoom;
        double py = (ny * static_cast<double>(slot->view_h)) / zoom;

        auto now = std::chrono::steady_clock::now();
        auto& last_tp   = use_tv ? g_state.tv_last_click_tp   : g_state.phone_last_click_tp;
        double& last_x  = use_tv ? g_state.tv_last_click_x    : g_state.phone_last_click_x;
        double& last_y  = use_tv ? g_state.tv_last_click_y    : g_state.phone_last_click_y;
        bool& has_last  = use_tv ? g_state.tv_has_last_click  : g_state.phone_has_last_click;

        int click_count = 1;
        double dbl_thresh = 30.0 / zoom;
        if (has_last) {
            auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_tp).count();
            double dist = std::hypot(px - last_x, py - last_y);
            if (dt_ms <= 400 && dist <= dbl_thresh) {
                click_count = 2;
            }
        }
        if (click_count == 2) {
            has_last = false;
        } else {
            last_tp = now;
            last_x = px;
            last_y = py;
            has_last = true;
        }

        wchar_t p_move[192]{};
        wchar_t p_down[256]{};
        wchar_t p_up[256]{};
        std::swprintf(p_move, 192,
            L"{\"type\":\"mouseMoved\",\"x\":%.1f,\"y\":%.1f,\"pointerType\":\"mouse\"}",
            px, py);
        std::swprintf(p_down, 256,
            L"{\"type\":\"mousePressed\",\"x\":%.1f,\"y\":%.1f,\"button\":\"left\",\"buttons\":1,\"clickCount\":%d,\"pointerType\":\"mouse\"}",
            px, py, click_count);
        std::swprintf(p_up, 256,
            L"{\"type\":\"mouseReleased\",\"x\":%.1f,\"y\":%.1f,\"button\":\"left\",\"buttons\":0,\"clickCount\":%d,\"pointerType\":\"mouse\"}",
            px, py, click_count);

        slot->webview->CallDevToolsProtocolMethod(L"Input.dispatchMouseEvent", p_move, nullptr);
        slot->webview->CallDevToolsProtocolMethod(L"Input.dispatchMouseEvent", p_down, nullptr);
        slot->webview->CallDevToolsProtocolMethod(L"Input.dispatchMouseEvent", p_up, nullptr);
    } else if (action == "back") {
        BOOL can_back = FALSE;
        if (SUCCEEDED(slot->webview->get_CanGoBack(&can_back)) && can_back) slot->webview->GoBack();
    } else if (action == "reload") {
        slot->webview->Reload();
    } else if (action == "home") {
        if (slot == &g_state.tv_yt) {
            force_tv_yt_fullscreen_off();
        }
        slot->webview->Navigate(slot->home_url);
    } else if (action == "play_pause") {
        slot->webview->ExecuteScript(
            L"(function(){try{var v=document.querySelector('video');if(v){if(v.paused)v.play();else v.pause();}}catch(e){}})();",
            nullptr);
    } else if (action == "mute") {
        g_state.muted = !g_state.muted;
        g_state.volume_osd_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        apply_volume_all();
    } else if (action == "scroll_down") {
        slot->webview->ExecuteScript(L"if(window.__gtaPhoneScroll)window.__gtaPhoneScroll(1);", nullptr);
    } else if (action == "scroll_up") {
        slot->webview->ExecuteScript(L"if(window.__gtaPhoneScroll)window.__gtaPhoneScroll(-1);", nullptr);
    } else if (action == "fullscreen") {
        // In-TV YouTube viewport fullscreen ONLY (never 3D phone, never non-YouTube TV channels)
        if (use_tv && slot == &g_state.tv_yt && g_state.tv_active.load(std::memory_order_relaxed) && g_state.active_tv_channel == 1) {
            slot->webview->ExecuteScript(L"if(window.__gtaTvFullscreen)window.__gtaTvFullscreen('toggle');", nullptr);
        }
    } else if (action == "fullscreen_off") {
        if (use_tv && g_state.tv_yt.ready && g_state.tv_yt.webview) {
            force_tv_yt_fullscreen_off();
        }
    }
}

void handle_command(const Command& c) {
    if (c.cmd == "shutdown") {
        close_login_window(false);
        g_state.handset.hide();
        g_state.tv_surface.hide();
        PostQuitMessage(0);
        return;
    }
    if (c.cmd == "login_window") {
        open_login_window(c.app);
        return;
    }
    if (c.cmd == "login_close") {
        close_login_window(true);
        return;
    }
    if (c.cmd == "tv_autofullscreen") {
        g_state.tv_autofullscreen = c.enabled;
        sync_tv_yt_autofullscreen();
        return;
    }
    if (c.cmd == "type_mode") {
        g_state.typing_on_tv = (c.target == "tv");
        g_state.typing_mode.store(c.typing, std::memory_order_relaxed);
        for (int vk = 8; vk <= 222; ++vk) {
            g_state.key_prev[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        }
        return;
    }
    if (c.cmd == "cursor") {
        float x = std::max(0.0f, std::min(1.0f, c.cx));
        float y = std::max(0.0f, std::min(1.0f, c.cy));
        if (c.target == "tv") {
            g_state.tv_cursor_x = x;
            g_state.tv_cursor_y = y;
        } else {
            g_state.phone_cursor_x = x;
            g_state.phone_cursor_y = y;
        }
        return;
    }
    if (c.cmd == "volume") {
        g_state.volume = std::max(0.0f, std::min(1.0f, c.volume));
        g_state.muted = c.muted;
        g_state.volume_osd_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        apply_volume_all();
        return;
    }
    if (c.cmd == "close") {
        if (!g_state.typing_on_tv) g_state.typing_mode.store(false, std::memory_order_relaxed);
        g_state.phone_active.store(false, std::memory_order_release);
        g_state.active_phone_app.clear();
        g_state.phone_has_frame = false;
        g_state.phone_frame_dirty = false;
        g_state.handset.hide();
        // Close all phone WebView2 controllers so 0 Chromium RAM/CPU is used when phone app is closed
        // (g_state.env stays alive once created so reopening apps is fast)
        destroy_slot_webview(g_state.phone_yt);
        destroy_slot_webview(g_state.phone_tt);
        destroy_slot_webview(g_state.phone_tw);
        apply_volume_all();
        sync_controller_visibility();
        return;
    }
    if (c.cmd == "open") {
        WebSlot* next = get_phone_slot(c.app);
        if (!next) return;
        screen_gpu::install_hooks();
        g_state.autopause = c.autopause;
        g_state.volume = std::max(0.0f, std::min(1.0f, c.volume));
        g_state.muted = c.muted;

        // Destroy any other phone WebView2 slot so only 1 phone app runs at a time
        WebSlot* phone_slots[] = { &g_state.phone_yt, &g_state.phone_tt, &g_state.phone_tw };
        for (WebSlot* s : phone_slots) {
            if (s != next) destroy_slot_webview(*s);
        }
        g_state.active_phone_app = c.app;
        ++g_state.phone_capture_gen;
        g_state.phone_preview_in_flight = false;
        g_state.phone_capture_start = {};
        if (g_state.hwnd) KillTimer(g_state.hwnd, TIMER_CAPTURE_PHONE);
        g_state.phone_active.store(true, std::memory_order_release);

        // Immediately paint & bind branded dark loading splash so GTA VI's native Weather app NEVER shows
        paint_phone_loading_splash(c.app);

        if (!g_state.env) ensure_environment();
        else ensure_slot_created(next);
        sync_controller_visibility();
        apply_volume_all();
        capture_phone_frame();
        return;
    }
    if (c.cmd == "tv_control") {
        g_state.tv_controlling.store(c.controlling, std::memory_order_relaxed);
        if (!c.controlling && g_state.typing_on_tv) {
            g_state.typing_mode.store(false, std::memory_order_relaxed);
        }
        if (g_state.tv_active.load(std::memory_order_relaxed)) {
            capture_tv_frame();
        }
        return;
    }
    if (c.cmd == "tv_dist_gain") {
        g_state.tv_dist_gain = std::max(0.0f, std::min(1.0f, c.dist_gain));
        if (g_state.active_tv_channel > 0) {
            WebSlot* s = get_tv_slot(g_state.active_tv_channel);
            if (s) apply_volume_to_slot(*s);
        }
        return;
    }
    if (c.cmd == "tv_close") {
        force_tv_yt_fullscreen_off();
        if (g_state.typing_on_tv) g_state.typing_mode.store(false, std::memory_order_relaxed);
        g_state.tv_controlling.store(false, std::memory_order_relaxed);
        g_state.tv_dist_gain = 1.0f;
        g_state.active_tv_channel = 0;
        g_state.tv_osd_frames = 0;
        g_state.tv_has_frame = false;
        g_state.tv_frame_dirty = false;
        g_state.tv_active.store(false, std::memory_order_release);
        tv_watch::g_hold_active.store(false, std::memory_order_release);
        tv_watch::g_desired_rt_id.store(0, std::memory_order_release);
        g_state.tv_surface.hide();
        // Close all TV WebView2 controllers so 0 Chromium RAM/CPU is used when TV is off
        // (g_state.env stays alive once created so reopening channels is fast)
        destroy_slot_webview(g_state.tv_yt);
        destroy_slot_webview(g_state.tv_tw);
        destroy_slot_webview(g_state.tv_tt);
        apply_volume_all();
        sync_controller_visibility();
        return;
    }
    if (c.cmd == "tv_open") {
        int ch = c.channel;
        if (ch < 1 || ch > 3) {
            if (c.app == "youtube") ch = 1;
            else if (c.app == "twitch") ch = 2;
            else if (c.app == "tiktok") ch = 3;
            else return;
        }
        WebSlot* next = get_tv_slot(ch);
        if (!next) return;
        screen_gpu::install_hooks();
        g_state.autopause = c.autopause;
        g_state.volume = std::max(0.0f, std::min(1.0f, c.volume));
        g_state.muted = c.muted;

        // Destroy any other TV channel WebView2 so only the active TV channel runs
        WebSlot* tv_slots[] = { &g_state.tv_yt, &g_state.tv_tw, &g_state.tv_tt };
        for (WebSlot* s : tv_slots) {
            if (s != next) destroy_slot_webview(*s);
        }
        g_state.active_tv_channel = ch;
        g_state.tv_controlling.store(true, std::memory_order_relaxed);
        g_state.tv_dist_gain = 1.0f;
        g_state.tv_osd_frames = 90; // ~3s channel OSD banner
        ++g_state.tv_capture_gen;
        g_state.tv_preview_in_flight = false;
        g_state.tv_capture_start = {};
        if (g_state.hwnd) KillTimer(g_state.hwnd, TIMER_CAPTURE_TV);
        g_state.tv_active.store(true, std::memory_order_release);
        if (c.rt_id > 0) {
            tv_watch::g_desired_rt_id.store(c.rt_id, std::memory_order_release);
        }
        tv_watch::g_hold_active.store(true, std::memory_order_release);

        // Immediately paint & bind branded dark loading splash on the TV RT
        paint_tv_loading_splash(ch);

        if (!g_state.env) ensure_environment();
        else ensure_slot_created(next);
        sync_controller_visibility();
        apply_volume_all();
        if (ch == 1) {
            sync_tv_yt_autofullscreen();
        }
        capture_tv_frame();
        return;
    }
    if (c.cmd == "action") {
        run_action(c.target, c.action);
    }
}

void drain_commands() {
    std::queue<Command> local;
    {
        std::lock_guard<std::mutex> lock(g_state.cmd_mtx);
        std::swap(local, g_state.cmd_queue);
    }
    while (!local.empty()) {
        handle_command(local.front());
        local.pop();
    }
}

LRESULT CALLBACK login_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        if (g_state.login_controller) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            g_state.login_controller->put_Bounds(rc);
        }
        return 0;
    case WM_CLOSE:
        // Never call PostQuitMessage! Close only the login popup and reload shared-cookie slots.
        close_login_window(true);
        return 0;
    case WM_DESTROY:
        if (g_state.login_hwnd == hwnd) {
            g_state.login_hwnd = nullptr;
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PHONEWEB_CMD:
        drain_commands();
        return 0;
    case WM_PHONEWEB_CAPTURE_PHONE:
        capture_phone_frame();
        return 0;
    case WM_PHONEWEB_CAPTURE_TV:
        capture_tv_frame();
        return 0;
    case WM_TIMER:
        if (wp == TIMER_CAPTURE_PHONE) {
            KillTimer(hwnd, TIMER_CAPTURE_PHONE);
            capture_phone_frame();
        } else if (wp == TIMER_CAPTURE_TV) {
            KillTimer(hwnd, TIMER_CAPTURE_TV);
            capture_tv_frame();
        } else if (wp == TIMER_CAPTURE) {
            if (!screen_gpu::g_installed.load(std::memory_order_relaxed) && GetModuleHandleW(L"D3D12Core.dll")) {
                screen_gpu::install_hooks();
            }
            poll_typing_keyboard();
            auto now = std::chrono::steady_clock::now();
            if (g_state.phone_active.load(std::memory_order_relaxed)) {
                if (g_state.phone_has_frame) {
                    present_phone_buffer();
                }
                if (g_state.phone_preview_in_flight) {
                    auto stuck_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_state.phone_capture_start).count();
                    if (stuck_ms > 1500) {
                        g_state.phone_preview_in_flight = false;
                        ++g_state.phone_capture_gen;
                    }
                }
            }
            if (g_state.tv_active.load(std::memory_order_relaxed)) {
                if (g_state.tv_has_frame) {
                    present_tv_buffer();
                }
                if (g_state.tv_preview_in_flight) {
                    auto stuck_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_state.tv_capture_start).count();
                    if (stuck_ms > 1500) {
                        g_state.tv_preview_in_flight = false;
                        ++g_state.tv_capture_gen;
                    }
                }
            }
            capture_phone_frame();
            capture_tv_frame();
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_CAPTURE);
        KillTimer(hwnd, TIMER_CAPTURE_PHONE);
        KillTimer(hwnd, TIMER_CAPTURE_TV);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void ui_thread_main() {
    HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::wstring loader_path = get_self_dir() + L"\\WebView2Loader.dll";
    g_state.wv2_loader = LoadLibraryW(loader_path.c_str());
    if (!g_state.wv2_loader) g_state.wv2_loader = LoadLibraryW(L"WebView2Loader.dll");
    if (g_state.wv2_loader) {
        g_state.create_env = reinterpret_cast<CreateEnvFn>(
            GetProcAddress(g_state.wv2_loader, "CreateCoreWebView2EnvironmentWithOptions"));
    }
    if (!g_state.create_env) {
        log_err("[phone_web] WebView2Loader.dll not found next to phone_web.asi!");
    }

    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                     IID_IWICImagingFactory, reinterpret_cast<void**>(&g_state.wic));
    g_state.phone_frame_rgba.resize(PHONE_TEX_BYTES, 0);
    g_state.tv_frame_rgba.resize(TV_TEX_BYTES, 0);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"GTA6PhoneWeb3DHostClass";
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    RegisterClassExW(&wc);

    WNDCLASSEXW lwc{};
    lwc.cbSize = sizeof(lwc);
    lwc.lpfnWndProc = login_wnd_proc;
    lwc.hInstance = wc.hInstance;
    lwc.lpszClassName = L"GTA6PhoneWebLoginClass";
    lwc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    lwc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassExW(&lwc);

    auto make_hidden_hwnd = [&](const wchar_t* title, int w, int h) -> HWND {
        HWND h_wnd = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
            wc.lpszClassName, title,
            WS_POPUP | WS_CLIPCHILDREN,
            0, 0, w, h,
            nullptr, nullptr, wc.hInstance, nullptr);
        if (h_wnd) {
            SetLayeredWindowAttributes(h_wnd, 0, 1, LWA_ALPHA);
            ShowWindow(h_wnd, SW_SHOWNOACTIVATE);
        }
        return h_wnd;
    };

    g_state.hwnd = make_hidden_hwnd(L"GTA6PhoneWeb3D_Msg", 64, 64);

    // 3 Dedicated offscreen portrait HWNDs for 3D Phone
    g_state.phone_yt.host_hwnd = make_hidden_hwnd(L"GTA6PhoneWeb3D_YT", PHONE_WEB_W, PHONE_WEB_H);
    g_state.phone_tt.host_hwnd = make_hidden_hwnd(L"GTA6PhoneWeb3D_TT", PHONE_WEB_W, PHONE_WEB_H);
    g_state.phone_tw.host_hwnd = make_hidden_hwnd(L"GTA6PhoneWeb3D_TW", PHONE_WEB_W, PHONE_WEB_H);

    // 3 Dedicated offscreen widescreen HWNDs for In-Game TV Channels
    g_state.tv_yt.host_hwnd = make_hidden_hwnd(L"GTA6TVWeb_YT", TV_WEB_W, TV_WEB_H);
    g_state.tv_tw.host_hwnd = make_hidden_hwnd(L"GTA6TVWeb_TW", TV_WEB_W, TV_WEB_H);
    g_state.tv_tt.host_hwnd = make_hidden_hwnd(L"GTA6TVWeb_TT", TV_WEB_W, TV_WEB_H);

    if (g_state.hwnd) {
        SetTimer(g_state.hwnd, TIMER_CAPTURE, 16, nullptr);
        // Intentionally do NOT call ensure_environment() at startup:
        // WebView2 is created strictly on-demand when the player opens a Phone or TV app,
        // avoiding low-address memory contention with Tequila Native and saving RAM.
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    close_login_window(false);
    g_state.handset.hide();
    g_state.tv_surface.hide();
    auto release_slot = [](WebSlot& s) {
        destroy_slot_webview(s);
        if (s.host_hwnd) { DestroyWindow(s.host_hwnd); s.host_hwnd = nullptr; }
    };
    release_slot(g_state.phone_yt);
    release_slot(g_state.phone_tt);
    release_slot(g_state.phone_tw);
    release_slot(g_state.tv_yt);
    release_slot(g_state.tv_tw);
    release_slot(g_state.tv_tt);
    if (g_state.env) { g_state.env->Release(); g_state.env = nullptr; }
    if (g_state.wic) { g_state.wic->Release(); g_state.wic = nullptr; }
    if (g_state.hwnd) { DestroyWindow(g_state.hwnd); g_state.hwnd = nullptr; }
    if (g_state.wv2_loader) { FreeLibrary(g_state.wv2_loader); g_state.wv2_loader = nullptr; }
    if (SUCCEEDED(com_hr)) CoUninitialize();
}

void push_command(Command&& c) {
    {
        std::lock_guard<std::mutex> lock(g_state.cmd_mtx);
        g_state.cmd_queue.push(std::move(c));
    }
    if (g_state.hwnd) PostMessageW(g_state.hwnd, WM_PHONEWEB_CMD, 0, 0);
}

void post_tv_dist_gain(float gain) {
    if (g_state.shutting_down.load(std::memory_order_relaxed)) return;
    Command c;
    c.cmd = "tv_dist_gain";
    c.dist_gain = gain;
    push_command(std::move(c));
}

void VISE_CALL on_phoneweb_event(void* /*user*/, vise_str_view_t /*name*/, vise_str_view_t payload_json) {
    if (g_state.shutting_down.load() || !payload_json.data || payload_json.len == 0) return;
    std::string json(payload_json.data, payload_json.len);
    Command c;
    if (!json_get_string(json, "cmd", c.cmd)) return;

    json_get_string(json, "app", c.app);
    json_get_string(json, "target", c.target);
    json_get_string(json, "action", c.action);
    json_get_int(json, "channel", c.channel);
    json_get_int(json, "rt_id", c.rt_id);
    json_get_bool(json, "autopause", c.autopause);
    json_get_float(json, "volume", c.volume);
    json_get_bool(json, "muted", c.muted);
    json_get_float(json, "x", c.cx);
    json_get_float(json, "y", c.cy);
    json_get_bool(json, "typing", c.typing);
    json_get_bool(json, "enabled", c.enabled);
    json_get_bool(json, "controlling", c.controlling);
    push_command(std::move(c));
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!host || !info) return VISE_ERR_INVALID_ARG;
    if (host->abi_major != 1 || host->abi_minor < 3) return VISE_ERR_ABI_MISMATCH;

    static const char kName[]    = "Phone & TV Web 3D (YouTube, Twitch, TikTok)";
    static const char kVersion[] = "3.0.0";
    static const char kAuthor[]  = "zMngo";

    info->size      = sizeof(*info);
    info->abi_major = 1;
    info->abi_minor = 3;
    info->name      = {kName, sizeof(kName) - 1};
    info->version   = {kVersion, sizeof(kVersion) - 1};
    info->author    = {kAuthor, sizeof(kAuthor) - 1};

    g_host = host;
    g_state.shutting_down.store(false);

    if (host->subscribe_event) {
        static const char kEvt[] = "phoneweb:cmd";
        vise_str_view_t ev{kEvt, sizeof(kEvt) - 1};
        host->subscribe_event(host->ctx, ev, on_phoneweb_event, nullptr, &g_state.event_handle);
    }

    g_state.ui_thread = std::thread(ui_thread_main);
    tv_watch::install(host);
    log_info("[phone_web] init OK (3D Phone + In-Game TV SRV engine + Game TV Bink hooks)");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    g_state.shutting_down.store(true);
    g_state.phone_active.store(false);
    g_state.tv_active.store(false);
    tv_watch::shutdown(host);
    if (host && host->unsubscribe_event && vise_handle_valid(g_state.event_handle)) {
        host->unsubscribe_event(host->ctx, g_state.event_handle);
        g_state.event_handle = {0, 0};
    }
    Command c;
    c.cmd = "shutdown";
    push_command(std::move(c));
    if (g_state.ui_thread.joinable()) g_state.ui_thread.join();
    g_host = nullptr;
}
