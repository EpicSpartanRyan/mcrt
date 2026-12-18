#include "scene/GreedyMesh.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace mcrt {

namespace {

struct GroupKey {
  uint32_t material;
  uint64_t rect;        // rectángulo del atlas en unorm16 (u0, v0, u1, v1)
  int64_t  plane;       // coordenada del plano * 4096 (redondeada)
  uint8_t  axis, sign, orient;
  bool operator==(const GroupKey& o) const {
    return material == o.material && rect == o.rect && plane == o.plane && axis == o.axis && sign == o.sign &&
           orient == o.orient;
  }
};
struct GroupKeyHash {
  size_t operator()(const GroupKey& k) const {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(k.material); mix(k.rect); mix(k.rect >> 32); mix(uint64_t(k.plane)); mix(k.axis | (k.sign << 2) | (uint32_t(k.orient) << 3));
    return size_t(h);
  }
};
struct Group {
  float plane = 0.0f;                    // coordenada exacta del plano (de la primera cara)
  int   tl00u, tl00v, du_u, du_v, dv_u, dv_v;  // UV en "baldosas": esquina (0,0) y derivadas por bloque
  bool  random = false;                  // bloque con variantes de rotación aleatorias
  int   firstDet = 0;
  bool  sawRotation = false, sawMirror = false;
  std::vector<std::pair<int64_t, int64_t>> cells;  // esquina mínima (u, v) de cada cara 1x1
  std::vector<uint32_t> sources;         // primer triángulo original de cada cara (por si no se fusiona)
};

inline uint64_t cellKey(int64_t a, int64_t b) { return (uint64_t(uint32_t(int32_t(a))) << 32) | uint32_t(int32_t(b)); }

}  // namespace

bool hasRandomRotation(const std::string& blockId) {
  // Lista sacada de los blockstates de Java 1.21 (variantes en array con y/x/mirrored distintos)
  static const std::unordered_set<std::string> ids = {
      "bedrock", "black_concrete_powder", "blue_concrete_powder", "brown_concrete_powder", "cyan_concrete_powder",
      "deepslate", "dirt", "dirt_path", "grass_block", "gray_concrete_powder", "green_concrete_powder",
      "infested_deepslate", "infested_stone", "light_blue_concrete_powder", "light_gray_concrete_powder",
      "lime_concrete_powder", "magenta_concrete_powder", "mycelium", "netherrack", "orange_concrete_powder",
      "pink_concrete_powder", "podzol", "purple_concrete_powder", "red_concrete_powder", "red_sand", "rooted_dirt",
      "sand", "sculk", "stone", "white_concrete_powder", "yellow_concrete_powder"};
  std::string id = blockId;
  if (id.rfind("minecraft:", 0) == 0) id = id.substr(10);
  if (auto p = id.find_first_of("[@"); p != std::string::npos) id = id.substr(0, p);
  return ids.count(id) > 0;
}

