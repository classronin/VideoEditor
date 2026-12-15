// 「设置」的实现：一个纯文本文件，键值一行一条。
// 为什么是文件而不是注册表：需求要的是「保存启动默认 / 恢复启动默认」这一对操作，
// 删文件 = 恢复默认，语义最直接，也最容易在自动化验证里核对（读回来一行行比对即可）。
#include "settings.h"

#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app.h"

namespace app {
namespace {
constexpr int kMinWinW = 400;   // 小于这个宽度的窗口矩形不当它是真的（多半是读坏了）
constexpr int kMinWinH = 300;

// 「panel」那一行：左侧每一组标题左边的小三角各一位，1=展开。格子按 PanelId 的下标定，
// 不是面板自上而下的视觉顺序（文本排在末尾，画在「格式」之后）。
std::string panel_line(const App &a) {
  std::string s = "panel";
  for (int i = 0; i < kPanelCount; i++) s += ' ' + std::to_string(int(a.panel_open[i]));
  return s;
}

std::wstring local_app_data() {
  wchar_t buf[MAX_PATH];
  if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, buf))) return std::wstring();
  return std::wstring(buf);
}

// 设置文件里唯一两处「长度没有上界」的值就是文本的内容和家族名，所以行按不定长读：
// 定长缓冲会把超出的一截留成下一行，读回来的是半句话 + 一行读不懂的垃圾。
bool read_line(FILE *f, std::string &out) {
  out.clear();
  char buf[256];
  while (fgets(buf, sizeof buf, f)) {
    out += buf;
    if (!out.empty() && out.back() == '\n') {
      out.pop_back();
      return true;
    }
  }
  return !out.empty();
}

std::string utf8_of(const std::wstring &w) {
  if (w.empty()) return std::string();
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring wide_of(const std::string &s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
  return w;
}

// 文本参数两行：一行开关与数（样式、字号行距、三个相对量、三层色）+ 字体家族。
// 内容（内容键表 / 那串字）按需求不进启动默认：关掉 exe 不保存文本的内容，下次新建文本
// 永远从出厂那一条键（帧 0「文本」）起；内容只活在工程 .ve 里。
std::string text_lines(const TextVars &t) {
  char buf[512];
  snprintf(buf, sizeof buf,
           "text %d %d %.4f %.4f %.6f %.6f %.6f"
           " %.7g %.7g %.7g %.7g %.7g %.7g %.7g %.7g %.7g %.7g %.7g %.7g\n",
           int(t.bold), int(t.italic), t.size, t.line_spacing, t.outline_width, t.box_margin,
           t.box_roundness, t.color[0], t.color[1], t.color[2], t.color[3], t.outline_color[0],
           t.outline_color[1], t.outline_color[2], t.outline_color[3], t.box_color[0],
           t.box_color[1], t.box_color[2], t.box_color[3]);
  return std::string(buf) + "text_family " + utf8_of(t.family) + "\n";
}

// 只有显式读到的行才覆盖：一份只写了 text 没有 text_content 的清单，不该被当成「内容清空」。
bool text_row(const std::string &line, TextVars &t) {
  int b = 0, i = 0;
  double size = 0, ls = 0, ow = 0, bm = 0, br = 0;
  float c[12] = {};
  if (sscanf(line.c_str(),
             "text %d %d %lf %lf %lf %lf %lf %f %f %f %f %f %f %f %f %f %f %f %f", &b, &i, &size,
             &ls, &ow, &bm, &br, &c[0], &c[1], &c[2], &c[3], &c[4], &c[5], &c[6], &c[7], &c[8],
             &c[9], &c[10], &c[11]) != 19)
    return false;
  t.bold = b != 0;
  t.italic = i != 0;
  t.size = size;
  t.line_spacing = ls;
  t.outline_width = ow;
  t.box_margin = bm;
  t.box_roundness = br;
  for (int k = 0; k < 4; k++) t.color[k] = c[k];
  for (int k = 0; k < 4; k++) t.outline_color[k] = c[4 + k];
  for (int k = 0; k < 4; k++) t.box_color[k] = c[8 + k];
  return true;
}
}  // namespace

