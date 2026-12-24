#ifdef IMAGEPP_HAVE_AI
#include "ai/complete.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <vector>

#include <opencv2/imgproc.hpp>
#include <opencv2/photo.hpp>

#include "ai/ai.hpp"

namespace imagepp::ai {

namespace {

constexpr int R = 3;                 // patch radius: 7 x 7 patches
constexpr int MAX_TARGETS = 220000;  // patches to match at the finest level (keeps a call ~1-3 s)

struct P {
    int x, y;
};

template <int C>
class Level {
  public:
    Level(cv::Mat img, cv::Mat hole) : img_(std::move(img)), hole_(std::move(hole)), W_(img_.cols), H_(img_.rows) {
        cv::Mat dil;
        cv::dilate(hole_, dil, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(2 * R + 1, 2 * R + 1)));
        // copy from the picture around the hole only (not from a face on the other side)
        cv::Rect hb = cv::boundingRect(hole_);
        int band = std::max(4 * R, std::min(hb.width, hb.height));
        cv::Mat near;
        cv::dilate(hole_, near, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(2 * band + 1, 2 * band + 1)));
        nnf_.assign(std::size_t(W_) * H_, P{-1, -1});
        dist_.assign(std::size_t(W_) * H_, 0.0);
        for (int y = 0; y < H_; y++)
            for (int x = 0; x < W_; x++) {
                bool touches = dil.at<uchar>(y, x) != 0;
                if (touches) targets_.push_back({x, y});
                bool inside = x >= R && y >= R && x < W_ - R && y < H_ - R;
                if (!touches && inside && near.at<uchar>(y, x)) sources_.push_back({x, y});
            }
        if (sources_.size() < 64) {  // too little around it: anywhere in the picture
            sources_.clear();
            for (int y = R; y < H_ - R; y++)
                for (int x = R; x < W_ - R; x++)
                    if (!dil.at<uchar>(y, x)) sources_.push_back({x, y});
        }
        valid_.assign(std::size_t(W_) * H_, 0);
        for (auto s : sources_) valid_[idx(s.x, s.y)] = 1;
    }

    bool hasSources() const { return !sources_.empty(); }
    cv::Mat &image() { return img_; }
    const cv::Mat &hole() const { return hole_; }

    // fresh random matches
    void randomInit(std::mt19937 &rng) {
        std::uniform_int_distribution<std::size_t> pick(0, sources_.size() - 1);
        for (auto t : targets_) nnf_[idx(t.x, t.y)] = sources_[pick(rng)];
    }

    // matches from the level above (half the size): twice its offsets
    void initFrom(const Level &coarse, std::mt19937 &rng) {
        std::uniform_int_distribution<std::size_t> pick(0, sources_.size() - 1);
        for (auto t : targets_) {
            int cx = std::min(t.x / 2, coarse.W_ - 1), cy = std::min(t.y / 2, coarse.H_ - 1);
            P c = coarse.nnf_[coarse.idx(cx, cy)];
            P q{-1, -1};
            if (c.x >= 0) {
                q = {std::clamp(c.x * 2 + (t.x - cx * 2), 0, W_ - 1), std::clamp(c.y * 2 + (t.y - cy * 2), 0, H_ - 1)};
                if (!valid_[idx(q.x, q.y)]) q = {-1, -1};
            }
            nnf_[idx(t.x, t.y)] = q.x >= 0 ? q : sources_[pick(rng)];
        }
    }

    // knownFirst: the first round matches on the picture around the hole only (the guess inside it is
    // just a smooth smear, which would otherwise pull in smooth patches)
    void em(int iterations, int pmIterations, std::mt19937 &rng, bool knownFirst = false) {
        for (int i = 0; i < iterations; i++) {
            knownOnly_ = knownFirst && i == 0;
            for (auto t : targets_) dist_[idx(t.x, t.y)] = distance(t, nnf_[idx(t.x, t.y)], std::numeric_limits<double>::max());
            for (int k = 0; k < pmIterations; k++) patchMatch(k % 2 == 0, rng);
            vote();
        }
    }

  private:
    std::size_t idx(int x, int y) const { return std::size_t(y) * W_ + x; }

    // mean squared difference per pixel channel of the patches at p (target) and q (source);
    // stops early when it can't beat `best`
    double distance(P p, P q, double best) const {
        std::int64_t sum = 0;
        int n = 0;
        double limit = best * (2 * R + 1) * (2 * R + 1) * C;
        for (int dy = -R; dy <= R; dy++) {
            int py = p.y + dy;
            if (py < 0 || py >= H_) continue;
            const uchar *a = img_.ptr<uchar>(py);
            const uchar *b = img_.ptr<uchar>(q.y + dy);
            for (int dx = -R; dx <= R; dx++) {
                int px = p.x + dx;
                if (px < 0 || px >= W_) continue;
                if (knownOnly_ && hole_.at<uchar>(py, px)) continue;
                const uchar *pa = a + px * C, *pb = b + (q.x + dx) * C;
                for (int c = 0; c < C; c++) {
                    int d = int(pa[c]) - int(pb[c]);
                    sum += d * d;
                }
                n++;
            }
            if (double(sum) > limit) return std::numeric_limits<double>::max();
        }
        return n ? double(sum) / (n * C) : std::numeric_limits<double>::max();
    }

