#include "app/CaptureGuides.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace mcrt {

namespace {

constexpr float kPhi = 1.6180339887f;

struct Rgb {
  float r, g, b;
};
constexpr Rgb kWhite{255, 255, 255}, kBlack{0, 0, 0}, kGold{255, 212, 90}, kOrange{255, 179, 90},
    kViolet{198, 155, 255}, kActionSafe{157, 255, 157}, kTitleSafe{255, 227, 122}, kSharp{40, 220, 90},
    kNear{60, 140, 255}, kFar{255, 150, 40}, kPeak{255, 40, 40};

// Lienzo RGB de 8 bits con mezcla por cobertura
struct Canvas {
  int                   w, h;
  std::vector<uint8_t>& px;
  void blend(int x, int y, Rgb c, float a) {
    if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.0f) return;
    a = std::min(a, 1.0f);
    uint8_t* p = &px[(size_t(y) * w + x) * 3];
    p[0] = uint8_t(p[0] + (c.r - p[0]) * a + 0.5f);
    p[1] = uint8_t(p[1] + (c.g - p[1]) * a + 0.5f);
    p[2] = uint8_t(p[2] + (c.b - p[2]) * a + 0.5f);
  }
  // Segmento con antialias (cobertura por distancia); dash > 0 = trazos de 'dash' px y huecos de gap
  void line(float x0, float y0, float x1, float y1, Rgb c, float width, float alpha, float dash = 0.0f,
            float gap = 0.0f) {
    const float hw = width * 0.5f;
    const int bx0 = std::max(0, int(std::floor(std::min(x0, x1) - hw - 1))),
              bx1 = std::min(w - 1, int(std::ceil(std::max(x0, x1) + hw + 1)));
    const int by0 = std::max(0, int(std::floor(std::min(y0, y1) - hw - 1))),
              by1 = std::min(h - 1, int(std::ceil(std::max(y0, y1) + hw + 1)));
    const float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, len = std::sqrt(len2);
    for (int y = by0; y <= by1; ++y)
      for (int x = bx0; x <= bx1; ++x) {
        const float px0 = x + 0.5f - x0, py0 = y + 0.5f - y0;
        const float t = len2 > 0.0f ? std::clamp((px0 * dx + py0 * dy) / len2, 0.0f, 1.0f) : 0.0f;
        const float ex = px0 - t * dx, ey = py0 - t * dy;
        const float cov = std::clamp(hw + 0.5f - std::sqrt(ex * ex + ey * ey), 0.0f, 1.0f);
        if (cov <= 0.0f) continue;
        if (dash > 0.0f && std::fmod(t * len, dash + gap) > dash) continue;
        blend(x, y, c, cov * alpha);
      }
  }
  void disk(float cx, float cy, float r, Rgb c, float alpha) {
    for (int y = int(cy - r - 1); y <= int(cy + r + 1); ++y)
      for (int x = int(cx - r - 1); x <= int(cx + r + 1); ++x) {
        const float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy);
        blend(x, y, c, std::clamp(r + 0.5f - d, 0.0f, 1.0f) * alpha);
      }
  }
  void rect(float x0, float y0, float x1, float y1, Rgb c, float width, float alpha, float dash = 0.0f,
            float gap = 0.0f) {
    line(x0, y0, x1, y0, c, width, alpha, dash, gap);
    line(x1, y0, x1, y1, c, width, alpha, dash, gap);
    line(x1, y1, x0, y1, c, width, alpha, dash, gap);
    line(x0, y1, x0, y0, c, width, alpha, dash, gap);
  }
};