GreedyStats greedyMerge(std::vector<MeshTri>& tris, std::vector<gpu::Vertex>& verts,
                        const std::vector<gpu::Material>& materials, std::vector<glm::vec4>& tileRects,
                        uint32_t maxSize) {
  GreedyStats st;
  st.trianglesIn = tris.size();
  std::unordered_map<GroupKey, Group, GroupKeyHash> groups;
  // (rectángulo, flags) -> índice en tileRects. Flags en el signo: z < 0 = girar al azar por bloque,
  // w < 0 = espejo al azar por bloque.
  std::map<std::pair<uint64_t, int>, uint32_t> rectIds;
  for (size_t i = 0; i < tileRects.size(); ++i) {
    const glm::vec4& r = tileRects[i];
    auto q = [](float x) { return uint64_t(std::lround(std::abs(x) * 65535.0f)) & 0xFFFF; };
    int flags = (r.z < 0.0f ? 1 : 0) | (r.w < 0.0f ? 2 : 0);
    rectIds[{q(r.x) | (q(r.y) << 16) | (q(r.x + std::abs(r.z)) << 32) | (q(r.y + std::abs(r.w)) << 48), flags}] = uint32_t(i);
  }
  std::vector<char> consumed(tris.size(), 0);

  for (size_t i = 0; i + 1 < tris.size(); ++i) {
    const MeshTri& t0 = tris[i];
    const MeshTri& t1 = tris[i + 1];
    if (t0.material != t1.material || t0.tile || t1.tile) continue;
    if (materials[t0.material].emitMode != EMIT_NONE) continue;
    // Los dos triángulos de un quad comparten 2 vértices: 4 distintos en total
    uint32_t ids[4];
    int n = 0;
    for (uint32_t v : {t0.a, t0.b, t0.c, t1.a, t1.b, t1.c}) {
      bool seen = false;
      for (int k = 0; k < n; ++k) seen = seen || ids[k] == v;
      if (!seen) {
        if (n == 4) { n = 5; break; }
        ids[n++] = v;
      }
    }
    if (n != 4) continue;
    glm::vec3 p[4];
    for (int k = 0; k < 4; ++k) p[k] = verts[ids[k]].pos;
    glm::vec3 mn = glm::min(glm::min(p[0], p[1]), glm::min(p[2], p[3]));
    glm::vec3 mx = glm::max(glm::max(p[0], p[1]), glm::max(p[2], p[3]));
    glm::vec3 ext = mx - mn;
    int axis = -1, flat = 0;
    for (int a = 0; a < 3; ++a)
      if (ext[a] < 1e-4f) { axis = a; ++flat; }
    if (flat != 1) continue;
    const int ua = (axis + 1) % 3, va = (axis + 2) % 3;
    // Cara completa de bloque: 1x1 y alineada a la rejilla en el plano
    if (std::abs(ext[ua] - 1.0f) > 1e-4f || std::abs(ext[va] - 1.0f) > 1e-4f) continue;
    if (std::abs(mn[ua] - std::round(mn[ua])) > 1e-4f || std::abs(mn[va] - std::round(mn[va])) > 1e-4f) continue;
    // UV: rectángulo del atlas y esquina de baldosa (0/1) de cada vértice
    uint32_t u0 = 0xFFFF, v0 = 0xFFFF, u1 = 0, v1 = 0;
    for (int k = 0; k < 4; ++k) {
      uint32_t uv = verts[ids[k]].uv, u = uv & 0xFFFF, v = uv >> 16;
      u0 = std::min(u0, u); v0 = std::min(v0, v); u1 = std::max(u1, u); v1 = std::max(v1, v);
    }
    if (u1 <= u0 || v1 <= v0) continue;
    int tlu[2][2], tlv[2][2], found = 0;
    bool ok = true;
    for (int k = 0; k < 4 && ok; ++k) {
      int da = p[k][ua] - mn[ua] > 0.5f, db = p[k][va] - mn[va] > 0.5f;
      uint32_t uv = verts[ids[k]].uv, u = uv & 0xFFFF, v = uv >> 16;
      if ((u != u0 && u != u1) || (v != v0 && v != v1)) ok = false;
      tlu[da][db] = u == u1;
      tlv[da][db] = v == v1;
      found |= 1 << (da * 2 + db);
    }
    if (!ok || found != 15) continue;
    // Mapeo afín (rotaciones/espejos de 90°), no "estirado" en diagonal
    if (tlu[1][1] != tlu[1][0] + tlu[0][1] - tlu[0][0] || tlv[1][1] != tlv[1][0] + tlv[0][1] - tlv[0][0]) continue;
    // Sentido de la normal (los triángulos ya están orientados como la normal del GLB)
    auto windingSign = [&](const MeshTri& t) {
      glm::vec3 nrm = glm::cross(verts[t.b].pos - verts[t.a].pos, verts[t.c].pos - verts[t.a].pos);
      return nrm[axis] > 0.0f ? 1 : 0;
    };
    int sign = windingSign(t0);
    if (windingSign(t1) != sign) continue;

    uint64_t rkey = uint64_t(u0) | (uint64_t(v0) << 16) | (uint64_t(u1) << 32) | (uint64_t(v1) << 48);
    // Bloques con rotación aleatoria (hierba, tierra, arena, piedra...): se unen sin mirar la
    // orientación de cada cara y el shader vuelve a girar cada bloque al azar.
    const bool random = t0.randomRotation != 0;
    const uint8_t orient =
        random ? 0x80 : uint8_t(tlu[0][0] | tlv[0][0] << 1 | tlu[1][0] << 2 | tlv[1][0] << 3 | tlu[0][1] << 4 | tlv[0][1] << 5);
    GroupKey key{t0.material, rkey, std::llround(double(p[0][axis]) * 4096.0), uint8_t(axis), uint8_t(sign), orient};
    Group& g = groups[key];
    const int du_u = tlu[1][0] - tlu[0][0], du_v = tlv[1][0] - tlv[0][0];
    const int dv_u = tlu[0][1] - tlu[0][0], dv_v = tlv[0][1] - tlv[0][0];
    const int det = du_u * dv_v - du_v * dv_u;
    if (g.cells.empty()) {
      g.random = random;
      g.firstDet = det;
      g.plane = p[0][axis];
      g.tl00u = tlu[0][0];
      g.tl00v = tlv[0][0];
      g.du_u = tlu[1][0] - tlu[0][0];
      g.du_v = tlv[1][0] - tlv[0][0];
      g.dv_u = tlu[0][1] - tlu[0][0];
      g.dv_v = tlv[0][1] - tlv[0][0];
    } else if (random) {
      if (det != g.firstDet) g.sawMirror = true;
      else if (du_u != g.du_u || du_v != g.du_v || dv_u != g.dv_u || dv_v != g.dv_v) g.sawRotation = true;
    }
    g.cells.push_back({int64_t(std::llround(mn[ua])), int64_t(std::llround(mn[va]))});
    g.sources.push_back(uint32_t(i));
    consumed[i] = consumed[i + 1] = 1;
    ++i;
  }

  // Triángulos que no se fusionan, tal cual
  std::vector<MeshTri> outTris;
  outTris.reserve(tris.size() / 2);
  for (size_t i = 0; i < tris.size(); ++i)
    if (!consumed[i]) outTris.push_back(tris[i]);

  // Rectángulos codiciosos por grupo: crecer en u y luego en v
  for (auto& [key, g] : groups) {
    st.facesMerged += g.cells.size();
    std::unordered_set<uint64_t> cells;
    cells.reserve(g.cells.size() * 2);
    for (auto& c : g.cells) cells.insert(cellKey(c.first, c.second));
    std::sort(g.cells.begin(), g.cells.end(), [](auto& x, auto& y) { return x.second != y.second ? x.second < y.second : x.first < y.first; });
    const int ua = (key.axis + 1) % 3, va = (key.axis + 2) % 3;
    const int flags = g.random ? ((g.sawRotation ? 1 : 0) | (g.sawMirror ? 2 : 0)) : 0;
    uint32_t rect;
    if (auto it = rectIds.find({key.rect, flags}); it != rectIds.end()) {
      rect = it->second;
    } else if (tileRects.size() < 0xFFFE) {  // índice de 16 bits
      rect = uint32_t(tileRects.size());
      float u0 = float(key.rect & 0xFFFF), v0 = float((key.rect >> 16) & 0xFFFF);
      float u1 = float((key.rect >> 32) & 0xFFFF), v1 = float(key.rect >> 48);
      tileRects.push_back(glm::vec4(u0 / 65535.0f, v0 / 65535.0f, (flags & 1 ? -1.0f : 1.0f) * (u1 - u0) / 65535.0f,
                                    (flags & 2 ? -1.0f : 1.0f) * (v1 - v0) / 65535.0f));
      rectIds[{key.rect, flags}] = rect;
    } else {  // sin hueco para más rectángulos (índice de 16 bits): estas caras se quedan como estaban
      for (uint32_t src : g.sources) {
        outTris.push_back(tris[src]);
        outTris.push_back(tris[src + 1]);
      }
      st.facesMerged -= g.cells.size();
      continue;
    }
    for (auto& c : g.cells) {
      if (!cells.count(cellKey(c.first, c.second))) continue;
      int64_t W = 1, H = 1;
      while (W < maxSize && cells.count(cellKey(c.first + W, c.second))) ++W;
      while (H < maxSize) {
        bool row = true;
        for (int64_t a = 0; a < W && row; ++a) row = cells.count(cellKey(c.first + a, c.second + H)) > 0;
        if (!row) break;
        ++H;
      }
      for (int64_t b = 0; b < H; ++b)
        for (int64_t a = 0; a < W; ++a) cells.erase(cellKey(c.first + a, c.second + b));

      // 4 vértices nuevos; UV = coordenadas enteras de baldosa + 32768 (unorm16 reinterpretado)
      uint32_t base = uint32_t(verts.size());
      const int64_t corners[4][2] = {{0, 0}, {W, 0}, {W, H}, {0, H}};
      // Las coordenadas de baldosa parten de la posición del bloque (módulo 256): así el giro
      // aleatorio del shader depende del bloque y no se repite en cada rectángulo
      const int64_t ou = ((c.first % 256) + 256) % 256, ov = ((c.second % 256) + 256) % 256;
      for (auto& cr : corners) {
        gpu::Vertex v{};
        v.pos[key.axis] = g.plane;
        v.pos[ua] = float(c.first + cr[0]);
        v.pos[va] = float(c.second + cr[1]);
        int64_t lu = g.tl00u + (ou + cr[0]) * g.du_u + (ov + cr[1]) * g.dv_u;
        int64_t lv = g.tl00v + (ou + cr[0]) * g.du_v + (ov + cr[1]) * g.dv_v;
        v.uv = uint32_t(lu + 32768) | (uint32_t(lv + 32768) << 16);
        verts.push_back(v);
      }
      MeshTri ta{base, base + 1, base + 2, key.material, rect + 1, 0, 0};
      MeshTri tb{base, base + 2, base + 3, key.material, rect + 1, 0, 0};
      glm::vec3 nrm = glm::cross(verts[base + 1].pos - verts[base].pos, verts[base + 2].pos - verts[base].pos);
      if ((nrm[key.axis] > 0.0f ? 1 : 0) != key.sign) {
        std::swap(ta.b, ta.c);
        std::swap(tb.b, tb.c);
      }
      outTris.push_back(ta);
      outTris.push_back(tb);
      ++st.rectangles;
    }
  }
  tris.swap(outTris);
  st.trianglesOut = tris.size();
  return st;
}

