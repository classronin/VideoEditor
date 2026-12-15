#include "db.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <ctime>

#include "third_party/sqlite/sqlite3.h"

namespace app {
void trace(const std::wstring &s);
}

namespace db {

namespace {

sqlite3 *g_db = nullptr;
std::wstring g_err;

std::wstring widen(const char *s) {
  if (!s) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  if (n <= 1) return std::wstring();
  std::wstring w(size_t(n - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
  return w;
}

bool exec(const char *sql) {
  if (!g_db) return false;
  char *msg = nullptr;
  if (sqlite3_exec(g_db, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
    g_err = widen(msg ? msg : sqlite3_errstr(sqlite3_errcode(g_db)));
    if (msg) sqlite3_free(msg);
    return false;
  }
  if (msg) sqlite3_free(msg);
  return true;
}

// media 表：旧库（上一版自检建的）只有 8 列（path/size/mtime/width/height/fps/duration/seen），
// 装不下 VideoInfo 的全部可落盘字段。它只是缓存 ⇒ 列不对就整表删掉按新结构重建，不迁数据。
bool ensure_media_table() {
  if (!g_db) return false;
  sqlite3_stmt *st = nullptr;
  const bool has_new_cols =
      sqlite3_prepare_v2(g_db, "SELECT sar_num FROM media LIMIT 1", -1, &st, nullptr) == SQLITE_OK;
  if (st) sqlite3_finalize(st);
  if (has_new_cols) return true;
  if (!exec("DROP TABLE IF EXISTS media;")) return false;
  return exec("CREATE TABLE IF NOT EXISTS media(path TEXT PRIMARY KEY, size INTEGER, mtime INTEGER,"
              " width INTEGER, height INTEGER, sar_num INTEGER, sar_den INTEGER,"
              " fps_num INTEGER, fps_den INTEGER, cfr INTEGER, frame_count INTEGER,"
              " duration REAL, start_time REAL, has_audio INTEGER, audio_rate INTEGER,"
              " audio_channels INTEGER, audio_start_time REAL, codec TEXT, seen INTEGER);");
}

}  // namespace

bool enabled() {
  wchar_t b[8]{};
  const DWORD n = GetEnvironmentVariableW(L"VSE_DB", b, 8);
  // 默认开：用户是直接双击 exe 用的，不可能先开命令行设环境变量。
  // VSE_DB=0 才关（自动化/排查时想让磁盘干净就设它）。
  if (n == 0) return true;
  return !(b[0] == L'0' && b[1] == L'\0');
}

bool open(const std::wstring &path) {
  if (g_db) return true;
  g_err.clear();
  // 16 位版：路径直接给 UTF-16，不用自己转 UTF-8（中文目录名是常态）。
  const int rc = sqlite3_open16(path.c_str(), &g_db);
  if (rc != SQLITE_OK) {
    g_err = g_db ? widen(sqlite3_errmsg(g_db)) : std::wstring(L"打开失败");
    if (g_db) {
      sqlite3_close(g_db);
      g_db = nullptr;
    }
    return false;
  }
  // 默认就是 DELETE 日志：进程被杀也只有一个 -journal 要清，不会像 WAL 那样留 -wal/-shm。
  sqlite3_busy_timeout(g_db, 1000);
  return true;
}

void close() {
  if (!g_db) return;
  sqlite3_close(g_db);
  g_db = nullptr;
}

bool self_test() {
  if (!g_db) {
    g_err = L"数据库没有打开";
    return false;
  }
  // 四张表先立着，业务按需往里写（本轮一条业务都没接，只自检）。
  //   meta  ：schema 版本、上次打开的工程路径
  //   media ：媒体索引（路径、大小、mtime、宽高、帧率、时长）—— 省掉重复 ffprobe
  //   undo  ：撤消历史（label + 整份快照 BLOB）—— 把 Snapshot 的深拷贝从内存挪到盘
  //   wave  ：波形/缩略图缓存（key、BLOB）
  if (!exec("CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);") ||
      !ensure_media_table() ||
      !exec("CREATE TABLE IF NOT EXISTS undo(id INTEGER PRIMARY KEY AUTOINCREMENT,"
            " label TEXT, bytes BLOB, at INTEGER);") ||
      !exec("CREATE TABLE IF NOT EXISTS wave(key TEXT PRIMARY KEY, bytes BLOB);"))
    return false;

  if (!exec("INSERT OR REPLACE INTO meta(key,value) VALUES('schema','1');")) return false;
  const std::string engine = std::string("INSERT OR REPLACE INTO meta(key,value) VALUES('engine','") +
                             sqlite3_libversion() + "');";
  if (!exec(engine.c_str())) return false;

  sqlite3_stmt *st = nullptr;
  std::wstring ver;
  if (sqlite3_prepare_v2(g_db, "SELECT value FROM meta WHERE key='engine'", -1, &st, nullptr) ==
      SQLITE_OK) {
    if (sqlite3_step(st) == SQLITE_ROW) ver = widen((const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
  }
  if (ver.empty()) {
    g_err = L"自检读回失败";
    return false;
  }
  app::trace(L"数据库: SQLite=" + ver + L" 表=meta/media/undo/wave 单线程模式");
  return true;
}

const std::wstring &last_error() { return g_err; }

// ---------------------------------------------------------------- media 表

bool media_get(const std::wstring &path, long long size, long long mtime, MediaRow *out) {
  if (!g_db || !out || path.empty()) return false;
  sqlite3_stmt *st = nullptr;
  const char *sql =
      "SELECT size,mtime,width,height,sar_num,sar_den,fps_num,fps_den,cfr,frame_count,"
      "duration,start_time,has_audio,audio_rate,audio_channels,audio_start_time,codec"
      " FROM media WHERE path=?1";
  if (sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr) != SQLITE_OK) {
    if (st) sqlite3_finalize(st);
    return false;
  }
  sqlite3_bind_text16(st, 1, path.c_str(), int(path.size() * sizeof(wchar_t)), SQLITE_TRANSIENT);
  bool ok = false;
  if (sqlite3_step(st) == SQLITE_ROW) {
    MediaRow r;
    const long long s = sqlite3_column_int64(st, 0);
    const long long mt = sqlite3_column_int64(st, 1);
    r.width = sqlite3_column_int(st, 2);
    r.height = sqlite3_column_int(st, 3);
    r.sar_num = sqlite3_column_int(st, 4);
    r.sar_den = sqlite3_column_int(st, 5);
    r.fps_num = sqlite3_column_int(st, 6);
    r.fps_den = sqlite3_column_int(st, 7);
    r.cfr = sqlite3_column_int(st, 8);
    r.frame_count = sqlite3_column_int64(st, 9);
    r.duration = sqlite3_column_double(st, 10);
    r.start_time = sqlite3_column_double(st, 11);
    r.has_audio = sqlite3_column_int(st, 12);
    r.audio_rate = sqlite3_column_int(st, 13);
    r.audio_channels = sqlite3_column_int(st, 14);
    r.audio_start_time = sqlite3_column_double(st, 15);
    if (const unsigned char *c = sqlite3_column_text(st, 16)) r.codec = widen((const char *)c);
    // 三门都一致才算同一条素材：大小/时间戳任一变就作废重探。
    if (s == size && mt == mtime && r.width > 0 && r.height > 0 && r.fps_num > 0 && r.fps_den > 0) {
      *out = std::move(r);
      ok = true;
    }
  }
  sqlite3_finalize(st);
  return ok;
}

bool media_put(const std::wstring &path, long long size, long long mtime, const MediaRow &r) {
  if (!g_db || path.empty()) return false;
  sqlite3_stmt *st = nullptr;
  const char *sql =
      "INSERT OR REPLACE INTO media(path,size,mtime,width,height,sar_num,sar_den,fps_num,"
      "fps_den,cfr,frame_count,duration,start_time,has_audio,audio_rate,audio_channels,"
      "audio_start_time,codec,seen) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,"
      "?15,?16,?17,?18,?19)";
  if (sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr) != SQLITE_OK) {
    if (st) sqlite3_finalize(st);
    return false;
  }
  sqlite3_bind_text16(st, 1, path.c_str(), int(path.size() * sizeof(wchar_t)), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 2, size);
  sqlite3_bind_int64(st, 3, mtime);
  sqlite3_bind_int(st, 4, r.width);
  sqlite3_bind_int(st, 5, r.height);
  sqlite3_bind_int(st, 6, r.sar_num);
  sqlite3_bind_int(st, 7, r.sar_den);
  sqlite3_bind_int(st, 8, r.fps_num);
  sqlite3_bind_int(st, 9, r.fps_den);
  sqlite3_bind_int(st, 10, r.cfr);
  sqlite3_bind_int64(st, 11, r.frame_count);
  sqlite3_bind_double(st, 12, r.duration);
  sqlite3_bind_double(st, 13, r.start_time);
  sqlite3_bind_int(st, 14, r.has_audio);
  sqlite3_bind_int(st, 15, r.audio_rate);
  sqlite3_bind_int(st, 16, r.audio_channels);
  sqlite3_bind_double(st, 17, r.audio_start_time);
  const std::string codec = [&] {
    std::string s;
    if (r.codec.empty()) return s;
    const int n = WideCharToMultiByte(CP_UTF8, 0, r.codec.c_str(), int(r.codec.size()), nullptr,
                                      0, nullptr, nullptr);
    if (n > 0) {
      s.resize(size_t(n));
      WideCharToMultiByte(CP_UTF8, 0, r.codec.c_str(), int(r.codec.size()), &s[0], n, nullptr,
                          nullptr);
    }
    return s;
  }();
  sqlite3_bind_text(st, 18, codec.c_str(), int(codec.size()), SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 19, (sqlite3_int64)time(nullptr));
  const bool ok = sqlite3_step(st) == SQLITE_DONE;
  if (!ok) g_err = widen(sqlite3_errmsg(g_db));
  sqlite3_finalize(st);
  return ok;
}

}  // namespace db