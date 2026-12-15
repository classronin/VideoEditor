// 工程存档（.ve）。格式写在本文件里，只有一处答案。
//
// 为什么不照 Blender 的 .blend：那是 DNA 反射序列化（makesdna 把每个结构体的布局
// 反射成一张表，读写都走同一张表），代价是整套 makesdna 的注册与版本迁移机制，
// 换来的是「任意结构体都能存」。本工程的工程数据只有 Project 一个根、字段二十来个，
// 直接按字段写比带一套反射解析器可靠得多，也不会因为改一个成员就悄悄读错位。
// 不存版本号：单人工程只认当前这一版布局，旧 .ve 不兼容读（读坏了靠 magic + 边界检查
// 报「文件断了」兜底）。
//
// 布局（小端）：
//   "VSEP"       4 字节 magic
//   OutputFormat 的 14 个字段（见 put_fmt）
//   i32 chan_count / f64 playhead / f64 duration
//   tracks:    u32 n, 每条 i32 index + wstr name + u8 muted + u8 locked
//   clips:     u32 n, 每条见 put_clip
//   trackers:  u32 n, 每条 i32 id + f64 ofs_x/ofs_y/diam + i32 start/end + 2 条曲线
// wstr = u32 字符数 + UTF-16LE 字节。曲线 = u8 hold_endpoints + u8 accel_smooth +
// u32 键数 + 逐键 {f64 x, f32 y/h1x/h1y/h2x/h2y, u8 interp/h1/h2/locked_final}。
//
// 不存的：Clip::info（由 MediaCache 持有，读回时按 source_path 重新探）、
// 所有派生量（duration 存着只为对账，读回还会 recompute_duration）。
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

#include "app.h"
#include "media.h"

