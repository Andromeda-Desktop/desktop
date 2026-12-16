#include "shell/settings/settings_display_models.h"

#include "shell/settings/settings_content_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <vector>

namespace settings {

  namespace {

    struct Pt {
      float x = 0.0F;
      float y = 0.0F;
    };

    constexpr const char* kInk = "#171a21";

    std::string num(float v) { return std::format("{:.1f}", v); }
    std::string pt(Pt p) { return num(p.x) + " " + num(p.y); }

    std::string hex(const Color& c) {
      const auto byte = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
      return std::format("#{:02x}{:02x}{:02x}", byte(c.r), byte(c.g), byte(c.b));
    }

    // A point moved along its ray to the vanishing point: t > 0 recedes, t < 0 comes forward.
    Pt persp(Pt vp, Pt p, float t) { return {vp.x + (p.x - vp.x) * (1.0F - t), vp.y + (p.y - vp.y) * (1.0F - t)}; }

    std::string poly(const std::vector<Pt>& ps) {
      std::string d = "M";
      for (std::size_t i = 0; i < ps.size(); ++i) {
        d += (i == 0 ? "" : "L") + pt(ps[i]);
      }
      return d + "Z";
    }

    std::vector<Pt> hull(std::vector<Pt> ps) {
      std::ranges::sort(ps, [](Pt a, Pt b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
      const auto cross = [](Pt o, Pt a, Pt b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); };
      std::vector<Pt> out;
      const auto half = [&](auto begin, auto end) {
        const std::size_t base = out.size();
        for (auto it = begin; it != end; ++it) {
          while (out.size() >= base + 2 && cross(out[out.size() - 2], out.back(), *it) <= 0.0F) {
            out.pop_back();
          }
          out.push_back(*it);
        }
        out.pop_back();
      };
      half(ps.begin(), ps.end());
      half(ps.rbegin(), ps.rend());
      return out;
    }

    // Radii in the order top-left, top-right, bottom-right, bottom-left.
    std::string rrect(float x, float y, float w, float h, std::array<float, 4> r) {
      const auto [a, b, c, d] = r;
      return std::format(
          "M{} {}H{}A{} {} 0 0 1 {} {}V{}A{} {} 0 0 1 {} {}H{}A{} {} 0 0 1 {} {}V{}A{} {} 0 0 1 {} {}Z", num(x + a),
          num(y), num(x + w - b), num(b), num(b), num(x + w), num(y + b), num(y + h - c), num(c), num(c),
          num(x + w - c), num(y + h), num(x + d), num(d), num(d), num(x), num(y + h - d), num(y + a), num(a), num(a),
          num(x + a), num(y)
      );
    }

    struct Bounds {
      float x0 = std::numeric_limits<float>::max();
      float y0 = std::numeric_limits<float>::max();
      float x1 = std::numeric_limits<float>::lowest();
      float y1 = std::numeric_limits<float>::lowest();
      void grow(float px, float py, float rx = 0.0F, float ry = 0.0F) {
        x0 = std::min(x0, px - rx);
        y0 = std::min(y0, py - ry);
        x1 = std::max(x1, px + rx);
        y1 = std::max(y1, py + ry);
      }
    };

  } // namespace