size_t cullInteriorFaces(std::vector<MeshTri>& tris, const std::vector<gpu::Vertex>& verts, bool onlyLeaves) {
  // Clave: eje, plano y celda (enteros) de una cara 1x1 alineada a la rejilla -> primer triángulo de
  // cada cara con normal positiva / negativa
  struct Faces { int64_t pos = -1, neg = -1; bool mixed = false; };
  std::unordered_map<uint64_t, Faces> faces;
  auto key = [](int axis, int64_t plane, int64_t u, int64_t v) {
    // 20 bits por coordenada (+-524288 bloques) y 2 de eje: sobra para cualquier escena que quepa en VRAM
    auto c = [](int64_t x) { return uint64_t(x + (1 << 19)) & 0xFFFFF; };
    return uint64_t(axis) << 60 | c(plane) << 40 | c(u) << 20 | c(v);
  };
  auto isInt = [](float x) { return std::abs(x - std::round(x)) < 1e-4f; };
  for (size_t i = 0; i + 1 < tris.size(); ++i) {
    const MeshTri& t0 = tris[i];
    const MeshTri& t1 = tris[i + 1];
    if ((onlyLeaves && (!t0.leaves || !t1.leaves)) || t0.tile || t1.tile) continue;
    uint32_t ids[4];
    int n = 0;
    for (uint32_t v : {t0.a, t0.b, t0.c, t1.a, t1.b, t1.c}) {
      bool seen = false;
      for (int k = 0; k < n; ++k) seen = seen || ids[k] == v;
      if (!seen) {
        if (n == 4) { n = 5; break; }
        ids[n++] = v;
      }
    }
    if (n != 4) continue;
    glm::vec3 mn(verts[ids[0]].pos), mx(mn);
    for (int k = 1; k < 4; ++k) {
      mn = glm::min(mn, verts[ids[k]].pos);
      mx = glm::max(mx, verts[ids[k]].pos);
    }
    const glm::vec3 ext = mx - mn;
    int axis = -1, flat = 0;
    for (int a = 0; a < 3; ++a)
      if (ext[a] < 1e-4f) { axis = a; ++flat; }
    if (flat != 1) continue;
    const int ua = (axis + 1) % 3, va = (axis + 2) % 3;
    if (std::abs(ext[ua] - 1.0f) > 1e-4f || std::abs(ext[va] - 1.0f) > 1e-4f) continue;
    if (!isInt(mn[axis]) || !isInt(mn[ua]) || !isInt(mn[va])) continue;
    auto sign = [&](const MeshTri& t) {
      return glm::cross(verts[t.b].pos - verts[t.a].pos, verts[t.c].pos - verts[t.a].pos)[axis] > 0.0f;
    };
    const bool positive = sign(t0);
    if (sign(t1) != positive) continue;
    if (t1.block != t0.block) continue;
    Faces& f = faces[key(axis, std::llround(mn[axis]), std::llround(mn[ua]), std::llround(mn[va]))];
    int64_t& slot = positive ? f.pos : f.neg;
    if (slot >= 0) f.mixed = true;  // dos caras en el mismo sentido y sitio: no tocar
    slot = int64_t(i);
    ++i;  // el segundo triángulo del quad
  }
  std::vector<char> drop(tris.size(), 0);
  size_t culled = 0;
  for (auto& [k, f] : faces)
    if (f.pos >= 0 && f.neg >= 0 && !f.mixed && tris[size_t(f.pos)].block != tris[size_t(f.neg)].block) {
      for (int64_t i : {f.pos, f.neg}) drop[size_t(i)] = drop[size_t(i) + 1] = 1;
      culled += 2;
    }
  if (culled) {
    size_t w = 0;
    for (size_t i = 0; i < tris.size(); ++i)
      if (!drop[i]) tris[w++] = tris[i];
    tris.resize(w);
  }
  return culled;
}

void compactVertices(std::vector<std::vector<MeshTri>*> lists, std::vector<gpu::Vertex>& verts) {
  std::vector<uint32_t> remap(verts.size(), UINT32_MAX);
  std::vector<gpu::Vertex> out;
  out.reserve(verts.size());
  for (auto* list : lists)
    for (auto& t : *list)
      for (uint32_t* idx : {&t.a, &t.b, &t.c}) {
        uint32_t& r = remap[*idx];
        if (r == UINT32_MAX) {
          r = uint32_t(out.size());
          out.push_back(verts[*idx]);
        }
        *idx = r;
      }
  verts.swap(out);
}

}  // namespace mcrt
