#pragma once
// 「默认」= 关闭 exe 时自动保存启动默认 + 菜单里的恢复启动默认。
// 文件里存的是「怎么开机」：窗口状态（放大/还原 + 还原态矩形）、导出格式参数
// （分辨率X/Y、宽高比X/Y、帧率、质量 CRF、无音频）、XY 成对锁、界面开关（预览网格）
// 与面板布局（整块面板的折叠 + 每一组标题左边的小三角 + 两条分隔条 + 面板在哪一边）
// 以及文本组的全部参数。条带、时间线内容、变换与关键帧、裁切、速度、帧范围一律不进。
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

namespace app {
struct App;

// 与 exe 同级的 VEData 文件夹：设置、库、将来的缓存都放这里，点击 exe 就自动建。
// exe 所在目录写不了（例如放在 Program Files）才退到 %LOCALAPPDATA%\VideoEditor\VEData。
// 两边都拿不到就返回空串 —— 调用方必须按「没有持久化位置」处理，不要往别处撒文件。
std::wstring data_dir();
// VEData\settings.txt；拿不到任何位置时返回空串。
std::wstring settings_path();
// 启动时（建窗口之前）调用：文件不存在或某行读坏都不出声，那一项就保持出厂值。
void settings_load(App &a);
// 关闭 exe 时调用：整份写盘 —— 窗口还原态矩形 + 是否最大化 + 格式参数 + 布局 + 文本组。
void settings_save(App &a);
// 「恢复启动默认」= 删掉文件，下次启动回到出厂默认（本次会话不受影响）。
void settings_reset(App &a);

}  // namespace app