namespace {

constexpr uint32_t kMagic = 0x50455356u;  // 'VSEP' 按小端读

struct Buf {
  std::vector<unsigned char> b;
  void raw(const void *p, size_t n) {
    const unsigned char *q = static_cast<const unsigned char *>(p);
    b.insert(b.end(), q, q + n);
  }
  void u8v(unsigned v) {
    unsigned char c = static_cast<unsigned char>(v);
    b.push_back(c);
  }
  void u32v(uint32_t v) { raw(&v, sizeof v); }
  void i32v(int v) { raw(&v, sizeof v); }
  void i64v(int64_t v) { raw(&v, sizeof v); }
  void f32v(float v) { raw(&v, sizeof v); }
  void f64v(double v) { raw(&v, sizeof v); }
  void wstr(const std::wstring &s) {
    u32v(uint32_t(s.size()));
    if (!s.empty()) raw(s.data(), s.size() * sizeof(wchar_t));
  }
};

void put_curve(Buf &o, const FCurve &c) {
  o.u8v(c.hold_endpoints ? 1 : 0);
  o.u8v(c.accel_smooth ? 1 : 0);
  o.u32v(uint32_t(c.keys.size()));
  for (const Key &k : c.keys) {
    o.f64v(k.x);
    o.f32v(k.y);
    o.f32v(k.h1x);
    o.f32v(k.h1y);
    o.f32v(k.h2x);
    o.f32v(k.h2y);
    o.u8v(k.interp);
    o.u8v(k.h1);
    o.u8v(k.h2);
    o.u8v(k.locked_final ? 1 : 0);
  }
}

void put_fmt(Buf &o, const OutputFormat &f) {
  o.i32v(f.width);
  o.i32v(f.height);
  o.i32v(f.fps);
  o.f64v(f.fps_base);
  o.f64v(f.par_x);
  o.f64v(f.par_y);
  o.i32v(f.scale_percent);
  o.i32v(f.frame_start);
  o.i32v(f.frame_end);
  o.i32v(f.frame_step);
  o.i32v(f.crf);
  o.i32v(f.bitrate);
  o.i32v(f.speed);
  o.u8v(f.no_audio ? 1 : 0);
}

void put_text(Buf &o, const TextVars &t) {
  // 内容键表：先条数，再每条 (局部帧, 内容)。style 仍是一份（整条文本带共用）。
  o.u32v(uint32_t(t.keys.size()));
  for (const TextKey &k : t.keys) {
    o.f64v(k.frame);
    o.wstr(k.content);
  }
  o.wstr(t.family);
  o.u8v(t.bold ? 1 : 0);
  o.u8v(t.italic ? 1 : 0);
  o.f64v(t.size);
  o.f64v(t.line_spacing);
  for (float v : t.color) o.f32v(v);
  for (float v : t.outline_color) o.f32v(v);
  o.f64v(t.outline_width);
  for (float v : t.box_color) o.f32v(v);
  o.f64v(t.box_margin);
  o.f64v(t.box_roundness);
}

void put_clip(Buf &o, const Clip &c) {
  // 源：只存路径。info 是 MediaCache 里的只读缓存，读回时按路径重探（见文件头）。
  o.wstr(c.source_path);
  // id 是条带的身份（预览按 lane=id 建流、connections 按 id 指人、a.sel 存 id），
  // 重新编号会让读回的东西各自指向别人 ⇒ 必须原样存。
  o.i64v(c.id);
  o.i32v(c.track);
  o.i32v(int(c.kind));
  put_text(o, c.text);
  o.f64v(c.timeline_start);
  o.f64v(c.source_in);
  o.f64v(c.duration);
  o.u32v(uint32_t(c.retiming.size()));
  for (const RetimeKey &k : c.retiming) {
    o.f64v(k.strip_frame);
    o.f64v(k.src);
  }
  o.u8v(c.show_retiming ? 1 : 0);
  o.u8v(c.muted ? 1 : 0);
  o.u8v(c.locked ? 1 : 0);
  o.i32v(c.handle_sel);
  o.f64v(c.ofs_x);
  o.f64v(c.ofs_y);
  o.f64v(c.scale_x);
  o.f64v(c.scale_y);
  o.f64v(c.rotation);
  o.f64v(c.origin_x);
  o.f64v(c.origin_y);
  o.u8v(c.flip_x ? 1 : 0);
  o.u8v(c.flip_y ? 1 : 0);
  o.i32v(c.crop_l);
  o.i32v(c.crop_r);
  o.i32v(c.crop_t);
  o.i32v(c.crop_b);
  o.i32v(c.res_w);
  o.i32v(c.res_h);
  for (int i = 0; i < kAnimCount; i++) put_curve(o, c.anim[i]);
  o.wstr(c.label);
  o.u32v(uint32_t(c.connections.size()));
  for (int64_t id : c.connections) o.i64v(id);
  o.i32v(c.tracker_id);
}

void put_tracker(Buf &o, const Tracker &t) {
  o.i32v(t.id);
  o.f64v(t.ofs_x);
  o.f64v(t.ofs_y);
  o.f64v(t.diam);
  o.i32v(t.start);
  o.i32v(t.end);
  put_curve(o, t.anim[0]);
  put_curve(o, t.anim[1]);
}

// ---------------------------------------------------------------- 读（put_* 的镜像）
// 全部按「先问够不够、再读」走：任何一步越界就 ok=false，后面的读都退化成空操作。
// 上层只在 ok 仍然为真时才把临时 Project 换进 App —— 坏文件不会留下半个工程。
struct Rd {
  const unsigned char *p = nullptr;
  size_t n = 0, at = 0;
  bool ok = true;