// Fuente de mapa de bits 5 x 7 (solo lo que usan las etiquetas)
const char* glyph(char ch) {
  struct G {
    char        c;
    const char* rows;  // 7 filas de 5 bits
  };
  static const G font[] = {
      {'A', "01110100011000111111100011000110001"}, {'B', "11110100011000111110100011000111110"},
      {'C', "01110100011000010000100001000101110"}, {'D', "11110100011000110001100011000111110"},
      {'E', "11111100001000011110100001000011111"}, {'F', "11111100001000011110100001000010000"},
      {'G', "01110100011000010111100011000101111"}, {'H', "10001100011000111111100011000110001"},
      {'I', "01110001000010000100001000010001110"}, {'J', "00111000100001000010000101001001100"},
      {'K', "10001100101010011000101001001010001"}, {'L', "10000100001000010000100001000011111"},
      {'M', "10001110111010110101100011000110001"}, {'N', "10001100011100110101100111000110001"},
      {'O', "01110100011000110001100011000101110"}, {'P', "11110100011000111110100001000010000"},
      {'Q', "01110100011000110001101011001001101"}, {'R', "11110100011000111110101001001010001"},
      {'S', "01111100001000001110000010000111110"}, {'T', "11111001000010000100001000010000100"},
      {'U', "10001100011000110001100011000101110"}, {'V', "10001100011000110001100010101000100"},
      {'W', "10001100011000110101101011010101010"}, {'X', "10001100010101000100010101000110001"},
      {'Y', "10001100010101000100001000010000100"}, {'Z', "11111000010001000100010001000011111"},
      {'0', "01110100011001110101110011000101110"}, {'1', "00100011000010000100001000010001110"},
      {'2', "01110100010000100010001000100011111"}, {'3', "11111000100010000010000011000101110"},
      {'4', "00010001100101010010111110001000010"}, {'5', "11111100001111000001000011000101110"},
      {'6', "00110010001000011110100011000101110"}, {'7', "11111000010001000100010000100001000"},
      {'8', "01110100011000101110100011000101110"}, {'9', "01110100011000101111000010001001100"},
      {'%', "11000110010001000100010001001100011"}, {'.', "00000000000000000000000000110001100"},
      {':', "00000011000110000000011000110000000"}, {'-', "00000000000000011111000000000000000"},
      {'/', "00000000010001000100010001000000000"}, {'<', "00010001000100010000010000010000010"},
      {'>', "01000001000001000001000100010001000"},
  };
  for (const G& g : font)
    if (g.c == ch) return g.rows;
  return nullptr;
}

// Texto con borde negro (se lee sobre cualquier fondo). align: 0 izquierda, 1 centrado. y = centro
void text(Canvas& cv, float x, float y, const std::string& s, Rgb c, int scale, int align = 0) {
  const int adv = 6 * scale, gh = 7 * scale;
  const int tw = int(s.size()) * adv - scale;
  int x0 = int(std::lround(align == 1 ? x - tw * 0.5f : x)), y0 = int(std::lround(y - gh * 0.5f));
  auto draw = [&](int ox, int oy, Rgb col) {
    for (size_t i = 0; i < s.size(); ++i) {
      const char* g = glyph(char(std::toupper(static_cast<unsigned char>(s[i]))));
      if (!g) continue;
      for (int r = 0; r < 7; ++r)
        for (int k = 0; k < 5; ++k)
          if (g[r * 5 + k] == '1')
            for (int sy = 0; sy < scale; ++sy)
              for (int sx = 0; sx < scale; ++sx)
                cv.blend(x0 + int(i) * adv + k * scale + sx + ox, y0 + r * scale + sy + oy, col, 1.0f);
    }
  };
  for (int oy = -1; oy <= 1; ++oy)
    for (int ox = -1; ox <= 1; ++ox)
      if (ox || oy) draw(ox * std::max(1, scale / 2), oy * std::max(1, scale / 2), kBlack);
  draw(0, 0, c);
}

int labelScale(int h) { return std::max(1, int(std::lround(h / 300.0f))); }

// Letras de columna abajo y números de fila a la izquierda (en las 4 imágenes, para cruzarlas)
void cellLabels(Canvas& cv, Rgb c) {
  const int s = labelScale(cv.h);
  const float cw = float(cv.w) / kGuideCols, ch = float(cv.h) / kGuideRows;
  for (int i = 0; i < kGuideCols; ++i)
    text(cv, (i + 0.5f) * cw, cv.h - 5.0f * s, std::string(1, char('A' + i)), c, s, 1);
  for (int j = 0; j < kGuideRows; ++j) text(cv, 2.0f * s, (j + 0.5f) * ch, std::to_string(j + 1), c, s, 0);
}

void drawGrid(Canvas& cv) {
  const float cw = float(cv.w) / kGuideCols, ch = float(cv.h) / kGuideRows;
  for (int i = 1; i < kGuideCols; ++i) cv.line(i * cw, 0, i * cw, float(cv.h), kWhite, 1.0f, 0.55f);
  for (int j = 1; j < kGuideRows; ++j) cv.line(0, j * ch, float(cv.w), j * ch, kWhite, 1.0f, 0.55f);
  const float r = std::max(1.5f, cv.h / 300.0f);
  for (int i = 0; i < kGuideCols; ++i)
    for (int j = 0; j < kGuideRows; ++j) {
      cv.disk((i + 0.5f) * cw, (j + 0.5f) * ch, r + 1.0f, kBlack, 0.7f);
      cv.disk((i + 0.5f) * cw, (j + 0.5f) * ch, r, kWhite, 0.95f);
    }
  cellLabels(cv, kWhite);
}

