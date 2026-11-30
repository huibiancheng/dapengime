#ifndef DAPENGIME_XIM_CANDIDATE_WINDOW_H
#define DAPENGIME_XIM_CANDIDATE_WINDOW_H

#include <X11/Xlib.h>
#include <X11/Xft/Xft.h>

#include <string>
#include <vector>

/*
 * 悬浮候选窗（Xlib + Xft）
 *
 * 独立 XIM 服务器不依赖客户端画预编辑，所以拼音串和候选词都画在
 * 这个 override-redirect 窗口里，位置按光标（spot）或鼠标指针定位。
 */
class CandidateWindow {
public:
    CandidateWindow() = default;
    ~CandidateWindow();

    bool init(Display *dpy);
    void destroy();

    /* 更新内容（拼音 + 本页候选 + 页码），并立即重绘 */
    void setContent(const std::string &pinyin,
                    const std::vector<std::string> &items, int page,
                    int pages);
    /* 隐藏并清空 */
    void clear();

    /* 以 root 坐标为锚点移动窗口（自动避开屏幕边缘） */
    void moveTo(int x, int y);

    void handleExpose();
    bool visible() const { return mapped_; }

private:
    void layout();
    void paint();
    void applyGeometry();
    int textWidth(const std::string &s) const;

    Display *dpy_ = nullptr;
    int screen_ = 0;
    Window root_ = 0;
    Window win_ = 0;
    Visual *visual_ = nullptr;
    Colormap cmap_ = 0;
    XftDraw *draw_ = nullptr;
    XftFont *font_ = nullptr;
    GC gc_ = 0;
    XftColor fg_{};
    XftColor dim_{};
    XftColor bg_{};
    XftColor border_{};

    std::string pinyin_;
    std::vector<std::string> items_;
    int page_ = 1;
    int pages_ = 1;

    int width_ = 1;
    int height_ = 1;
    int x_ = 0;
    int y_ = 0;
    bool mapped_ = false;

    struct ItemPos {
        int x;
        int y;
    };
    std::vector<ItemPos> itemPos_;
    int pinyinLineH_ = 0;
};

#endif /* DAPENGIME_XIM_CANDIDATE_WINDOW_H */