  bool need(size_t k) {
    if (!ok || k > n - at) {
      ok = false;
      return false;
    }
    return true;
  }
  void raw(void *d, size_t k) {
    if (!need(k)) return;
    std::memcpy(d, p + at, k);
    at += k;
  }
  unsigned u8v() {
    unsigned char c = 0;
    raw(&c, 1);
    return unsigned(c);
  }
  uint32_t u32v() {
    uint32_t v = 0;
    raw(&v, 4);
    return v;
  }
  int i32v() {
    int32_t v = 0;
    raw(&v, 4);
    return int(v);
  }
  int64_t i64v() {
    int64_t v = 0;
    raw(&v, 8);
    return v;
  }
  float f32v() {
    float v = 0;
    raw(&v, 4);
    return v;
  }
  double f64v() {
    double v = 0;
    raw(&v, 8);
    return v;
  }
  std::wstring wstr() {
    std::wstring s;
    const uint32_t k = u32v();
    if (!ok) return s;
    if (k > (n - at) / sizeof(wchar_t)) {  // 长度字段本身就是坏的
      ok = false;
      return s;
    }
    s.resize(k);
    if (k) raw(s.data(), size_t(k) * sizeof(wchar_t));
    return s;
  }
};

// 一个「条数」的上限：坏文件里 count 可能是 40 亿，resize 之前先挡一下。
constexpr uint32_t kMaxCount = 1u << 22;

FCurve get_curve(Rd &r) {
  FCurve c;
  c.hold_endpoints = r.u8v() != 0;
  c.accel_smooth = r.u8v() != 0;
  const uint32_t n = r.u32v();
  if (!r.ok || n > kMaxCount) {
    r.ok = false;
    return c;
  }
  c.keys.resize(n);
  for (Key &k : c.keys) {
    k.x = r.f64v();
    k.y = r.f32v();
    k.h1x = r.f32v();
    k.h1y = r.f32v();
    k.h2x = r.f32v();
    k.h2y = r.f32v();
    k.interp = uint8_t(r.u8v());
    k.h1 = uint8_t(r.u8v());
    k.h2 = uint8_t(r.u8v());
    k.locked_final = r.u8v() != 0;
  }
  return c;
}

void get_fmt(Rd &r, OutputFormat &f) {
  f.width = r.i32v();
  f.height = r.i32v();
  f.fps = r.i32v();
  f.fps_base = r.f64v();
  f.par_x = r.f64v();
  f.par_y = r.f64v();
  f.scale_percent = r.i32v();
  f.frame_start = r.i32v();
  f.frame_end = r.i32v();
  f.frame_step = r.i32v();
  f.crf = r.i32v();
  f.bitrate = r.i32v();
  f.speed = r.i32v();
  f.no_audio = r.u8v() != 0;
}

TextVars get_text(Rd &r) {
  TextVars t;
  t.keys.clear();
  const uint32_t n = r.u32v();
  if (!r.ok || n > uint32_t(app::kTextKeyMax)) {
    r.ok = false;
    return t;
  }
  t.keys.resize(n);
  for (TextKey &k : t.keys) {
    k.frame = r.f64v();
    k.content = r.wstr();
  }
  t.normalize_keys();
  t.family = r.wstr();
  t.bold = r.u8v() != 0;
  t.italic = r.u8v() != 0;
  t.size = r.f64v();
  t.line_spacing = r.f64v();
  for (float &v : t.color) v = r.f32v();
  for (float &v : t.outline_color) v = r.f32v();
  t.outline_width = r.f64v();
  for (float &v : t.box_color) v = r.f32v();
  t.box_margin = r.f64v();
  t.box_roundness = r.f64v();
  return t;
}

Clip get_clip(Rd &r) {
  Clip c;
  c.source_path = r.wstr();
  c.id = r.i64v();
  c.track = r.i32v();
  c.kind = StripKind(r.i32v());
  c.text = get_text(r);
  c.timeline_start = r.f64v();
  c.source_in = r.f64v();
  c.duration = r.f64v();
  const uint32_t rk = r.u32v();
  if (!r.ok || rk > kMaxCount) {
    r.ok = false;
    return c;
  }
  c.retiming.resize(rk);
  for (RetimeKey &k : c.retiming) {
    k.strip_frame = r.f64v();
    k.src = r.f64v();
  }
  c.show_retiming = r.u8v() != 0;
  c.muted = r.u8v() != 0;
  c.locked = r.u8v() != 0;
  c.handle_sel = r.i32v();
  c.ofs_x = r.f64v();
  c.ofs_y = r.f64v();
  c.scale_x = r.f64v();
  c.scale_y = r.f64v();
  c.rotation = r.f64v();
  c.origin_x = r.f64v();
  c.origin_y = r.f64v();
  c.flip_x = r.u8v() != 0;
  c.flip_y = r.u8v() != 0;
  c.crop_l = r.i32v();
  c.crop_r = r.i32v();
  c.crop_t = r.i32v();
  c.crop_b = r.i32v();
  c.res_w = r.i32v();
  c.res_h = r.i32v();
  for (int i = 0; i < kAnimCount; i++) c.anim[i] = get_curve(r);
  c.label = r.wstr();
  const uint32_t cn = r.u32v();
  if (!r.ok || cn > kMaxCount) {
    r.ok = false;
    return c;
  }
  c.connections.resize(cn);
  for (int64_t &id : c.connections) id = r.i64v();
  c.tracker_id = r.i32v();
  return c;
}

Tracker get_tracker(Rd &r) {
  Tracker t;
  t.id = r.i32v();
  t.ofs_x = r.f64v();
  t.ofs_y = r.f64v();
  t.diam = r.f64v();
  t.start = r.i32v();
  t.end = r.i32v();
  t.anim[0] = get_curve(r);
  t.anim[1] = get_curve(r);
  return t;
}

}  // namespace

