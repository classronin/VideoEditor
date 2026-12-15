#pragma once
// 工程旁的小库（SQLite 3.55.0，amalgamation 单文件编进 exe，不加 DLL）。
//
// 用途定位（见 AI操作痕迹.md 的「SQLite 决策」那一节）：它**不**参与排版/渲染/解码，
// 只承接「进程内存里的短板」——工程存档、撤消历史、媒体索引、波形/缩略图缓存。
// 已接业务：media 表（媒体索引，打开素材时省掉重复 ffprobe；见 media.cpp 的 MediaCache::open）。
//
// 开关：默认开（双击 exe 用的就是默认）；设环境变量 VSE_DB=0 才关。
// 线程：sqlite3.c 用 SQLITE_THREADSAFE=0 编（互斥全关），所以**只有主线程**能碰这里的接口，
// 预览/音频的工作线程一律不许调。
#include <string>

namespace db {

// VSE_DB=1 才为真。
bool enabled();

// 打开/新建库文件（UTF-16 路径）。已经在用时直接返回 true。失败原因见 last_error()。
bool open(const std::wstring &path);
void close();

// 建表 + 写读一条 meta，结果进 trace。用来验证「编得进、跑得通、单文件无 DLL」。
bool self_test();

// ---- media 表：媒体索引（第一顺位接入的业务，见 AI操作痕迹.md 的「SQLite 决策」）----
// 一条记录 = 一只媒体文件探出来的全部字段（VideoInfo 的可落盘部分）。命中判据是
// path + size + mtime 三个都一致：文件改过/换过就重新 ffprobe 并覆盖这一行。
// 这两条只在主线程调（SQLITE_THREADSAFE=0，见文件头）。库没开/表没建/任何读失败
// 都返回 false，调用方退回 ffprobe —— 这张表只是缓存，不是真相。
struct MediaRow {
  int width = 0, height = 0;
  int sar_num = 1, sar_den = 1;
  int fps_num = 0, fps_den = 1;
  int cfr = 1;
  long long frame_count = 0;
  double duration = 0.0;
  double start_time = 0.0;
  int has_audio = 0, audio_rate = 48000, audio_channels = 2;
  double audio_start_time = 0.0;
  std::wstring codec;
};
bool media_get(const std::wstring &path, long long size, long long mtime, MediaRow *out);
bool media_put(const std::wstring &path, long long size, long long mtime, const MediaRow &row);

const std::wstring &last_error();

}  // namespace db