    void tryMatch(P p, P cand, P &best, double &bestD) const {
        if (cand.x < 0 || cand.y < 0 || cand.x >= W_ || cand.y >= H_ || !valid_[idx(cand.x, cand.y)]) return;
        if (cand.x == best.x && cand.y == best.y) return;
        double d = distance(p, cand, bestD);
        if (d < bestD) bestD = d, best = cand;
    }

    void patchMatch(bool forward, std::mt19937 &rng) {
        int n = static_cast<int>(targets_.size());
        int step = forward ? 1 : -1;
        int dir = forward ? -1 : 1;  // look at the neighbour already visited in this pass
        int maxRad = std::max(W_, H_);
        for (int i = forward ? 0 : n - 1; forward ? i < n : i >= 0; i += step) {
            P p = targets_[i];
            P best = nnf_[idx(p.x, p.y)];
            double bestD = dist_[idx(p.x, p.y)];
            // propagation: the neighbour's match, shifted back
            int nx = p.x + dir, ny = p.y + dir;
            if (nx >= 0 && nx < W_) {
                P m = nnf_[idx(nx, p.y)];
                if (m.x >= 0) tryMatch(p, {m.x - dir, m.y}, best, bestD);
            }
            if (ny >= 0 && ny < H_) {
                P m = nnf_[idx(p.x, ny)];
                if (m.x >= 0) tryMatch(p, {m.x, m.y - dir}, best, bestD);
            }
            // random search around the best, in shrinking windows
            for (int rad = maxRad; rad >= 1; rad /= 2) {
                std::uniform_int_distribution<int> off(-rad, rad);
                tryMatch(p, {std::clamp(best.x + off(rng), 0, W_ - 1), std::clamp(best.y + off(rng), 0, H_ - 1)}, best, bestD);
            }
            nnf_[idx(p.x, p.y)] = best;
            dist_[idx(p.x, p.y)] = bestD;
        }
    }

    // every hole pixel: weighted mean of what the overlapping patches' matches say it is
    void vote() {
        std::vector<double> ds;
        ds.reserve(targets_.size());
        for (auto t : targets_) {
            double d = dist_[idx(t.x, t.y)];
            if (d < std::numeric_limits<double>::max()) ds.push_back(d);
        }
        if (ds.empty()) return;
        auto mid = ds.begin() + ds.size() * 3 / 4;
        std::nth_element(ds.begin(), mid, ds.end());
        double sigma2 = std::max(1.0, *mid);
        std::vector<double> acc(std::size_t(W_) * H_ * C, 0.0), wsum(std::size_t(W_) * H_, 0.0);
        for (auto t : targets_) {
            P q = nnf_[idx(t.x, t.y)];
            double d = dist_[idx(t.x, t.y)];
            if (q.x < 0 || d == std::numeric_limits<double>::max()) continue;
            double w = std::exp(-d / (2 * sigma2));
            for (int dy = -R; dy <= R; dy++) {
                int y = t.y + dy;
                if (y < 0 || y >= H_) continue;
                const uchar *hrow = hole_.ptr<uchar>(y);
                const uchar *src = img_.ptr<uchar>(q.y + dy);
                for (int dx = -R; dx <= R; dx++) {
                    int x = t.x + dx;
                    if (x < 0 || x >= W_ || !hrow[x]) continue;
                    const uchar *s = src + (q.x + dx) * C;
                    double *a = &acc[idx(x, y) * C];
                    for (int c = 0; c < C; c++) a[c] += w * s[c];
                    wsum[idx(x, y)] += w;
                }
            }
        }
        for (int y = 0; y < H_; y++) {
            const uchar *hrow = hole_.ptr<uchar>(y);
            uchar *row = img_.ptr<uchar>(y);
            for (int x = 0; x < W_; x++) {
                if (!hrow[x]) continue;
                double w = wsum[idx(x, y)];
                if (w <= 0) continue;
                for (int c = 0; c < C; c++) row[x * C + c] = cv::saturate_cast<uchar>(acc[idx(x, y) * C + c] / w);
            }
        }
    }

    cv::Mat img_, hole_;
    int W_, H_;
    std::vector<P> targets_, sources_;
    std::vector<P> nnf_;
    std::vector<double> dist_;
    std::vector<uchar> valid_;
    bool knownOnly_ = false;
};

cv::Mat holeAt(const cv::Mat &hole, cv::Size size) {
    cv::Mat h;
    cv::resize(hole, h, size, 0, 0, cv::INTER_AREA);
    cv::threshold(h, h, 0, 255, cv::THRESH_BINARY);  // any part of a hole pixel is hole
    return h;
}