namespace app {

bool is_project_path(const std::wstring &path) {
  // 只看后缀，不碰磁盘：拖放/「打开」在决定走哪条路之前不需要（也不该）去读文件。
  const size_t dot = path.find_last_of(L'.');
  const size_t slash = path.find_last_of(L"\\/");
  if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return false;
  std::wstring ext = path.substr(dot);
  for (wchar_t &ch : ext) ch = wchar_t(towlower(ch));
  return ext == L".ve";
}

bool save_project(App &a, const std::wstring &path, std::wstring *err) {
  // 落点：调用方给就用它；没给就现算一个（= 存一份新的，不覆盖前一份）。
  // 目录、文件名、-VE<n> 全在 project_target_path 一处，这里只负责写。
  const std::wstring target = path.empty() ? project_target_path(a) : path;

  Buf o;
  o.b.reserve(1 << 16);
  o.u32v(kMagic);
  put_fmt(o, a.project.fmt);
  o.i32v(a.project.chan_count);
  o.f64v(a.project.playhead);
  o.f64v(a.project.duration);
  o.u32v(uint32_t(a.project.tracks.size()));
  for (const Track &t : a.project.tracks) {
    o.i32v(t.index);
    o.wstr(t.name);
    o.u8v(t.muted ? 1 : 0);
    o.u8v(t.locked ? 1 : 0);
  }
  o.u32v(uint32_t(a.project.clips.size()));
  for (const Clip &c : a.project.clips) put_clip(o, c);
  o.u32v(uint32_t(a.project.trackers.size()));
  for (const Tracker &t : a.project.trackers) put_tracker(o, t);

  // 先写同目录的 .tmp，再整份替换目标：写到一半崩了/掉电，原来那份 .ve 还在，
  // 不会留下半截存档；替换用 MoveFileEx 的原子换名（别的程序要么看见旧的，要么看见新的）。
  const std::wstring tmp = target + L".tmp";
  HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (err) *err = L"保存失败：写不进这个位置（目标被占用或没有权限）";
    return false;
  }
  DWORD wrote = 0;
  const bool ok = WriteFile(h, o.b.data(), DWORD(o.b.size()), &wrote, nullptr) != 0 &&
                  wrote == DWORD(o.b.size());
  CloseHandle(h);
  if (!ok) {
    DeleteFileW(tmp.c_str());
    if (err) *err = L"保存失败：写入中断";
    return false;
  }
  if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tmp.c_str());
    if (err) *err = L"保存失败：无法替换目标文件（被占用或没有权限）";
    return false;
  }
  a.project_path = target;
  return true;
}

