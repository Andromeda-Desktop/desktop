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
    const float md = std::min(w, h);
    Bounds ext;
    std::string defs;
    std::string under;
    std::string back;
    std::string body;

    const std::array<Pt, 4> face{{{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}};
    // The slab behind the face: a fixed up-right oblique, so every model shows its top and right side.
    const float dx = lap ? std::clamp(md * 0.03F, 1.5F, 3.5F) : std::clamp(md * 0.07F, 3.0F, 9.0F);
    const float dy = dx * 0.7F;
    std::array<Pt, 4> slab{};
    for (std::size_t i = 0; i < 4; ++i) {
      slab[i] = {face[i].x + dx, face[i].y - dy};
      ext.grow(face[i].x, face[i].y);
      ext.grow(slab[i].x, slab[i].y);
    }

    float floorY = 0.0F;
    float footX = 0.0F;
    float footRx = 0.0F;
    if (lap) {
      const float drop = std::clamp(h * 0.3F, 10.0F, 26.0F);
      const float td = drop / std::max(1.0F, y + h - vp.y);
      const Pt hl{x + w * 0.03F, y + h};
      const Pt hr{x + w * 0.97F, y + h};
      const Pt fl = persp(vp, hl, -td);
      const Pt fr = persp(vp, hr, -td);
      const float th = std::clamp(drop * 0.16F, 2.0F, 4.0F);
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
          R"svg(<stop offset="0" stop-color="#eef0f4"/><stop offset="1" stop-color="#cdd2db"/></linearGradient>)svg",
          num(hl.y), num(fl.y)
      );
      back += std::format(
          R"svg(<path d="{}" fill="#979dab" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg",
          poly({fl, fr, fr2, fl2}), kInk
      );
      back += std::format(
          R"svg(<path d="{}" fill="url(#deck)" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg",
          poly({hl, hr, fr, fl}), kInk
      );
      back += std::format(
          R"svg(<path d="{}" fill="#b4bac6" stroke="#b4bac6" stroke-width="1.2" stroke-linejoin="round"/>)svg",
          poly(quad(0.1F, 0.9F, 0.12F, 0.56F))
      );
      for (int i = 1; i < 4; ++i) {
        const float v = 0.12F + 0.44F * static_cast<float>(i) / 4.0F;
        back += std::format(
            R"svg(<path d="M{}L{}" stroke="#d3d7df" stroke-width="0.8"/>)svg", pt(at(0.12F, v)), pt(at(0.88F, v))
        );
      }
      back += std::format(
          R"svg(<path d="{}" fill="#dde0e7" stroke="#a6acb8" stroke-width="0.8" stroke-linejoin="round"/>)svg",
          poly(quad(0.38F, 0.62F, 0.64F, 0.9F))
      );
      const float notchX0 = fl2.x + (fr2.x - fl2.x) * 0.43F;
      const float notchX1 = fl2.x + (fr2.x - fl2.x) * 0.57F;
      back += std::format(
          R"svg(<rect x="{}" y="{}" width="{}" height="{}" rx="1" fill="#7c8290"/>)svg", num(notchX0), num(fl.y),
          num(notchX1 - notchX0), num(th * 0.5F)
      );
    } else {
      const float standH = std::clamp(h * 0.17F, 8.0F, 16.0F);
      floorY = y + h + standH;
      footX = x + w * 0.5F + dx * 0.5F;
      const float nw = std::clamp(w * 0.09F, 5.0F, 13.0F);
      footRx = std::clamp(w * 0.2F, 10.0F, 40.0F);
      const float ry = footRx * 0.3F;
      ext.grow(footX, floorY + 2.0F, footRx, ry);
      defs += R"svg(<linearGradient id="neck"><stop offset="0" stop-color="#d6d9e0"/><stop offset="0.55" )svg"
              R"svg(stop-color="#b8bdc7"/><stop offset="1" stop-color="#8d939f"/></linearGradient>)svg"
              R"svg(<radialGradient id="foot" cx="0.4" cy="0.3" r="0.8"><stop offset="0" stop-color="#f4f5f8"/>)svg"
              R"svg(<stop offset="1" stop-color="#c2c7d0"/></radialGradient>)svg";
      back += std::format(
          R"svg(<rect x="{}" y="{}" width="{}" height="{}" rx="{}" fill="url(#neck)" stroke="{}" stroke-width="1.5"/>)svg",
          num(footX - nw * 0.5F), num(y + h * 0.6F), num(nw), num(floorY - y - h * 0.6F), num(nw * 0.3F), kInk
      );
      back += std::format(
          R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="#8b909b" stroke="{}" stroke-width="1.5"/>)svg", num(footX),
          num(floorY + 2.0F), num(footRx), num(ry), kInk
      );
      back += std::format(
          R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="url(#foot)" stroke="{}" stroke-width="1.5"/>)svg",
          num(footX), num(floorY), num(footRx), num(ry), kInk
      );
      back += std::format(
          R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="#ffffff" opacity="0.8"/>)svg", num(footX - footRx * 0.42F),
          num(floorY - ry * 0.35F), num(footRx * 0.2F), num(ry * 0.28F)
      );
    }

    // Floor: the accent pool under a selected model, then a contact shadow.
    const float shadowY = floorY + (lap ? 1.0F : 2.0F);
    if (m.selected) {
      const float prx = std::max(footRx * 1.8F, w * 0.6F);
      // Flat enough to stay inside the room under the lowest model.
      const float pry = std::min(prx * 0.22F, 12.0F);
      ext.grow(footX, shadowY, prx, pry);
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
    defs += R"svg(<radialGradient id="shadow"><stop offset="0" stop-color="#000" stop-opacity="0.32"/>)svg"
            R"svg(<stop offset="1" stop-color="#000" stop-opacity="0"/></radialGradient>)svg";
    const float shadowRy = std::min(footRx * 0.3F, 8.0F);
    under += std::format(
        R"svg(<ellipse cx="{}" cy="{}" rx="{}" ry="{}" fill="url(#shadow)"/>)svg", num(footX), num(shadowY),
        num(footRx * 1.25F), num(shadowRy)
    );
    ext.grow(footX, shadowY, footRx * 1.25F, shadowRy);

    // Body: the slab, its top lit and its right side in shade, then the bezel.
    const float r = std::clamp(md * 0.09F, 4.0F, 10.0F);
    const std::array<float, 4> radii = lap ? std::array{r, r, 1.5F, 1.5F} : std::array{r, r, r, r};
    std::vector<Pt> corners(face.begin(), face.end());
    corners.insert(corners.end(), slab.begin(), slab.end());
    body += std::format(
        R"svg(<path d="{}" fill="{}" stroke="{}" stroke-width="1.5" stroke-linejoin="round"/>)svg", poly(hull(corners)),
        lap ? "#24262d" : "#22252d", kInk
    );
    body += std::format(
        R"svg(<path d="{}" fill="{}"/>)svg", poly({face[0], face[1], slab[1], slab[0]}), lap ? "#4a4d57" : "#5d6374"
    );
    body += std::format(
        R"svg(<path d="{}" fill="{}"/>)svg", poly({face[1], face[2], slab[2], slab[1]}), lap ? "#1b1c22" : "#1c1f26"
    );
    defs += std::format(
        R"svg(<linearGradient id="bezel" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="{}"/>)svg"
        R"svg(<stop offset="1" stop-color="{}"/></linearGradient>)svg",
        lap ? "#33363e" : "#474c5a", lap ? "#1a1b20" : "#2b2f39"
    );
    body += std::format(
        R"svg(<path d="{}" fill="url(#bezel)" stroke="{}" stroke-width="1.5"/>)svg", rrect(x, y, w, h, radii), kInk
    );
    body += std::format(
        R"svg(<path d="M{} {}H{}" stroke="#fff" stroke-opacity="0.22" stroke-width="1" stroke-linecap="round"/>)svg",
        num(x + r), num(y + 1.3F), num(x + w - r)
    );

    // Glass.
    const float b = lap ? std::clamp(md * 0.04F, 2.0F, 5.0F) : std::clamp(md * 0.045F, 2.5F, 6.0F);
    const float chin = lap ? b * 1.5F : b * 1.9F;
    const float gx = x + b;
    const float gy = y + b;
    const float gw = w - 2.0F * b;
    const float gh = h - b - chin;
    const float gr = std::max(1.0F, r - b);
    const std::string glass = rrect(gx, gy, gw, gh, {gr, gr, gr, gr});
    const std::string gloss = poly({{gx + gw * 0.08F, gy}, {gx + gw * 0.4F, gy}, {gx + gw * 0.1F, gy + gh},
                                    {gx - gw * 0.22F, gy + gh}});
    defs += std::format(R"svg(<clipPath id="glass"><path d="{}"/></clipPath>)svg", glass);
    if (m.screen == DisplayModelScreen::Lit) {
      // A lit screen glows in the light illustration colours in both themes.
      const auto lit = wallpaperIllustrationColors(true);
      defs += std::format(
          R"svg(<linearGradient id="lit"><stop offset="0" stop-color="{}"/><stop offset="0.6" stop-color="{}"/>)svg"
          R"svg(<stop offset="1" stop-color="{}"/></linearGradient>)svg",
          hex(lit[0]), hex(lit[1]), hex(lit[2])
      );
      body += std::format(R"svg(<path d="{}" fill="url(#lit)"/>)svg", glass);
      body += std::format(
          R"svg(<g clip-path="url(#glass)"><path d="{}" fill="#fff" opacity="0.2"/>)svg"
          R"svg(<path d="{}" fill="#fff" opacity="0.12"/></g>)svg",
          gloss,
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
          num(std::max(0.9F, b * 0.22F))
      );
    } else {
      body += std::format(
          R"svg(<circle cx="{}" cy="{}" r="1.1" fill="{}"/>)svg", num(x + w - b * 2.4F), num(y + h - chin * 0.5F),
          m.screen == DisplayModelScreen::Lit ? "#7ee0a8" : "#5a5f6b"
      );
    }
    if (m.selected) {
      const float o = m.ringOffset;
      body += std::format(
          R"svg(<path d="{}" fill="none" stroke="{}" stroke-width="{}"/>)svg",
          rrect(x - o, y - o, w + 2.0F * o, h + 2.0F * o, {radii[0] + o, radii[1] + o, radii[2] + o, radii[3] + o}),
          hex(m.accent), num(m.ringWidth)
      );
      const float edge = o + m.ringWidth * 0.5F;
      ext.grow(x - edge, y - edge);
      ext.grow(x + w + edge, y + h + edge);
    }

    DisplayModelArt art;
    art.x = std::floor(ext.x0 - 2.0F);
    art.y = std::floor(ext.y0 - 2.0F);
    art.w = std::ceil(ext.x1 + 2.0F) - art.x;
    art.h = std::ceil(ext.y1 + 2.0F) - art.y;
    art.svg = std::format(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="{}" height="{}" viewBox="{} {} {} {}"><defs>{}</defs>{}{}{}</svg>)svg",
        num(art.w), num(art.h), num(art.x), num(art.y), num(art.w), num(art.h), defs, under, back, body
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
