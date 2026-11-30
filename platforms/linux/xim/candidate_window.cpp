#include "candidate_window.h"

#include <X11/Xlib.h>
#include <X11/Xft/Xft.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

constexpr int kPad = 8;
constexpr int kGap = 18;

} // namespace

CandidateWindow::~CandidateWindow() { destroy(); }

bool CandidateWindow::init(Display *dpy) {
    dpy_ = dpy;
    screen_ = DefaultScreen(dpy_);
    root_ = RootWindow(dpy_, screen_);
    visual_ = DefaultVisual(dpy_, screen_);
    cmap_ = DefaultColormap(dpy_, screen_);

    if (!XftColorAllocName(dpy_, visual_, cmap_, "#f7f7f7", &bg_) ||
        !XftColorAllocName(dpy_, visual_, cmap_, "#222222", &fg_) ||
        !XftColorAllocName(dpy_, visual_, cmap_, "#8a8a8a", &dim_) ||
        !XftColorAllocName(dpy_, visual_, cmap_, "#b8b8b8", &border_)) {
        std::fprintf(stderr, "dapeng-xim: 分配候选窗颜色失败\n");
        return false;
    }

    font_ = XftFontOpenName(dpy_, screen_, "Sans-11:lang=zh-cn");
    if (!font_) {
        font_ = XftFontOpenName(dpy_, screen_, "Sans-11");
    }
    if (!font_) {
        std::fprintf(stderr, "dapeng-xim: 打开字体失败\n");
        return false;
    }

    XSetWindowAttributes swa;
    std::memset(&swa, 0, sizeof(swa));
    swa.override_redirect = True;
    swa.background_pixel = bg_.pixel;
    swa.border_pixel = border_.pixel;
    swa.event_mask = ExposureMask;

    win_ = XCreateWindow(dpy_, root_, 0, 0, 1, 1, 1, CopyFromParent,
                         InputOutput, visual_,
                         CWOverrideRedirect | CWBackPixel | CWBorderPixel |
                             CWEventMask,
                         &swa);
    if (!win_) {
        return false;
    }
    draw_ = XftDrawCreate(dpy_, win_, visual_, cmap_);
    gc_ = XCreateGC(dpy_, win_, 0, nullptr);
    if (!draw_ || !gc_) {
        return false;
    }
    XSetForeground(dpy_, gc_, border_.pixel);
    pinyinLineH_ = font_->ascent + font_->descent + 8;
    return true;
}

void CandidateWindow::destroy() {
    if (!dpy_) {
        return;
    }
    if (draw_) {
        XftDrawDestroy(draw_);
        draw_ = nullptr;
    }
    if (gc_) {
        XFreeGC(dpy_, gc_);
        gc_ = nullptr;
    }
    if (win_) {
        XDestroyWindow(dpy_, win_);
        win_ = 0;
    }
    if (font_) {
        XftFontClose(dpy_, font_);
        font_ = nullptr;
    }
    XftColorFree(dpy_, visual_, cmap_, &bg_);
    XftColorFree(dpy_, visual_, cmap_, &fg_);
    XftColorFree(dpy_, visual_, cmap_, &dim_);
    XftColorFree(dpy_, visual_, cmap_, &border_);
    dpy_ = nullptr;
}

int CandidateWindow::textWidth(const std::string &s) const {
    if (!font_ || s.empty()) {
        return 0;
    }
    XGlyphInfo ext;
    std::memset(&ext, 0, sizeof(ext));
    XftTextExtentsUtf8(dpy_, font_, reinterpret_cast<const FcChar8 *>(s.data()),
                       static_cast<int>(s.size()), &ext);
    return static_cast<int>(ext.xOff);
}