bool load_project(App &a, const std::wstring &path, std::wstring *err) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (err) *err = L"打不开这个文件";
    return false;
  }
  LARGE_INTEGER sz{};
  std::vector<unsigned char> data;
  bool ok = GetFileSizeEx(h, &sz) != 0 && sz.QuadPart > 0 && sz.QuadPart <= (256ll << 20);
  if (ok) {
    data.resize(size_t(sz.QuadPart));
    DWORD got = 0;
    ok = ReadFile(h, data.data(), DWORD(data.size()), &got, nullptr) != 0 &&
         got == DWORD(data.size());
  }
  CloseHandle(h);
  if (!ok) {
    if (err) *err = L"文件读不出来（空的、过大，或读取中断）";
    return false;
  }

  Rd r;
  r.p = data.data();
  r.n = data.size();
  if (r.u32v() != kMagic) {
    if (err) *err = L"不是本工程的存档（文件头不对）";
    return false;
  }

  // 先整体读进临时对象：任何一处不对就直接扔掉，界面上那个工程原样不动。
  Project p;
  get_fmt(r, p.fmt);
  p.chan_count = r.i32v();
  p.playhead = r.f64v();
  p.duration = r.f64v();

  uint32_t n = r.u32v();
  if (!r.ok || n > kMaxCount) {
    if (err) *err = L"工程文件损坏（通道表）";
    return false;
  }
  p.tracks.resize(n);
  for (Track &t : p.tracks) {
    t.index = r.i32v();
    t.name = r.wstr();
    t.muted = r.u8v() != 0;
    t.locked = r.u8v() != 0;
  }

  n = r.u32v();
  if (!r.ok || n > kMaxCount) {
    if (err) *err = L"工程文件损坏（条带表）";
    return false;
  }
  p.clips.resize(n);
  for (Clip &c : p.clips) c = get_clip(r);

  n = r.u32v();
  if (!r.ok || n > kMaxCount) {
    if (err) *err = L"工程文件损坏（追踪表）";
    return false;
  }
  p.trackers.resize(n);
  for (Tracker &t : p.trackers) t = get_tracker(r);

  if (!r.ok) {
    wchar_t b[128];
    swprintf(b, 128, L"工程文件在 %zu 字节处断了（文件被截短？）", r.at);
    if (err) *err = b;
    return false;
  }

  a.project = std::move(p);
  a.project_path = path;
  // 条带编号的计数器：读回的东西 id 是存档里的，新增的必须接着往上走，否则新片段会和
  // 老片段撞同一个 id（预览按 lane=id 建流，一撞就是两条带抢一条流）。
  // next_id 本身不回退（见 ops.cpp 快照那一段的注释），所以只往上推、不往下收。
  for (const Clip &c : a.project.clips) a.next_id = std::max(a.next_id, c.id + 1);
  // 重新绑 info：存档里只有 source_path，VideoInfo 是 MediaCache 的只读缓存，不落盘。
  // 找不到文件的条带留着（画面空、导出跳过），但要报出来 —— 不然用户以为工程存坏了。
  int missing = 0;
  for (Clip &c : a.project.clips) {
    if (c.kind == kStripText || c.source_path.empty()) continue;
    std::wstring e;
    c.info = MediaCache::instance().open(c.source_path, &e);
    if (!c.info) ++missing;
  }
  a.sel.clear();
  a.retime_sel.clear();
  a.selected = -1;
  a.track_sel = a.project.trackers.empty() ? -1 : 0;
  a.key_field = 0;
  a.gesture.reset();
  // 输入态/重命名态/拖拽数值钮/弹出菜单都是「上一个工程」的会话状态，和选中一样换工程就作废：
  // 否则数值框会把新工程里同 id 的字段当旧目标提交，重命名会指到不存在的通道上。
  a.edit_id = 0;
  a.edit_text.clear();
  a.edit_ts = {};
  a.edit_anchor = -1;
  a.edit_scroll = 0.0f;
  a.edit_sb_drag = false;
  a.edit_sb_y = 0.0f;
  a.edit_undo.clear();
  a.edit_redo.clear();
  a.edit_coalesce = false;
  a.rename_track = -1;
  a.rename_text.clear();
  a.ndrag = ui::NumDrag{};
  a.pop.close();
  // 换工程之前先把播放停下来：否则播放循环会拿着旧工程的计时继续走，音频也还挂着旧的。
  if (a.playing) toggle_play(a);
  recompute_duration(a);
  layout(a);
  undo_reset(a);
  sync_preview(a);
  sync_audio(a);
  a.dirty = kRegionAll;
  if (missing > 0) {
    wchar_t b[160];
    swprintf(b, 160, L"工程已打开，但有 %d 个素材找不到（路径变了或文件被移走）", missing);
    set_status(a, b);
  } else {
    set_status(a, L"工程已打开：" + path);
  }
  return true;
}

}  // namespace app