// Espiral áurea: cuadrados de Fibonacci en un marco 1 x 1/phi estirado al encuadre (como Blender),
// con el ojo abajo a la derecha
void drawGolden(Canvas& cv) {
  for (float f : {1.0f / 3.0f, 2.0f / 3.0f}) {
    cv.line(cv.w * f, 0, cv.w * f, float(cv.h), kWhite, 1.5f, 0.8f, 8.0f, 6.0f);
    cv.line(0, cv.h * f, float(cv.w), cv.h * f, kWhite, 1.5f, 0.8f, 8.0f, 6.0f);
  }
  const float FW = 1.0f, FH = 1.0f / kPhi;
  float rx = 0, ry = 0, rw = FW, rh = FH;
  auto X = [&](float v) { return v / FW * cv.w; };
  auto Y = [&](float v) { return v / FH * cv.h; };
  const float lw = std::max(2.0f, cv.h / 240.0f);
  for (int i = 0, dir = 0; i < 10; ++i, dir = (dir + 1) % 4) {
    float s, sx, sy, cx, cy, a0;
    if (dir == 0) { s = rh; sx = rx; sy = ry; cx = sx + s; cy = sy + s; a0 = 180; rx += s; rw -= s; }
    else if (dir == 1) { s = rw; sx = rx; sy = ry; cx = sx; cy = sy + s; a0 = 270; ry += s; rh -= s; }
    else if (dir == 2) { s = rh; sx = rx + rw - s; sy = ry; cx = sx; cy = sy; a0 = 0; rw -= s; }
    else { s = rw; sx = rx; sy = ry + rh - s; cx = sx + s; cy = sy; a0 = 90; rh -= s; }
    cv.rect(X(sx), Y(sy), X(sx + s), Y(sy + s), kGold, 1.0f, 0.45f);
    float px = 0, py = 0;
    for (int t = 0; t <= 24; ++t) {
      const float a = (a0 + 90.0f * t / 24.0f) * 3.14159265f / 180.0f;
      const float qx = X(cx + s * std::cos(a)), qy = Y(cy + s * std::sin(a));
      if (t) cv.line(px, py, qx, qy, kGold, lw, 0.95f);
      px = qx;
      py = qy;
    }
  }
  cellLabels(cv, kWhite);
}

void drawComposition(Canvas& cv) {
  const float W = float(cv.w), H = float(cv.h);
  // Recorte 1:1 centrado: fuera, oscurecido
  const float cw = std::min(W, H), cx0 = (W - cw) * 0.5f, cy0 = (H - cw) * 0.5f;
  for (int y = 0; y < cv.h; ++y)
    for (int x = 0; x < cv.w; ++x)
      if (x < cx0 || x >= cx0 + cw || y < cy0 || y >= cy0 + cw) cv.blend(x, y, kBlack, 0.55f);
  cv.rect(cx0, cy0, cx0 + cw, cy0 + cw, kWhite, 1.5f, 0.9f);
  const int s = labelScale(cv.h);
  text(cv, cx0 + cw - 6.0f * s, cy0 + 8.0f * s, "1:1", kWhite, s, 1);
  // Rejilla phi (38,2 % y 61,8 %)
  for (float f : {1.0f - 1.0f / kPhi, 1.0f / kPhi}) {
    cv.line(W * f, 0, W * f, H, kOrange, 1.8f, 0.9f);
    cv.line(0, H * f, W, H * f, kOrange, 1.8f, 0.9f);
  }
  // Triángulos áureos: diagonal y las perpendiculares desde las otras dos esquinas
  auto foot = [&](float px, float py, float ax, float ay, float bx, float by, float& fx, float& fy) {
    const float dx = bx - ax, dy = by - ay, t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy);
    fx = ax + t * dx;
    fy = ay + t * dy;
  };
  float f1x, f1y, f2x, f2y;
  foot(W, 0, 0, 0, W, H, f1x, f1y);
  foot(0, H, 0, 0, W, H, f2x, f2y);
  cv.line(0, 0, W, H, kViolet, 1.8f, 0.9f);
  cv.line(W, 0, f1x, f1y, kViolet, 1.8f, 0.9f);
  cv.line(0, H, f2x, f2y, kViolet, 1.8f, 0.9f);
  // Zonas seguras: acción 93 %, título 80 %
  struct Safe {
    float       f;
    Rgb         c;
    const char* label;
  };
  for (const Safe& z : {Safe{0.93f, kActionSafe, "ACCION 93%"}, Safe{0.80f, kTitleSafe, "TITULO 80%"}}) {
    const float w = W * z.f, h = H * z.f, x = (W - w) * 0.5f, y = (H - h) * 0.5f;
    cv.rect(x, y, x + w, y + h, z.c, 1.5f, 0.9f, 10.0f, 6.0f);
    text(cv, x + 4.0f * s, y + 6.0f * s, z.label, z.c, s, 0);
  }
  cellLabels(cv, kWhite);
}