  DisplayModelArt displayModelArt(const DisplayModelSpec& m) {
    const float x = m.x;
    const float y = m.y;
    const float w = m.w;
    const float h = m.h;
    const Pt vp{m.vpX, m.vpY};
    const bool lap = m.laptop;
    const bool closed = lap && m.screen == DisplayModelScreen::Closed;
    const float lift = std::clamp(m.lift, 0.0F, kDisplayModelMaxLift);
    const float md = std::min(w, h);
    Bounds ext;
    std::string defs;
    std::string under;
    std::string back;
    std::string body;

    const std::array<Pt, 4> face{{{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}};
    // The slab behind the face: a fixed up-right oblique, so every model shows its top and right side. A laptop lid is
    // a few millimetres thick; a monitor is thin too, just not that thin.
    const float dx = lap ? std::clamp(md * 0.025F, 1.2F, 3.0F) : std::clamp(md * 0.05F, 2.5F, 6.0F);
    const float dy = dx * 0.7F;
    std::array<Pt, 4> slab{};
    for (std::size_t i = 0; i < 4; ++i) {
      slab[i] = {face[i].x + dx, face[i].y - dy};
      // The face stays in the bounds when the lid is shut: it is still the tile, and the ring goes round it.
      ext.grow(face[i].x, face[i].y);
      ext.grow(slab[i].x, slab[i].y);
    }

    float floorY = 0.0F;
    float footX = 0.0F;
    float footRx = 0.0F;
    if (lap) {
      // The deck comes toward the viewer from the hinge, along the rays from the vanishing point.
      const float drop = std::clamp(h * 0.32F, 10.0F, 28.0F);
      const float td = drop / std::max(1.0F, y + h - vp.y);
      const Pt hl{x + w * 0.03F, y + h};
      const Pt hr{x + w * 0.97F, y + h};
      const Pt fl = persp(vp, hl, -td);
      const Pt fr = persp(vp, hr, -td);
      const float th = std::clamp(drop * 0.15F, 2.0F, 4.0F);
      const Pt fl2{fl.x, fl.y + th};
      const Pt fr2{fr.x, fr.y + th};
      ext.grow(fl2.x, fl2.y);
      ext.grow(fr2.x, fr2.y);
      floorY = fl2.y;
      footX = (fl.x + fr.x) * 0.5F;
      footRx = (fr.x - fl.x) * 0.55F;
      const auto at = [&](float u, float v) {
        const float top = hl.x + (hr.x - hl.x) * u;
        const float bottom = fl.x + (fr.x - fl.x) * u;
        return Pt{top + (bottom - top) * v, hl.y + (fl.y - hl.y) * v};
      };
      const auto quad = [&](float u0, float u1, float v0, float v1) {
        return std::vector<Pt>{at(u0, v0), at(u1, v0), at(u1, v1), at(u0, v1)};
      };
      defs += std::format(
          R"svg(<linearGradient id="deck" gradientUnits="userSpaceOnUse" x1="0" y1="{}" x2="0" y2="{}">)svg"
          R"svg(<stop offset="0" stop-color="#e4e7ed"/><stop offset="1" stop-color="#c9ced8"/></linearGradient>)svg",
          num(hl.y), num(fl.y)
      );
      // The front edge, in shade.
      back += std::format(
          R"svg(<path d="{}" fill="#8e94a1" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg",
          poly({fl, fr, fr2, fl2}), kInk
      );
      back += std::format(
          R"svg(<path d="{}" fill="url(#deck)" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg",
          poly({hl, hr, fr, fl}), kInk
      );
      // The light catches the top of the front edge.
      back += std::format(
          R"svg(<path d="M{}L{}" stroke="#fff" stroke-opacity="0.55" stroke-width="0.8" stroke-linecap="round"/>)svg",
          pt(at(0.02F, 0.97F)), pt(at(0.98F, 0.97F))
      );
      if (closed) {
        // The lid lies on the deck: a slightly smaller slab one lid thickness above it, with the maker's mark.
        const float lt = std::clamp(th * 0.6F, 1.2F, 2.4F);
        const auto up = [lt](Pt p) { return Pt{p.x, p.y - lt}; };
        const Pt ll = at(0.01F, 0.0F);
        const Pt lr = at(0.99F, 0.0F);
        const Pt lfl = at(0.01F, 0.96F);
        const Pt lfr = at(0.99F, 0.96F);
        defs += std::format(
            R"svg(<linearGradient id="lid" gradientUnits="userSpaceOnUse" x1="0" y1="{}" x2="0" y2="{}">)svg"
            R"svg(<stop offset="0" stop-color="#d4d8e0"/><stop offset="1" stop-color="#b3b9c5"/></linearGradient>)svg",
            num(ll.y - lt), num(lfl.y - lt)
        );
        back += std::format(
            R"svg(<path d="{}" fill="#7f8592" stroke="{}" stroke-width="1.2" stroke-linejoin="round"/>)svg",
            poly({up(lfl), up(lfr), lfr, lfl}), kInk
        );
        back += std::format(
            R"svg(<path d="{}" fill="url(#lid)" stroke="{}" stroke-width="1.2" stroke-linejoin="round"/>)svg",
            poly({up(ll), up(lr), up(lfr), up(lfl)}), kInk
        );
        const Pt mark = up(at(0.5F, 0.48F));
        back += std::format(
            R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="#fff" opacity="0.6"/>)svg", num(mark.x), num(mark.y),
            num(std::max(1.5F, w * 0.03F)), num(std::max(0.8F, (lfl.y - ll.y) * 0.12F))
        );
        ext.grow(ll.x, ll.y - lt);
      } else {
        // The hinge: a dark barrel just under the lid's bottom edge.
        const float hingeH = std::clamp(drop * 0.1F, 1.2F, 2.6F);
        back += std::format(
            R"svg(<rect x="{}" y="{}" width="{}" height="{}" rx="{}" fill="#2b2d34"/>)svg", num(x + w * 0.1F),
            num(y + h - 0.5F), num(w * 0.8F), num(hingeH + 0.5F), num(hingeH * 0.5F)
        );
        // The keyboard well, then key caps where there is room for them, else rows.
        back += std::format(
            R"svg(<path d="{}" fill="#a9afbb" stroke="#a9afbb" stroke-width="1" stroke-linejoin="round"/>)svg",
            poly(quad(0.09F, 0.91F, 0.14F, 0.58F))
        );
        constexpr int kRows = 4;
        if (drop >= 13.0F && w >= 56.0F) {
          const int cols = std::clamp(static_cast<int>(std::lround(w / 8.0F)), 9, 15);
          const float gapU = 0.12F;
          const float gapV = 0.2F;
          const float span = 0.8F / static_cast<float>(cols);
          const auto key = [&](int c0, int c1, float v0, float v1) {
            return poly(
                quad(0.1F + span * static_cast<float>(c0), 0.1F + span * (static_cast<float>(c1) - gapU), v0, v1)
            );
          };
          std::string keys;
          for (int row = 0; row < kRows; ++row) {
            const float v0 = 0.15F + 0.42F * static_cast<float>(row) / kRows;
            const float v1 = 0.15F + 0.42F * (static_cast<float>(row) + 1.0F - gapV) / kRows;
            // The bottom row has the space bar across its middle third.
            const int bar0 = row == kRows - 1 ? cols / 3 : cols;
            const int bar1 = cols - cols / 3;
            for (int c = 0; c < cols; ++c) {
              if (c == bar0) {
                keys += key(bar0, bar1, v0, v1);
                c = bar1 - 1;
              } else {
                keys += key(c, c + 1, v0, v1);
              }
            }
          }
          back += std::format(R"svg(<path d="{}" fill="#eef0f4"/>)svg", keys);
        } else {
          for (int i = 1; i < kRows; ++i) {
            const float v = 0.14F + 0.44F * static_cast<float>(i) / kRows;
            back += std::format(
                R"svg(<path d="M{}L{}" stroke="#d3d7df" stroke-width="0.8"/>)svg", pt(at(0.11F, v)), pt(at(0.89F, v))
            );
          }
        }
        back += std::format(
            R"svg(<path d="{}" fill="#d9dce3" stroke="#a6acb8" stroke-width="0.8" stroke-linejoin="round"/>)svg",
            poly(quad(0.37F, 0.63F, 0.65F, 0.91F))
        );
        // The thumb notch in the front edge.
        const float notchX0 = fl2.x + (fr2.x - fl2.x) * 0.44F;
        const float notchX1 = fl2.x + (fr2.x - fl2.x) * 0.56F;
        back += std::format(
            R"svg(<rect x="{}" y="{}" width="{}" height="{}" rx="1" fill="#6f7583"/>)svg", num(notchX0), num(fl.y),
            num(notchX1 - notchX0), num(th * 0.45F)
        );
      }
    } else {
      // A stand: a neck from behind the screen down to a plate on the floor, the plate drawn in the floor's
      // perspective so it lies on the same grid.
      const float standH = std::clamp(h * 0.22F, 10.0F, 20.0F);
      const float frontY = y + h + standH;
      footX = x + w * 0.5F + dx * 0.5F;
      const float bw = std::clamp(w * 0.2F, 10.0F, 36.0F);
      footRx = bw;
      const float bd = std::clamp(bw * 0.45F, 4.0F, 12.0F);
      const float tb = bd / std::max(1.0F, frontY - vp.y);
      const Pt bfl{footX - bw, frontY};
      const Pt bfr{footX + bw, frontY};
      const Pt bbl = persp(vp, bfl, tb);
      const Pt bbr = persp(vp, bfr, tb);
      const float bth = std::clamp(bw * 0.1F, 1.5F, 3.0F);
      const Pt bfl2{bfl.x, bfl.y + bth};
      const Pt bfr2{bfr.x, bfr.y + bth};
      floorY = bfl2.y;
      for (const Pt& p : {bbl, bbr, bfl2, bfr2}) {
        ext.grow(p.x, p.y);
      }
      const float nw = std::clamp(w * 0.07F, 5.0F, 12.0F);
      const float neckBottom = (bbl.y + frontY) * 0.5F;
      defs += R"svg(<linearGradient id="neck"><stop offset="0" stop-color="#d4d8e0"/><stop offset="0.55" )svg"
              R"svg(stop-color="#b3b9c4"/><stop offset="1" stop-color="#868c99"/></linearGradient>)svg";
      defs += std::format(
          R"svg(<linearGradient id="base" gradientUnits="userSpaceOnUse" x1="0" y1="{}" x2="0" y2="{}">)svg"
          R"svg(<stop offset="0" stop-color="#c7ccd5"/><stop offset="1" stop-color="#e9ecf1"/></linearGradient>)svg",
          num(bbl.y), num(frontY)
      );
      back += std::format(
          R"svg(<path d="{}" fill="#7a808d" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg",
          poly({bfl, bfr, bfr2, bfl2}), kInk
      );
      back += std::format(
          R"svg(<path d="{}" fill="url(#base)" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg",
          poly({bbl, bbr, bfr, bfl}), kInk
      );
      back += std::format(
          R"svg(<path d="M{} {}H{}" stroke="#fff" stroke-opacity="0.7" stroke-width="0.8" stroke-linecap="round"/>)svg",
          num(bfl.x + 2.0F), num(frontY - 0.6F), num(bfr.x - 2.0F)
      );
      back += std::format(
          R"svg(<rect x="{}" y="{}" width="{}" height="{}" rx="{}" fill="url(#neck)" stroke="{}" stroke-width="1.5"/>)svg",
          num(footX - nw * 0.5F), num(y + h * 0.6F), num(nw), num(neckBottom - y - h * 0.6F),
          num(std::min(1.5F, nw * 0.2F)), kInk
      );
      // The screen's shadow falls on the top of the neck.
      defs += std::format(
          R"svg(<linearGradient id="neckShade" gradientUnits="userSpaceOnUse" x1="0" y1="{}" x2="0" y2="{}">)svg"
          R"svg(<stop offset="0" stop-color="#000" stop-opacity="0.45"/><stop offset="1" stop-color="#000" )svg"
          R"svg(stop-opacity="0"/></linearGradient>)svg",
          num(y + h), num(y + h + std::min(5.0F, standH * 0.5F))
      );
      back += std::format(
          R"svg(<rect x="{}" y="{}" width="{}" height="{}" fill="url(#neckShade)"/>)svg",
          num(footX - nw * 0.5F + 0.75F), num(y + h), num(nw - 1.5F), num(std::min(5.0F, standH * 0.5F))
      );
    }

    // Floor: the accent pool under a selected model, then a contact shadow that shrinks as the model rises. Both are
    // in the bounds whatever the state, so the image keeps one size.
    const float shadowY = floorY + 1.0F;
    const float prx = std::max(footRx * 1.8F, w * 0.6F);
    // Flat enough to stay inside the room under the lowest model.
    const float pry = std::min(prx * 0.22F, 12.0F);
    ext.grow(footX, shadowY, prx, pry);
    if (m.selected) {
      const std::string accent = hex(m.accent);
      defs += std::format(
          R"svg(<radialGradient id="pool"><stop offset="0" stop-color="{}" stop-opacity="0.5"/>)svg"
          R"svg(<stop offset="1" stop-color="{}" stop-opacity="0"/></radialGradient>)svg",
          accent, accent
      );
      under += std::format(
          R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="url(#pool)"/>)svg", num(footX), num(shadowY), num(prx),
          num(pry)
      );
    }
    const float rise = lift / kDisplayModelMaxLift;
    defs += std::format(
        R"svg(<radialGradient id="shadow"><stop offset="0" stop-color="#000" stop-opacity="{}"/>)svg"
        R"svg(<stop offset="1" stop-color="#000" stop-opacity="0"/></radialGradient>)svg",
        num(0.34F - 0.12F * rise)
    );
    const float shadowRx = footRx * 1.25F;
    const float shadowRy = std::min(footRx * 0.3F, 8.0F);
    under += std::format(
        R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="url(#shadow)"/>)svg", num(footX), num(shadowY),
        num(shadowRx * (1.0F - 0.15F * rise)), num(shadowRy * (1.0F - 0.15F * rise))
    );
    ext.grow(footX, shadowY, shadowRx, shadowRy);

    const float r = std::clamp(md * 0.09F, 4.0F, 10.0F);
    const std::array<float, 4> radii = lap && !closed ? std::array{r, r, 1.5F, 1.5F} : std::array{r, r, r, r};
    if (closed) {
      // Where the screen would stand: an outline, so the tile still reads as a display that can be picked.
      body += std::format(
          R"svg(<path d="{}" fill="#fff" fill-opacity="0.03" stroke="#9aa1b0" stroke-opacity="0.5" stroke-width="1.2" )svg"
          R"svg(stroke-dasharray="4 3"/>)svg",
          rrect(x + 0.6F, y + 0.6F, w - 1.2F, h - 1.2F, radii)
      );
    } else {
      // Body: the slab, its top lit and its right side in shade, then the bezel. A laptop's lid is silver behind a
      // black glass bezel; a monitor is graphite all round.
      std::vector<Pt> corners(face.begin(), face.end());
      corners.insert(corners.end(), slab.begin(), slab.end());
      body += std::format(
          R"svg(<path d="{}" fill="{}" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg",
          poly(hull(corners)), lap ? "#a7adb9" : "#22252d", kInk
      );
      body += std::format(
          R"svg(<path d="{}" fill="{}"/>)svg", poly({face[0], face[1], slab[1], slab[0]}), lap ? "#dadde4" : "#5d6374"
      );
      body += std::format(
          R"svg(<path d="{}" fill="{}"/>)svg", poly({face[1], face[2], slab[2], slab[1]}), lap ? "#8a909d" : "#1c1f26"
      );
      defs += std::format(
          R"svg(<linearGradient id="bezel" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="{}"/>)svg"
          R"svg(<stop offset="1" stop-color="{}"/></linearGradient>)svg",
          lap ? "#2c2e35" : "#434856", lap ? "#16171b" : "#272b34"
      );
      body += std::format(
          R"svg(<path d="{}" fill="url(#bezel)" stroke="{}" stroke-width="1.5"/>)svg", rrect(x, y, w, h, radii), kInk
      );
      body += std::format(
          R"svg(<path d="M{} {}H{}" stroke="#fff" stroke-opacity="0.22" stroke-width="1" stroke-linecap="round"/>)svg",
          num(x + r), num(y + 1.3F), num(x + w - r)
      );

      // Glass.
      const float b = lap ? std::clamp(md * 0.035F, 1.8F, 4.5F) : std::clamp(md * 0.04F, 2.2F, 5.5F);
      const float chin = lap ? b * 1.6F : b * 2.0F;
      const float gx = x + b;
      const float gy = y + b;
      const float gw = w - 2.0F * b;
      const float gh = h - b - chin;
      const float gr = std::max(1.0F, r - b);
      const std::string glass = rrect(gx, gy, gw, gh, {gr, gr, gr, gr});
      const std::string gloss =
          poly({{gx + gw * 0.08F, gy}, {gx + gw * 0.4F, gy}, {gx + gw * 0.1F, gy + gh}, {gx - gw * 0.22F, gy + gh}});
      defs += std::format(R"svg(<clipPath id="glass"><path d="{}"/></clipPath>)svg", glass);
      if (m.screen == DisplayModelScreen::Lit) {
        // A lit screen glows in the light illustration colours in both themes, with the shell's bar along its top so
        // it reads as a desktop.
        const auto lit = wallpaperIllustrationColors(true);
        defs += std::format(
            R"svg(<linearGradient id="lit"><stop offset="0" stop-color="{}"/><stop offset="0.6" stop-color="{}"/>)svg"
            R"svg(<stop offset="1" stop-color="{}"/></linearGradient>)svg",
            hex(lit[0]), hex(lit[1]), hex(lit[2])
        );
        body += std::format(R"svg(<path d="{}" fill="url(#lit)"/>)svg", glass);
        const float barH = std::clamp(gh * 0.07F, 1.5F, 4.0F);
        body += std::format(
            R"svg(<g clip-path="url(#glass)"><rect x="{}" y="{}" width="{}" height="{}" fill="#fff" opacity="0.45"/>)svg"
            R"svg(<path d="{}" fill="#fff" opacity="0.2"/><path d="{}" fill="#fff" opacity="0.12"/></g>)svg",
            num(gx), num(gy), num(gw), num(barH), gloss,
            poly({{gx + gw * 0.47F, gy}, {gx + gw * 0.55F, gy}, {gx + gw * 0.25F, gy + gh}, {gx + gw * 0.17F, gy + gh}})
        );
      } else {
        defs += R"svg(<linearGradient id="dark" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#2a2d36"/>)svg"
                R"svg(<stop offset="1" stop-color="#131419"/></linearGradient>)svg";
        body += std::format(R"svg(<path d="{}" fill="url(#dark)"/>)svg", glass);
        if (m.screen == DisplayModelScreen::Striped) {
          defs += R"svg(<pattern id="stripes" width="12" height="12" patternUnits="userSpaceOnUse" )svg"
                  R"svg(patternTransform="rotate(45)"><rect width="6" height="12" fill="#30333c"/></pattern>)svg";
          body += std::format(R"svg(<path d="{}" fill="url(#stripes)"/>)svg", glass);
        }
        body += std::format(R"svg(<g clip-path="url(#glass)"><path d="{}" fill="#fff" opacity="0.05"/></g>)svg", gloss);
      }
      if (lap) {
        body += std::format(
            R"svg(<circle cx="{}" cy="{}" r="{}" fill="#555a66"/>)svg", num(x + w * 0.5F), num(y + b * 0.5F),
            num(std::max(0.7F, b * 0.22F))
        );
      } else {
        body += std::format(
            R"svg(<circle cx="{}" cy="{}" r="1.1" fill="{}"/>)svg", num(x + w - b * 2.4F), num(y + h - chin * 0.5F),
            m.screen == DisplayModelScreen::Lit ? "#7ee0a8" : "#5a5f6b"
        );
      }
    }

    // The ring: solid on the selected model, faint under the pointer. Its room is in the bounds either way.
    const float o = m.ringOffset;
    if (m.selected || m.hovered) {
      body += std::format(
          R"svg(<path d="{}" fill="none" stroke="{}" stroke-opacity="{}" stroke-width="{}"/>)svg",
          rrect(x - o, y - o, w + 2.0F * o, h + 2.0F * o, {radii[0] + o, radii[1] + o, radii[2] + o, radii[3] + o}),
          hex(m.accent), m.selected ? "1" : "0.45", num(m.ringWidth)
      );
    }
    const float edge = o + m.ringWidth * 0.5F;
    ext.grow(x - edge, y - edge);
    ext.grow(x + w + edge, y + h + edge);
    // Room for the model to rise into.
    ext.y0 -= kDisplayModelMaxLift;

    DisplayModelArt art;
    art.x = std::floor(ext.x0 - 2.0F);
    art.y = std::floor(ext.y0 - 2.0F);
    art.w = std::ceil(ext.x1 + 2.0F) - art.x;
    art.h = std::ceil(ext.y1 + 2.0F) - art.y;
    const std::string raised = lift > 0.0F ? std::format(R"svg( transform="translate(0 {})")svg", num(-lift)) : "";
    art.svg = std::format(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="{}" height="{}" viewBox="{} {} {} {}"><defs>{}</defs>{})svg"
        R"svg(<g{}>{}{}</g></svg>)svg",
        num(art.w), num(art.h), num(art.x), num(art.y), num(art.w), num(art.h), defs, under, raised, back, body
    );
    return art;
  }

  std::string displayFloorSvg(float width, float height, float vpX, float vpY, bool light) {
    const char* top = light ? "#eef0f6" : "#141720";
    const char* bottom = light ? "#dfe3ec" : "#0c0e13";
    const char* grid = light ? "#3c4878" : "#96afff";
    const char* spot = light ? "#ffffff" : "#6e8cff";
    const float spotOpacity = light ? 0.75F : 0.12F;
    std::string svg = std::format(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="{0}" height="{1}" viewBox="0 0 {0} {1}"><defs>)svg"
        R"svg(<linearGradient id="fl" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="{2}"/>)svg"
        R"svg(<stop offset="1" stop-color="{3}"/></linearGradient>)svg"
        R"svg(<radialGradient id="spot"><stop offset="0" stop-color="{4}" stop-opacity="{5}"/>)svg"
        R"svg(<stop offset="1" stop-color="{4}" stop-opacity="0"/></radialGradient>)svg"
        R"svg(<linearGradient id="fade" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="{2}"/>)svg"
        R"svg(<stop offset="0.55" stop-color="{2}" stop-opacity="0"/></linearGradient></defs>)svg"
        R"svg(<rect width="{0}" height="{1}" fill="url(#fl)"/>)svg",
        num(width), num(height), top, bottom, spot, num(spotOpacity)
    );
    svg += std::format(
        R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="url(#spot)"/>)svg", num(width * 0.5F), num(height * 0.72F),
        num(width * 0.42F), num(height * 0.42F)
    );
    constexpr float kStep = 44.0F;
    std::string lines;
    const int span = static_cast<int>(std::ceil(width / kStep)) * 3;
    for (int i = -span; i <= span; ++i) {
      lines += std::format(
          "M{} {}L{} {}", num(vpX), num(vpY), num(width * 0.5F + static_cast<float>(i) * kStep * 1.6F), num(height)
      );
    }
    float d = height - vpY;
    for (int k = 0; k < 12; ++k, d *= 0.82F) {
      const float yy = vpY + d;
      if (yy < 0.0F) {
        break;
      }
      lines += std::format("M0 {}H{}", num(yy), num(width));
    }
    svg += std::format(
        R"svg(<path d="{}" stroke="{}" stroke-opacity="0.1" stroke-width="1" fill="none"/>)svg", lines, grid
    );
    svg += std::format(R"svg(<rect width="{}" height="{}" fill="url(#fade)"/></svg>)svg", num(width), num(height));
    return svg;
  }

} // namespace settings