std::wstring data_dir() {
  // 只算一次：第一次调用就把目录建出来，后面所有模块拿的都是同一个路径。
  static const std::wstring cached = [] {
    wchar_t exe[MAX_PATH]{};
    std::wstring dir;
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
      dir.assign(exe);
      const size_t slash = dir.find_last_of(L"\\/");
      if (slash != std::wstring::npos) dir.resize(slash);
    }
    // 首选：与 exe 同级（绿色版形态，拷走整个文件夹就是全部数据）
    if (!dir.empty()) {
      const std::wstring p = dir + L"\\VEData";
      if (CreateDirectoryW(p.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return p;
    }
    // 退路：exe 放在没有写权限的地方（Program Files 之类）
    const std::wstring base = local_app_data();
    if (base.empty()) return std::wstring();
    CreateDirectoryW((base + L"\\VideoEditor").c_str(), nullptr);
    const std::wstring p = base + L"\\VideoEditor\\VEData";
    if (CreateDirectoryW(p.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return p;
    return std::wstring();
  }();
  return cached;
}

std::wstring settings_path() {
  const std::wstring d = data_dir();
  if (!d.empty()) return d + L"\\settings.txt";
  const std::wstring base = local_app_data();  // 兜底：跟老版本同一个位置
  return base.empty() ? std::wstring() : base + L"\\VSE\\settings.txt";
}

// 老位置（%LOCALAPPDATA%\VSE\settings.txt）搬一次：升级后设置不丢，也不留两个真相。
// 只在「新位置还没有文件」时搬，之后就以 VEData 为准。
static void migrate_old_settings(const std::wstring &dst) {
  if (dst.empty() || GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) return;
  const std::wstring base = local_app_data();
  if (base.empty()) return;
  const std::wstring old = base + L"\\VSE\\settings.txt";
  if (GetFileAttributesW(old.c_str()) == INVALID_FILE_ATTRIBUTES) return;
  if (CopyFileW(old.c_str(), dst.c_str(), FALSE)) trace(L"settings: 已从 " + old + L" 迁到 " + dst);
}

// 一行一个键，读不懂的行直接跳过：老版本的设置文件不该让新程序起不来。
void settings_load(App &a) {
  const std::wstring p = settings_path();
  migrate_old_settings(p);
  FILE *f = p.empty() ? nullptr : _wfopen(p.c_str(), L"rb");
  if (!f) {
    trace(L"settings load: 无文件 ⇒ 全部走出厂默认");
    return;
  }
  OutputFormat &m = a.project.fmt;
  std::string line;
  int n = 0;
  while (read_line(f, line)) {
    const char *raw = line.c_str();
    int i0 = 0, i1 = 0, i2 = 0, i3 = 0, i4 = 0;
    double d0 = 0.0, d1 = 0.0;
    // 文本的内容行（老版本写过的 text_key / text_content）按需求不恢复：直接跳过，
    // 内容永远从出厂默认「文本」起，只存样式与字体家族。
    if (line.rfind("text_key ", 0) == 0 || line.rfind("text_content", 0) == 0) {
      continue;
    } else if (line.rfind("text_family ", 0) == 0) {
      a.text_def.family = wide_of(line.substr(12));
    } else if (line.rfind("text ", 0) == 0) {
      text_row(line, a.text_def);
    } else if (sscanf(raw, "window %d %d %d %d %d", &i0, &i1, &i2, &i3, &i4) == 5) {
      if (i3 >= kMinWinW && i4 >= kMinWinH) {
        // 存过的那块屏幕拔掉以后，矩形可能整个落在桌面外（看得见日志看不见窗口）。
        // 不丢弃，只把它拉回虚拟桌面里：宽高照存，位置夹到还能抓到标题栏。
        const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        a.win_saved = true;
        a.win_max = i0 != 0;
        a.win_w = i3;
        a.win_h = i4;
        a.win_x = std::min(std::max(i1, vx - i3 + 100), std::max(vx, vx + vw - 100));
        a.win_y = std::min(std::max(i2, vy), std::max(vy, vy + vh - 40));
      }
    } else if (sscanf(raw, "resolution %d %d", &i0, &i1) == 2) {
      if (i0 > 0 && i1 > 0) {
        m.width = i0;
        m.height = i1;
      }
    } else if (sscanf(raw, "aspect %lf %lf", &d0, &d1) == 2) {
      // xasp/yasp 的 RNA 范围是 1..200（rna_scene.cc:7452 起），越界当读坏了丢掉。
      if (d0 >= 1.0 && d0 <= 200.0 && d1 >= 1.0 && d1 <= 200.0) {
        m.par_x = d0;
        m.par_y = d1;
      }
    } else if (sscanf(raw, "fps %d %lf", &i0, &d0) == 2) {
      if (i0 > 0 && d0 > 0.0) {
        m.fps = i0;
        m.fps_base = d0;
      }
    } else if (sscanf(raw, "crf %d", &i0) == 1) {
      // -1 = 恒定码率（FFM_CRF_NONE）是合法档位，CRF 本身只收 0..51。
      if (i0 == -1 || (i0 >= 0 && i0 <= 51)) m.crf = i0;
    } else if (sscanf(raw, "speed %d", &i0) == 1) {
      // eFFMpegPreset 只有三个数：GOOD 10 / BEST 11 / REALTIME 12，读坏就当没有这一行。
      if (i0 == 10 || i0 == 11 || i0 == 12) m.speed = i0;
    } else if (sscanf(raw, "bitrate %d", &i0) == 1) {
      // kbit/s，0 = 不发码率（Blender 的新场景默认）；负数读坏，当没有这一行。
      if (i0 >= 0) m.bitrate = i0;
    } else if (sscanf(raw, "no_audio %d", &i0) == 1) {
      m.no_audio = i0 != 0;
    } else if (strncmp(raw, "lock ", 5) == 0) {
      // XY 成对锁：位置、缩放、分辨率各一位。出厂默认都是锁着，所以只有显式写了 0 才解锁。
      // 分辨率那位是后加的：老清单只有两个数，读不到第三个数就不动它（保持默认的锁）。
      const int nf = sscanf(raw, "lock %d %d %d", &i0, &i1, &i2);
      if (nf < 2) continue;  // 读坏当没有这一行
      a.lock_pos = i0 != 0;
      a.lock_scale = i1 != 0;
      if (nf >= 3) a.lock_res = i2 != 0;
    } else if (sscanf(raw, "layout %d %d %d %d", &i0, &i1, &i2, &i3) >= 3) {  // 左侧面板折叠 + 两条分隔条 + 面板在哪一边。
      // 存的是像素，读回来仍由 layout() 夹到合法区间，所以这里只挡「明显读坏了」（<=0）。
      // 第 4 个字段是后加的：老清单只有 3 个数，i3 保持 0 = 面板放左（出厂默认）。
      a.sidebar_on = i0 != 0;
      if (i1 > 0) a.props_px = float(i1);
      if (i2 > 0) a.tl_px = float(i2);
      a.props_side = i3 != 0;
    } else if (strncmp(raw, "panel ", 6) == 0) {
      // 每一组标题左边的小三角（PanelId 的下标顺序），一位一组、1=展开。
      // 出厂全展开，所以行里缺的格子保持展开，多余的格子忽略。
      const char *q = raw + 6;
      for (int i = 0; i < kPanelCount; i++) {
        char *end = nullptr;
        const long v = strtol(q, &end, 10);
        if (end == q) break;
        a.panel_open[i] = v != 0;
        q = end;
      }
    } else if (sscanf(raw, "grid %d", &i0) == 1) {
      // 出厂默认是开（做跟踪要靠它找画面中心），所以只有显式写了 0 才关。
      a.preview_grid = i0 != 0;
    } else {
      continue;
    }
    ++n;
  }
  fclose(f);
  a.text_def.normalize_keys();  // 键表不变量：非空、首键帧 0、帧互不相同、不排序
  wchar_t b[320];
  swprintf(b, 320,
           L"settings load: %d 项生效 窗口=%d %d,%d %dx%d 最大化=%d 分辨率=%dx%d 宽高比=%.3f/%.3f "
           L"帧率=%d/%.3f CRF=%d 速度=%d 码率=%d 无音频=%d 面板=%d 宽=%d 时间线高=%d 面板边=%d 位置锁=%d 缩放锁=%d "
           L"网格=%d 小三角=%d%d%d%d%d%d%d%d",
           n, int(a.win_saved), a.win_x, a.win_y, a.win_w, a.win_h, int(a.win_max), m.width,
           m.height, m.par_x, m.par_y, m.fps, m.fps_base, m.crf, m.speed, m.bitrate,
           int(m.no_audio),
           int(a.sidebar_on), int(a.props_px), int(a.tl_px), int(a.props_side), int(a.lock_pos),
           int(a.lock_scale), int(a.preview_grid), int(a.panel_open[0]), int(a.panel_open[1]),
           int(a.panel_open[2]), int(a.panel_open[3]), int(a.panel_open[4]), int(a.panel_open[5]),
           int(a.panel_open[6]), int(a.panel_open[7]));
  trace(b);
  const TextVars &t = a.text_def;
  wchar_t w[200];
  swprintf(w, 200,
           L"settings load 文本: 家族=%ls 内容键=%d(首键=%d字) 字号=%.4g 行距=%.4g 粗=%d 斜=%d 轮廓=%.6f "
           L"边距=%.6f 圆度=%.6f",
           t.family.c_str(), int(t.keys.size()), int(t.keys.empty() ? 0 : t.keys.front().content.size()),
           t.size, t.line_spacing, int(t.bold), int(t.italic), t.outline_width, t.box_margin,
           t.box_roundness);
  trace(w);
}

void settings_save(App &a) {
  const std::wstring dir = data_dir();
  if (dir.empty()) {
    set_status(a, L"保存失败：找不到可写的数据目录");
    return;
  }
  const std::wstring p = settings_path();
  FILE *f = _wfopen(p.c_str(), L"wb");
  if (!f) {
    set_status(a, L"保存失败：写不了 " + p);
    trace(L"settings save: 打不开文件 " + p);
    return;
  }
  fprintf(f, "vse.settings 1\n");
  // 存的是「还原态」矩形 + 当前是不是最大化：最大化状态下 GetWindowRect 拿到的是
  // 盖住任务栏的那块，退出后没法还原，所以走 WINDOWPLACEMENT::rcNormalPosition。
  WINDOWPLACEMENT wp{};
  wp.length = sizeof(wp);
  if (a.hwnd && GetWindowPlacement(a.hwnd, &wp) && wp.showCmd != SW_HIDE &&
      wp.rcNormalPosition.right > wp.rcNormalPosition.left) {
    const RECT &r = wp.rcNormalPosition;
    fprintf(f, "window %d %d %d %d %d\n", wp.showCmd == SW_SHOWMAXIMIZED ? 1 : 0, int(r.left),
            int(r.top), int(r.right - r.left), int(r.bottom - r.top));
  }
  const OutputFormat &m = a.project.fmt;
  fprintf(f, "resolution %d %d\n", m.width, m.height);
  fprintf(f, "aspect %.6f %.6f\n", m.par_x, m.par_y);
  fprintf(f, "fps %d %.6f\n", m.fps, m.fps_base);
  fprintf(f, "crf %d\n", m.crf);
  fprintf(f, "speed %d\n", m.speed);
  fprintf(f, "bitrate %d\n", m.bitrate);
  fprintf(f, "no_audio %d\n", m.no_audio ? 1 : 0);
  // 磁盘代理池的三位参数不再进设置文件：界面里没有它的开关和档位（那四行已删），
  // 一条只有代码能读的持久项等于一个悄悄生效的后门。旧文件里的 disk_proxy 行会被忽略。
  // XY 成对锁（位置、缩放、分辨率各一位）：这是「怎么编辑」的偏好，跟条带数据无关，所以进默认清单。
  fprintf(f, "lock %d %d %d\n", int(a.lock_pos), int(a.lock_scale), int(a.lock_res));
  fprintf(f, "grid %d\n", int(a.preview_grid));  // 顶栏「网络」：预览画幅上的等分网格
  // 面板折叠状态 + 两条分隔条拖出来的像素宽度（竖的是属性面板宽，横的是时间线区高）+
  // 面板在哪一边（0=左，1=右）。
  fprintf(f, "layout %d %d %d %d\n", int(a.sidebar_on), int(a.props_px), int(a.tl_px),
          int(a.props_side));
  fprintf(f, "%s\n", panel_line(a).c_str());  // 每一组标题左边的小三角
  // 文本参数：只存样式与字体家族（内容不进启动默认，见 text_lines 注释）。
  const std::string tl = text_lines(text_target(a, props_clip(a)));
  fwrite(tl.data(), 1, tl.size(), f);
  fclose(f);
  wchar_t b[320];
  swprintf(b, 320,
           L"settings save -> %ls（分辨率=%dx%d 帧率=%d/%.3f CRF=%d 速度=%d 码率=%d 无音频=%d 面板=%d 宽=%d "
           L"时间线高=%d 面板边=%d 位置锁=%d 缩放锁=%d 网格=%d 小三角=%d%d%d%d%d%d%d%d）",
           p.c_str(), m.width, m.height, m.fps, m.fps_base, m.crf, m.speed, m.bitrate,
           int(m.no_audio),
           int(a.sidebar_on), int(a.props_px), int(a.tl_px), int(a.props_side), int(a.lock_pos),
           int(a.lock_scale), int(a.preview_grid), int(a.panel_open[0]), int(a.panel_open[1]),
           int(a.panel_open[2]), int(a.panel_open[3]), int(a.panel_open[4]), int(a.panel_open[5]),
           int(a.panel_open[6]), int(a.panel_open[7]));
  trace(b);
  set_status(a, L"已保存启动默认");
}

void settings_reset(App &a) {
  const std::wstring p = settings_path();
  const bool deleted = !p.empty() && DeleteFileW(p.c_str()) != FALSE;
  trace(std::wstring(L"settings reset: 删除=") + (deleted ? L"1" : L"0") + L" " + p);
  set_status(a, deleted ? L"已恢复启动默认（下次启动生效）" : L"没有保存过启动默认");
}

}  // namespace app