void drawFocus(Canvas& cv, const GuideInput& in) {
  const int W = cv.w, H = cv.h;
  // Luminancia de la captura para el peaking
  std::vector<float> lum(size_t(W) * H);
  for (size_t i = 0; i < lum.size(); ++i) {
    const uint8_t* p = &(*in.rgb)[i * 3];
    lum[i] = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
  }
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const int dx = std::min(in.dw - 1, x * in.dw / W), dy = std::min(in.dh - 1, y * in.dh / H);
      const float d = in.depth.empty() ? -1.0f : in.depth[size_t(dy) * in.dw + dx];
      const float coc = circleOfConfusionPx(in.lens, d, in.cocHeightPx > 0 ? in.cocHeightPx : H);
      const bool sharp = coc < 1.0f;
      const bool nearer = !sharp && d > 0.0f && d < in.lens.focus;
      cv.blend(x, y, sharp ? kSharp : nearer ? kNear : kFar, 0.45f);
      if (sharp && x > 0 && y > 0 && x < W - 1 && y < H - 1) {
        const size_t i = size_t(y) * W + x;
        const float gx = lum[i + 1] - lum[i - 1], gy = lum[i + W] - lum[i - W];
        if (gx * gx + gy * gy > 48.0f * 48.0f) cv.blend(x, y, kPeak, 1.0f);
      }
    }
  cellLabels(cv, kWhite);
  // Leyenda
  const int s = labelScale(H);
  const float y0 = 8.0f * s, x0 = W - 4.0f * s - 13 * 6 * s;
  text(cv, x0, y0, "NITIDO", kSharp, s);
  text(cv, x0, y0 + 10.0f * s, "MAS CERCA", kNear, s);
  text(cv, x0, y0 + 20.0f * s, "MAS LEJOS", kFar, s);
  text(cv, x0, y0 + 30.0f * s, "PEAKING", kPeak, s);
}

}  // namespace

float circleOfConfusionPx(const GuideLens& l, float depth, int heightPx) {
  if (!l.dof || l.radius <= 0.0f || l.focus <= 0.0f) return 0.0f;
  const float F = 0.5f * float(heightPx) / std::max(l.tanHalfFovY, 1e-4f);  // focal en píxeles
  // En el plano de enfoque, el haz de un punto a 'depth' mide 2r|z - S|/z; visto desde S, en píxeles
  const float rel = depth > 0.0f ? std::abs(depth - l.focus) / depth : 1.0f;
  return 2.0f * l.radius * rel / l.focus * F;
}

void sharpRange(const GuideLens& l, int heightPx, float& nearD, float& farD) {
  nearD = 0.0f;
  farD = -1.0f;
  if (!l.dof || l.radius <= 0.0f || l.focus <= 0.0f) return;
  const float F = 0.5f * float(heightPx) / std::max(l.tanHalfFovY, 1e-4f);
  const float k = l.focus / (2.0f * l.radius * F);  // |z - S| / z < k
  nearD = l.focus / (1.0f + k);
  farD = k < 1.0f ? l.focus / (1.0f - k) : -1.0f;
}

GuideImages drawGuides(const GuideInput& in) {
  GuideImages out;
  out.grid = out.golden = out.focus = out.composition = *in.rgb;
  Canvas g{in.w, in.h, out.grid};
  drawGrid(g);
  Canvas s{in.w, in.h, out.golden};
  drawGolden(s);
  Canvas f{in.w, in.h, out.focus};
  drawFocus(f, in);
  Canvas c{in.w, in.h, out.composition};
  drawComposition(c);
  return out;
}

bool cellToUv(const std::string& cell, float x, float y, float& u, float& v, std::string& error) {
  std::string c;
  for (char ch : cell)
    if (!std::isspace(static_cast<unsigned char>(ch))) c += char(std::toupper(static_cast<unsigned char>(ch)));
  if (c.size() != 2 || c[0] < 'A' || c[0] >= char('A' + kGuideCols) || c[1] < '1' || c[1] >= char('1' + kGuideRows)) {
    error = "celda no válida: \"" + cell + "\" (columnas A-P, filas 1-9, p. ej. F4)";
    return false;
  }
  if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 1.0f || std::abs(y) > 1.0f) {
    error = "x e y van de -1 a 1 dentro de la celda (0, 0 = centro)";
    return false;
  }
  u = (float(c[0] - 'A') + 0.5f + 0.5f * x) / kGuideCols;
  v = (float(c[1] - '1') + 0.5f + 0.5f * y) / kGuideRows;
  return true;
}

std::string uvToCell(float u, float v) {
  const int i = std::clamp(int(u * kGuideCols), 0, kGuideCols - 1), j = std::clamp(int(v * kGuideRows), 0, kGuideRows - 1);
  return std::string(1, char('A' + i)) + char('1' + j);
}

}  // namespace mcrt