void CandidateWindow::layout() {
    const int lineH = font_->ascent + font_->descent + 6;
    const int maxWidth =
        std::max(280, std::min(DisplayWidth(dpy_, screen_) * 3 / 4, 1000));
    const int contentMax = maxWidth - kPad * 2;

    itemPos_.clear();

    int rowY = 0;
    int x = 0;
    int usedW = 0;
    for (size_t i = 0; i < items_.size(); ++i) {
        const std::string label =
            std::to_string(i + 1) + ". " + items_[i];
        const int w = textWidth(label);
        if (x > 0 && x + w > contentMax) {
            x = 0;
            rowY += lineH;
        }
        itemPos_.push_back(ItemPos{kPad + x, kPad + pinyinLineH_ + rowY});
        x += w + kGap;
        usedW = std::max(usedW, x - kGap);
    }
    const int rows = items_.empty() ? 0 : rowY / lineH + 1;

    int pinyinW = 0;
    if (!pinyin_.empty()) {
        pinyinW = textWidth(pinyin_);
        if (pages_ > 1) {
            char pageBuf[32];
            std::snprintf(pageBuf, sizeof(pageBuf), "%d/%d", page_, pages_);
            pinyinW += 20 + textWidth(pageBuf);
        }
    }

    width_ = std::max(kPad * 2 + usedW, kPad * 2 + pinyinW);
    width_ = std::max(width_, 100);
    height_ = kPad * 2 + (pinyin_.empty() ? 0 : pinyinLineH_) + rows * lineH;
    if (height_ < kPad * 2 + font_->ascent + font_->descent) {
        height_ = kPad * 2 + font_->ascent + font_->descent;
    }
    applyGeometry();
}

void CandidateWindow::applyGeometry() {
    if (dpy_ && win_) {
        XMoveResizeWindow(dpy_, win_, x_, y_, width_, height_);
    }
}

void CandidateWindow::setContent(const std::string &pinyin,
                                 const std::vector<std::string> &items,
                                 int page, int pages) {
    if (!dpy_ || !win_) {
        return;
    }
    pinyin_ = pinyin;
    items_ = items;
    page_ = page;
    pages_ = pages;
    if (pinyin_.empty() && items_.empty()) {
        clear();
        return;
    }
    layout();
}

void CandidateWindow::moveTo(int x, int y) {
    if (!dpy_ || !win_) {
        return;
    }
    const int sw = DisplayWidth(dpy_, screen_);
    const int sh = DisplayHeight(dpy_, screen_);
    if (x + width_ > sw) {
        x = sw - width_ - 2;
    }
    if (x < 2) {
        x = 2;
    }
    if (y + height_ > sh) {
        y = y - height_ - 32; /* 下方放不下就翻到光标上方 */
    }
    if (y < 2) {
        y = 2;
    }
    x_ = x;
    y_ = y;
    XMoveWindow(dpy_, win_, x_, y_);
    if (!mapped_) {
        XMapRaised(dpy_, win_);
        mapped_ = true;
    }
    paint();
}

void CandidateWindow::clear() {
    if (!dpy_) {
        return;
    }
    pinyin_.clear();
    items_.clear();
    itemPos_.clear();
    page_ = 1;
    pages_ = 1;
    if (mapped_ && win_) {
        XUnmapWindow(dpy_, win_);
        mapped_ = false;
    }
}

void CandidateWindow::paint() {
    if (!dpy_ || !win_ || !draw_) {
        return;
    }
    XClearWindow(dpy_, win_);

    int baseline = kPad + font_->ascent;
    if (!pinyin_.empty()) {
        XftDrawStringUtf8(draw_, &fg_, font_, kPad, baseline,
                          reinterpret_cast<const FcChar8 *>(pinyin_.data()),
                          static_cast<int>(pinyin_.size()));

        if (pages_ > 1) {
            char pageBuf[32];
            std::snprintf(pageBuf, sizeof(pageBuf), "%d/%d", page_, pages_);
            const int pw = textWidth(pageBuf);
            XftDrawStringUtf8(
                draw_, &dim_, font_, width_ - kPad - pw, baseline,
                reinterpret_cast<const FcChar8 *>(pageBuf),
                static_cast<int>(std::strlen(pageBuf)));
        }

        /* 拼音与候选之间的分隔线 */
        XSetForeground(dpy_, gc_, border_.pixel);
        XDrawLine(dpy_, win_, gc_, kPad, kPad + pinyinLineH_ - 3,
                  width_ - kPad, kPad + pinyinLineH_ - 3);
    }

    for (size_t i = 0; i < items_.size() && i < itemPos_.size(); ++i) {
        const std::string label = std::to_string(i + 1) + ". " + items_[i];
        const int tx = itemPos_[i].x;
        const int ty = itemPos_[i].y + font_->ascent;
        XftDrawStringUtf8(draw_, &fg_, font_, tx, ty,
                          reinterpret_cast<const FcChar8 *>(label.data()),
                          static_cast<int>(label.size()));
    }
}

void CandidateWindow::handleExpose() {
    if (mapped_) {
        paint();
    }
}