// Telea fill: the starting guess at the coarsest level
cv::Mat roughFill(const cv::Mat &img, const cv::Mat &hole) {
    std::vector<cv::Mat> ch;
    cv::split(img, ch);
    cv::Mat colour, out;
    std::vector<cv::Mat> three(ch.begin(), ch.begin() + 3);
    cv::merge(three, colour);
    cv::inpaint(colour, hole, colour, 3, cv::INPAINT_TELEA);
    if (img.channels() == 4) {
        cv::Mat a;
        cv::inpaint(ch[3], hole, a, 3, cv::INPAINT_TELEA);
        std::vector<cv::Mat> four;
        cv::split(colour, four);
        four.push_back(a);
        cv::merge(four, out);
        return out;
    }
    return colour;
}

template <int C>
cv::Mat complete(const cv::Mat &work, const cv::Mat &hole) {
    // pyramid: halve until the hole is small (~24 px) or the picture is tiny
    std::vector<cv::Size> sizes{work.size()};
    for (int i = 0; i < 8; i++) {
        cv::Rect box = cv::boundingRect(holeAt(hole, sizes.back()));
        cv::Size next(sizes.back().width / 2, sizes.back().height / 2);
        if (std::max(box.width, box.height) <= 8 || std::min(next.width, next.height) < 48) break;
        sizes.push_back(next);
    }
    std::mt19937 rng(20261224);
    std::unique_ptr<Level<C>> prev;
    for (int li = static_cast<int>(sizes.size()) - 1; li >= 0; li--) {
        cv::Mat img;
        if (sizes[li] == work.size()) img = work.clone();
        else cv::resize(work, img, sizes[li], 0, 0, cv::INTER_AREA);
        cv::Mat h = li == 0 ? hole.clone() : holeAt(hole, sizes[li]);
        if (!prev) {
            img = roughFill(img, h);
        } else {
            cv::Mat up;
            cv::resize(prev->image(), up, sizes[li], 0, 0, cv::INTER_LINEAR);
            up.copyTo(img, h);
        }
        auto level = std::make_unique<Level<C>>(img, h);
        if (!level->hasSources()) throw InputError("the area to remove leaves too little of the picture to fill it from");
        if (!prev) level->randomInit(rng);
        else level->initFrom(*prev, rng);
        bool coarsest = !prev, finest = li == 0;
        level->em(coarsest ? 10 : finest ? 2 : 4, coarsest ? 3 : 2, rng, coarsest);
        prev = std::move(level);
    }
    return prev->image();
}

}  // namespace

cv::Mat completeImage(const cv::Mat &img, const cv::Mat &holeIn) {
    CV_Assert(img.depth() == CV_8U && (img.channels() == 3 || img.channels() == 4));
    CV_Assert(holeIn.size() == img.size() && holeIn.type() == CV_8U);
    cv::Mat hole;
    cv::threshold(holeIn, hole, 127, 255, cv::THRESH_BINARY);
    int area = cv::countNonZero(hole);
    if (area == 0) return img.clone();

    // work at a size where the hole has at most MAX_TARGETS pixels (and the picture at most 2000 px)
    double s = std::min({1.0, std::sqrt(double(MAX_TARGETS) / area), 2000.0 / std::max(img.cols, img.rows)});
    cv::Mat work = img, workHole = hole;
    if (s < 1.0) {
        cv::Size ws(std::max(16, int(img.cols * s)), std::max(16, int(img.rows * s)));
        cv::resize(img, work, ws, 0, 0, cv::INTER_AREA);
        workHole = holeAt(hole, ws);
    }
    cv::Mat done = img.channels() == 3 ? complete<3>(work, workHole) : complete<4>(work, workHole);
    if (s >= 1.0) {
        cv::Mat out = img.clone();
        done.copyTo(out, hole);
        return out;
    }
    // back to full size: the enlarged fill goes into the hole with a soft edge
    cv::Mat up;
    cv::resize(done, up, img.size(), 0, 0, cv::INTER_CUBIC);
    cv::Mat soft;
    int r = std::max(1, int(1 / s));
    cv::dilate(hole, soft, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(2 * r + 1, 2 * r + 1)));
    cv::GaussianBlur(soft, soft, cv::Size(0, 0), r);
    cv::max(soft, hole, soft);
    cv::Mat out = img.clone();
    for (int y = 0; y < img.rows; y++) {
        const uchar *m = soft.ptr<uchar>(y);
        const uchar *u = up.ptr<uchar>(y);
        uchar *o = out.ptr<uchar>(y);
        for (int x = 0; x < img.cols; x++) {
            if (!m[x]) continue;
            for (int c = 0; c < img.channels(); c++) {
                int i = x * img.channels() + c;
                o[i] = cv::saturate_cast<uchar>((o[i] * (255 - m[x]) + u[i] * m[x]) / 255.0);
            }
        }
    }
    return out;
}

}  // namespace imagepp::ai
#endif
