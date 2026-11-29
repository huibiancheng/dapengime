/*
 * langbar_item.h - 语言栏按钮（任务栏输入法图标）与它的右键菜单
 *
 * 为什么需要它：
 *   TSF 输入法默认只是一个"键盘 TIP"，系统只负责在输入指示器里画个中/英，
 *   不提供任何自定义菜单。微软拼音右键能弹出「设置」，是因为它自己实现了
 *   ITfLangBarItemButton，并把菜单项通过 ITfMenu 交给语言栏渲染。
 *   这里做同一件事：一个按钮 + 「配置 / 打开配置目录 / 关于」三项菜单。
 *
 * 生命周期与线程：
 *   语言栏项是**按线程**注册的，所以每个 CTsfTextService 实例
 *   （= 每个 GUI 线程一份）都要 Create 一次，Deactivate 时 Destroy。
 */

#ifndef DAPENG_LANGBAR_ITEM_H
#define DAPENG_LANGBAR_ITEM_H

#include <windows.h>
#include <msctf.h>

struct LangBarItem;

/* 注册语言栏按钮；返回 nullptr 表示当前环境不支持（例如宿主没加载语言栏），
   这种情况不影响打字，调用方按"没有菜单"处理即可。 */
LangBarItem* LangBar_Create(REFCLSID clsid_service, const wchar_t* description,
                            ITfThreadMgr* thread_mgr);

/* 从语言栏移除并释放 */
void LangBar_Destroy(LangBarItem* item);

/* 拉起 Flutter 设置页（dapeng_settings.exe）；找不到可执行文件时弹提示。
   菜单项「配置」、左键点击按钮都走这里，也方便外部测试。 */
void LangBar_OpenSettings();

#endif /* DAPENG_LANGBAR_ITEM_H */
